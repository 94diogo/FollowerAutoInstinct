#include "PCH.h"

#include "Mcm.h"

#include <filesystem>

#include "Growth.h"
#include "Party.h"
#include "Sff.h"
#include "Skills.h"

namespace fai::mcm
{
    namespace
    {
        constexpr const char* kPlugin = "FollowerAutoInstinct.esp";

        // FormIDs from tools/PluginGen/formids.txt (pinned: never change)
        constexpr RE::FormID kEnabled = 0x80D, kNotices = 0x80E, kLines = 0x80F, kShake = 0x810, kLowFlash = 0x811;
        constexpr RE::FormID kClassFirst = 0x812;  // per class: On, Cd, Dur, Cost (4 in a row), 9 classes
        constexpr RE::FormID kReviveCd = 0x836, kClassFaction = 0x837;
        constexpr RE::FormID kTopicFirst = 0x839;  // per line: topic, info A, info B (3 in a row), 10 lines
        // FAE (optional): FAE_Role0..8 factions, same numbers as our classes (FAE_Role9 is never used)
        constexpr const char* kFaePlugin = "FollowerAutoEquip.esp";
        constexpr RE::FormID  kFaeRoleFirst = 0x8A3;

        constexpr float kDefCd[kClassCount] = { 20, 45, 60, 40, 25, 40, 60, 45, 30 };
        constexpr float kDefDur[kClassCount] = { 8, 10, 10, 3, 0, 6, 30, 15, 15 };
        constexpr float kDefCost[kClassCount] = { 30, 25, 50, 30, 40, 60, 80, 30, 40 };  // (1.2) Paladin 50 -> 30

        RE::TESGlobal*  g_enabled = nullptr;
        RE::TESGlobal*  g_notices = nullptr;
        RE::TESGlobal*  g_lines = nullptr;
        RE::TESGlobal*  g_shake = nullptr;
        RE::TESGlobal*  g_lowFlash = nullptr;
        RE::TESGlobal*  g_on[kClassCount] = {};
        RE::TESGlobal*  g_cd[kClassCount] = {};
        RE::TESGlobal*  g_dur[kClassCount] = {};
        RE::TESGlobal*  g_cost[kClassCount] = {};
        RE::TESGlobal*  g_reviveCd = nullptr;
        RE::TESFaction* g_classFaction = nullptr;
        RE::TESTopic*   g_topics[kLineRevive + 1] = {};
        RE::TESFaction* g_faeRole[kClassCount] = {};  // all null without the FAE

        using Clock = std::chrono::steady_clock;
        Clock::time_point g_lastLine{};  // main thread only

        float Get(const RE::TESGlobal* a_global, float a_default) { return a_global ? a_global->value : a_default; }

        bool ValidClass(int a_class) { return a_class >= 0 && a_class < kClassCount; }

        // ---- Papyrus natives (registered without callableFromTasklets: the VM runs them in sync
        // with the main thread, so reading the process lists here is safe)
        std::vector<RE::Actor*> GetFollowers(RE::StaticFunctionTag*)
        {
            std::vector<RE::Actor*> out;
            auto* pl = RE::ProcessLists::GetSingleton();
            if (!pl) {
                return out;
            }
            for (auto& h : pl->highActorHandles) {
                auto p = h.get();
                auto* a = p.get();
                // a summoned or raised creature (anyone's) is not a follower of its own
                if (IsGroupMember(a)) {
                    out.push_back(a);
                }
            }
            return out;
        }

        std::int32_t DetectClassNative(RE::StaticFunctionTag*, RE::Actor* a_actor) { return a_actor ? DetectClass(a_actor) : -1; }

        std::int32_t FaeRoleNative(RE::StaticFunctionTag*, RE::Actor* a_actor) { return FaeRole(a_actor); }

        RE::BSFixedString GetVersionNative(RE::StaticFunctionTag*) { return kVersion; }

        RE::BSFixedString GetBlockerNative(RE::StaticFunctionTag*) { return party::Blocker(); }
        bool              SffFriendlyNative(RE::StaticFunctionTag*) { return sff::FriendlyFireBySff(); }

