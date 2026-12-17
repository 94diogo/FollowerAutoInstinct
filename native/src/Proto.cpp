#include "PCH.h"

#include "Proto.h"

#include "Abilities.h"
#include "Mcm.h"
#include "Party.h"
#include "Sff.h"
#include "Skills.h"
#include "RealCast.h"
#include "Spells.h"

#include <Windows.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <unordered_map>

namespace fai::proto
{
    namespace
    {
        using Clock = std::chrono::steady_clock;

        // ------------------------------------------------------------ settings
        // Data/SKSE/Plugins/FollowerAutoInstinct.ini, [Proto]. Read on every load.
        struct Settings
        {
            std::uint32_t tauntKey = 0x41;  // F7 (DirectInput scan code)
            std::uint32_t castKey = 0x42;   // F8
            std::uint32_t tankFxKey = 0x44;  // F10 (F9 is the game's quickload): next Tank taunt visual on the nearest follower
            std::uint32_t markFxKey = 0x57;  // F11: next taunted-enemy mark on the nearest enemy
            std::uint32_t classKey = 0x40;   // F6: next class mechanic test
            std::uint32_t fireKey = 0x58;    // F12: fire hit on the nearest follower, cast by an NPC (incoming fire test)
            std::uint32_t ctrlKey = 0x3D;    // F3: the same fire hit between two NPCs outside the group (control)
            std::uint32_t diffKey = 0x3E;    // F4: difficulty Adept <-> Legendary (memory only, the INI is untouched)
            std::uint32_t weapKey = 0x3C;    // F2: the nearest follower attacks the nearest NPC; each weapon hit's damage is logged
            std::uint32_t friendFireKey = 0xD2;   // Insert: the player's fire on the nearest follower (friendly fire)
            std::uint32_t friendFightKey = 0xC7;  // Home: the nearest follower attacks another follower (or the player)
            std::uint32_t friendInfoKey = 0xCF;   // End: group / SFF state in the log; the nearest follower joins SFF's faction
            std::uint32_t realCastKey = 0x0D;     // "=": (1.2) a real cast test on the nearest follower
            std::uint32_t realSelf = 0x0005AD5C;  // Oakflesh
            std::uint32_t realAimed = 0x0001C789; // Firebolt
            std::uint32_t friendHitKey = 0;       // (INI only) a killing hit from the player on the nearest follower
            bool          testKeys = false;  // the keys above; off: the real abilities run alone
            int           tickMs = 300;
            float         tauntRadius = 768.0F;
            float         tauntTrigger = 1000.0F;
            float         tauntSeconds = 8.0F;
            float         tauntStamina = 30.0F;
        };
        Settings g_set;
        std::atomic_int g_tickMs{ 300 };  // read by the tick thread

        void ReadSettings()
        {
            const auto path = std::filesystem::absolute("Data/SKSE/Plugins/FollowerAutoInstinct.ini").string();
            auto geti = [&](const char* k, int def) { return static_cast<int>(GetPrivateProfileIntA("Proto", k, def, path.c_str())); };
            g_set.tauntKey = static_cast<std::uint32_t>(geti("TauntKey", 0x41));
            g_set.castKey = static_cast<std::uint32_t>(geti("CastKey", 0x42));
            g_set.tankFxKey = static_cast<std::uint32_t>(geti("TankFxKey", 0x44));
            g_set.markFxKey = static_cast<std::uint32_t>(geti("MarkFxKey", 0x57));
            g_set.classKey = static_cast<std::uint32_t>(geti("ClassKey", 0x40));
            g_set.fireKey = static_cast<std::uint32_t>(geti("FireKey", 0x58));
            g_set.diffKey = static_cast<std::uint32_t>(geti("DiffKey", 0x3E));
            g_set.friendFireKey = static_cast<std::uint32_t>(geti("FriendFireKey", 0xD2));
            g_set.friendFightKey = static_cast<std::uint32_t>(geti("FriendFightKey", 0xC7));
            g_set.friendInfoKey = static_cast<std::uint32_t>(geti("FriendInfoKey", 0xCF));
            g_set.friendHitKey = static_cast<std::uint32_t>(geti("FriendHitKey", 0));
            g_set.realCastKey = static_cast<std::uint32_t>(geti("RealCastKey", 0x0D));
            g_set.realSelf = static_cast<std::uint32_t>(geti("RealCastSelf", 0x0005AD5C));
            g_set.realAimed = static_cast<std::uint32_t>(geti("RealCastAimed", 0x0001C789));
            g_set.testKeys = geti("TestKeys", 0) != 0;
            sff::DevLog(g_set.testKeys);
            g_set.tickMs = std::clamp(geti("TickMs", 300), 100, 2000);
            g_tickMs.store(g_set.tickMs);
            spdlog::info("ini: TestKeys {} TauntKey {} CastKey {} TankFxKey {} MarkFxKey {} ClassKey {} TickMs {} ({})", g_set.testKeys,
                g_set.tauntKey, g_set.castKey, g_set.tankFxKey, g_set.markFxKey, g_set.classKey, g_set.tickMs,
                std::filesystem::exists(path) ? "file" : "defaults");
        }

        // ---------------------------------------------------------------- forms
        // Taunt visuals the author chose on 2026-12-03 (tq3 explosion dropped):
        // Tank = Dragon Aspect ("player.cast 0401DF96 player left para o tanque"): the body
        // spell's own visual is MGEF DLC2DragonAspectArmsEffect02 -> hit shader
        // DLC2DragonbornAspectFXS02 + hit art DLC2DragonAspectBurst. Only the visual is used
        // here, not the spell (it would give its armor/damage bonus for minutes).
        // Taunted enemies = option 4, ParalyzeFxShader ("vamos de 4").
        RE::TESEffectShader* g_tankAspect = nullptr;  // Dragonborn.esm 021734
        RE::BGSArtObject*    g_tankBurst = nullptr;   // Dragonborn.esm 03D58E
        RE::TESEffectShader* g_tauntMark = nullptr;   // Skyrim.esm 06DE84

        struct TestSpell
        {
            RE::FormID       localId;
            std::string_view file;
            const char*      label;  // ASCII: HUD text
            float            magicka;
            RE::SpellItem*   spell = nullptr;
        };
        // Visuals the author chose (VFX-TESTE.md): pa1, as3 (invisibility part), in1.
        TestSpell g_spells[] = {
            { 0x0038B5, "Dawnguard.esm", "Aura de Stendarr", 50.0F },
            { 0x027EB6, "Skyrim.esm", "Invisibilidade", 30.0F },
            { 0x0640B6, "Skyrim.esm", "Invocar Familiar", 80.0F },
        };
        std::size_t g_nextSpell = 0;

        // Gallery (author asked for other Tank visuals than tq3 and a mark on taunted
        // enemies that is not the Archer's ar1). Shaders and art only: no explosion, so
        // nothing pushes, staggers or calms.
        struct FxPart
        {
            RE::FormID       localId;
            std::string_view file;
            RE::TESForm*     form = nullptr;
        };
        struct FxCombo
        {
            const char*         code;
            const char*         label;  // ASCII: HUD text
            std::vector<FxPart> parts;
        };
        std::vector<FxCombo> g_tankFx = {
            { "tq4", "Onda do grito", { { 0x07534B, "Skyrim.esm" } } },
            { "tq5", "Pele de ebano", { { 0x094162, "Skyrim.esm" } } },
            { "tq6", "Alma de dragao", { { 0x0280C0, "Skyrim.esm" }, { 0x02E6AA, "Skyrim.esm" } } },
            { "tq7", "Carga de escudo", { { 0x10F803, "Skyrim.esm" } } },
            { "tq8", "Sussurro", { { 0x08AFD1, "Skyrim.esm" } } },
            { "tq9", "Aura solar", { { 0x00A3B7, "Dawnguard.esm" } } },
            { "tq10", "Pele de dragao", { { 0x0E9AC8, "Skyrim.esm" } } },
        };
        std::vector<FxCombo> g_markFx = {
            { "mk1", "Pavor", { { 0x07E8F9, "Skyrim.esm" } } },
            { "mk2", "Dragonrend", { { 0x085FAA, "Skyrim.esm" } } },
            { "mk3", "Prisao de alma", { { 0x0506D6, "Skyrim.esm" } } },
            { "mk4", "Brilho de chefe", { { 0x0138FD, "Dawnguard.esm" } } },
            { "mk5", "Brilho de Sovngarde", { { 0x10B2DB, "Skyrim.esm" } } },
            { "mk6", "Desarmar", { { 0x0829EF, "Skyrim.esm" } } },
            { "mk7", "Fogo solar", { { 0x00A3BB, "Dawnguard.esm" } } },
            { "mk8", "Furia", { { 0x0FD7D9, "Skyrim.esm" } } },
        };
        std::size_t g_nextTankFx = 0;
        std::size_t g_nextMarkFx = 0;
        constexpr float kFxSeconds = 8.0F;

        // Class tests: vanilla forms standing in for the future ESP ones.
        RE::SpellItem*      g_fireball = nullptr;     // Mago
        RE::SpellItem*      g_atronach = nullptr;     // Invocador (Familiar is g_spells[2])
        RE::BGSHazard*      g_vitality = nullptr;     // Curandeiro circle (cu choice)
        RE::TESEffectShader* g_archerMark = nullptr;  // ar1 LifeDetectedEnemy

        // FollowerAutoInstinct.esp (tools/PluginGen). IDs fixed there: never change them.
        // Element order everywhere: 0 fire, 1 frost, 2 shock.
        constexpr const char* kPlugin = "FollowerAutoInstinct.esp";
        constexpr float       kSpellBaseMagnitude = 30.0F;  // magnitude written in the ESP spells
        const char*           kElemName[3] = { "fire", "frost", "shock" };
        RE::SpellItem*        g_elemSpell[3] = {};          // FAI_SpellFire/Frost/Shock 803-805
        RE::BGSExplosion*     g_elemExp[3] = {};            // FAI_ExpFire/Frost/Shock 806-808
        RE::SpellItem*        g_bladeSpell = nullptr;       // FAI_BladeSpell 80C

