#include "PCH.h"
#include "Sff.h"
#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>

#include "Mcm.h"

namespace fai::sff
{
    namespace
    {
        constexpr const char* kPlugin = "FollowerAutoInstinct.esp";
        constexpr RE::FormID  kFriendlyOn = 0x915;  // FAI_FriendlyOn (1.1.5)

        RE::TESGlobal*  g_friendlyOn = nullptr;
        RE::TESFaction* g_sffFaction = nullptr;  // SFF.esp 0x801, rank 0 = one of its followers
        bool            g_loaded = false;

        // SFF.ini: read on every load and again when the file changes (SFF's menu writes it during the game)
        std::atomic<bool>               g_sffFriendly{ false };  // [Optional] FriendlyFire: its protection is on
        std::atomic<int>                g_sffEssential{ 0 };     // [Protection] EssentialStatus
        std::wstring                    g_iniPath;               // next to the game's exe (not the working folder)
        std::filesystem::file_time_type g_iniTime{};
        double                          g_iniCheckAt = 0.0;

        // the group as the hooks see it (they may run off the main thread): published once per tick
        std::shared_mutex              g_lock;
        std::unordered_set<RE::FormID> g_group;    // followers and the summons of the player and the followers
        std::unordered_set<RE::FormID> g_sffSkip;  // SFF's followers while SFF's own protection is on: its call
        std::atomic<bool>              g_on{ false };

        // fights inside the group: last stop per follower, so one fight is stopped once
        std::unordered_map<RE::FormID, double> g_stoppedAt;

        // test keys
        std::atomic<bool>                     g_devLog{ false };
        std::chrono::steady_clock::time_point g_holdUntil{};

        // (1.2) followers casting an area spell around themselves: their hostile effects never reach the player until then
        // deadlines in the tick's game seconds (frozen in menus and pauses, like the cast and the burn)
        std::unordered_map<RE::FormID, double> g_playerShield;  // under g_lock
        std::atomic<double>                    g_clock{ 0.0 };   // the tick's time, for the hooks off the main thread

        bool InGroup(RE::FormID a_id)
        {
            std::shared_lock l(g_lock);
            return g_group.contains(a_id);
        }

        // a follower (or a summon of the group) hit by the player, a follower or a summon of the group
        bool Friendly(RE::TESObjectREFR* a_target, RE::TESObjectREFR* a_source)
        {
            if (!g_on.load(std::memory_order_relaxed) || !a_target || !a_source || a_target == a_source) {
                return false;
            }
            const auto      target = a_target->GetFormID();
            std::shared_lock l(g_lock);
            if (a_target->IsPlayerRef()) {
                auto it = g_playerShield.find(a_source->GetFormID());
                return it != g_playerShield.end() && g_clock.load(std::memory_order_relaxed) < it->second;
            }
            return g_group.contains(target) && !g_sffSkip.contains(target) && (a_source->IsPlayerRef() || g_group.contains(a_source->GetFormID()));
        }

        // Actor::HandleHealthDamage (vfunc 0x104): the damage has landed; a friendly hit is given back at once and
        // the original is skipped (no grudge against the one who hit; the stagger of the swing may still play)
        template <int I>
        struct HealthDamage
        {
            static void thunk(RE::Actor* a_this, RE::Actor* a_attacker, float a_damage)
            {
                if (a_attacker && Friendly(a_this, a_attacker)) {
                    const float amount = std::fabs(a_damage);
                    if (amount > 0.0F) {
                        a_this->AsActorValueOwner()->RestoreActorValue(RE::ActorValue::kHealth, amount);
                    }
                    if (g_devLog.load(std::memory_order_relaxed)) {
                        spdlog::info("friendly fire test: hit on {} by {} undone ({:.1f})", a_this->GetName(), a_attacker->GetName(), amount);
                    }
                    return;
                }
                func(a_this, a_attacker, a_damage);
            }
            static inline REL::Relocation<decltype(thunk)> func;
        };

        // MagicTarget::AddTarget (vfunc 0x01 of the actor's MagicTarget part): a hostile effect from the player or a
        // follower never lands on a follower (fire, frost, paralysis, a stray Fury...). Heals and buffs pass. A mod that
        // puts a hostile effect on a follower on purpose with the player as caster is blocked too while the option is on.
        template <int I>
        struct AddTarget
        {
            static bool thunk(RE::MagicTarget* a_this, RE::MagicTarget::AddTargetData& a_data)
            {
                const auto* base = a_data.effect ? a_data.effect->baseEffect : nullptr;
                if (base && base->IsHostile() && a_data.caster) {
                    if (auto* target = a_this->GetTargetStatsObject(); target && Friendly(target, a_data.caster)) {
                        if (g_devLog.load(std::memory_order_relaxed)) {
                            spdlog::info("friendly fire test: {} on {} from {} blocked", base->GetFullName(), target->GetName(), a_data.caster->GetName());
                        }
                        return false;
                    }
                }
                return func(a_this, a_data);
            }
            static inline REL::Relocation<decltype(thunk)> func;
        };