        // (1.1) optional mods for the MCM page: 0 Follower Auto Equip, 1 Fuz Ro D'oh, 2 The Dragonborn's Bestiary
        bool ModInstalledNative(RE::StaticFunctionTag*, std::int32_t a_mod)
        {
            auto* dh = RE::TESDataHandler::GetSingleton();
            auto  loaded = [&](std::string_view a_name) {
                return dh && (dh->LookupLoadedModByName(a_name) || dh->LookupLoadedLightModByName(a_name));
            };
            switch (a_mod) {
            case 0:
                return loaded(kFaePlugin);
            case 1:  // an SKSE DLL only, no plugin: found by its file, like the FAE does for FEC
                {
                    std::error_code ec;
                    return std::filesystem::exists("Data/SKSE/Plugins/Fuz Ro D'oh.dll", ec);
                }
            case 2:
                return loaded("Dragonborns Bestiary.esp");
            case 3:  // (1.1.5) SLOP Follower Framework
                return loaded("SFF.esp");
            default:
                return false;
            }
        }

        // (1.1.4) the Growth page's preview: pairs (label, value), see growth::Preview
        std::vector<std::string> GrowPreviewNative(RE::StaticFunctionTag*, std::int32_t a_class, std::int32_t a_h, std::int32_t a_m, std::int32_t a_s)
        {
            return growth::Preview(a_class, a_h, a_m, a_s);
        }

        // (1.2) skills by use: the sheet (names; level and value now per skill) and whether the FAE does it instead
        std::vector<std::string>  SkillNamesNative(RE::StaticFunctionTag*) { return skills::Names(); }
        std::vector<std::int32_t> SkillSheetNative(RE::StaticFunctionTag*, RE::Actor* a_actor) { return skills::Sheet(a_actor); }
        bool                      SkillsByFaeNative(RE::StaticFunctionTag*) { return skills::FaeHasIt(); }
    }

    void ResolveForms()
    {
        auto* dh = RE::TESDataHandler::GetSingleton();
        if (!dh) {
            return;
        }
        auto glob = [&](RE::FormID a_id) { return dh->LookupForm<RE::TESGlobal>(a_id, kPlugin); };
        g_enabled = glob(kEnabled);
        g_notices = glob(kNotices);
        g_lines = glob(kLines);
        g_shake = glob(kShake);
        g_lowFlash = glob(kLowFlash);
        int found = 0;
        for (int c = 0; c < kClassCount; ++c) {
            const RE::FormID base = kClassFirst + static_cast<RE::FormID>(c) * 4;
            g_on[c] = glob(base);
            g_cd[c] = glob(base + 1);
            g_dur[c] = glob(base + 2);
            g_cost[c] = glob(base + 3);
            found += (g_on[c] != nullptr) + (g_cd[c] != nullptr) + (g_dur[c] != nullptr) + (g_cost[c] != nullptr);
        }
        g_reviveCd = glob(kReviveCd);
        g_classFaction = dh->LookupForm<RE::TESFaction>(kClassFaction, kPlugin);
        int topics = 0;
        for (int i = 0; i <= kLineRevive; ++i) {
            g_topics[i] = dh->LookupForm<RE::TESTopic>(kTopicFirst + static_cast<RE::FormID>(i) * 3, kPlugin);
            topics += g_topics[i] != nullptr;
        }
        int fae = 0;
        for (int c = 0; c < kClassCount; ++c) {
            g_faeRole[c] = dh->LookupForm<RE::TESFaction>(kFaeRoleFirst + static_cast<RE::FormID>(c), kFaePlugin);
            fae += g_faeRole[c] != nullptr;
        }
        spdlog::info("mcm forms: enabled {} notices {} lines {} shake {} lowflash {}, class globals {}/36, revive {}, faction {}, topics {}/10, FAE roles {}/9",
            g_enabled != nullptr, g_notices != nullptr, g_lines != nullptr, g_shake != nullptr, g_lowFlash != nullptr, found,
            g_reviveCd != nullptr, g_classFaction != nullptr, topics, fae);
    }