        void ResolveForms()
        {
            auto* dh = RE::TESDataHandler::GetSingleton();
            if (!dh) {
                spdlog::error("forms: no TESDataHandler");
                return;
            }
            g_tankAspect = dh->LookupForm<RE::TESEffectShader>(0x021734, "Dragonborn.esm");
            g_tankBurst = dh->LookupForm<RE::BGSArtObject>(0x03D58E, "Dragonborn.esm");
            g_tauntMark = dh->LookupForm<RE::TESEffectShader>(0x06DE84, "Skyrim.esm");
            spdlog::info("forms: taunt tank aspect {} burst {} enemy mark {}", g_tankAspect != nullptr, g_tankBurst != nullptr,
                g_tauntMark != nullptr);
            for (auto& s : g_spells) {
                s.spell = dh->LookupForm<RE::SpellItem>(s.localId, s.file);
                spdlog::info("forms: {} {}:{:06X} {}", s.label, s.file, s.localId, s.spell ? "ok" : "MISSING");
            }
            auto resolveFx = [&](std::vector<FxCombo>& a_list) {
                for (auto& c : a_list) {
                    for (auto& p : c.parts) {
                        p.form = dh->LookupForm(p.localId, p.file);
                        const bool ok = p.form && (p.form->Is(RE::FormType::ArtObject) || p.form->Is(RE::FormType::EffectShader));
                        if (!ok) {
                            p.form = nullptr;
                        }
                        spdlog::info("forms: fx {} {}:{:06X} {}", c.code, p.file, p.localId, ok ? "ok" : "MISSING");
                    }
                }
            };
            resolveFx(g_tankFx);
            resolveFx(g_markFx);
            g_fireball = dh->LookupForm<RE::SpellItem>(0x01C789, "Skyrim.esm");
            g_atronach = dh->LookupForm<RE::SpellItem>(0x0204C3, "Skyrim.esm");
            g_vitality = dh->LookupForm<RE::BGSHazard>(0x0B62EA, "Skyrim.esm");
            g_archerMark = dh->LookupForm<RE::TESEffectShader>(0x0DC209, "Skyrim.esm");
            spdlog::info("forms: class tests fireball {} atronach {} vitality {} archer mark {}", g_fireball != nullptr,
                g_atronach != nullptr, g_vitality != nullptr, g_archerMark != nullptr);
            // LookupForm returns null when the plugin isn't active: every user checks for null.
            for (int i = 0; i < 3; ++i) {
                g_elemSpell[i] = dh->LookupForm<RE::SpellItem>(0x803 + i, kPlugin);
                g_elemExp[i] = dh->LookupForm<RE::BGSExplosion>(0x806 + i, kPlugin);
            }
            g_bladeSpell = dh->LookupForm<RE::SpellItem>(0x80C, kPlugin);
            spdlog::info("forms: {} spells fire {} frost {} shock {}, explosions {} {} {}, blade {}", kPlugin, g_elemSpell[0] != nullptr,
                g_elemSpell[1] != nullptr, g_elemSpell[2] != nullptr, g_elemExp[0] != nullptr, g_elemExp[1] != nullptr,
                g_elemExp[2] != nullptr, g_bladeSpell != nullptr);
        }

        // -------------------------------------------------------------- helpers
        std::atomic_bool g_ready{ false };
        bool g_active = false;  // the plugin is loaded: set once at data loaded
        std::atomic_bool g_pending{ false };

        void Hud(const std::string& a_text)
        {
            RE::SendHUDMessage::ShowHUDMessage(a_text.c_str());
        }

        std::string NameOf(RE::Actor* a_actor)
        {
            if (!a_actor) {
                return "<none>";
            }
            const char* n = a_actor->GetDisplayFullName();
            return fmt::format("{} ({:08X})", n && *n ? n : "?", a_actor->GetFormID());
        }

        RE::NiPointer<RE::Actor> TargetOf(RE::Actor* a_actor)
        {
            return a_actor->GetActorRuntimeData().currentCombatTarget.get();
        }

        float Dist(RE::Actor* a, RE::Actor* b)
        {
            return a->GetPosition().GetDistance(b->GetPosition());
        }

        // Loaded, living actors of the high process list (the player is not in it).
        template <class F>
        void ForEachHighActor(F&& a_fn)
        {
            auto* pl = RE::ProcessLists::GetSingleton();
            if (!pl) {
                return;
            }
            for (auto& h : pl->highActorHandles) {
                auto ptr = h.get();
                auto* a = ptr.get();
                if (a && !a->IsDead()) {
                    a_fn(a);
                }
            }
        }

        RE::NiPointer<RE::Actor> NearestFollower()
        {
            auto* player = RE::PlayerCharacter::GetSingleton();
            RE::NiPointer<RE::Actor> best;
            float bestD = 1e30F;
            ForEachHighActor([&](RE::Actor* a) {
                if (!mcm::IsGroupMember(a)) {
                    return;
                }
                const float d = Dist(a, player);
                if (d < bestD) {
                    bestD = d;
                    best.reset(a);
                }
            });
            return best;
        }

        bool IsOurSide(RE::Actor* a_actor)
        {
            return a_actor && (a_actor == RE::PlayerCharacter::GetSingleton() || a_actor->IsPlayerTeammate());
        }

        // ---------------------------------------------------------- target hook
        // The engine's own target choice: CombatTargetSelectorStandard, vfunc 6 (offset
        // 0x30), the same slot on SE and AE. The original picks first; for an enemy under
        // a taunt the pick is replaced by its Tank. 2026-12-03 test: StartCombat returned
        // true and writing the controller/actor handles were both overwritten by this
        // choice within a frame, so the choice itself is what has to change.
        // May run on AI worker threads: the table is read under a shared lock and only
        // the main thread writes it. The hook never reads the engine's combat group: whether the
        // new target is among the group's targets is checked on the main thread, under the group's
        // own lock, when the redirect is set and on every tick (RefreshRedirects).
        struct RedirectEntry
        {
            RE::ActorHandle enemy;
            RE::ActorHandle to;
            bool            inTargets = false;
        };
        std::shared_mutex                                g_redirectLock;
        std::unordered_map<std::uint32_t, RedirectEntry> g_redirect;  // enemy handle -> where it goes
        std::atomic<std::uint64_t>                        g_hookCalls{ 0 };
        std::atomic<std::uint64_t>                        g_hookOurs{ 0 };
        std::atomic<std::uint64_t>                        g_hookRedirected{ 0 };
        std::atomic<std::uint64_t>                        g_hookRefused{ 0 };
        bool                                              g_hookInstalled = false;

        RE::CombatController* ControllerOf(void* a_selector)
        {
            // CombatObject is 0x10 (vtable + NiRefObject count); the controller follows.
            return *reinterpret_cast<RE::CombatController**>(static_cast<std::byte*>(a_selector) + 0x10);
        }

        // Main thread only. a_who is among the targets of a_enemy's combat group; read under the
        // group's own lock (an AI thread may be updating it). Never called from the hook.
        bool GroupHasTarget(RE::Actor* a_enemy, const RE::ActorHandle& a_who)
        {
            auto* cc = a_enemy ? a_enemy->GetActorRuntimeData().combatController : nullptr;
            auto* grp = cc ? cc->combatGroup : nullptr;
            if (!grp) {
                return false;
            }
            grp->lock.LockForRead();
            bool found = false;
            for (auto& t : grp->targets) {
                if (t.targetHandle == a_who) {
                    found = true;
                    break;
                }
            }
            grp->lock.UnlockForRead();
            return found;
        }

        struct SelectTargetHook
        {
            static std::uint64_t thunk(void* a_selector, RE::ActorHandle* a_out)
            {
                const auto result = func(a_selector, a_out);
                g_hookCalls.fetch_add(1, std::memory_order_relaxed);
                if (!a_selector || !a_out) {
                    return result;
                }
                auto* cc = ControllerOf(a_selector);
                if (!cc) {
                    return result;
                }
                RE::ActorHandle tank;
                bool            inTargets = false;
                {
                    std::shared_lock lock(g_redirectLock);
                    if (g_redirect.empty()) {
                        return result;
                    }
                    const auto it = g_redirect.find(cc->attackerHandle.native_handle());
                    if (it == g_redirect.end()) {
                        return result;
                    }
                    tank = it->second.to;
                    inTargets = it->second.inTargets;
                }
                g_hookOurs.fetch_add(1, std::memory_order_relaxed);
                if (*a_out == tank) {
                    return result;
                }
                auto tankPtr = tank.get();
                if (!inTargets || !tankPtr || tankPtr->IsDead() || !tankPtr->IsInCombat()) {
                    g_hookRefused.fetch_add(1, std::memory_order_relaxed);
                    return result;
                }
                *a_out = tank;
                g_hookRedirected.fetch_add(1, std::memory_order_relaxed);
                return result;
            }
            static inline REL::Relocation<decltype(thunk)> func;
        };

        void InstallHook()
        {
            REL::Relocation<std::uintptr_t> vtbl{ RE::VTABLE_CombatTargetSelectorStandard[0] };
            SelectTargetHook::func = vtbl.write_vfunc(6, SelectTargetHook::thunk);
            g_hookInstalled = true;
            spdlog::info("hook: combat target selector installed");
        }

        // main thread only (it reads the enemy's combat group under the group's lock)
        void SetRedirect(const RE::ActorHandle& a_enemy, const RE::ActorHandle& a_tank)
        {
            auto       ptr = a_enemy.get();
            const bool in = GroupHasTarget(ptr.get(), a_tank);  // outside our lock: never both locks at once
            std::unique_lock lock(g_redirectLock);
            g_redirect[a_enemy.native_handle()] = { a_enemy, a_tank, in };
        }

        void RemoveRedirect(const RE::ActorHandle& a_enemy, const RE::ActorHandle& a_to)
        {
            // only while it still points where this skill sent it (the Tank or the Assassin may have changed it)
            std::unique_lock lock(g_redirectLock);
            const auto it = g_redirect.find(a_enemy.native_handle());
            if (it != g_redirect.end() && it->second.to.native_handle() == a_to.native_handle()) {
                g_redirect.erase(it);
            }
        }

        void ClearRedirects()
        {
            std::unique_lock lock(g_redirectLock);
            g_redirect.clear();
        }

