#include "PCH.h"

#include "Spells.h"

#include "Abilities.h"
#include "Mcm.h"
#include "Sff.h"
#include "Skills.h"
#include "RealCast.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <deque>
#include <mutex>
#include <random>
#include <unordered_map>
#include <unordered_set>

namespace fai::spells
{
    namespace
    {
        constexpr const char* kPlugin = "FollowerAutoInstinct.esp";
        constexpr RE::FormID  kVaryOn = 0x916;  // FAI_SpellVaryOn

        constexpr std::size_t kRecentMemory = 8;      // attack casts the penalty looks back on
        constexpr float       kRecentPenalty = 0.5F;  // the last spell again: x0.5, the one before: x0.75...
        constexpr double      kHoldSeconds = 3.0;     // a draw stands at least this long once its spell is cast
        constexpr double      kMaxHoldSeconds = 15.0; // and never longer than this
        constexpr float       kDrawCap = 0.6931472F;  // ln 2: a draw moves a score at most x2 or /2
        constexpr double      kSeenSeconds = 5.0;     // an attack spell scored this recently counts as a choice

        RE::TESGlobal* g_varyGlob = nullptr;
        RE::TESGlobal* g_selfGlob = nullptr;  // 917 (1.2) FAI_SpellSelfOn: area spells around oneself

        constexpr RE::FormID kSelfOn = 0x917;
        constexpr float      kFeetToUnits = 22.0F;     // the engine's ring size for a spell's area (feet)
        constexpr float      kKeepOutMargin = 160.0F;  // the player may walk in during the charge
        constexpr double     kAreaCooldown = 12.0;     // one area cast per follower this often at most
        std::unordered_map<RE::FormID, double> g_areaNext;  // main thread only

        std::atomic<bool> g_vary{ false };

        struct Draw
        {
            float           factor{ 1.0F };
            double          at{ -1.0 };
            RE::ActorHandle target;
            std::uint32_t   casts{ 0 };  // its spell's casts when drawn
            RE::FormID      spell{ 0 };  // an entry address can come back for another spell
        };

        // one follower in one fight, across the engine's controller swaps (out of combat past the grace, it is forgotten)
        struct Mind
        {
            std::unordered_map<const void*, Draw>         draws;   // by entry: each hand has its own
            std::deque<RE::FormID>                        recent;  // attack spells cast, newest first
            std::unordered_map<RE::FormID, std::uint32_t> casts;
            std::unordered_set<RE::FormID>                attacks;  // spells scored here as attacks
            std::unordered_map<RE::FormID, double>        seen;     // attack spells with a score above 0, when
        };

        std::mutex                             g_lock;  // AI threads score, the game thread casts and ticks
        std::unordered_map<RE::FormID, Mind>   g_minds;
        std::unordered_set<RE::FormID>         g_members;
        std::unordered_map<RE::FormID, double> g_outSince;  // followers seen out of combat
        constexpr double                       kOutGrace = 2.0;  // IsInCombat flickers
        std::unordered_set<int>                g_saidClass;  // (entry class, category) pairs logged once a session
        std::mt19937_64                        g_rng{ std::random_device{}() };

        double Now()
        {
            using namespace std::chrono;
            return duration<double>(steady_clock::now().time_since_epoch()).count();
        }

        float Recency(const Mind& a_mind, RE::FormID a_spell)
        {
            float factor = 1.0F;
            float penalty = kRecentPenalty;
            for (const auto id : a_mind.recent) {
                if (id == a_spell) {
                    factor *= 1.0F - penalty;
                }
                penalty *= 0.5F;
            }
            return factor;
        }

        float NewDraw()
        {
            // Gumbel noise around its mean, capped: most draws stay near x1, none past x2 or /2
            std::uniform_real_distribution<double> u(1e-9, 1.0 - 1e-9);
            const double                           g = -std::log(-std::log(u(g_rng))) - 0.5772156649;
            return static_cast<float>(std::exp(std::clamp(static_cast<float>(g), -kDrawCap, kDrawCap)));
        }