        int ReadInt(const std::wstring& a_path, const wchar_t* a_section, const wchar_t* a_key, int a_def, int a_min, int a_max)
        {
            return std::clamp(static_cast<int>(GetPrivateProfileIntW(a_section, a_key, a_def, a_path.c_str())), a_min, a_max);
        }

        // Data\SKSE\Plugins\SFF.ini next to SkyrimSE.exe (a launcher may start the game from another folder)
        const std::wstring& IniPath()
        {
            if (g_iniPath.empty()) {
                std::wstring exe(MAX_PATH, L'\0');
                DWORD        n = 0;
                while (true) {  // a long game path: grow until it fits
                    n = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
                    if (n == 0 || n < exe.size() || exe.size() >= 32768) {
                        break;
                    }
                    exe.resize(exe.size() * 2);
                }
                exe.resize(n > 0 && n < exe.size() ? n : 0);
                std::error_code ec;
                const auto      dir = exe.empty() ? std::filesystem::current_path(ec) : std::filesystem::path(exe).parent_path();
                g_iniPath = (dir / L"Data" / L"SKSE" / L"Plugins" / L"SFF.ini").wstring();
            }
            return g_iniPath;
        }

        // its two values; never throws (an odd character in the path or a file error would end the game here)
        void ReadValues(const char* a_why)
        {
            std::error_code ec;
            const auto&     path = IniPath();
            const bool      found = std::filesystem::exists(path, ec) && !ec;
            const auto t = found ? std::filesystem::last_write_time(path, ec) : std::filesystem::file_time_type{};
            g_iniTime = ec ? std::filesystem::file_time_type{} : t;  // same rule as the check in Update
            // its defaults when the file is missing: protection off, essential as the NPC is
            const bool friendly = found && ReadInt(path, L"Optional", L"FriendlyFire", 0, 0, 1) != 0;
            const int  essential = found ? ReadInt(path, L"Protection", L"EssentialStatus", 0, 0, 3) : 0;
            g_sffFriendly = friendly;
            g_sffEssential = essential;
            spdlog::info("sff: ini {} ({}) | its friendly fire {} essential mode {}{}", found ? "read" : "missing (its defaults)", a_why, friendly, essential,
                essential == 3 ? " (mortal: a follower who falls dies, the Healer can't lift them)" : "");
        }
    }

    void ResolveForms()
    {
        auto* dh = RE::TESDataHandler::GetSingleton();
        g_friendlyOn = dh ? dh->LookupForm<RE::TESGlobal>(kFriendlyOn, kPlugin) : nullptr;
        // SFF.esp is ESL-flagged (light): the full-plugin lookup misses it (in-game 11/12: "plugin false")
        g_loaded = dh && (dh->LookupLoadedModByName("SFF.esp") || dh->LookupLoadedLightModByName("SFF.esp"));
        g_sffFaction = g_loaded ? dh->LookupForm<RE::TESFaction>(0x801, "SFF.esp") : nullptr;
        spdlog::info("sff: plugin {} faction {} | friendly fire option {}", g_loaded, g_sffFaction != nullptr, g_friendlyOn != nullptr);
        ReadIni();
    }

    void Install()
    {
        REL::Relocation<std::uintptr_t> character{ RE::VTABLE_Character[0] };
        HealthDamage<0>::func = character.write_vfunc(0x104, HealthDamage<0>::thunk);
        REL::Relocation<std::uintptr_t> magicTarget{ RE::VTABLE_Character[4] };  // Character's MagicTarget part
        AddTarget<0>::func = magicTarget.write_vfunc(0x01, AddTarget<0>::thunk);
        // (1.2) the player has its own tables: a follower's area spell must not burn the player (ShieldPlayer)
        REL::Relocation<std::uintptr_t> player{ RE::VTABLE_PlayerCharacter[0] };
        HealthDamage<1>::func = player.write_vfunc(0x104, HealthDamage<1>::thunk);
        REL::Relocation<std::uintptr_t> playerTarget{ RE::VTABLE_PlayerCharacter[4] };  // same base order as Character
        AddTarget<1>::func = playerTarget.write_vfunc(0x01, AddTarget<1>::thunk);
        spdlog::info("friendly fire hooks installed");
    }

    void ReadIni()
    {
        {
            std::unique_lock l(g_lock);  // a new save: last session's group is gone until the next tick
            g_group.clear();
            g_sffSkip.clear();
            g_playerShield.clear();
        }
        g_on = false;
        g_stoppedAt.clear();
        g_iniCheckAt = 0.0;
        if (!g_loaded) {
            g_sffFriendly = false;
            g_sffEssential = 0;
            return;
        }
        ReadValues("load");
    }

    bool Loaded() { return g_loaded; }