    bool RegisterNatives(RE::BSScript::IVirtualMachine* a_vm)
    {
        a_vm->RegisterFunction("GetFollowers", "FAI_Native", GetFollowers);
        a_vm->RegisterFunction("DetectClass", "FAI_Native", DetectClassNative);
        a_vm->RegisterFunction("FaeRole", "FAI_Native", FaeRoleNative);
        a_vm->RegisterFunction("GetVersion", "FAI_Native", GetVersionNative);
        a_vm->RegisterFunction("GetBlocker", "FAI_Native", GetBlockerNative);
        a_vm->RegisterFunction("SffFriendly", "FAI_Native", SffFriendlyNative);
        a_vm->RegisterFunction("ModInstalled", "FAI_Native", ModInstalledNative);
        a_vm->RegisterFunction("GrowPreview", "FAI_Native", GrowPreviewNative);
        a_vm->RegisterFunction("SkillNames", "FAI_Native", SkillNamesNative);
        a_vm->RegisterFunction("SkillSheet", "FAI_Native", SkillSheetNative);
        a_vm->RegisterFunction("SkillsByFae", "FAI_Native", SkillsByFaeNative);
        spdlog::info("papyrus natives registered (FAI_Native)");
        return true;
    }

    bool  Enabled() { return Get(g_enabled, 1.0F) != 0.0F; }
    bool  Notices() { return Get(g_notices, 1.0F) != 0.0F; }
    bool  Lines() { return Get(g_lines, 1.0F) != 0.0F; }
    float Shake() { return std::clamp(Get(g_shake, 100.0F), 0.0F, 100.0F); }
    bool  LowFlash() { return Get(g_lowFlash, 0.0F) != 0.0F; }
    bool  ClassOn(int a_class) { return ValidClass(a_class) && Get(g_on[a_class], 1.0F) != 0.0F; }
    float Cooldown(int a_class) { return ValidClass(a_class) ? std::max(Get(g_cd[a_class], kDefCd[a_class]), 0.0F) : 0.0F; }
    float Duration(int a_class) { return ValidClass(a_class) ? std::max(Get(g_dur[a_class], kDefDur[a_class]), 0.0F) : 0.0F; }
    float Cost(int a_class) { return ValidClass(a_class) ? std::max(Get(g_cost[a_class], kDefCost[a_class]), 0.0F) : 0.0F; }
    float ReviveCooldown() { return std::max(Get(g_reviveCd, 90.0F), 0.0F); }

    // The FAE's GetAutoRoleRaw, on base skills.
    int DetectClass(RE::Actor* a)
    {
        auto* o = a->AsActorValueOwner();
        auto  b = [&](RE::ActorValue v) { return o->GetBaseActorValue(v); };
        const float oneH = b(RE::ActorValue::kOneHanded), twoH = b(RE::ActorValue::kTwoHanded), bow = b(RE::ActorValue::kArchery);
        const float block = b(RE::ActorValue::kBlock), heavy = b(RE::ActorValue::kHeavyArmor), light = b(RE::ActorValue::kLightArmor);
        const float sneak = b(RE::ActorValue::kSneak), destr = b(RE::ActorValue::kDestruction), conj = b(RE::ActorValue::kConjuration);
        const float resto = b(RE::ActorValue::kRestoration), alter = b(RE::ActorValue::kAlteration), illus = b(RE::ActorValue::kIllusion);

        const float bestMagic = std::max({ destr, conj, resto, alter, illus });
        const float bestMelee = std::max(oneH, twoH);
        const float bestCombat = std::max(bestMelee, bow);
        if (bestMagic > bestCombat) {
            if (resto >= destr && resto >= conj) {
                return heavy >= light && heavy > 25.0F ? kPaladin : kHealer;
            }
            if (conj > destr) {
                return kSummoner;
            }
            if (oneH >= bestMagic - 10.0F) {
                return kSpellsword;
            }
            return kMage;
        }
        if (bow >= bestMelee) {
            return kArcher;
        }
        if (sneak >= bestMelee - 5.0F && light >= heavy && oneH >= twoH) {
            return kAssassin;
        }
        if (block >= twoH && heavy >= light && oneH >= twoH) {
            return kTank;
        }
        if (resto >= 30.0F && heavy >= light) {
            return kPaladin;
        }
        if (destr >= 30.0F && oneH >= twoH && light >= heavy) {
            return kSpellsword;
        }
        return kWarrior;
    }

