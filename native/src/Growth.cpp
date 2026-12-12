#include "PCH.h"

#include "Growth.h"

#include "Mcm.h"
#include "Party.h"

#include <array>
#include <chrono>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

namespace fai::growth
{
    namespace
    {
        constexpr const char* kPlugin = "FollowerAutoInstinct.esp";

        // FollowerAutoInstinct.esp (tools/PluginGen/formids.txt, pinned)
        constexpr RE::FormID kGrowOn = 0x8BA;
        constexpr RE::FormID kWeightFirst = 0x8BB;  // per class: health, magicka, stamina (3 in a row), 9 classes
        // per value (health, magicka, stamina, 0x15 apart): the effect, then 10 "+" abilities (1, 2, 4 .. 512),
        // then 10 "-" abilities
        constexpr RE::FormID kFxFirst = 0x8D6, kFxStride = 0x15;
        constexpr int        kBits = 10;
        constexpr int        kMaxDelta = (1 << kBits) - 1;  // 1023

        constexpr int kDefW[mcm::kClassCount][3] = {
            { 4, 0, 2 }, { 3, 0, 3 }, { 2, 0, 4 }, { 2, 1, 3 }, { 2, 4, 0 }, { 2, 3, 1 }, { 2, 4, 0 }, { 3, 3, 0 }, { 2, 2, 2 },
        };
        constexpr RE::ActorValue kAv[3] = { RE::ActorValue::kHealth, RE::ActorValue::kMagicka, RE::ActorValue::kStamina };

        using Triple = std::array<int, 3>;

        RE::TESGlobal*   g_on = nullptr;
        RE::TESGlobal*   g_w[mcm::kClassCount][3] = {};
        RE::SpellItem*   g_spell[3][2][kBits] = {};  // value, sign (0 +, 1 -), bit
        bool             g_ready = false;            // every ability found
        std::unordered_map<RE::FormID, Triple> g_applied;  // follower ref -> what its abilities add now (main thread)
        std::unordered_set<RE::FormID>         g_warned;   // fixed-stat followers already logged
        std::unordered_set<RE::FormID>         g_checked;  // loaded non-members already checked for our abilities
        std::unordered_set<RE::FormID>         g_back;     // (1.1.6) abilities taken off for a save: back on even mid-fight
        std::chrono::steady_clock::time_point  g_lentAt{};  // when they came off: never back in the same frame

        int PointsPerLevel()
        {
            if (auto* gs = RE::GameSettingCollection::GetSingleton()) {
                if (auto* s = gs->GetSetting("iAVDhmsLevelUp")) {
                    return std::clamp(s->GetInteger(), 0, 100);
                }
            }
            return 10;
        }