        // the follower whose entry this is, if it is one of the group's (any thread)
        RE::Actor* MemberOf(RE::CombatController* a_controller)
        {
            if (!a_controller) {
                return nullptr;
            }
            auto ptr = a_controller->attackerHandle.get();
            auto* a = ptr.get();
            return a && !a->IsPlayerRef() ? a : nullptr;
        }

        RE::SpellItem* SpellOf(RE::CombatInventoryItem* a_entry)
        {
            auto* form = a_entry ? a_entry->item : nullptr;
            return form && form->GetFormType() == RE::FormType::Spell ? static_cast<RE::SpellItem*>(form) : nullptr;
        }

        float OnScore(std::size_t a_class, RE::CombatInventoryItem* a_entry, RE::CombatController* a_controller, float a_engine)
        {
            if (a_controller && a_engine > 0.0F) {
                // (1.2) a real cast of ours is in flight: the AI keeps its hands off
                if (auto att = a_controller->attackerHandle.get(); att && realcast::Busy(att.get())) {
                    return 0.0F;
                }
            }
            if (!g_vary.load() || a_engine <= 0.0F) {
                return a_engine;
            }
            const int category = static_cast<int>(a_entry->GetCategory());
            auto*     spell = SpellOf(a_entry);
            auto* actor = spell ? MemberOf(a_controller) : nullptr;
            if (!actor) {
                return a_engine;
            }
            const double now = Now();
            const auto   id = spell->GetFormID();
            std::scoped_lock l(g_lock);
            if (!g_members.contains(actor->GetFormID())) {
                return a_engine;
            }
            if (g_saidClass.insert(static_cast<int>(a_class) * 16 + category).second) {
                spdlog::info("spells: entry class {} category {} (first seen: {} of {})", a_class, category, spell->GetName(), actor->GetName());
            }
            if (category != 0) {
                return a_engine;  // only the attack category: heals, wards and buffs keep the engine's choice
            }
            // the engine swaps controllers mid-fight, even back and forth: the mind is the follower's, not the controller's
            auto& mind = g_minds[actor->GetFormID()];
            mind.attacks.insert(id);
            mind.seen[id] = now;
            // weapons share this category: with one spell only, a draw would just trade it for the dagger
            const auto choices = std::count_if(mind.seen.begin(), mind.seen.end(), [&](const auto& kv) { return now - kv.second <= kSeenSeconds; });
            if (choices < 2) {
                return a_engine;
            }
            auto&      d = mind.draws[a_entry];
            const auto target = a_controller->targetHandle;
            const auto c = mind.casts.find(id);
            const auto casts = c != mind.casts.end() ? c->second : 0U;
            if (d.at < 0.0 || d.spell != id || d.target != target || now - d.at > kMaxHoldSeconds || (casts != d.casts && now - d.at >= kHoldSeconds)) {
                d = Draw{ NewDraw(), now, target, casts, id };
            }
            return a_engine * Recency(mind, id) * d.factor;
        }

        // the attack spells' entries, one vtable each: every class has its own original
        constexpr std::size_t kTables = 6;
        using ScoreFn = float (*)(RE::CombatInventoryItem*, RE::CombatController*);
        std::array<ScoreFn, kTables> g_score{};

        template <std::size_t I>
        struct Hook
        {
            static float Score(RE::CombatInventoryItem* a_entry, RE::CombatController* a_controller)
            {
                return OnScore(I, a_entry, a_controller, g_score[I](a_entry, a_controller));
            }
            static void Install(REL::VariantID a_table)
            {
                REL::Relocation<std::uintptr_t> vtbl{ a_table };
                g_score[I] = reinterpret_cast<ScoreFn>(vtbl.write_vfunc(0x0C, Score));
            }
        };