    bool IsGroupMember(RE::Actor* a_actor)
    {
        auto* a = a_actor;
        if (!a || a->IsDead() || !a->IsPlayerTeammate() || a->IsDisabled() || a->IsDeleted() || a->IsAMount()) {
            return false;
        }
        if (a->GetCommandingActor() || a->IsCommandedActor() || a->IsSummoned()) {
            return false;
        }
        if (auto* st = a->AsActorState(); st && st->IsReanimated()) {
            return false;
        }
        // a reference made at runtime (a copy of a corpse raised by a script, Shallow Graves and the like, whose
        // base may be the vanilla NPC) is a teammate only for the spell. A follower recruited that way is in
        // CurrentFollowerFaction, or the FAE gives it a role, and stays.
        if (a->IsDynamicForm()) {
            static auto* current = RE::TESForm::LookupByID<RE::TESFaction>(0x0005C84E);
            const bool recruited = current && a->GetFactionRank(current, false) >= 0;
            if (!recruited && FaeRole(a) < 0) {
                return false;
            }
        }
        return true;
    }

    int FaeRole(RE::Actor* a_actor)
    {
        if (!a_actor) {
            return -1;
        }
        // the FAE keeps a follower in at most one of them, and only while it looks after it
        for (int c = 0; c < kClassCount; ++c) {
            if (g_faeRole[c] && a_actor->GetFactionRank(g_faeRole[c], false) >= 0) {
                return c;
            }
        }
        return -1;
    }

    bool FaeInstalled()
    {
        for (auto* f : g_faeRole) {
            if (f) {
                return true;
            }
        }
        return false;
    }

    int ArcherPlan(RE::Actor* a_actor)
    {
        auto* fac = g_faeRole[kArcher];
        if (!a_actor || !fac) {
            return kPlanBow;
        }
        const auto r = a_actor->GetFactionRank(fac, false);
        return (r == kPlanSword || r == kPlanFallBack) ? r : kPlanBow;
    }

    int ClassOf(RE::Actor* a_actor)
    {
        if (!a_actor) {
            return -1;
        }
        if (const int fae = FaeRole(a_actor); fae >= 0) {
            return fae;
        }
        if (g_classFaction) {
            const auto r = a_actor->GetFactionRank(g_classFaction, a_actor->IsPlayerRef());
            if (ValidClass(r)) {
                return r;
            }
        }
        return DetectClass(a_actor);
    }

    namespace
    {
        std::unordered_map<RE::FormID, int> g_classNow;  // main thread only
    }

    int ClassNow(RE::Actor* a_actor)
    {
        if (!a_actor) {
            return -1;
        }
        const auto [it, added] = g_classNow.try_emplace(a_actor->GetFormID(), 0);
        if (added) {
            it->second = ClassOf(a_actor);
        }
        return it->second;
    }

    void NewTick() { g_classNow.clear(); }

    bool SayLine(RE::Actor* a_actor, int a_line)
    {
        if (!a_actor || a_line < 0 || a_line > kLineRevive || !Lines()) {
            return false;
        }
        auto* topic = g_topics[a_line];
        auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
        const auto now = Clock::now();
        if (!topic || !vm) {
            spdlog::warn("line {}: topic {} vm {}", a_line, topic != nullptr, vm != nullptr);
            return false;
        }
        if (now - g_lastLine < std::chrono::seconds(2)) {
            spdlog::info("line {}: skipped, another line in the last 2 s", a_line);
            return false;
        }
        g_lastLine = now;
        RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> none;
        RE::Actor*    speaker = a_actor;  // copies: the arguments take theirs by move
        RE::TESTopic* said = topic;
        auto*         args = RE::MakeFunctionArguments(std::move(speaker), std::move(said));
        const bool ok = vm->DispatchStaticCall("FAI_Native", "Say", args, none);
        spdlog::info("line {}: {:08X} says topic {:08X} ({})", a_line, a_actor->GetFormID(), topic->GetFormID(), ok ? "sent" : "FAILED");
        return ok;
    }

    void ResetLines() { g_lastLine = {}; }
}