        // Ends one shader on one actor (same way the engine's StopAllMagicEffects does it:
        // flag the effect finished, the engine removes it on its next update). Main thread.
        void StopShaderOn(RE::ActorHandle a_actor, RE::TESEffectShader* a_shader)
        {
            auto* pl = RE::ProcessLists::GetSingleton();
            auto  ptr = a_actor.get();
            auto* actor = ptr.get();
            if (!pl || !actor || !a_shader) {
                return;
            }
            const auto refHandle = actor->GetHandle().native_handle();
            pl->ForEachShaderEffect([&](RE::ShaderReferenceEffect* a_fx) {
                if (a_fx && a_fx->effectData == a_shader && a_fx->target.native_handle() == refHandle) {
                    a_fx->finished = true;
                }
                return RE::BSContainer::ForEachResult::kContinue;
            });
        }

        // ---------------------------------------------------------------- taunt
        struct EnemyTrack
        {
            RE::ActorHandle handle;
            std::string     name;
            bool            onTank = false;
            bool            addedToFight = false;  // the Tank was not among its targets: StartCombat once
        };

        struct TauntState
        {
            bool                    active = false;
            RE::ActorHandle         tank;
            std::string             tankName;
            Clock::time_point       start{};
            Clock::time_point       end{};
            std::vector<EnemyTrack> enemies;
            int                     switched = 0;  // turned on the tank
            int                     lost = 0;      // left the tank while the taunt lasted
        };
        TauntState g_taunt;

        void EndTaunt(const char* a_why)
        {
            if (!g_taunt.active) {
                return;
            }
            for (auto& e : g_taunt.enemies) {  // only the Tank's: an Assassin redirect may be running
                RemoveRedirect(e.handle, g_taunt.tank);
            }
            // Ended before its time (tank down, test key): the shaders were applied for the
            // full taunt length, so take them off now.
            if (Clock::now() < g_taunt.end) {
                StopShaderOn(g_taunt.tank, g_tankAspect);
                for (auto& e : g_taunt.enemies) {
                    StopShaderOn(e.handle, g_tauntMark);
                }
            }
            int onTank = 0;
            for (auto& e : g_taunt.enemies) {
                onTank += e.onTank ? 1 : 0;
                spdlog::info("taunt end: {} onTank {} addedToFight {}", e.name, e.onTank, e.addedToFight);
            }
            spdlog::info("taunt end ({}): {} enemies, {} on tank, switched {}, lost {}", a_why, g_taunt.enemies.size(),
                onTank, g_taunt.switched, g_taunt.lost);
            Hud(fmt::format("FAI teste: fim, {} de {} no Tanque", onTank, g_taunt.enemies.size()));
            g_taunt = {};
        }

        void UpdateTaunt()
        {
            if (!g_taunt.active) {
                return;
            }
            auto tankPtr = g_taunt.tank.get();
            auto* tank = tankPtr.get();
            if (!tank || tank->IsDead()) {
                EndTaunt("tank gone");
                return;
            }
            if (Clock::now() >= g_taunt.end) {
                EndTaunt("time");
                return;
            }
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - g_taunt.start).count();
            for (auto& e : g_taunt.enemies) {
                auto ptr = e.handle.get();
                auto* enemy = ptr.get();
                if (!enemy || enemy->IsDead() || !enemy->IsInCombat()) {
                    continue;
                }
                auto cur = TargetOf(enemy);
                if (cur.get() == tank) {
                    if (!e.onTank) {
                        e.onTank = true;
                        g_taunt.switched++;
                        spdlog::info("taunt: {} now targets the tank ({} ms)", e.name, ms);
                    }
                    continue;
                }
                if (e.onTank) {
                    e.onTank = false;
                    g_taunt.lost++;
                    spdlog::info("taunt: {} left the tank for {} ({} ms)", e.name, NameOf(cur.get()), ms);
                }
                if (!e.addedToFight && enemy->GetActorRuntimeData().combatController && !GroupHasTarget(enemy, g_taunt.tank)) {
                    e.addedToFight = true;
                    const bool ok = enemy->StartCombat(tank);
                    spdlog::info("taunt: {} did not have the tank among its targets: StartCombat -> {}", e.name, ok);
                }
            }
        }

        void StartTaunt()
        {
            if (g_taunt.active) {
                spdlog::info("taunt: already active");
                return;
            }
            if (!g_hookInstalled) {
                spdlog::info("taunt: no hook, skipped");
                return;
            }
            auto tankPtr = NearestFollower();
            auto* tank = tankPtr.get();
            if (!tank) {
                Hud("FAI teste: nenhum seguidor perto");
                return;
            }
            auto* av = tank->AsActorValueOwner();
            const float stamina = av->GetActorValue(RE::ActorValue::kStamina);
            if (stamina < g_set.tauntStamina) {
                spdlog::info("taunt: {} stamina {:.0f} < {:.0f}, skipped", NameOf(tank), stamina, g_set.tauntStamina);
                Hud("FAI teste: Tanque sem vigor");
                return;
            }
            g_taunt = {};
            g_taunt.tank = tank->GetHandle();
            g_taunt.tankName = NameOf(tank);
            g_taunt.start = Clock::now();
            g_taunt.end = g_taunt.start + std::chrono::milliseconds(static_cast<int>(g_set.tauntSeconds * 1000));
            ForEachHighActor([&](RE::Actor* a) {
                if (IsOurSide(a) || !a->IsInCombat() || Dist(a, tank) > g_set.tauntRadius || !a->IsHostileToActor(tank)) {
                    return;
                }
                EnemyTrack e;
                e.handle = a->GetHandle();
                e.name = NameOf(a);
                e.onTank = TargetOf(a).get() == tank;
                spdlog::info("taunt: enemy {} dist {:.0f} target {}", e.name, Dist(a, tank), NameOf(TargetOf(a).get()));
                g_taunt.enemies.push_back(std::move(e));
            });
            if (g_taunt.enemies.empty()) {
                spdlog::info("taunt: {} has no enemy within {:.0f}", g_taunt.tankName, g_set.tauntRadius);
                Hud("FAI teste: nenhum inimigo perto do Tanque");
                g_taunt = {};
                return;
            }
            for (auto& e : g_taunt.enemies) {
                SetRedirect(e.handle, g_taunt.tank);
            }
            av->DamageActorValue(RE::ActorValue::kStamina, g_set.tauntStamina);
            if (g_tankAspect) {
                tank->ApplyEffectShader(g_tankAspect, g_set.tauntSeconds);
            }
            if (g_tankBurst) {
                tank->ApplyArtObject(g_tankBurst, 3.0F);
            }
            if (g_tauntMark) {
                for (auto& e : g_taunt.enemies) {
                    auto p = e.handle.get();
                    if (auto* en = p.get()) {
                        en->ApplyEffectShader(g_tauntMark, g_set.tauntSeconds);
                    }
                }
            }
            g_taunt.active = true;
            spdlog::info("taunt start: {} stamina {:.0f} -> {:.0f}, {} enemies", g_taunt.tankName, stamina,
                av->GetActorValue(RE::ActorValue::kStamina), g_taunt.enemies.size());
            Hud(fmt::format("FAI teste: Provocacao em {} inimigos", g_taunt.enemies.size()));
            mcm::SayLine(tank, mcm::kTank);
            UpdateTaunt();
        }


        // ------------------------------------------------------------- gallery
        RE::NiPointer<RE::Actor> NearestEnemy()
        {
            auto* player = RE::PlayerCharacter::GetSingleton();
            RE::NiPointer<RE::Actor> best;
            float bestD = 1e30F;
            ForEachHighActor([&](RE::Actor* a) {
                if (IsOurSide(a) || !a->IsInCombat() || !a->IsHostileToActor(player)) {
                    return;
                }
                const float d = Dist(a, player);
                if (d < bestD) {
                    bestD = d;
                    best.reset(a);
                }
            });
            return best;
        }

        void ApplyCombo(RE::Actor* a_actor, const FxCombo& a_combo, float a_seconds)
        {
            for (auto& p : a_combo.parts) {
                if (!p.form) {
                    continue;
                }
                if (auto* art = p.form->As<RE::BGSArtObject>()) {
                    a_actor->ApplyArtObject(art, a_seconds);
                } else if (auto* sh = p.form->As<RE::TESEffectShader>()) {
                    a_actor->ApplyEffectShader(sh, a_seconds);
                }
            }
        }

        void ShowNextFx(bool a_tank)
        {
            auto& list = a_tank ? g_tankFx : g_markFx;
            auto& next = a_tank ? g_nextTankFx : g_nextMarkFx;
            auto  who = a_tank ? NearestFollower() : NearestEnemy();
            if (!who) {
                Hud(a_tank ? "FAI teste: nenhum seguidor perto" : "FAI teste: nenhum inimigo em combate");
                return;
            }
            const auto& c = list[next];
            next = (next + 1) % list.size();
            ApplyCombo(who.get(), c, kFxSeconds);
            spdlog::info("gallery: {} {} on {}", c.code, c.label, NameOf(who.get()));
            Hud(fmt::format("FAI {}: {}", c.code, c.label));
        }

        // ----------------------------------------------------------------- cast
        struct CastCheck
        {
            RE::ActorHandle caster;
            std::string     label;
            float           before = 0.0F;
            int             ticksLeft = 0;
        };
        CastCheck g_castCheck;

        // (1.2) real cast test: Oakflesh on oneself, then Firebolt at the nearest enemy, from the left hand
        int g_realNext = 0;
        void TestRealCast()
        {
            // the follower with the most magicka (the test spells cost it)
            RE::NiPointer<RE::Actor> casterPtr;
            float most = -1.0F;
            ForEachHighActor([&](RE::Actor* a) {
                if (!mcm::IsGroupMember(a)) {
                    return;
                }
                if (const float m = a->AsActorValueOwner()->GetActorValue(RE::ActorValue::kMagicka); m > most) {
                    most = m;
                    casterPtr.reset(a);
                }
            });
            auto* caster = casterPtr.get();
            if (!caster) {
                Hud("FAI teste: nenhum seguidor perto");
                return;
            }
            const bool aimed = (g_realNext++ % 2) == 1;
            auto* spell = RE::TESForm::LookupByID<RE::SpellItem>(aimed ? g_set.realAimed : g_set.realSelf);
            RE::Actor* target = caster;
            if (aimed) {
                target = nullptr;
                float best = 1e30F;
                ForEachHighActor([&](RE::Actor* a) {
                    if (a->IsDead() || IsOurSide(a) || !a->IsHostileToActor(RE::PlayerCharacter::GetSingleton())) {
                        return;
                    }
                    if (const float d = Dist(a, caster); d < best) {
                        best = d;
                        target = a;
                    }
                });
                if (!target) {
                    Hud("FAI teste: sem inimigo perto");
                    return;
                }
            }
            const auto  th = target->GetHandle();
            const float hp0 = target->AsActorValueOwner()->GetActorValue(RE::ActorValue::kHealth);
            const bool ok = spell && realcast::Start(caster, spell, target, [th, hp0](bool fired) {
                Hud(fired ? "FAI teste: lancou" : "FAI teste: nao lancou");
                std::thread([th, hp0] {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
                    SKSE::GetTaskInterface()->AddTask([th, hp0] {
                        if (auto p = th.get()) {
                            spdlog::info("test: real cast target {} health {:.0f} -> {:.0f} (1.5 s after)", NameOf(p.get()), hp0,
                                p->AsActorValueOwner()->GetActorValue(RE::ActorValue::kHealth));
                        }
                    });
                }).detach();
            });
            spdlog::info("test: real cast {} by {} at {} ({})", spell ? spell->GetName() : "missing", NameOf(caster),
                target ? NameOf(target) : "-", ok ? "started" : "not started");
            Hud(ok ? fmt::format("FAI teste: {}", spell->GetName()) : std::string("FAI teste: ocupado"));
        }