        struct CastSink : RE::BSTEventSink<RE::TESSpellCastEvent>
        {
            RE::BSEventNotifyControl ProcessEvent(const RE::TESSpellCastEvent* a_event, RE::BSTEventSource<RE::TESSpellCastEvent>*) override
            {
                auto* actor = a_event && a_event->object ? a_event->object->As<RE::Actor>() : nullptr;
                if (!actor) {
                    return RE::BSEventNotifyControl::kContinue;
                }
                realcast::OnCastEvent(actor, a_event->spell);  // (1.2) a real cast of ours has left the hand
                if (!abilities::IsCarrier(a_event->spell)) {
                    skills::OnCast(actor, a_event->spell);
                }  // (1.2) the school trains after the fight
                std::scoped_lock l(g_lock);
                auto             it = g_minds.find(actor->GetFormID());
                if (it == g_minds.end() || !it->second.attacks.contains(a_event->spell)) {
                    return RE::BSEventNotifyControl::kContinue;  // heals and buffs neither count nor age the others
                }
                auto& mind = it->second;
                mind.recent.push_front(a_event->spell);
                if (mind.recent.size() > kRecentMemory) {
                    mind.recent.pop_back();
                }
                ++mind.casts[a_event->spell];
                auto* spell = RE::TESForm::LookupByID(a_event->spell);
                std::string last;
                for (std::size_t i = 1; i < mind.recent.size() && i < 4; ++i) {
                    auto* f = RE::TESForm::LookupByID(mind.recent[i]);
                    last += i > 1 ? ", " : "";
                    last += f ? f->GetName() : "?";
                }
                spdlog::info("spells: {} cast {} (before: {})", actor->GetName(), spell ? spell->GetName() : "?", last.empty() ? "-" : last);
                return RE::BSEventNotifyControl::kContinue;
            }
        };
        CastSink g_castSink;
    }

    void ResolveForms()
    {
        auto* dh = RE::TESDataHandler::GetSingleton();
        g_varyGlob = dh ? dh->LookupForm<RE::TESGlobal>(kVaryOn, kPlugin) : nullptr;
        g_selfGlob = dh ? dh->LookupForm<RE::TESGlobal>(kSelfOn, kPlugin) : nullptr;
        spdlog::info("spells: options {}/{}", g_varyGlob != nullptr, g_selfGlob != nullptr);
    }

    void Install()
    {
        using namespace RE;
        Hook<0>::Install(VTABLE_CombatInventoryItemMagicT_CombatInventoryItemMagic_CombatMagicCasterOffensive_[0]);
        Hook<1>::Install(VTABLE_CombatInventoryItemMagicT_CombatInventoryItemMagic_CombatMagicCasterScript_[0]);
        Hook<2>::Install(VTABLE_CombatInventoryItemMagicT_CombatInventoryItemMagic_CombatMagicCasterTargetEffect_[0]);
        Hook<3>::Install(VTABLE_CombatInventoryItemMagicT_CombatInventoryItemMagic_CombatMagicCasterStagger_[0]);
        Hook<4>::Install(VTABLE_CombatInventoryItemMagicT_CombatInventoryItemMagic_CombatMagicCasterParalyze_[0]);
        Hook<5>::Install(VTABLE_CombatInventoryItemMagicT_CombatInventoryItemMagic_CombatMagicCasterDisarm_[0]);
        if (auto* src = ScriptEventSourceHolder::GetSingleton()) {
            src->AddEventSink<TESSpellCastEvent>(&g_castSink);
        }
        spdlog::info("spells: score hooks installed ({} entry classes)", kTables);
    }

    void Reset()
    {
        std::scoped_lock l(g_lock);
        g_minds.clear();
        g_members.clear();
        g_outSince.clear();
        g_areaNext.clear();
    }

    void Update(const std::vector<RE::Actor*>& a_followers)
    {
        g_vary = mcm::Enabled() && g_varyGlob && g_varyGlob->value != 0.0F;
        std::scoped_lock l(g_lock);
        g_members.clear();
        for (auto* f : a_followers) {
            if (f) {
                g_members.insert(f->GetFormID());
            }
        }
        // a follower out of the group, or out of combat past the grace: its fight is forgotten
        const double now = Now();
        for (auto* f : a_followers) {
            if (!f || f->IsInCombat()) {
                if (f) {
                    g_outSince.erase(f->GetFormID());
                }
            } else {
                g_outSince.try_emplace(f->GetFormID(), now);
            }
        }
        std::erase_if(g_outSince, [](const auto& kv) { return !g_members.contains(kv.first); });
        std::erase_if(g_minds, [&](const auto& kv) {
            auto it = g_outSince.find(kv.first);
            return (it != g_outSince.end() && now - it->second >= kOutGrace) || !g_members.contains(kv.first);
        });
    }