    bool Member(RE::Actor* a_actor)
    {
        return g_sffFaction && a_actor && a_actor->GetFactionRank(g_sffFaction, false) >= 0;
    }

    bool FriendlyFireBySff() { return g_sffFriendly.load(); }
    int  EssentialMode() { return g_sffEssential.load(); }
    bool FriendlyOn() { return g_on.load(); }

    void ShieldPlayer(RE::FormID a_caster, double a_seconds)
    {
        const double now = g_clock.load();
        const double until = now + a_seconds;
        std::unique_lock l(g_lock);
        std::erase_if(g_playerShield, [now](const auto& kv) { return now >= kv.second; });
        auto& u = g_playerShield[a_caster];
        u = (std::max)(u, until);
    }

    bool Covers(RE::FormID a_id)
    {
        if (!g_on.load()) {
            return false;
        }
        std::shared_lock l(g_lock);
        return g_group.contains(a_id) && !g_sffSkip.contains(a_id);
    }

    void DevLog(bool a_on) { g_devLog = a_on; }
    void HoldStops(double a_seconds)
    {
        g_holdUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(static_cast<long long>(a_seconds * 1000.0));
    }
    RE::TESFaction* Faction() { return g_sffFaction; }

    void Update(double a_now, RE::PlayerCharacter* a_player, const std::vector<RE::Actor*>& a_followers)
    {
        g_clock = a_now;
        // SFF's menu writes its INI during the game: look at the file's time every few seconds
        if (g_loaded && a_now >= g_iniCheckAt) {
            g_iniCheckAt = a_now + 5.0;
            std::error_code ec;
            const auto      t = std::filesystem::last_write_time(IniPath(), ec);
            const auto      now = ec ? std::filesystem::file_time_type{} : t;  // gone: its defaults
            if (now != g_iniTime) {
                ReadValues("changed");
            }
        }
        const bool on = mcm::Enabled() && g_friendlyOn && g_friendlyOn->value != 0.0F;
        std::vector<RE::NiPointer<RE::Actor>> summons;  // of the player and the group, this tick (kept alive)
        if (on != g_on.load()) {
            spdlog::info("friendly fire protection {}{}", on ? "on" : "off", on && g_sffFriendly.load() ? " (SFF's followers: SFF's setting)" : "");
        }
        {
            std::unordered_set<RE::FormID> group, skip;
            summons.clear();
            const bool                     sffDoes = g_sffFriendly.load();
            for (auto* f : a_followers) {
                if (f && mcm::IsGroupMember(f)) {
                    group.insert(f->GetFormID());
                    if (sffDoes && Member(f)) {
                        skip.insert(f->GetFormID());
                    }
                }
            }
            // summons, thralls and the like of the player and the group (they are never group members themselves)
            if (on && a_player) {
                if (auto* pl = RE::ProcessLists::GetSingleton()) {
                    for (auto& h : pl->highActorHandles) {
                        auto  ap = h.get();
                        auto* a = ap.get();
                        if (!a || a->IsDead() || !a->IsCommandedActor()) {
                            continue;
                        }
                        auto  cp = a->GetCommandingActor();
                        auto* c = cp.get();
                        if (c && (c == a_player || group.contains(c->GetFormID()))) {
                            group.insert(a->GetFormID());
                            summons.push_back(ap);
                        }
                    }
                }
            }
            std::unique_lock l(g_lock);
            g_group.swap(group);
            g_sffSkip.swap(skip);
        }
        g_on = on;
        if (!on || !a_player) {
            g_stoppedAt.clear();
            return;
        }
        // a fight inside the group (an old grudge, a hit before the option was on, a spell from another mod):
        // the follower who aims at the player or at another follower stops, and so does the one aimed at
        if (std::chrono::steady_clock::now() < g_holdUntil) {
            return;  // test key: the fight is left alone for a while, so hits land
        }
        auto* pl = RE::ProcessLists::GetSingleton();
        std::vector<RE::Actor*> fighters(a_followers.begin(), a_followers.end());
        for (auto& sp : summons) {  // a summon that turned on the group
            fighters.push_back(sp.get());
        }
        for (auto* f : fighters) {
            if (!f || !f->IsInCombat() || !InGroup(f->GetFormID())) {
                continue;
            }
            auto  tp = f->GetActorRuntimeData().currentCombatTarget.get();
            auto* t = tp.get();
            if (!t || (t != a_player && !InGroup(t->GetFormID()))) {
                continue;
            }
            auto& at = g_stoppedAt.try_emplace(f->GetFormID(), -1.0e9).first->second;
            if (a_now - at < 3.0) {
                continue;  // give the engine time to drop it
            }
            at = a_now;
            spdlog::info("friendly fire: {} was fighting {}, stopped", f->GetName(), t == a_player ? "the player" : t->GetName());
            if (pl) {
                pl->StopCombatAndAlarmOnActor(f, false);
                if (t != a_player) {
                    pl->StopCombatAndAlarmOnActor(t, false);
                }
            }
        }
    }
}