        void TestCast()
        {
            auto casterPtr = NearestFollower();
            auto* caster = casterPtr.get();
            if (!caster) {
                Hud("FAI teste: nenhum seguidor perto");
                return;
            }
            auto& ts = g_spells[g_nextSpell];
            g_nextSpell = (g_nextSpell + 1) % std::size(g_spells);
            if (!ts.spell) {
                spdlog::info("cast: {} missing", ts.label);
                return;
            }
            auto* av = caster->AsActorValueOwner();
            const float before = av->GetActorValue(RE::ActorValue::kMagicka);
            if (before < ts.magicka) {
                spdlog::info("cast: {} magicka {:.0f} < {:.0f}, skipped", NameOf(caster), before, ts.magicka);
                Hud("FAI teste: seguidor sem magia");
                return;
            }
            auto* mc = caster->GetMagicCaster(RE::MagicSystem::CastingSource::kInstant);
            if (!mc) {
                spdlog::info("cast: {} has no instant caster", NameOf(caster));
                return;
            }
            av->DamageActorValue(RE::ActorValue::kMagicka, ts.magicka);
            const float paid = av->GetActorValue(RE::ActorValue::kMagicka);
            mc->CastSpellImmediate(ts.spell, false, caster, 1.0F, false, 0.0F, caster);
            const float after = av->GetActorValue(RE::ActorValue::kMagicka);
            spdlog::info("cast: {} {} magicka {:.0f} -> paid {:.0f} -> after cast {:.0f} (spell cost field {:.0f})",
                NameOf(caster), ts.label, before, paid, after, ts.spell->CalculateMagickaCost(caster));
            g_castCheck = { caster->GetHandle(), ts.label, paid, 4 };
            Hud(fmt::format("FAI teste: {}", ts.label));
        }

        void UpdateCastCheck()
        {
            if (g_castCheck.ticksLeft <= 0 || --g_castCheck.ticksLeft > 0) {
                return;
            }
            auto ptr = g_castCheck.caster.get();
            if (auto* a = ptr.get()) {
                spdlog::info("cast check ~1s later: {} {} magicka {:.0f} (right after paying {:.0f})", NameOf(a),
                    g_castCheck.label, a->AsActorValueOwner()->GetActorValue(RE::ActorValue::kMagicka), g_castCheck.before);
            }
        }


        // ---------------------------------------------------------- class tests
        // Each F6 runs the next class's native mechanic with vanilla stand-ins and logs
        // before/after. Timed steps run from the tick (g_later), memory only.
        std::vector<std::pair<Clock::time_point, std::function<void()>>> g_later;

        void Later(float a_seconds, std::function<void()> a_fn)
        {
            g_later.emplace_back(Clock::now() + std::chrono::milliseconds(static_cast<int>(a_seconds * 1000)), std::move(a_fn));
        }

        void RunLater()
        {
            const auto now = Clock::now();
            std::vector<std::function<void()>> due;
            for (auto it = g_later.begin(); it != g_later.end();) {
                if (it->first <= now) {
                    due.push_back(std::move(it->second));
                    it = g_later.erase(it);
                } else {
                    ++it;
                }
            }
            for (auto& f : due) {
                f();
            }
        }

        // F12: a 30-point fire hit on the nearest follower, cast by the nearest
        // other NPC (so the player's own difficulty multiplier stays out), or by the follower itself
        // when no NPC is near. Logs the health lost 1.5 s later: the group balance should make it
        // x1 on Adept and x3 on Legendary.
        void TestFireHit(bool a_control = false)
        {
            // a_control (F3): the same hit between two NPCs outside the group, to see what the game
            // itself does with the difficulty when no follower is involved
            RE::NiPointer<RE::Actor> fp;
            if (a_control) {
                auto* pl = RE::PlayerCharacter::GetSingleton();
                float bd = 3000.0F;
                ForEachHighActor([&](RE::Actor* a) {
                    if (a->IsPlayerRef() || a->IsPlayerTeammate() || a->IsDead()) {
                        return;
                    }
                    const float d = Dist(a, pl);
                    if (d < bd) {
                        bd = d;
                        fp.reset(a);
                    }
                });
            } else {
                fp = NearestFollower();
            }
            auto* f = fp.get();
            // FAI_SpellFire: the vanilla fire damage effect (MagicDamageFire keyword) delivered
            // straight to the target, 30 points; a vanilla Firebolt projectile did not land here.
            auto* bolt = g_elemSpell[0];
            if (!f || !bolt) {
                Hud("FAI teste: sem seguidor ou Firebolt");
                return;
            }
            RE::NiPointer<RE::Actor> cp;
            float best = 3000.0F;
            ForEachHighActor([&](RE::Actor* a) {
                if (a == f || a->IsPlayerRef() || a->IsPlayerTeammate() || a->IsDead()) {
                    return;
                }
                const float d = Dist(a, f);
                if (d < best) {
                    best = d;
                    cp.reset(a);
                }
            });
            auto* caster = cp ? cp.get() : f;
            auto* mc = caster->GetMagicCaster(RE::MagicSystem::CastingSource::kInstant);
            auto* av = f->AsActorValueOwner();
            if (!mc || !av) {
                return;
            }
            if (a_control && av->GetBaseActorValue(RE::ActorValue::kHealth) < 2000.0F) {
                av->SetBaseActorValue(RE::ActorValue::kHealth, 2000.0F);  // a chicken has 5
            }
            const float before = av->GetActorValue(RE::ActorValue::kHealth);
            const auto  diff = RE::PlayerCharacter::GetSingleton()->GetGameStatsData().difficulty;
            mc->CastSpellImmediate(bolt, false, f, 1.0F, false, 0.0F, caster);
            spdlog::info("fire test: {} casts fire on {} (difficulty {}), hp {:.1f}", NameOf(caster), NameOf(f), diff, before);
            Later(1.5F, [h = f->GetHandle(), before, diff] {
                auto p = h.get();
                auto* a = p.get();
                if (!a) {
                    return;
                }
                const float after = a->AsActorValueOwner()->GetActorValue(RE::ActorValue::kHealth);
                spdlog::info("fire test: {} hp {:.1f} -> {:.1f}, lost {:.1f} (difficulty {})", NameOf(a), before, after, before - after, diff);
                Hud(std::format("FAI teste fogo: -{:.1f} vida", before - after));
            });
        }

        float AV(RE::Actor* a, RE::ActorValue v) { return a->AsActorValueOwner()->GetActorValue(v); }

        // Temporary modifier (what a value effect uses), reverted after a_seconds.
        // Prototype only: the modifier goes into a save, the revert lives in memory, so a save made before
        // the revert keeps it. The real skills use timed magic effects (the engine saves those right).
        // Never save during the class tests.
        void TempMod(RE::Actor* a_actor, RE::ActorValue a_av, float a_amount, float a_seconds, const char* a_what)
        {
            auto* o = a_actor->AsActorValueOwner();
            const float before = o->GetActorValue(a_av);
            o->ModActorValue(RE::ACTOR_VALUE_MODIFIER::kTemporary, a_av, a_amount);
            spdlog::info("class: {} {} {:.2f} -> {:.2f} (for {:.0f} s)", NameOf(a_actor), a_what, before, o->GetActorValue(a_av), a_seconds);
            Later(a_seconds, [h = a_actor->GetHandle(), a_av, a_amount, a_what, before] {
                auto p = h.get();
                if (auto* a = p.get()) {
                    auto* ow = a->AsActorValueOwner();
                    ow->ModActorValue(RE::ACTOR_VALUE_MODIFIER::kTemporary, a_av, -a_amount);
                    const float now = ow->GetActorValue(a_av);
                    spdlog::info("class: {} {} reverted -> {:.2f} (start {:.2f}) {}", NameOf(a), a_what, now, before,
                        std::abs(now - before) < 0.01F ? "OK" : "DIFF");
                }
            });
        }

        int CommandedBy(RE::Actor* a_owner)
        {
            int n = 0;
            ForEachHighActor([&](RE::Actor* a) {
                if (a->GetCommandingActor().get() == a_owner) {
                    ++n;
                    spdlog::info("class:   summon {} of {}", NameOf(a), NameOf(a_owner));
                }
            });
            return n;
        }

        // set by a class test that could not run (no target, no form, skipped): no ability line then
        bool g_testAborted = false;

        void TestWarrior(RE::Actor* f)
        {
            TempMod(f, RE::ActorValue::kAttackDamageMult, 0.25F, 10.0F, "AttackDamageMult");
            TempMod(f, RE::ActorValue::kStaminaRateMult, 50.0F, 10.0F, "StaminaRateMult");
            Hud("FAI teste: Guerreiro (+dano, +vigor 10 s)");
        }

        void TestArcher(RE::Actor*)
        {
            auto e = NearestEnemy();
            if (!e) {
                Hud("FAI teste: nenhum inimigo em combate");
                g_testAborted = true;
                return;
            }
            TempMod(e.get(), RE::ActorValue::kDamageResist, -150.0F, 10.0F, "DamageResist");
            TempMod(e.get(), RE::ActorValue::kResistMagic, -20.0F, 10.0F, "ResistMagic");
            if (g_archerMark) {
                e->ApplyEffectShader(g_archerMark, 10.0F);
            }
            Hud("FAI teste: Arqueiro (marca e -armadura)");
        }