    namespace
    {
        // the ring a self spell burns around its caster: 0 when it has no damage ring
        float RingOf(const RE::SpellItem* a_spell)
        {
            float radius = 0.0F;
            for (auto* e : a_spell->effects) {
                auto* base = e ? e->baseEffect : nullptr;
                if (!base || !base->IsHostile() || base->data.flags.any(RE::EffectSetting::EffectSettingData::Flag::kNoArea) || e->GetArea() == 0) {
                    continue;
                }
                using A = RE::EffectSetting::Archetype;
                const auto arch = base->GetArchetype();
                if (arch != A::kValueModifier && arch != A::kPeakValueModifier && arch != A::kDualValueModifier) {
                    continue;
                }
                const auto av = base->data.primaryAV;
                if (av != RE::ActorValue::kHealth && av != RE::ActorValue::kMagicka && av != RE::ActorValue::kStamina) {
                    continue;
                }
                radius = (std::max)(radius, static_cast<float>(e->GetArea()) * kFeetToUnits);
            }
            return radius;
        }

        // the follower's widest area spell around itself that it can pay for now
        RE::SpellItem* AreaSpellOf(RE::Actor* a_actor, float& a_ring)
        {
            RE::SpellItem* best = nullptr;
            a_ring = 0.0F;
            const float have = a_actor->AsActorValueOwner()->GetActorValue(RE::ActorValue::kMagicka);
            auto consider = [&](RE::SpellItem* a_spell) {
                if (!a_spell || a_spell->GetSpellType() != RE::MagicSystem::SpellType::kSpell ||
                    a_spell->GetDelivery() != RE::MagicSystem::Delivery::kSelf ||
                    a_spell->GetCastingType() != RE::MagicSystem::CastingType::kFireAndForget) {
                    return;
                }
                const float ring = RingOf(a_spell);
                if (ring > a_ring && a_spell->CalculateMagickaCost(a_actor) <= have) {
                    best = a_spell;
                    a_ring = ring;
                }
            };
            if (auto* npc = a_actor->GetActorBase()) {
                if (auto* list = npc->GetSpellList(); list && list->spells) {
                    for (std::uint32_t i = 0; i < list->numSpells; ++i) {
                        consider(list->spells[i]);
                    }
                }
            }
            for (auto* sp : a_actor->GetActorRuntimeData().addedSpells) {
                consider(sp);
            }
            return best;
        }

        // anyone the ring must not touch stands in it (or close to it): every living actor that is neither an enemy
        // nor covered by a friendly fire protection (guards, townsfolk, a horse). The player is shielded from the
        // caster instead (sff::ShieldPlayer), so a ring around a follower fighting beside the player still goes off
        bool KeptOut(const RE::NiPoint3& a_at, RE::FormID a_self, float a_ring, const std::unordered_set<RE::FormID>& a_enemies)
        {
            const float reach = a_ring + kKeepOutMargin;
            auto*       player = RE::PlayerCharacter::GetSingleton();
            const bool  bySff = sff::FriendlyFireBySff();
            auto* lists = RE::ProcessLists::GetSingleton();
            if (!lists) {
                return true;
            }
            for (const auto& h : lists->highActorHandles) {
                auto a = h.get();
                if (!a || a->GetFormID() == a_self || a->IsDead() || a_enemies.contains(a->GetFormID()) || sff::Covers(a->GetFormID()) ||
                    (bySff && sff::Member(a.get()))) {
                    continue;  // an enemy, or one of ours the protection covers (SFF's own for its followers)
                }
                if (player && a->IsInCombat() && a->IsHostileToActor(player)) {
                    continue;  // an enemy that joined after the list was made
                }
                if (a_at.GetDistance(a->GetPosition()) <= reach) {
                    return true;
                }
            }
            return false;
        }