        // the game's split (CK wiki "Class", UESP Skyrim:Classes): the highest weight first (ties: health,
        // magicka, stamina), each takes floor(left * w / weights left), the last one takes what is left
        Triple Split(int a_points, const Triple& a_w)
        {
            Triple out{ 0, 0, 0 };
            std::array<int, 3> order{ 0, 1, 2 };
            std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return a_w[a] > a_w[b]; });
            int left = a_points;
            int wLeft = a_w[0] + a_w[1] + a_w[2];
            if (wLeft <= 0 || a_points <= 0) {
                return out;
            }
            for (int i = 0; i < 3; ++i) {
                const int v = order[i];
                if (i == 2) {
                    out[v] = left;
                    break;
                }
                const int share = wLeft > 0 ? static_cast<int>((static_cast<long long>(left) * a_w[v]) / wLeft) : 0;
                out[v] = share;
                left -= share;
                wLeft -= a_w[v];
            }
            return out;
        }

        // the MCM's weights for a class: 0..6 each and 6 in total, else the defaults
        Triple Weights(int a_class)
        {
            Triple w{};
            int    sum = 0;
            for (int v = 0; v < 3; ++v) {
                const float f = g_w[a_class][v] ? g_w[a_class][v]->value : static_cast<float>(kDefW[a_class][v]);
                w[v] = std::clamp(static_cast<int>(f + 0.5F), 0, 6);
                sum += w[v];
            }
            if (sum != 6) {
                return { kDefW[a_class][0], kDefW[a_class][1], kDefW[a_class][2] };
            }
            return w;
        }

        // the follower's own weights and level points, or false (stats typed by hand, no class)
        bool Own(RE::Actor* a, Triple& a_w, int& a_points)
        {
            auto* npc = a ? a->GetActorBase() : nullptr;
            // stats from a template ("Use Stats"): the class and auto calc are the template's; a leveled list in
            // the chain can't be read, so that follower is left as is
            for (int depth = 0; npc && npc->UsesTemplate() && npc->actorData.templateUseFlags.any(RE::ACTOR_BASE_DATA::TEMPLATE_USE_FLAG::kStats);
                 ++depth) {
                auto* next = npc->baseTemplateForm ? npc->baseTemplateForm->As<RE::TESNPC>() : nullptr;
                if (!next || depth >= 8) {
                    return false;
                }
                npc = next;
            }
            if (!npc || !npc->HasAutoCalcStats() || !npc->npcClass) {
                return false;
            }
            const auto& cw = npc->npcClass->data.attributeWeights;
            a_w = { cw.health, cw.magicka, cw.stamina };
            if (a_w[0] + a_w[1] + a_w[2] <= 0) {
                return false;
            }
            a_points = std::max(static_cast<int>(a->GetLevel()) - 1, 0) * PointsPerLevel();
            return true;
        }

        Triple Delta(const Triple& a_own, const Triple& a_want, int a_points)
        {
            const Triple from = Split(a_points, a_own), to = Split(a_points, a_want);
            Triple d{};
            for (int v = 0; v < 3; ++v) {
                d[v] = std::clamp(to[v] - from[v], -kMaxDelta, kMaxDelta);
            }
            return d;
        }

        // what the follower's abilities add right now
        Triple ReadApplied(RE::Actor* a)
        {
            Triple t{ 0, 0, 0 };
            for (int v = 0; v < 3; ++v) {
                for (int b = 0; b < kBits; ++b) {
                    if (a->HasSpell(g_spell[v][0][b])) {
                        t[v] += 1 << b;
                    }
                    if (a->HasSpell(g_spell[v][1][b])) {
                        t[v] -= 1 << b;
                    }
                }
            }
            return t;
        }

        Triple& Applied(RE::Actor* a)
        {
            const auto [it, added] = g_applied.try_emplace(a->GetFormID(), Triple{ 0, 0, 0 });
            if (added) {
                it->second = ReadApplied(a);
            }
            return it->second;
        }

        // one value from a_old to a_new: first every change that raises it (new "+", "-" no longer needed), then
        // every change that lowers it, so it never goes below the new value (a heal before covers that one)
        void SetValue(RE::Actor* a, int v, int a_old, int a_new)
        {
            auto bitsOf = [](int x, int sign) { return (sign == 0 ? (x > 0 ? x : 0) : (x < 0 ? -x : 0)); };
            const int haveP = bitsOf(a_old, 0), wantP = bitsOf(a_new, 0), haveN = bitsOf(a_old, 1), wantN = bitsOf(a_new, 1);
            for (int b = 0; b < kBits; ++b) {
                const int m = 1 << b;
                if (!(haveP & m) && (wantP & m)) {
                    a->AddSpell(g_spell[v][0][b]);
                }
                if ((haveN & m) && !(wantN & m)) {
                    a->RemoveSpell(g_spell[v][1][b]);
                }
            }
            for (int b = 0; b < kBits; ++b) {
                const int m = 1 << b;
                if ((haveP & m) && !(wantP & m)) {
                    a->RemoveSpell(g_spell[v][0][b]);
                }
                if (!(haveN & m) && (wantN & m)) {
                    a->AddSpell(g_spell[v][1][b]);
                }
            }
        }

        void Apply(RE::Actor* a, Triple& a_have, const Triple& a_want, const char* a_why, bool a_log = true)
        {
            if (a_have == a_want) {
                return;
            }
            // health going down: heal first so at least 10% of the new maximum is left (never a death by it)
            const int dH = a_want[0] - a_have[0];
            if (dH < 0) {
                auto*       o = a->AsActorValueOwner();
                const float cur = o->GetActorValue(RE::ActorValue::kHealth);
                const float newMax = a->GetActorValueMax(RE::ActorValue::kHealth) + static_cast<float>(dH);
                const float floor = std::max(1.0F, newMax * 0.1F);
                if (cur + static_cast<float>(dH) < floor) {
                    o->RestoreActorValue(RE::ActorValue::kHealth, floor - (cur + static_cast<float>(dH)));
                }
            }
            for (int v = 0; v < 3; ++v) {
                if (a_have[v] != a_want[v]) {
                    SetValue(a, v, a_have[v], a_want[v]);
                }
            }
            if (a_log) {
                spdlog::info("growth: {} ({:08X}) {:+d}/{:+d}/{:+d} -> {:+d}/{:+d}/{:+d} ({})", a->GetDisplayFullName(), a->GetFormID(), a_have[0], a_have[1],
                    a_have[2], a_want[0], a_want[1], a_want[2], a_why);
            }
            a_have = a_want;
        }

        bool On() { return g_ready && mcm::Enabled() && (!g_on || g_on->value != 0.0F) && std::strcmp(party::Blocker(), "Paths of the Companion") != 0; }
    }

    void ResolveForms()
    {
        auto* dh = RE::TESDataHandler::GetSingleton();
        if (!dh) {
            return;
        }
        g_on = dh->LookupForm<RE::TESGlobal>(kGrowOn, kPlugin);
        int globals = 0, spells = 0;
        for (int c = 0; c < mcm::kClassCount; ++c) {
            for (int v = 0; v < 3; ++v) {
                g_w[c][v] = dh->LookupForm<RE::TESGlobal>(kWeightFirst + static_cast<RE::FormID>(c * 3 + v), kPlugin);
                globals += g_w[c][v] != nullptr;
            }
        }
        for (int v = 0; v < 3; ++v) {
            for (int s = 0; s < 2; ++s) {
                for (int b = 0; b < kBits; ++b) {
                    const RE::FormID id = kFxFirst + static_cast<RE::FormID>(v) * kFxStride + 1 + static_cast<RE::FormID>(s * kBits + b);
                    g_spell[v][s][b] = dh->LookupForm<RE::SpellItem>(id, kPlugin);
                    spells += g_spell[v][s][b] != nullptr;
                }
            }
        }
        g_ready = spells == 3 * 2 * kBits;
        spdlog::info("growth forms: option {} weights {}/27 abilities {}/60, {} points per level", g_on != nullptr, globals, spells, PointsPerLevel());
    }

    void Reset()
    {
        g_back.clear();
        g_applied.clear();
        g_warned.clear();
        g_checked.clear();
    }

    void Update(const std::vector<RE::Actor*>& a_followers)
    {
        if (!g_ready || std::chrono::steady_clock::now() - g_lentAt < std::chrono::milliseconds(250)) {
            return;  // a save just took them off: not back in the same frame (they would stay with no effect)
        }
        const bool                     on = On();
        std::unordered_set<RE::FormID> here;
        for (auto* f : a_followers) {
            if (!f || !mcm::IsGroupMember(f)) {
                continue;
            }
            here.insert(f->GetFormID());
            const bool back = g_back.contains(f->GetFormID());
            if (!f->Is3DLoaded() || (f->IsInCombat() && !back)) {
                continue;  // between fights only: no maximum moves in the middle of one (but what a save took off)
            }
            if (back) {
                g_back.erase(f->GetFormID());
            }
            Triple own{}, want{ 0, 0, 0 };
            int    points = 0;
            const int c = mcm::ClassNow(f);
            if (on && c >= 0 && c < mcm::kClassCount) {
                if (Own(f, own, points)) {
                    want = Delta(own, Weights(c), points);
                } else if (g_warned.insert(f->GetFormID()).second) {
                    spdlog::info("growth: {} ({:08X}) has fixed stats (no auto calc): left as is", f->GetDisplayFullName(), f->GetFormID());
                }
            }
            Apply(f, Applied(f), want, on ? "class" : "option off");
        }
        // an ex-follower that kept our abilities across a load (dismissed while unloaded or fighting): each loaded
        // actor is checked once per session, and one that has them goes on the list below
        if (auto* pl = RE::ProcessLists::GetSingleton()) {
            for (auto& h : pl->highActorHandles) {
                auto  p = h.get();
                auto* a = p.get();
                if (!a || a->IsPlayerRef() || here.contains(a->GetFormID()) || !g_checked.insert(a->GetFormID()).second ||
                    g_applied.contains(a->GetFormID())) {
                    continue;
                }
                if (const Triple t = ReadApplied(a); t != Triple{ 0, 0, 0 }) {
                    g_applied[a->GetFormID()] = t;
                    spdlog::info("growth: {} ({:08X}) kept {:+d}/{:+d}/{:+d} out of the group: taking it off", a->GetDisplayFullName(), a->GetFormID(), t[0], t[1], t[2]);
                }
            }
        }
        // followers that left the group (or are out of reach): their own growth back, once loaded and calm
        for (auto it = g_applied.begin(); it != g_applied.end();) {
            if (here.contains(it->first)) {
                ++it;
                continue;
            }
            auto* a = RE::TESForm::LookupByID<RE::Actor>(it->first);
            if (!a) {
                it = g_applied.erase(it);
                continue;
            }
            if (a->IsInCombat() || !a->Is3DLoaded()) {
                ++it;
                continue;
            }
            Apply(a, it->second, Triple{ 0, 0, 0 }, "left the group");
            it = g_applied.erase(it);
        }
    }

    // (1.1.6) A save keeps what an NPC's ability did to a value, even with the spell gone (Follower Tactics,
    // measured in game): with the mod removed, the follower would keep the difference. So the abilities come off
    // just before the game writes, and the next tick puts them back (also mid-fight, for those only). Not in a task
    // right after the write: an ability taken off and put back in the same frame stays listed with no effect on the
    // value (seen in game 12/12). The engine takes the value off and puts it back by itself.
    void BeforeSave()
    {
        if (!g_ready) {
            return;
        }
        int  members = 0, others = 0;
        int  kept = 0;
        auto take = [&](RE::Actor* a, Triple& t) {
            // not bleeding out, loaded (no process: the modifier may not move) and not so hurt that taking the health
            // off would need a heal (the save would heal her): those few keep it in this save
            if (!a || a->IsDead() || t == Triple{ 0, 0, 0 }) {
                return;
            }
            bool keep = a->IsBleedingOut() || !a->Is3DLoaded();
            if (!keep && t[0] > 0) {
                const float cur = a->AsActorValueOwner()->GetActorValue(RE::ActorValue::kHealth);
                const float newMax = a->GetActorValueMax(RE::ActorValue::kHealth) - static_cast<float>(t[0]);
                keep = cur - static_cast<float>(t[0]) < std::max(1.0F, newMax * 0.1F);
            }
            if (keep) {
                ++kept;
                return;
            }
            const bool member = mcm::IsGroupMember(a);
            Apply(a, t, Triple{ 0, 0, 0 }, "save", false);  // t becomes 0: the bookkeeping says what is on
            if (member) {
                g_back.insert(a->GetFormID());
                ++members;
            } else {
                ++others;
            }
        };
        for (auto& [id, t] : g_applied) {
            take(RE::TESForm::LookupByID<RE::Actor>(id), t);
        }
        // loaded actors not seen yet this session (a save from 1.1.5 or older still carries the abilities): off for
        // good, the tick puts them back if they are in the group
        if (auto* pl = RE::ProcessLists::GetSingleton()) {
            for (auto& h : pl->highActorHandles) {
                auto  p = h.get();
                auto* a = p.get();
                if (a && !a->IsPlayerRef() && !g_applied.contains(a->GetFormID())) {
                    Triple t = ReadApplied(a);
                    take(a, t);
                }
            }
        }
        g_lentAt = std::chrono::steady_clock::now();
        if (members + others + kept > 0) {
            spdlog::info("growth: abilities off for the save ({} in the group, {} others), back on the next tick; {} kept (down, away or badly hurt)",
                members, others, kept);
        }
    }

    std::vector<std::string> Preview(int a_class, int a_health, int a_magicka, int a_stamina)
    {
        std::vector<std::string> out;
        if (a_class < 0 || a_class >= mcm::kClassCount) {
            return out;
        }
        Triple want{ std::clamp(a_health, 0, 6), std::clamp(a_magicka, 0, 6), std::clamp(a_stamina, 0, 6) };
        if (want[0] + want[1] + want[2] != 6) {
            want = Weights(a_class);
        }
        if (auto* pl = RE::ProcessLists::GetSingleton()) {
            for (auto& h : pl->highActorHandles) {
                auto  p = h.get();
                auto* a = p.get();
                if (!mcm::IsGroupMember(a) || mcm::ClassOf(a) != a_class) {
                    continue;
                }
                const char* n = a->GetDisplayFullName();
                out.push_back(fmt::format("{} ({})", n && *n ? n : "?", a->GetLevel()));
                Triple own{};
                int    points = 0;
                if (!g_ready || !Own(a, own, points)) {
                    out.push_back("-");  // fixed stats: the MCM help explains
                    continue;
                }
                const Triple d = Delta(own, want, points);
                const Triple& have = Applied(a);
                int           val[3];
                for (int v = 0; v < 3; ++v) {
                    val[v] = static_cast<int>(a->GetActorValueMax(kAv[v]) + 0.5F) - have[v] + d[v];
                }
                out.push_back(fmt::format("{} / {} / {}", val[0], val[1], val[2]));
                if (out.size() >= 20) {
                    break;
                }
            }
        }
        if (out.empty()) {
            // nobody in that class: what the weights give at the player's level
            auto*       player = RE::PlayerCharacter::GetSingleton();
            const int   lvl = player ? player->GetLevel() : 1;
            const Triple g = Split(std::max(lvl - 1, 0) * PointsPerLevel(), want);
            out.push_back("$FAI_GrowGain");
            out.push_back(fmt::format("+{} / +{} / +{}", g[0], g[1], g[2]));
        }
        return out;
    }
}