        // Assassin: enemies on the follower are pointed elsewhere (the player) by the same
        // target hook; logs whether each one leaves the follower.
        void TestAssassin(RE::Actor* f)
        {
            if (g_taunt.active) {
                EndTaunt("assassin test");
            }
            auto* player = RE::PlayerCharacter::GetSingleton();
            const auto fh = f->GetHandle();
            std::vector<RE::ActorHandle> moved;
            ForEachHighActor([&](RE::Actor* a) {
                if (IsOurSide(a) || !a->IsInCombat() || TargetOf(a).get() != f) {
                    return;
                }
                SetRedirect(a->GetHandle(), player->GetHandle());
                moved.push_back(a->GetHandle());
                spdlog::info("class: assassin {} drops {}", NameOf(a), NameOf(f));
            });
            if (g_spells[1].spell) {
                if (auto* mc = f->GetMagicCaster(RE::MagicSystem::CastingSource::kInstant)) {
                    mc->CastSpellImmediate(g_spells[1].spell, false, f, 1.0F, false, 0.0F, f);
                }
            }
            spdlog::info("class: assassin {} invisible, {} enemies redirected", NameOf(f), moved.size());
            Hud(fmt::format("FAI teste: Assassino ({} inimigos)", moved.size()));
            for (float t : { 0.5F, 1.5F, 3.0F }) {
                Later(t, [moved, fh, t] {
                    auto fp = fh.get();
                    for (auto& h : moved) {
                        auto p = h.get();
                        if (auto* a = p.get()) {
                            spdlog::info("class: assassin +{:.1f}s {} target {} {}", t, NameOf(a), NameOf(TargetOf(a).get()),
                                TargetOf(a).get() == fp.get() ? "STILL ON FOLLOWER" : "left");
                        }
                    }
                });
            }
            Later(6.0F, [moved, ph = player->GetHandle()] {
                for (auto& h : moved) {
                    RemoveRedirect(h, ph);
                }
                spdlog::info("class: assassin redirect over");
            });
        }

        // ---- elemental damage (Mago and Espadachim), ESP spells delivered on the target
        // Which way of sending the damage works is not proven yet (the aimed Fireball with
        // magnitudeOverride did 0): each Mago test switches, and the log compares the HP drop
        // with what is expected. 0 = magnitudeOverride, 1 = effectiveness (damage / base 30).
        int g_dmgMode = 0;

        constexpr RE::ActorValue kResistAV[3] = { RE::ActorValue::kResistFire, RE::ActorValue::kResistFrost,
            RE::ActorValue::kResistShock };

        // Element the target resists least; on a tie the class default wins (Mago frost,
        // Espadachim shock), else the first lowest.
        int PickElement(RE::Actor* a_target, int a_tieDefault)
        {
            float r[3];
            for (int i = 0; i < 3; ++i) {
                r[i] = AV(a_target, kResistAV[i]);
            }
            const float low = std::min({ r[0], r[1], r[2] });
            if (std::abs(r[a_tieDefault] - low) < 0.01F) {
                return a_tieDefault;
            }
            for (int i = 0; i < 3; ++i) {
                if (std::abs(r[i] - low) < 0.01F) {
                    return i;
                }
            }
            return a_tieDefault;
        }

        // Expected health loss, the game's rule: element and magic resistance, each capped at 85%.
        float Expected(RE::Actor* a_target, int a_elem, float a_damage)
        {
            const float re = std::clamp(AV(a_target, kResistAV[a_elem]), -1000.0F, 85.0F);
            const float rm = std::clamp(AV(a_target, RE::ActorValue::kResistMagic), -1000.0F, 85.0F);
            return a_damage * (1.0F - re / 100.0F) * (1.0F - rm / 100.0F);
        }

        // Casts the element spell from a_caster on a_target and logs the HP at +0.5 s and +1.5 s.
        void ElementalHit(RE::Actor* a_caster, RE::Actor* a_target, int a_elem, float a_damage, const char* a_who)
        {
            auto* spell = g_elemSpell[a_elem];
            auto* mc = a_caster->GetMagicCaster(RE::MagicSystem::CastingSource::kInstant);
            if (!spell || !mc || a_damage <= 0.0F) {
                spdlog::warn("{}: no hit (spell {} caster {} damage {:.1f})", a_who, spell != nullptr, mc != nullptr, a_damage);
                return;
            }
            const float hp = AV(a_target, RE::ActorValue::kHealth);
            const float exp = Expected(a_target, a_elem, a_damage);
            if (g_dmgMode == 0) {
                mc->CastSpellImmediate(spell, false, a_target, 1.0F, false, a_damage, a_caster);
            } else {
                mc->CastSpellImmediate(spell, false, a_target, a_damage / kSpellBaseMagnitude, false, 0.0F, a_caster);
            }
            spdlog::info("{}: {} {} on {} damage {:.1f} mode {} hp {:.1f} expected -{:.1f} (resist {:.0f}, magic {:.0f})", a_who,
                NameOf(a_caster), kElemName[a_elem], NameOf(a_target), a_damage, g_dmgMode == 0 ? "override" : "effectiveness", hp,
                exp, AV(a_target, kResistAV[a_elem]), AV(a_target, RE::ActorValue::kResistMagic));
            for (float t : { 0.5F, 1.5F }) {
                Later(t, [h = a_target->GetHandle(), hp, exp, t, a_who] {
                    auto p = h.get();
                    if (auto* a = p.get()) {
                        const float now = AV(a, RE::ActorValue::kHealth);
                        spdlog::info("{}: +{:.1f}s {} hp {:.1f} -> {:.1f} (lost {:.1f}, expected {:.1f})", a_who, t, NameOf(a), hp, now,
                            hp - now, exp);
                    }
                });
            }
        }

        // Mago, Explosao Elemental: visual explosion on the nearest enemy, damage on every enemy
        // within kBurstRadius of it (enemies only: no friendly fire).
        constexpr float kBurstRadius = 300.0F;

        void TestMage(RE::Actor* f)
        {
            auto e = NearestEnemy();
            if (!e) {
                Hud("FAI teste: Mago sem alvo");
                g_testAborted = true;
                return;
            }
            const int   elem = PickElement(e.get(), 1);
            const float dmg = 1.5F * AV(f, RE::ActorValue::kDestruction);
            if (g_elemExp[elem]) {
                e->PlaceObjectAtMe(g_elemExp[elem], false);
            }
            const auto center = e->GetPosition();
            // Targets first, casts after: a cast (a kill, a reaction) may change the actor list.
            std::vector<RE::ActorHandle> targets;
            ForEachHighActor([&](RE::Actor* a) {
                if (IsOurSide(a) || a->IsDead() || !a->IsInCombat() || !a->IsHostileToActor(f) ||
                    a->GetPosition().GetDistance(center) > kBurstRadius) {
                    return;
                }
                targets.push_back(a->GetHandle());
            });
            const int n = static_cast<int>(targets.size());
            for (auto& h : targets) {
                auto p = h.get();
                if (auto* a = p.get(); a && !a->IsDead()) {
                    ElementalHit(f, a, elem, dmg, "mage");
                }
            }
            spdlog::info("class: mage {} burst {} on {} ({} enemies in {:.0f}), 1.5 x Destruction {:.0f} = {:.1f}, explosion {}",
                NameOf(f), kElemName[elem], NameOf(e.get()), n, kBurstRadius, AV(f, RE::ActorValue::kDestruction), dmg,
                g_elemExp[elem] != nullptr);
            Hud(fmt::format("FAI teste: Mago {} {:.0f} ({})", kElemName[elem], dmg, g_dmgMode == 0 ? "override" : "effect."));
            g_dmgMode = 1 - g_dmgMode;
        }

        // Espadachim, Lamina Encantada: the ESP spell puts the glow on the weapon for 15 s; each
        // melee hit in that time adds 10 + Destruction/5 of the element the target resists least.
        struct Blade
        {
            RE::ActorHandle   owner;
            Clock::time_point until{};
            RE::ActorHandle   lastTarget;
            Clock::time_point lastHit{};
        };
        Blade g_blade;
        std::atomic<RE::FormID> g_bladeOwnerId{ 0 };  // read by the hit sink (other thread)

        void TestSpellsword(RE::Actor* f)
        {
            auto* mc = f->GetMagicCaster(RE::MagicSystem::CastingSource::kInstant);
            if (!g_bladeSpell || !mc) {
                Hud("FAI teste: Espadachim sem o ESP");
                g_testAborted = true;
                return;
            }
            const float speed = AV(f, RE::ActorValue::kWeaponSpeedMult);
            mc->CastSpellImmediate(g_bladeSpell, false, f, 1.0F, false, 0.0F, f);
            g_blade = { f->GetHandle(), Clock::now() + std::chrono::seconds(15), {}, {} };
            g_bladeOwnerId.store(f->GetFormID());
            spdlog::info("class: spellsword {} blade on, extra per hit {:.1f}, WeaponSpeedMult {:.2f}", NameOf(f),
                10.0F + AV(f, RE::ActorValue::kDestruction) / 5.0F, speed);
            Later(0.5F, [h = f->GetHandle(), speed] {
                auto p = h.get();
                if (auto* a = p.get()) {
                    spdlog::info("class: spellsword +0.5s WeaponSpeedMult {:.2f} -> {:.2f} (should not change)", speed,
                        AV(a, RE::ActorValue::kWeaponSpeedMult));
                }
            });
            Hud("FAI teste: Espadachim (lamina 15 s)");
        }

        // Main thread (AddTask from the hit sink).
        void OnBladeHit(RE::ActorHandle a_attacker, RE::ActorHandle a_target)
        {
            auto ap = a_attacker.get();
            auto tp = a_target.get();
            auto* f = ap.get();
            auto* t = tp.get();
            if (!f || !t || t->IsDead() || IsOurSide(t) || !t->IsHostileToActor(f) || g_blade.owner != a_attacker ||
                Clock::now() >= g_blade.until) {
                return;
            }
            // An enchanted weapon raises the hit event twice for one swing (the blow and the
            // enchantment): one extra damage per target every 0.25 s.
            const auto now = Clock::now();
            if (g_blade.lastTarget == a_target && now - g_blade.lastHit < std::chrono::milliseconds(250)) {
                spdlog::info("blade: second event of the same swing on {}, skipped", NameOf(t));
                return;
            }
            g_blade.lastTarget = a_target;
            g_blade.lastHit = now;
            ElementalHit(f, t, PickElement(t, 2), 10.0F + AV(f, RE::ActorValue::kDestruction) / 5.0F, "blade");
        }