        int InRing(const RE::NiPoint3& a_at, float a_ring, const std::vector<RE::ActorHandle>& a_enemies)
        {
            int n = 0;
            for (const auto& h : a_enemies) {
                auto e = h.get();
                n += e && !e->IsDead() && a_at.GetDistance(e->GetPosition()) <= a_ring ? 1 : 0;
            }
            return n;
        }
    }

    void Area(double a_now, const std::vector<RE::Actor*>& a_followers, const std::vector<RE::Actor*>& a_allies,
        const std::vector<RE::Actor*>& a_enemies)
    {
        (void)a_allies;  // the keep-out looks at every actor nearby
        std::erase_if(g_areaNext, [&](const auto& kv) {
            return std::none_of(a_followers.begin(), a_followers.end(), [&](RE::Actor* f) { return f && f->GetFormID() == kv.first; });
        });
        if (!mcm::Enabled() || !g_selfGlob || g_selfGlob->value == 0.0F || !sff::FriendlyOn() || a_enemies.empty()) {
            return;  // no ring that may burn the group
        }
        std::vector<RE::ActorHandle>   enemies;
        std::unordered_set<RE::FormID> enemyIds;
        for (auto* e : a_enemies) {
            if (e && !e->IsDead()) {
                enemies.push_back(e->GetHandle());
                enemyIds.insert(e->GetFormID());
            }
        }
        for (auto* f : a_followers) {
            if (!f || f->IsDead() || !f->IsInCombat() || f->AsActorState()->IsBleedingOut() || realcast::Busy(f)) {
                continue;
            }
            const auto id = f->GetFormID();
            if (auto it = g_areaNext.find(id); it != g_areaNext.end() && a_now < it->second) {
                continue;
            }
            float ring = 0.0F;
            auto* spell = AreaSpellOf(f, ring);
            if (!spell) {
                continue;
            }
            const auto at = f->GetPosition();
            int        in = 0;
            int        around = 0;
            RE::Actor* closest = nullptr;
            float      best = 0.0F;
            for (auto* e : a_enemies) {
                if (!e || e->IsDead()) {
                    continue;
                }
                const float d = at.GetDistance(e->GetPosition());
                around += d <= ring * 2.0F ? 1 : 0;
                if (d <= ring) {
                    ++in;
                    if (!closest || d < best) {
                        closest = e;
                        best = d;
                    }
                }
            }
            // two enemies in the ring, or the only one around
            if (in == 0 || in < (std::min)(2, around) || KeptOut(at, id, ring, enemyIds)) {
                continue;
            }
            g_areaNext[id] = a_now + kAreaCooldown;  // also when the cast fails: no retry every tick
            auto check = [handle = f->GetHandle(), id, ring, enemyIds, enemies]() {
                auto a = handle.get();
                if (!a) {
                    return false;
                }
                const auto now = a->GetPosition();
                const bool ok = sff::FriendlyOn() && InRing(now, ring, enemies) > 0 && !KeptOut(now, id, ring, enemyIds);
                if (!ok) {
                    spdlog::info("spells: {} calls its area spell off (no enemy in the ring, or someone unprotected in it)", a->GetName());
                }
                return ok;
            };
            const std::string name = f->GetName();
            const std::string what = spell->GetName();
            if (realcast::Start(f, spell, closest, [name, what, id](bool fired) {
                    spdlog::info("spells: {} area spell {} {}", name, what, fired ? "cast" : "not cast");
                    if (fired) {
                        sff::ShieldPlayer(id, 12.0);  // the burn lasts after the cast
                    }
                }, check)) {
                sff::ShieldPlayer(id, spell->GetChargeTime() + 12.0);  // the charge, the cast and the burn after it
                spdlog::info("spells: {} begins {} around itself ({} enemies in {:.0f} u)", name, what, in, ring);
            } else {
                g_areaNext[id] = a_now + 3.0;  // (1.2.1) the hand was busy (another cast, the FAE's heal): try again soon
            }
        }
    }
}