        // Weapon test (TestKeys only): NPC-vs-NPC weapon damage at each difficulty. The target's health is read
        // 0.4 s after each hit; the drop since the last reading is that hit's damage.
        std::atomic<RE::FormID>                    g_wtTarget{ 0 };
        std::unordered_map<RE::FormID, float>      g_wtLast;  // main thread only: health at the last reading

        void TestWeaponStart()
        {
            auto* pl = RE::PlayerCharacter::GetSingleton();
            auto  fp = NearestFollower();
            RE::NiPointer<RE::Actor> tp;
            float bd = 3000.0F;
            ForEachHighActor([&](RE::Actor* a) {
                if (a->IsPlayerRef() || a->IsPlayerTeammate() || a->IsDead()) {
                    return;
                }
                const float d = Dist(a, pl);
                if (d < bd) {
                    bd = d;
                    tp.reset(a);
                }
            });
            auto* f = fp.get();
            auto* t = tp.get();
            if (!f || !t) {
                Hud("FAI teste: sem seguidor ou alvo");
                return;
            }
            auto* av = t->AsActorValueOwner();
            if (av->GetBaseActorValue(RE::ActorValue::kHealth) < 2000.0F) {
                av->SetBaseActorValue(RE::ActorValue::kHealth, 2000.0F);
            }
            av->RestoreActorValue(RE::ActorValue::kHealth, 100000.0F);
            g_wtLast.clear();
            g_wtLast[t->GetFormID()] = av->GetActorValue(RE::ActorValue::kHealth);
            g_wtTarget.store(t->GetFormID());
            // the followers too (incoming hits on them are logged the same way)
            ForEachHighActor([&](RE::Actor* a) {
                if (!a->IsPlayerTeammate() || a->IsDead()) {
                    return;
                }
                auto* fav = a->AsActorValueOwner();
                if (fav->GetBaseActorValue(RE::ActorValue::kHealth) < 2000.0F) {
                    fav->SetBaseActorValue(RE::ActorValue::kHealth, 2000.0F);
                }
                fav->RestoreActorValue(RE::ActorValue::kHealth, 100000.0F);
                g_wtLast[a->GetFormID()] = fav->GetActorValue(RE::ActorValue::kHealth);
            });
            const bool ok = f->StartCombat(t);
            spdlog::info("weapon test: {} attacks {} (difficulty {}), hp {:.1f}, StartCombat {}", NameOf(f), NameOf(t),
                pl->GetGameStatsData().difficulty, g_wtLast[t->GetFormID()], ok);
            Hud("FAI teste arma: comecou");
        }

        // ------------------------------------------------- friendly fire / SFF (1.1.5)
        // Insert: the player's fire (FAI_SpellFire, 30 points) on the nearest follower. With "No friendly fire" on
        // nothing lands (the log shows the blocked spell and 0 health lost).
        void TestFriendFire()
        {
            auto* pl = RE::PlayerCharacter::GetSingleton();
            auto  fp = NearestFollower();
            auto* f = fp.get();
            auto* bolt = g_elemSpell[0];
            auto* mc = pl ? pl->GetMagicCaster(RE::MagicSystem::CastingSource::kInstant) : nullptr;
            if (!f || !bolt || !mc) {
                Hud("FAI teste: sem seguidor ou Firebolt");
                return;
            }
            const float before = AV(f, RE::ActorValue::kHealth);
            mc->CastSpellImmediate(bolt, false, f, 1.0F, false, 0.0F, pl);
            spdlog::info("friendly fire test: the player casts fire on {} (protection {}), hp {:.1f}", NameOf(f), sff::FriendlyOn(), before);
            Later(1.5F, [h = f->GetHandle(), before] {
                auto p = h.get();
                auto* a = p.get();
                if (!a) {
                    return;
                }
                const float after = AV(a, RE::ActorValue::kHealth);
                spdlog::info("friendly fire test: {} hp {:.1f} -> {:.1f}, lost {:.1f}", NameOf(a), before, after, before - after);
                Hud(std::format("FAI teste fogo amigo: -{:.1f} vida", before - after));
            });
        }

        // FriendHitKey: a hit from the player worth more than the follower's health, through the engine's damage path
        // (the same HandleHealthDamage a weapon hit reaches): must be undone, no death, no bleedout
        void TestFriendHit()
        {
            auto* pl = RE::PlayerCharacter::GetSingleton();
            auto  fp = NearestFollower();
            auto* f = fp.get();
            if (!f || !pl) {
                Hud("FAI teste: nenhum seguidor perto");
                return;
            }
            const float before = AV(f, RE::ActorValue::kHealth);
            const float dmg = before + 30.0F;
            const bool  r = f->DoDamage(dmg, pl, true);
            spdlog::info("friendly fire test: killing hit {:.0f} from the player on {} (protection {}), hp {:.1f} -> {:.1f} right after, "
                         "dead {} bleeding {} (DoDamage {})",
                dmg, NameOf(f), sff::FriendlyOn(), before, AV(f, RE::ActorValue::kHealth), f->IsDead(), f->AsActorState()->IsBleedingOut(), r);
            for (float t : { 0.5F, 3.0F }) {
                Later(t, [h = f->GetHandle(), before, t] {
                    auto p = h.get();
                    auto* a = p.get();
                    if (!a) {
                        return;
                    }
                    spdlog::info("friendly fire test: {} s after the killing hit {} hp {:.1f} (was {:.1f}), dead {} bleeding {}", t, NameOf(a),
                        AV(a, RE::ActorValue::kHealth), before, a->IsDead(), a->AsActorState()->IsBleedingOut());
                    if (t > 1.0F) {
                        Hud(std::format("FAI teste golpe letal: vida {:.0f}, morto {}, caido {}", AV(a, RE::ActorValue::kHealth), a->IsDead(),
                            a->AsActorState()->IsBleedingOut()));
                    }
                });
            }
        }

        // Home: the nearest follower attacks the next follower (the player when alone). The stop is held 6 s so hits
        // land (each one undone shows in the log); then the tick must end the fight.
        void TestFriendFight()
        {
            auto* pl = RE::PlayerCharacter::GetSingleton();
            auto  fp = NearestFollower();
            auto* f = fp.get();
            if (!f || !pl) {
                Hud("FAI teste: nenhum seguidor perto");
                return;
            }
            RE::NiPointer<RE::Actor> op;
            float bd = 3000.0F;
            ForEachHighActor([&](RE::Actor* a) {
                if (a == f || a->IsPlayerRef() || a->IsDead() || !mcm::IsGroupMember(a)) {
                    return;
                }
                const float d = Dist(a, f);
                if (d < bd) {
                    bd = d;
                    op.reset(a);
                }
            });
            RE::Actor* t = op ? op.get() : pl;
            const float hpF = AV(f, RE::ActorValue::kHealth);
            const float hpT = AV(t, RE::ActorValue::kHealth);
            sff::HoldStops(6.0);
            const bool ok = f->StartCombat(t);
            spdlog::info("friendly fire test: {} attacks {} (StartCombat {}), hp {:.1f} / {:.1f}, stop held 6 s", NameOf(f), NameOf(t), ok, hpF, hpT);
            Hud("FAI teste: briga no grupo (6 s)");
            Later(10.0F, [fh = f->GetHandle(), th = t->GetHandle(), hpF, hpT] {
                auto fp2 = fh.get();
                auto tp2 = th.get();
                auto* a = fp2.get();
                auto* b = tp2.get();
                if (!a || !b) {
                    return;
                }
                spdlog::info("friendly fire test: after 10 s {} combat {} hp {:.1f} -> {:.1f} | {} combat {} hp {:.1f} -> {:.1f}", NameOf(a), a->IsInCombat(), hpF,
                    AV(a, RE::ActorValue::kHealth), NameOf(b), b->IsInCombat(), hpT, AV(b, RE::ActorValue::kHealth));
                Hud(a->IsInCombat() ? "FAI teste: a briga continua" : "FAI teste: a briga parou");
            });
        }

        // End: the group and SFF as FAI sees them; the nearest follower is put in SFF's faction (what SFF's recruit
        // does for membership), so its stance is left to SFF on the next tick.
        void TestFriendInfo()
        {
            auto fp = NearestFollower();
            if (auto* f = fp.get(); f && sff::Faction() && !sff::Member(f)) {
                f->AddToFaction(sff::Faction(), 0);
                spdlog::info("sff test: {} put in SFF's faction", NameOf(f));
            }
            spdlog::info("sff test: plugin {} | FAI protection {} | SFF's own friendly fire {} | essential mode {}", sff::Loaded(), sff::FriendlyOn(),
                sff::FriendlyFireBySff(), sff::EssentialMode());
            int n = 0;
            ForEachHighActor([&](RE::Actor* a) {
                if (!a->IsPlayerTeammate() || a->IsDead()) {
                    return;
                }
                ++n;
                spdlog::info("sff test: {} group {} sff {} hp {:.0f} combat {}", NameOf(a), mcm::IsGroupMember(a), sff::Member(a), AV(a, RE::ActorValue::kHealth),
                    a->IsInCombat());
            });
            Hud(std::format("FAI teste: {} seguidores no log", n));
        }

        class HitSink final : public RE::BSTEventSink<RE::TESHitEvent>
        {
        public:
            static HitSink* Get()
            {
                static HitSink sink;
                return &sink;
            }

            RE::BSEventNotifyControl ProcessEvent(const RE::TESHitEvent* a_event, RE::BSTEventSource<RE::TESHitEvent>*) override
            {
                // Cheap filters only here; the work runs on the main thread. Our own damage spell
                // also raises a hit event, but its source is a spell, not a weapon: no loop.
                if (!a_event || !g_ready.load() || !a_event->cause || !a_event->target) {
                    return RE::BSEventNotifyControl::kContinue;
                }
                // (1.2.1) skills grow by the blows really dealt, blocked and taken (blocked ones too, so before the filter)
                skills::OnHit(a_event->cause.get(), a_event->target.get(), a_event->source,
                    a_event->flags.any(RE::TESHitEvent::Flag::kHitBlocked), a_event->flags.any(RE::TESHitEvent::Flag::kBashAttack),
                    a_event->flags.any(RE::TESHitEvent::Flag::kSneakAttack));
                if (a_event->flags.any(RE::TESHitEvent::Flag::kHitBlocked, RE::TESHitEvent::Flag::kBashAttack)) {
                    return RE::BSEventNotifyControl::kContinue;
                }
                auto* attacker = a_event->cause->As<RE::Actor>();
                auto* target = a_event->target->As<RE::Actor>();
                if (!attacker || !target) {
                    return RE::BSEventNotifyControl::kContinue;
                }
                if (attacker->IsPlayerRef()) {
                    party::OnPlayerHit(target->GetHandle());  // the Warrior's "player's target"
                }
                if (g_wtTarget.load() != 0 && (target->GetFormID() == g_wtTarget.load() || target->IsPlayerTeammate())) {
                    const bool power = a_event->flags.any(RE::TESHitEvent::Flag::kPowerAttack);
                    const bool sneak = a_event->flags.any(RE::TESHitEvent::Flag::kSneakAttack);
                    SKSE::GetTaskInterface()->AddTask([ah = attacker->GetHandle(), th = target->GetHandle(), src = a_event->source, power, sneak] {
                        Later(0.4F, [ah, th, src, power, sneak] {
                            auto tp = th.get();
                            auto ap = ah.get();
                            if (!tp || !ap) {
                                return;
                            }
                            const float now = tp->AsActorValueOwner()->GetActorValue(RE::ActorValue::kHealth);
                            auto*       w = RE::TESForm::LookupByID(src);
                            auto it = g_wtLast.find(tp->GetFormID());
                            if (it == g_wtLast.end()) {
                                return;  // a teammate that was not reset by the test key
                            }
                            spdlog::info("weapon test: {} hits {} with {} (difficulty {}){}{}: -{:.1f} (hp {:.1f})", NameOf(ap.get()),
                                NameOf(tp.get()), w ? w->GetName() : "?", RE::PlayerCharacter::GetSingleton()->GetGameStatsData().difficulty,
                                power ? " power" : "", sneak ? " sneak" : "", it->second - now, now);
                            it->second = now;
                        });
                    });
                }
                const auto id = attacker->GetFormID();
                const bool test = id == g_bladeOwnerId.load();
                const bool ability = abilities::WantsHit(id);
                if (!test && !ability) {
                    return RE::BSEventNotifyControl::kContinue;
                }
                // weapon hits only (a spell's own hit, ours included, has a spell as its source)
                auto* w = RE::TESForm::LookupByID<RE::TESObjectWEAP>(a_event->source);
                if (!w || w->IsStaff()) {
                    return RE::BSEventNotifyControl::kContinue;
                }
                const bool melee = !w->IsBow() && !w->IsCrossbow();
                SKSE::GetTaskInterface()->AddTask([ah = attacker->GetHandle(), th = target->GetHandle(), test, ability, melee] {
                    if (!g_ready.load()) {
                        return;
                    }
                    if (test && melee) {
                        OnBladeHit(ah, th);
                    }
                    if (ability) {
                        abilities::OnWeaponHit(ah, th, melee);
                    }
                });
                return RE::BSEventNotifyControl::kContinue;
            }
        };

        // Curandeiro. 2026-12-03 test: the vanilla circle hazard shows but does not heal when
        // the DLL places it (4700 -> 4700). So the circle is only the visual and the DLL heals:
        // every 1 s for 5 s, the player and teammates within kHealRadius of where the circle
        // was placed get 5% of max health back (RestoreActorValue never goes above max).
        constexpr float kHealRadius = 300.0F;

        void HealPulse(RE::NiPoint3 a_center, int a_pulse)
        {
            // The player is not in highActorHandles: handled first, then teammates.
            auto heal = [&](RE::Actor* a) {
                if (!a || a->IsDead() || (!a->IsPlayerRef() && !a->IsPlayerTeammate())) {
                    return;
                }
                if (a->GetPosition().GetDistance(a_center) > kHealRadius) {
                    return;
                }
                const float maxHp = a->GetActorValueMax(RE::ActorValue::kHealth);
                const float before = AV(a, RE::ActorValue::kHealth);
                a->AsActorValueOwner()->RestoreActorValue(RE::ActorValue::kHealth, 0.05F * maxHp);
                spdlog::info("class: healer pulse {} {} hp {:.0f} -> {:.0f} (max {:.0f})", a_pulse, NameOf(a), before,
                    AV(a, RE::ActorValue::kHealth), maxHp);
            };
            heal(RE::PlayerCharacter::GetSingleton());
            ForEachHighActor(heal);
        }

        void TestHealer(RE::Actor* f)
        {
            auto* o = f->AsActorValueOwner();
            // never kills: a low-level follower may have under 300 health
            const float dmg = std::max(0.0F, std::min(300.0F, AV(f, RE::ActorValue::kHealth) - 1.0F));
            o->DamageActorValue(RE::ActorValue::kHealth, dmg);
            const float hp = AV(f, RE::ActorValue::kHealth);
            if (g_vitality) {
                f->PlaceObjectAtMe(g_vitality, false);
            }
            const auto center = f->GetPosition();
            spdlog::info("class: healer circle under {}, hp after {:.0f} damage {:.0f}", NameOf(f), dmg, hp);
            for (int i = 1; i <= 5; ++i) {
                Later(static_cast<float>(i), [center, i] { HealPulse(center, i); });
            }
            Hud("FAI teste: Curandeiro (cura 5 s)");
        }

        // Revive: puts the follower down (essential -> bleedout), then the healer's revive
        // gives 30% health back and we check whether that ends the bleedout.
        void TestRevive(RE::Actor* f)
        {
            if (!f->IsEssential()) {  // a non-essential follower would really die
                spdlog::info("class: revive skipped, {} is not essential", NameOf(f));
                Hud("FAI teste: Reviver pulado (nao essencial)");
                g_testAborted = true;
                return;
            }
            auto* o = f->AsActorValueOwner();
            const float hp = AV(f, RE::ActorValue::kHealth);
            o->DamageActorValue(RE::ActorValue::kHealth, hp + 50.0F);
            spdlog::info("class: revive {} damaged {:.0f} -> {:.0f}, essential {}", NameOf(f), hp, AV(f, RE::ActorValue::kHealth),
                f->IsEssential());
            Later(2.0F, [h = f->GetHandle()] {
                auto p = h.get();
                auto* a = p.get();
                if (!a) {
                    return;
                }
                auto*       st = a->AsActorState();
                const bool  down = st && st->IsBleedingOut();
                const float maxHp = a->GetActorValueMax(RE::ActorValue::kHealth);
                const float before = AV(a, RE::ActorValue::kHealth);
                if (down) {
                    a->AsActorValueOwner()->RestoreActorValue(RE::ActorValue::kHealth, 0.3F * maxHp);
                }
                spdlog::info("class: revive +2s {} bleeding out {} hp {:.0f} -> {:.0f} (30% of {:.0f}){}", NameOf(a), down, before,
                    AV(a, RE::ActorValue::kHealth), maxHp, down ? "" : " - not down, no revive");
            });
            for (float t : { 4.0F, 7.0F }) {
                Later(t, [h = f->GetHandle(), t] {
                    auto p = h.get();
                    if (auto* a = p.get()) {
                        spdlog::info("class: revive +{:.0f}s {} bleeding out {} hp {:.0f}", t, NameOf(a),
                            a->AsActorState()->IsBleedingOut(), AV(a, RE::ActorValue::kHealth));
                    }
                });
            }
            Hud("FAI teste: Reviver (cai e levanta)");
        }

        void TestSummoner(RE::Actor* f)
        {
            auto* mc = f->GetMagicCaster(RE::MagicSystem::CastingSource::kInstant);
            if (!mc || !g_spells[2].spell || !g_atronach) {
                Hud("FAI teste: Invocador sem magias");
                g_testAborted = true;
                return;
            }
            spdlog::info("class: summoner {} summons before {}", NameOf(f), CommandedBy(f));
            mc->CastSpellImmediate(g_spells[2].spell, false, f, 1.0F, false, 0.0F, f);
            Later(2.0F, [h = f->GetHandle()] {
                auto p = h.get();
                auto* a = p.get();
                if (!a) {
                    return;
                }
                spdlog::info("class: summoner +2s familiar: {} summons", CommandedBy(a));
                if (auto* m = a->GetMagicCaster(RE::MagicSystem::CastingSource::kInstant)) {
                    m->CastSpellImmediate(g_atronach, false, a, 1.0F, false, 0.0F, a);
                }
            });
            Later(4.0F, [h = f->GetHandle()] {
                auto p = h.get();
                if (auto* a = p.get()) {
                    spdlog::info("class: summoner +4s after atronach: {} summons (1 = replaced, 2 = both stay)", CommandedBy(a));
                }
            });
            Hud("FAI teste: Invocador (lobo, depois atronach)");
        }

        void TestPaladin(RE::Actor* f)
        {
            auto* mc = f->GetMagicCaster(RE::MagicSystem::CastingSource::kInstant);
            if (mc && g_spells[0].spell) {
                mc->CastSpellImmediate(g_spells[0].spell, false, f, 1.0F, false, 0.0F, f);
            }
            TempMod(f, RE::ActorValue::kDamageResist, 100.0F, 10.0F, "DamageResist (aura)");
            Hud("FAI teste: Paladino (aura, +armadura)");
        }

        struct ClassTest
        {
            const char* name;
            void (*fn)(RE::Actor*);
            int cls;   // MCM class (its "Enabled" switch)
            int line;  // ability line (mcm::SayLine)
        };
        constexpr ClassTest kClassTests[] = {
            { "Guerreiro", TestWarrior, mcm::kWarrior, mcm::kWarrior },
            { "Arqueiro", TestArcher, mcm::kArcher, mcm::kArcher },
            { "Assassino", TestAssassin, mcm::kAssassin, mcm::kAssassin },
            { "Mago", TestMage, mcm::kMage, mcm::kMage },
            { "Espadachim", TestSpellsword, mcm::kSpellsword, mcm::kSpellsword },
            { "Curandeiro", TestHealer, mcm::kHealer, mcm::kHealer },
            { "Reviver", TestRevive, mcm::kHealer, mcm::kLineRevive },
            { "Invocador", TestSummoner, mcm::kSummoner, mcm::kSummoner },
            { "Paladino", TestPaladin, mcm::kPaladin, mcm::kPaladin },
        };
        std::size_t g_nextClass = 0;

        void RunNextClassTest()
        {
            auto f = NearestFollower();
            if (!f) {
                Hud("FAI teste: nenhum seguidor perto");
                return;
            }
            const auto& t = kClassTests[g_nextClass];
            g_nextClass = (g_nextClass + 1) % std::size(kClassTests);
            const int cls = mcm::ClassOf(f.get());
            spdlog::info("class test: {} with {} (class {}, detected {}); MCM: on {} cd {:.0f} dur {:.0f} cost {:.0f}", t.name,
                NameOf(f.get()), cls, mcm::DetectClass(f.get()), mcm::ClassOn(t.cls), mcm::Cooldown(t.cls), mcm::Duration(t.cls),
                mcm::Cost(t.cls));
            if (!mcm::ClassOn(t.cls)) {
                Hud(fmt::format("FAI teste: {} desligado no MCM", t.name));
                return;
            }
            g_testAborted = false;
            t.fn(f.get());
            if (!g_testAborted) {
                mcm::SayLine(f.get(), t.line);
            }
        }

        // ----------------------------------------------------------------- tick
        struct TickStats
        {
            std::uint32_t     ticks = 0;
            long long         sumUs = 0;
            long long         maxUs = 0;
            std::size_t       maxActors = 0;
            std::size_t       maxFollowers = 0;
            Clock::time_point lastLog = Clock::now();
        };
        TickStats g_stats;

        // Main thread: the real abilities, then the test leftovers (taunt key, cast check, timed steps).
        void Tick()
        {
            if (!g_ready.load()) {
                return;
            }
            if (auto* ui = RE::UI::GetSingleton(); ui && ui->GameIsPaused()) {
                return;
            }
            const auto t0 = Clock::now();

            std::size_t actors = 0;
            std::size_t followers = 0;
            ForEachHighActor([&](RE::Actor* a) {
                ++actors;
                followers += mcm::IsGroupMember(a) ? 1 : 0;
            });

            abilities::Update();
            UpdateTaunt();
            UpdateCastCheck();
            RunLater();

            const auto now = Clock::now();

            const auto us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - t0).count();
            g_stats.ticks++;
            g_stats.sumUs += us;
            g_stats.maxUs = std::max(g_stats.maxUs, us);
            g_stats.maxActors = std::max(g_stats.maxActors, actors);
            g_stats.maxFollowers = std::max(g_stats.maxFollowers, followers);
            if (now - g_stats.lastLog >= std::chrono::seconds(30)) {
                spdlog::info("tick: {} ticks, avg {} us, max {} us, actors max {}, followers max {}; hook calls {} ours {} redirected {} refused {}",
                    g_stats.ticks, g_stats.ticks ? g_stats.sumUs / g_stats.ticks : 0, g_stats.maxUs, g_stats.maxActors,
                    g_stats.maxFollowers, g_hookCalls.load(), g_hookOurs.load(), g_hookRedirected.load(), g_hookRefused.load());
                g_stats = {};
            }
        }

        // Paces from its own thread: one AddTask per step, never a task that re-queues
        // itself (the SKSE queue drains until empty: that would run in one frame).
        void TickThread()
        {
            for (;;) {
                std::this_thread::sleep_for(std::chrono::milliseconds(g_tickMs.load()));
                if (!g_ready.load() || g_pending.exchange(true)) {
                    continue;
                }
                SKSE::GetTaskInterface()->AddTask([] {
                    Tick();
                    g_pending.store(false);
                });
            }
        }

        // ---------------------------------------------------------------- input
        class InputSink final : public RE::BSTEventSink<RE::InputEvent*>
        {
        public:
            static InputSink* Get()
            {
                static InputSink sink;
                return &sink;
            }

            RE::BSEventNotifyControl ProcessEvent(RE::InputEvent* const* a_event, RE::BSTEventSource<RE::InputEvent*>*) override
            {
                if (!a_event || !g_ready.load()) {
                    return RE::BSEventNotifyControl::kContinue;
                }
                for (auto* e = *a_event; e; e = e->next) {
                    if (e->GetEventType() != RE::INPUT_EVENT_TYPE::kButton || e->GetDevice() != RE::INPUT_DEVICES::kKeyboard) {
                        continue;
                    }
                    auto* b = e->AsButtonEvent();
                    if (!b || !b->IsDown()) {
                        continue;
                    }
                    const auto key = b->GetIDCode();
                    if (!g_set.testKeys || (key != g_set.tauntKey && key != g_set.castKey && key != g_set.tankFxKey &&
                                               key != g_set.markFxKey && key != g_set.classKey && key != g_set.fireKey &&
                                               key != g_set.diffKey && key != g_set.ctrlKey && key != g_set.weapKey &&
                                               key != g_set.friendFireKey && key != g_set.friendFightKey && key != g_set.friendInfoKey &&
                                               key != g_set.realCastKey &&
                                               (g_set.friendHitKey == 0 || key != g_set.friendHitKey))) {
                        continue;
                    }
                    auto* ui = RE::UI::GetSingleton();
                    if (!ui || ui->GameIsPaused() || ui->IsMenuOpen(RE::Console::MENU_NAME)) {
                        continue;
                    }
                    SKSE::GetTaskInterface()->AddTask([key] {
                        if (!g_ready.load()) {
                            return;
                        }
                        if (!mcm::Enabled()) {
                            Hud("FAI desligado no MCM");
                            return;
                        }
                        if (key == g_set.tauntKey) {
                            StartTaunt();
                        } else if (key == g_set.castKey) {
                            TestCast();
                        } else if (key == g_set.tankFxKey) {
                            ShowNextFx(true);
                        } else if (key == g_set.markFxKey) {
                            ShowNextFx(false);
                        } else if (key == g_set.fireKey) {
                            TestFireHit();
                        } else if (key == g_set.ctrlKey) {
                            TestFireHit(true);
                        } else if (key == g_set.weapKey) {
                            TestWeaponStart();
                        } else if (key == g_set.friendFireKey) {
                            TestFriendFire();
                        } else if (key == g_set.friendFightKey) {
                            TestFriendFight();
                        } else if (key == g_set.friendInfoKey) {
                            TestFriendInfo();
                        } else if (g_set.friendHitKey != 0 && key == g_set.friendHitKey) {
                            TestFriendHit();
                        } else if (key == g_set.realCastKey) {
                            TestRealCast();
                        } else if (key == g_set.diffKey) {
                            auto& d = RE::PlayerCharacter::GetSingleton()->GetGameStatsData().difficulty;
                            d = d == 5 ? 2 : 5;
                            spdlog::info("test: difficulty set to {}", d);
                            Hud(d == 5 ? "FAI teste: Lendario" : "FAI teste: Adepto");
                        } else {
                            RunNextClassTest();
                        }
                    });
                }
                return RE::BSEventNotifyControl::kContinue;
            }
        };
    }

    void OnDataLoaded()
    {
        // without the plugin there is no MCM to turn anything off: the DLL stays off too
        auto* dh = RE::TESDataHandler::GetSingleton();
        if (!dh || !dh->LookupModByName("FollowerAutoInstinct.esp")) {
            spdlog::warn("FollowerAutoInstinct.esp is not active: FAI stays off");
            return;
        }
        g_active = true;
        ReadSettings();
        ResolveForms();
        mcm::ResolveForms();
        abilities::ResolveForms();
        party::ResolveForms();
        sff::ResolveForms();
        sff::Install();
        spells::ResolveForms();
        spells::Install();
        realcast::InstallHold();
        skills::ResolveForms();
        InstallHook();
        party::InstallInput();
        if (auto* input = g_set.testKeys ? RE::BSInputDeviceManager::GetSingleton() : nullptr) {  // test keys only
            input->AddEventSink(InputSink::Get());
            spdlog::info("input sink registered");
        }
        if (auto* src = RE::ScriptEventSourceHolder::GetSingleton()) {
            src->AddEventSink<RE::TESHitEvent>(HitSink::Get());
            spdlog::info("hit sink registered");
        }
        std::thread(TickThread).detach();
        spdlog::info("tick thread started");
    }

    void OnPreLoad()
    {
        g_ready.store(false);
        ClearRedirects();
    }

    void OnGameLoaded()
    {
        if (!g_active) {
            return;
        }
        ReadSettings();
        sff::ReadIni();
        // Main thread: no tick task is running here. State is memory only.
        ClearRedirects();
        g_taunt = {};
        g_castCheck = {};
        g_blade = {};
        g_bladeOwnerId.store(0);
        mcm::ResetLines();
        g_later.clear();
        abilities::Reset();
        party::Reset();
        spells::Reset();
        skills::Reset();
        realcast::Reset();
        g_stats = {};
        g_ready.store(true);
        spdlog::info("game loaded: ready");
    }

    bool HookReady() { return g_hookInstalled; }

    void Redirect(RE::ActorHandle a_enemy, RE::ActorHandle a_to) { SetRedirect(a_enemy, a_to); }

    void Unredirect(RE::ActorHandle a_enemy, RE::ActorHandle a_to) { RemoveRedirect(a_enemy, a_to); }

    void RefreshRedirects()
    {
        std::vector<RedirectEntry> copy;
        {
            std::shared_lock lock(g_redirectLock);
            if (g_redirect.empty()) {
                return;
            }
            copy.reserve(g_redirect.size());
            for (auto& [k, v] : g_redirect) {
                copy.push_back(v);
            }
        }
        for (auto& e : copy) {
            auto ptr = e.enemy.get();
            e.inTargets = GroupHasTarget(ptr.get(), e.to);
        }
        std::unique_lock lock(g_redirectLock);
        for (auto& e : copy) {
            const auto it = g_redirect.find(e.enemy.native_handle());
            if (it != g_redirect.end() && it->second.to == e.to) {  // still the same redirect
                it->second.inTargets = e.inTargets;
            }
        }
    }

    bool FightsWith(RE::Actor* a_enemy, RE::ActorHandle a_who) { return GroupHasTarget(a_enemy, a_who); }

    void StopShader(RE::ActorHandle a_actor, RE::TESEffectShader* a_shader) { StopShaderOn(a_actor, a_shader); }
}
