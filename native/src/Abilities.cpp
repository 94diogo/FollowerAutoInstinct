#include "PCH.h"

#include "Abilities.h"

#include "Mcm.h"
#include "Party.h"
#include "Proto.h"
#include "Skills.h"
#include "RealCast.h"
#include "Spells.h"

#include <mutex>
#include <random>
#include <unordered_map>
#include <unordered_set>

namespace fai::abilities
{
    namespace
    {
        // ---------------------------------------------------------------- forms
        constexpr const char* kPlugin = "FollowerAutoInstinct.esp";

        // FollowerAutoInstinct.esp (tools/PluginGen/formids.txt, pinned)
        RE::SpellItem*    g_tankSpell = nullptr;      // 862 +armor
        RE::SpellItem*    g_warriorSpell = nullptr;   // 865 +damage +stamina regen
        RE::SpellItem*    g_archerSpell = nullptr;    // 868 -armor -magic resist, red outline
        RE::SpellItem*    g_assassinSpell = nullptr;  // 86A next blow x2
        RE::SpellItem*    g_paladinSpell = nullptr;   // 86D allies +armor +magic resist, fai_cu6
        RE::SpellItem*    g_summonMark = nullptr;     // 86F marker for the extra summon perk
        RE::SpellItem*    g_summonMark2 = nullptr;    // 87F second marker: one more slot (the two wolves)
        RE::BGSPerk*      g_summonPerk = nullptr;     // 870 +1 commanded actor while marked
        RE::BGSPerk*      g_markedPerk = nullptr;     // 8A7 (1.0.2) weapon hits +25% on an enemy marked by the Archer
        RE::SpellItem*    g_bladeSpell = nullptr;     // 80C weapon glow
        RE::SpellItem*    g_elemSpell[3] = {};        // 803-805 fire, frost, shock damage
        RE::BGSExplosion* g_elemExp[3] = {};          // 806-808 visual + sound only
        RE::SpellItem*    g_carrier[5] = {};          // 92E-936 (1.2) real-cast carriers: destruction, restoration, conjuration, alteration, illusion
        RE::BGSMessage*   g_names[mcm::kLineRevive + 1] = {};  // 871-87A ability names (notices)

        // game forms
        RE::SpellItem*        g_invisibility = nullptr;  // Skyrim 027EB6 (as3)
        RE::SpellItem*        g_stendarr = nullptr;      // Dawnguard 0038B5 (pa1, undead damage)
        // by Conjuration (03/12): two ghost wolves, ghost archer, ghost bear (ESP 882, 884, 886), Wrathman (Dawnguard 0045B3)
        RE::SpellItem*        g_summons[4] = {};
        RE::BGSHazard*        g_circle = nullptr;        // Skyrim 0B62EA CircleVitalityHazard (visual only)
        RE::TESEffectShader*  g_tankAspect = nullptr;    // Dragonborn 021734
        RE::TESEffectShader*  g_warriorSteam = nullptr;  // (1.0.2) Skyrim 10FDF9 SteamFXShader: steam off the body (fai_gu9)
        RE::BGSSoundDescriptorForm* g_warriorSound = nullptr;  // Dragonborn 03BD26 MAGPowerRacialBerserkerFire
        RE::BGSArtObject*     g_tankBurst = nullptr;     // Dragonborn 03D58E
        RE::TESEffectShader*  g_tauntMark = nullptr;     // Skyrim 06DE84 (taunted enemies)
        RE::BGSKeyword*       g_kwUndead = nullptr;      // Skyrim 013796
        // (1.1) weaknesses come from The Dragonborn's Bestiary, as in the FAE: without it, any element
        bool                  g_bestiary = false;        // Dragonborns Bestiary.esp loaded
        RE::BGSKeyword*       g_kwVampire = nullptr;     // Skyrim 0A82BB
        RE::TESRace*          g_raceAtroFlame = nullptr; // Skyrim 0131F5
        RE::TESRace*          g_raceAtroFrost = nullptr; // Skyrim 0131F6
        RE::BGSKeyword*       g_kwBoss[3] = {};          // ActorTypeDragon, ActorTypeGiant, ActorTypeDLC1Boss
        RE::BGSLocationRefType* g_lrBoss[3] = {};        // Boss, DLC2Miniboss1, DLC2Miniboss2
        // (1.1.6) dragon priests by race, and named bosses by their base: a spawned copy has no Boss marker of its
        // own (the list and the cases from Follower Tactics, GPL-3, Whocares66-Dev, dev/CONDITIONS.md "Rank: Boss")
        RE::TESRace*          g_raceBoss[2] = {};          // DragonPriestRace, DLC2AcolyteDragonPriestRace
        std::vector<RE::TESNPC*> g_npcBoss;

        const char* kElemName[3] = { "fire", "frost", "shock" };
        constexpr RE::ActorValue kResistAV[3] = { RE::ActorValue::kResistFire, RE::ActorValue::kResistFrost,
            RE::ActorValue::kResistShock };

        // ------------------------------------------------------------- numbers
        // HABILIDADES.md. 70 units ~ 1 m.
        constexpr float kTauntTrigger = 1000.0F;  // enemy this close to the Tank attacking someone else
        constexpr float kTauntRadius = 768.0F;
        constexpr float kWarriorHp = 0.50F;
        constexpr float kAssassinHp = 0.40F;
        constexpr float kStrikeSeconds = 6.0F;    // the next blow counts as a sneak attack this long
        constexpr float kBurstRadius = 300.0F;
        constexpr float kHealRadius = 300.0F;
        constexpr float kHealerHp = 0.50F;
        constexpr float kHealerOneHp = 0.30F;  // (1.1.5) one ally this low is enough (alone with the player, "2+" never came)
        constexpr float  kLiftOnlyCostScale = 0.5F;  // (1.1.5) a lift during the circle's cooldown: half the cost
        constexpr double kMoveCircleExtra = 3.0; // (1.1.5) a circle moved to a fallen ally lasts at least this long after
        constexpr float kRevivePct = 0.30F;
        constexpr float kAuraRadius = 500.0F;
        constexpr float kReach = 3000.0F;         // how far a follower looks for its trigger
        constexpr float kGapSeconds = 2.0F;       // between abilities of different followers
        constexpr float kOutOfCombatGrace = 1.0F; // combat state flickers when a target dies

        // -------------------------------------------------------------- clock
        // Game seconds: advances only while Update runs (never while paused), so a cooldown or a
        // duration does not run out in a menu, like the effects the engine times.
        double g_now = 0.0;
        std::chrono::steady_clock::time_point g_lastReal{};

        // ------------------------------------------------------------- helpers
        std::string NameOf(RE::Actor* a)
        {
            if (!a) {
                return "<none>";
            }
            const char* n = a->GetDisplayFullName();
            return fmt::format("{} ({:08X})", n && *n ? n : "?", a->GetFormID());
        }

        float AV(RE::Actor* a, RE::ActorValue v) { return a->AsActorValueOwner()->GetActorValue(v); }

        float HpPct(RE::Actor* a)
        {
            const float mx = a->GetActorValueMax(RE::ActorValue::kHealth);
            return mx > 0.0F ? AV(a, RE::ActorValue::kHealth) / mx : 1.0F;
        }

        float Dist(RE::Actor* a, RE::Actor* b) { return a->GetPosition().GetDistance(b->GetPosition()); }

        RE::Actor* TargetOf(RE::Actor* a) { return a->GetActorRuntimeData().currentCombatTarget.get().get(); }

        bool IsDown(RE::Actor* a)
        {
            auto* st = a->AsActorState();
            return st && st->IsBleedingOut();
        }

        bool IsAlly(RE::Actor* a)
        {
            if (!a) {
                return false;
            }
            if (a->IsPlayerRef() || a->IsPlayerTeammate()) {
                return true;
            }
            auto c = a->GetCommandingActor();
            return c && (c->IsPlayerRef() || c->IsPlayerTeammate());
        }

        bool Sees(RE::Actor* a_from, RE::Actor* a_to)
        {
            bool unused = false;
            return a_from->HasLineOfSight(a_to, unused);
        }

        bool IsBoss(RE::Actor* a)
        {
            if (auto* race = a->GetRace()) {
                for (auto* r : g_raceBoss) {
                    if (r && race == r) {
                        return true;
                    }
                }
            }
            const auto named = [](const RE::TESActorBase* b) {
                return b && std::ranges::find(g_npcBoss, b) != g_npcBoss.end();
            };
            if (named(a->GetActorBase())) {
                return true;
            }
            if (auto* lc = a->extraList.GetByType<RE::ExtraLeveledCreature>(); lc && named(lc->originalBase)) {
                return true;
            }
            for (auto* kw : g_kwBoss) {
                if (kw && a->HasKeyword(kw)) {
                    return true;
                }
            }
            if (auto* x = a->extraList.GetByType<RE::ExtraLocationRefType>(); x && x->locRefType) {
                for (auto* lr : g_lrBoss) {
                    if (lr && x->locRefType == lr) {
                        return true;
                    }
                }
            }
            return false;
        }

        // (1.1) The element the creature is weak to (0 fire, 1 frost, 2 shock), the FAE's rules for the elements:
        // undead, vampires and frost atronachs burn, flame atronachs freeze, and a negative resistance counts.
        // -1 without The Dragonborn's Bestiary (the group knows no weaknesses without it) or with no weakness.
        int WeaknessElem(RE::Actor* t)
        {
            if (!g_bestiary || !t) {
                return -1;
            }
            auto* race = t->GetRace();
            if ((g_kwUndead && t->HasKeyword(g_kwUndead)) || (g_kwVampire && t->HasKeyword(g_kwVampire)) ||
                (race && race == g_raceAtroFrost)) {
                return 0;
            }
            if (race && race == g_raceAtroFlame) {
                return 1;
            }
            int   best = -1;
            float low = 0.0F;
            for (int i = 0; i < 3; ++i) {
                if (const float r = AV(t, kResistAV[i]); r < low) {
                    low = r;
                    best = i;
                }
            }
            return best;
        }

        int AnyElement()
        {
            static std::mt19937 rng{ std::random_device{}() };
            return static_cast<int>(rng() % 3);
        }

        // (1.1.6) an element the target is immune to (100% or more, as a flame atronach to fire) is plain to see and
        // never chosen: a_elem if the target takes it, else another one it takes. No weakness is read here (that stays
        // the Bestiary's); immune to all three, a_elem stays
        constexpr float kImmune = 100.0F;
        int NotImmune(RE::Actor* a_target, int a_elem)
        {
            if (!a_target || AV(a_target, kResistAV[a_elem]) < kImmune) {
                return a_elem;
            }
            int ok[3];
            int n = 0;
            for (int i = 0; i < 3; ++i) {
                if (AV(a_target, kResistAV[i]) < kImmune) {
                    ok[n++] = i;
                }
            }
            if (n == 0) {
                return a_elem;
            }
            static std::mt19937 rng{ std::random_device{}() };
            return ok[rng() % n];
        }

        // the weakness with the Bestiary, else any element the target is not immune to
        int PickElement(RE::Actor* a_target)
        {
            const int w = WeaknessElem(a_target);
            return w >= 0 ? w : NotImmune(a_target, AnyElement());
        }

        // Damage straight on the target, the amount sent as the magnitude (Round 4: the clean way).
        void DealElement(RE::Actor* a_caster, RE::Actor* a_target, int a_elem, float a_damage, const char* a_who)
        {
            auto* spell = g_elemSpell[a_elem];
            auto* mc = a_caster->GetMagicCaster(RE::MagicSystem::CastingSource::kInstant);
            if (!spell || !mc || a_damage <= 0.0F) {
                spdlog::warn("{}: no hit (spell {} caster {} damage {:.1f})", a_who, spell != nullptr, mc != nullptr, a_damage);
                return;
            }
            const float hp = AV(a_target, RE::ActorValue::kHealth);
            mc->CastSpellImmediate(spell, false, a_target, 1.0F, false, a_damage, a_caster);
            // the spell lands a frame later: only the health before it is known here
            spdlog::info("{}: {} {} {:.1f} on {} (hp before {:.0f})", a_who, NameOf(a_caster), kElemName[a_elem], a_damage,
                NameOf(a_target), hp);
        }

        bool Cast(RE::Actor* a_caster, RE::SpellItem* a_spell, RE::Actor* a_target)
        {
            auto* mc = a_caster->GetMagicCaster(RE::MagicSystem::CastingSource::kInstant);
            if (!mc || !a_spell) {
                return false;
            }
            mc->CastSpellImmediate(a_spell, false, a_target, 1.0F, false, 0.0F, a_caster);
            return true;
        }

        // Effects of a_spell on a_target cast by a_caster. a_fresh: only the ones that just started
        // (a game spell the follower may also cast on its own: only ours).
        std::vector<RE::ActiveEffect*> EffectsOf(RE::Actor* a_target, RE::MagicItem* a_spell, RE::ActorHandle a_caster, bool a_fresh, float a_maxAge = 1.0F)
        {
            std::vector<RE::ActiveEffect*> out;
            auto* mt = a_target ? a_target->AsMagicTarget() : nullptr;
            auto* list = mt ? mt->GetActiveEffectList() : nullptr;
            if (!list || !a_spell) {
                return out;
            }
            for (auto* ae : *list) {
                if (ae && ae->spell == a_spell && ae->caster == a_caster && !ae->flags.any(RE::ActiveEffect::Flag::kDispelled) &&
                    (!a_fresh || ae->elapsedSeconds < a_maxAge)) {
                    out.push_back(ae);
                }
            }
            return out;
        }

        // Sets how long the effects still last. Returns how many it found.
        int SetRemaining(const std::vector<RE::ActiveEffect*>& a_effects, float a_seconds)
        {
            for (auto* ae : a_effects) {
                ae->duration = ae->elapsedSeconds + std::max(a_seconds, 0.1F);
            }
            return static_cast<int>(a_effects.size());
        }

        // Dispels only effects still in the target's list (a stored pointer is never read before that).
        void DispelKnown(RE::Actor* a_target, const std::vector<RE::ActiveEffect*>& a_known, RE::MagicItem* a_spell, RE::ActorHandle a_caster)
        {
            auto* mt = a_target ? a_target->AsMagicTarget() : nullptr;
            auto* list = mt ? mt->GetActiveEffectList() : nullptr;
            if (!list || a_known.empty()) {
                return;
            }
            std::vector<RE::ActiveEffect*> live;
            for (auto* ae : *list) {
                // same address AND same spell and caster: a freed effect's memory may hold a new, unrelated one
                if (ae && std::find(a_known.begin(), a_known.end(), ae) != a_known.end() && ae->spell == a_spell && ae->caster == a_caster) {
                    live.push_back(ae);
                }
            }
            for (auto* ae : live) {
                ae->Dispel(true);
            }
        }

        // Every effect of one of our ESP spells (nobody else casts them) from a_caster on a_target.
        void DispelOurs(RE::Actor* a_target, RE::SpellItem* a_spell, RE::ActorHandle a_caster)
        {
            for (auto* ae : EffectsOf(a_target, a_spell, a_caster, false)) {
                ae->Dispel(true);
            }
        }

        // ------------------------------------------------------------- notices
        // (1.1) only the big moments get a notice (Fury, a boss marked, an Elemental Burst, a fallen ally lifted),
        // as a line of the story; the rest is said by the follower only. Texts: FAI_Text* 8A8-8AF in the ESP.
        enum NoticeText : int { kTxFury, kTxMark, kTxBurstMany, kTxBurstOne, kTxRevive, kTxElem0, kTxCount = kTxElem0 + 3 };
        RE::BGSMessage* g_text[kTxCount] = {};

        std::string TextOf(int a_text)
        {
            const char* t = g_text[a_text] ? g_text[a_text]->GetFullName() : nullptr;
            return t ? t : "";
        }

        std::string ActorName(RE::Actor* a)
        {
            const char* n = a ? a->GetDisplayFullName() : nullptr;
            return n ? n : "";
        }

        // characters, not bytes (accents take two bytes in UTF-8)
        std::size_t Utf8Len(const std::string& s)
        {
            std::size_t n = 0;
            for (unsigned char c : s) {
                n += (c & 0xC0) != 0x80 ? 1 : 0;
            }
            return n;
        }

        void CutUtf8(std::string& s, std::size_t a_maxChars)
        {
            std::size_t chars = 0;
            for (std::size_t i = 0; i < s.size(); ++i) {
                if ((static_cast<unsigned char>(s[i]) & 0xC0) != 0x80 && chars++ == a_maxChars) {
                    s.resize(i);
                    return;
                }
            }
        }

        // %1 who, %2 the target (or a count), %3 the element; <= 50 characters: the target gives way first, then who
        // (a count never gives way: a_keepTarget)
        void Notice(int a_text, std::string a_who, std::string a_target = {}, const std::string& a_elem = {}, bool a_keepTarget = false)
        {
            std::string t = TextOf(a_text);
            if (!mcm::Notices() || t.empty()) {
                return;
            }
            constexpr std::size_t kMax = 50;
            auto       place = [&](const char* a_tag, const std::string& a_val) {
                if (auto p = t.find(a_tag); p != std::string::npos) {
                    t.replace(p, 2, a_val);
                }
            };
            place("%3", a_elem);
            const std::size_t fixed = Utf8Len(t) - (t.find("%1") != std::string::npos ? 2 : 0) - (t.find("%2") != std::string::npos ? 2 : 0);
            const std::size_t room = fixed < kMax ? kMax - fixed : 0;
            if (Utf8Len(a_who) + Utf8Len(a_target) > room) {
                const std::size_t who = Utf8Len(a_who);
                if (!a_keepTarget) {
                    CutUtf8(a_target, room > who ? room - who : 0);
                }
                CutUtf8(a_target, room);
                CutUtf8(a_who, room - Utf8Len(a_target));
            }
            place("%1", a_who);
            place("%2", a_target);
            RE::SendHUDMessage::ShowHUDMessage(t.c_str());
        }

        // ---------------------------------------------------------------- state
        struct Follower
        {
            double          ready = 0.0;        // cooldown over at
            double          reviveReady = 0.0;  // Healer: lifting a fallen ally
            double          waitLogged = -100.0;
            double          skipLogged = -100.0;  // why no ability, at most every 10 s in combat
            bool            inCombat = false;
            double          outSince = -1.0;  // out of combat since (a dying target makes it flicker)
            bool            usedThisCombat = false;
            RE::ActorHandle marked;             // Archer: last marked enemy
            float           markedMaxHp = 0.0F;
            RE::ActorHandle bladeTarget;        // Spellsword: target when the blade was lit
            int             markRetries = 0;    // Archer: marks that did not take this combat
            RE::ActorHandle markFailed;         // Archer: the enemy the last mark did not take on (skipped on the retry)
            double          castRetry = 0.0;    // (1.2) a cast that ended without the ability: no new cast before this
        };
        constexpr double kCastRetrySeconds = 3.0;
        constexpr double kMarkRetrySeconds = 5.0;
        constexpr int    kMarkRetryMax = 2;
        std::unordered_map<RE::FormID, Follower> g_fol;

        // (1.1.5) the Healer lifts a fallen ally at once, with or without the FAE: the FAI looks every 0.3 s, the
        // FAE's rescue every 2 s, so the FAI acts first and the FAE covers what the FAI can't (cooldown, magicka)
        constexpr float kFaeHealReserve = 0.25F;     // of the magicka bar, for an FAE Healer
        constexpr float kFaePaladinReserve = 0.5F;   // (1.2) the FAE keeps the Paladin's lower half for heals

        struct Applied
        {
            RE::ActorHandle                target;
            RE::SpellItem*                 spell = nullptr;
            bool                           ours = true;  // ESP spell: dispel every effect of it from the owner
            std::vector<RE::ActiveEffect*> known;        // a game spell: only the effects we started
            double                         until = 0.0;  // wanted end (game seconds)
            double                         added = 0.0;
            bool                           timed = false;  // duration set (else retried for 2 s)
            bool                           gaveUp = false; // logged once when the 2 s run out
        };

        struct Active
        {
            int                  cls = -1;
            RE::ActorHandle      owner;
            RE::FormID           ownerId = 0;
            double               start = 0.0;
            double               end = 0.0;
            double               outOfCombatSince = -1.0;
            std::vector<Applied> applied;
            std::vector<std::pair<RE::ActorHandle, RE::ActorHandle>>   redirects;  // enemy -> ally it was sent to
            std::vector<std::pair<RE::ActorHandle, RE::TESEffectShader*>> shaders;  // DLL shaders, stopped if ended early
            // Spellsword: the element without a known weakness (one per blade, not one per hit)
            int bladeElem = 2;
            // Assassin
            double invisEnd = 0.0;
            bool   strikeUsed = false;
            // Healer
            RE::NiPoint3       center{};
            double             nextPulse = 0.0;
            float              healPerSecond = 0.0F;
            RE::ObjectRefHandle hazard;
            RE::ActorHandle     revived;  // checked on the next pulse (does restoring health end the bleedout?)
            // Spellsword
            RE::ActorHandle lastHitTarget;
            std::chrono::steady_clock::time_point lastHit{};
        };
        std::vector<Active> g_active;
        double              g_lastAbility = -100.0;
        RE::FormID          g_lastAbilityOwner = 0;

        // owners whose weapon hits matter (Spellsword blade, Assassin strike): read by the hit sink thread
        std::mutex                     g_hitLock;
        std::unordered_set<RE::FormID> g_hitOwners;

        void RebuildHitOwners()
        {
            std::unordered_set<RE::FormID> s;
            for (auto& a : g_active) {
                if (a.cls == mcm::kSpellsword || (a.cls == mcm::kAssassin && !a.strikeUsed)) {
                    s.insert(a.ownerId);
                }
            }
            std::lock_guard lock(g_hitLock);
            g_hitOwners = std::move(s);
        }

        Active* ActiveOf(RE::FormID a_owner)
        {
            for (auto& a : g_active) {
                if (a.ownerId == a_owner) {
                    return &a;
                }
            }
            return nullptr;
        }

        void AddApplied(Active& a_act, RE::Actor* a_target, RE::SpellItem* a_spell, float a_seconds)
        {
            auto fx = EffectsOf(a_target, a_spell, a_act.owner, false);
            const int n = SetRemaining(fx, a_seconds);
            if (n == 0) {
                spdlog::info("ability: {} not on {} yet, retried on the next ticks", a_spell->GetName(), NameOf(a_target));
            }
            a_act.applied.push_back({ a_target->GetHandle(), a_spell, true, {}, g_now + a_seconds, g_now, n > 0 });
        }

        void AddAppliedGame(Active& a_act, RE::Actor* a_target, RE::SpellItem* a_spell, float a_seconds)
        {
            auto fx = EffectsOf(a_target, a_spell, a_act.owner, true);
            const int n = SetRemaining(fx, a_seconds);
            spdlog::info("ability: {} on {}: {} new effects set to {:.0f} s", a_spell->GetName(), NameOf(a_target), n, a_seconds);
            a_act.applied.push_back({ a_target->GetHandle(), a_spell, false, std::move(fx), g_now + a_seconds, g_now, n > 0 });
        }

        // a_early: ended before its time (combat over, owner down/dead/gone, option off). Natural
        // ends dispel too: harmless if the engine already ended them, and it covers a duration that
        // could not be set.
        void Finish(Active& a, const char* a_why, bool a_early)
        {
            for (auto& [enemy, to] : a.redirects) {
                proto::Unredirect(enemy, to);
            }
            for (auto& ap : a.applied) {
                auto p = ap.target.get();
                if (auto* t = p.get()) {
                    if (ap.ours) {
                        DispelOurs(t, ap.spell, a.owner);
                    } else {
                        DispelKnown(t, ap.known, ap.spell, a.owner);
                    }
                }
            }
            if (a_early) {
                for (auto& [who, shader] : a.shaders) {
                    proto::StopShader(who, shader);
                }
            }
            if (auto ref = a.hazard.get()) {
                ref->Disable();
                ref->SetDelete(true);
            }
            auto op = a.owner.get();
            spdlog::info("ability end: class {} {} ({}, {:.1f} s)", a.cls, NameOf(op.get()), a_why, g_now - a.start);
        }

        // ---------------------------------------------------------------- scene
        struct Scene
        {
            RE::PlayerCharacter*    player = nullptr;
            std::vector<RE::Actor*> followers;  // teammates (not summons, not mounts)
            std::vector<RE::Actor*> allies;     // player + teammates + their summons
            std::vector<RE::Actor*> enemies;    // in combat against our side
        };

        Scene Look()
        {
            Scene s;
            s.player = RE::PlayerCharacter::GetSingleton();
            if (!s.player) {
                return s;
            }
            if (!s.player->IsDead()) {
                s.allies.push_back(s.player);
            }
            auto* pl = RE::ProcessLists::GetSingleton();
            if (!pl) {
                return s;
            }
            for (auto& h : pl->highActorHandles) {
                auto  ptr = h.get();
                auto* a = ptr.get();
                if (!a || a->IsDead() || !a->Is3DLoaded()) {
                    continue;
                }
                if (IsAlly(a)) {
                    s.allies.push_back(a);
                    if (mcm::IsGroupMember(a)) {
                        s.followers.push_back(a);
                    }
                } else if (a->IsInCombat() && (IsAlly(TargetOf(a)) || (a->IsHostileToActor(s.player) && proto::FightsWith(a, s.player->GetHandle())))) {
                    // our fight only: on one of us, or the player among its combat targets (not a brawl with guards far away)
                    s.enemies.push_back(a);
                }
            }
            return s;
        }

        // the player or a follower of the group (not a summon, a thrall or a raised corpse)
        bool InParty(RE::Actor* a, const Scene& s)
        {
            return a == s.player || std::find(s.followers.begin(), s.followers.end(), a) != s.followers.end();
        }

        // same place as the player: not through a door, not in another worldspace
        bool SamePlace(RE::Actor* a, RE::PlayerCharacter* p)
        {
            auto* ac = a->GetParentCell();
            auto* pc = p->GetParentCell();
            if (!ac || !pc) {
                return false;
            }
            if (ac->IsInteriorCell() || pc->IsInteriorCell()) {
                return ac == pc;
            }
            return a->GetWorldspace() == p->GetWorldspace();
        }

        // ------------------------------------------------------------ abilities
        // Each Try* checks its own trigger and, when it fires, does the ability and returns true.
        // Cost and cooldown are handled by the caller.

        // (1.0.2) the Marked Shot perk: the player keeps it in the save (Actor::AddPerk works on the player);
        // an NPC's perks live on the base (Actor::AddPerk does nothing there), so only this perk's entries are
        // applied, as for the summoner's perk. It only acts on an enemy with the mark on, so it can stay.
        void GiveMarkedPerk(RE::Actor* a)
        {
            if (!g_markedPerk || !a || a->HasPerk(g_markedPerk)) {
                return;
            }
            if (a->IsPlayerRef()) {
                a->AddPerk(g_markedPerk, 0);
            } else if (auto* base = a->GetActorBase(); base && base->AddPerk(g_markedPerk, 1)) {
                for (auto* entry : g_markedPerk->perkEntries) {
                    if (entry) {
                        entry->ApplyPerkEntry(a);
                    }
                }
            }
            spdlog::info("archer: marked-shot perk on {} -> has {}", NameOf(a), a->HasPerk(g_markedPerk));
        }

        // (1.2) a dry run: the trigger is checked and nothing applied (the cast animation plays first); the ability
        // the trigger would face goes in g_dryFace
        bool       g_dry = false;
        RE::Actor* g_dryFace = nullptr;
        bool Dry(RE::Actor* a_face)
        {
            g_dryFace = a_face;
            return g_dry;
        }

        bool TryTank(RE::Actor* f, Follower&, const Scene& s, float dur)
        {
            if (!proto::HookReady()) {
                return false;
            }
            bool trigger = false;
            for (auto* e : s.enemies) {
                auto* t = TargetOf(e);
                if (t && t != f && IsAlly(t) && Dist(e, f) <= kTauntTrigger) {
                    trigger = true;
                    break;
                }
            }
            if (!trigger) {
                return false;
            }
            std::vector<RE::Actor*> hit;
            for (auto* e : s.enemies) {
                if (Dist(e, f) <= kTauntRadius && e->IsHostileToActor(f)) {
                    hit.push_back(e);
                }
            }
            // worth it only if it pulls someone who is not on the Tank already
            if (std::none_of(hit.begin(), hit.end(), [f](RE::Actor* e) { return TargetOf(e) != f; })) {
                return false;
            }
            if (Dry(nullptr)) {
                return true;
            }
            Active a;
            a.cls = mcm::kTank;
            a.owner = f->GetHandle();
            const auto fh = f->GetHandle();
            for (auto* e : hit) {
                proto::Redirect(e->GetHandle(), fh);
                a.redirects.emplace_back(e->GetHandle(), fh);
                if (!proto::FightsWith(e, fh)) {
                    const bool ok = e->StartCombat(f);
                    spdlog::info("taunt: {} did not have {} among its targets: StartCombat -> {}", NameOf(e), NameOf(f), ok);
                }
                if (g_tauntMark) {
                    e->ApplyEffectShader(g_tauntMark, dur);
                    a.shaders.emplace_back(e->GetHandle(), g_tauntMark);
                }
            }
            if (Cast(f, g_tankSpell, f)) {
                AddApplied(a, f, g_tankSpell, dur);
            }
            if (g_tankAspect) {
                f->ApplyEffectShader(g_tankAspect, dur);
                a.shaders.emplace_back(fh, g_tankAspect);
            }
            if (g_tankBurst) {
                f->ApplyArtObject(g_tankBurst, 3.0F);
            }
            spdlog::info("taunt: {} pulls {} enemies", NameOf(f), hit.size());
            g_active.push_back(std::move(a));
            return true;
        }

        bool TryWarrior(RE::Actor* f, Follower&, const Scene&, float dur)
        {
            if (HpPct(f) >= kWarriorHp || !g_warriorSpell) {
                return false;
            }
            if (Dry(nullptr)) {
                return true;
            }
            Active a;
            a.cls = mcm::kWarrior;
            a.owner = f->GetHandle();
            Cast(f, g_warriorSpell, f);
            AddApplied(a, f, g_warriorSpell, dur);
            // (1.0.2, the author 05/12: "fai_gu9 escolhido") steam off the body while the Fury lasts, Berserker sound
            if (g_warriorSteam) {
                f->ApplyEffectShader(g_warriorSteam, dur);
                a.shaders.emplace_back(f->GetHandle(), g_warriorSteam);
            }
            if (auto* am = RE::BSAudioManager::GetSingleton(); am && g_warriorSound) {
                RE::BSSoundHandle h;
                if (am->GetSoundHandle(h, g_warriorSound)) {
                    if (auto* node = f->Get3D()) {
                        h.SetObjectToFollow(node);
                    }
                    h.Play();
                }
            }
            g_active.push_back(std::move(a));
            return true;
        }

        bool TryArcher(RE::Actor* f, Follower& st, const Scene& s, float dur)
        {
            if (!g_archerSpell) {
                return false;
            }
            // strongest first; the line of sight (costly) only until one is seen
            std::vector<std::pair<float, RE::Actor*>> byHp;
            for (auto* e : s.enemies) {
                if (Dist(e, f) <= kReach) {
                    byHp.emplace_back(e->GetActorValueMax(RE::ActorValue::kHealth), e);
                }
            }
            std::sort(byHp.begin(), byHp.end(), [](auto& x, auto& y) { return x.first > y.first; });
            RE::Actor* best = nullptr;
            float      bestHp = 0.0F;
            for (auto& [mx, e] : byHp) {
                if (st.usedThisCombat && mx <= st.markedMaxHp) {
                    break;  // nobody stronger than the marked one: no trigger
                }
                if (e->GetHandle() == st.markFailed) {
                    continue;  // the mark did not take on this one: the next strongest
                }
                if (Sees(f, e)) {
                    best = e;
                    bestHp = mx;
                    break;
                }
            }
            if (!best) {
                return false;
            }
            // start of combat (nothing marked yet), or someone stronger than the marked one
            const bool trigger = !st.usedThisCombat || (bestHp > st.markedMaxHp && best->GetHandle() != st.marked);
            if (!trigger) {
                return false;
            }
            if (Dry(best)) {
                return true;
            }
            Active a;
            a.cls = mcm::kArcher;
            a.owner = f->GetHandle();
            // (1.0.2) whoever hits the marked one hits harder: the player and every member carry the perk
            GiveMarkedPerk(s.player);
            for (auto* m : s.followers) {
                GiveMarkedPerk(m);
            }
            Cast(f, g_archerSpell, best);
            AddApplied(a, best, g_archerSpell, dur);
            st.marked = best->GetHandle();
            st.markedMaxHp = bestHp;
            spdlog::info("archer: {} marks {} (max hp {:.0f})", NameOf(f), NameOf(best), bestHp);
            if (IsBoss(best)) {
                Notice(kTxMark, ActorName(f), ActorName(best));
            }
            g_active.push_back(std::move(a));
            return true;
        }

        bool TauntedByTank(RE::ActorHandle a_enemy)
        {
            for (auto& act : g_active) {
                if (act.cls == mcm::kTank) {
                    for (auto& [enemy, to] : act.redirects) {
                        if (enemy == a_enemy) {
                            return true;
                        }
                    }
                }
            }
            return false;
        }

        bool TryAssassin(RE::Actor* f, Follower&, const Scene& s, float dur)
        {
            int onMe = 0;
            for (auto* e : s.enemies) {
                onMe += TargetOf(e) == f ? 1 : 0;
            }
            if (onMe < 2 && HpPct(f) >= kAssassinHp) {
                return false;
            }
            if (Dry(nullptr)) {
                return true;
            }
            Active a;
            a.cls = mcm::kAssassin;
            a.owner = f->GetHandle();
            a.invisEnd = g_now + dur;
            if (g_invisibility && Cast(f, g_invisibility, f)) {
                AddAppliedGame(a, f, g_invisibility, dur);
            }
            if (g_assassinSpell && Cast(f, g_assassinSpell, f)) {
                AddApplied(a, f, g_assassinSpell, kStrikeSeconds);
            }
            // enemies on the Assassin lose it: each one is sent to the nearest other ally
            for (auto* e : s.enemies) {
                if (TargetOf(e) != f || TauntedByTank(e->GetHandle())) {
                    continue;  // a Tank's taunt already holds it: overwriting would end the taunt early
                }
                RE::Actor* to = nullptr;
                float      toD = 1e30F;
                for (auto* al : s.allies) {
                    // only someone already among its combat targets: the target hook refuses anyone else
                    if (al != f && !IsDown(al) && proto::FightsWith(e, al->GetHandle())) {
                        const float d = Dist(al, e);
                        if (d < toD) {
                            toD = d;
                            to = al;
                        }
                    }
                }
                if (to) {
                    proto::Redirect(e->GetHandle(), to->GetHandle());
                    a.redirects.emplace_back(e->GetHandle(), to->GetHandle());
                    spdlog::info("assassin: {} drops {} for {}", NameOf(e), NameOf(f), NameOf(to));
                }
            }
            g_active.push_back(std::move(a));
            return true;
        }

        bool TryMage(RE::Actor* f, Follower&, const Scene& s, float)
        {
            RE::Actor* center = nullptr;
            int        bestN = 0;
            for (auto* e : s.enemies) {
                if (Dist(e, f) > kReach) {
                    continue;
                }
                int n = 0;
                for (auto* o : s.enemies) {
                    n += Dist(o, e) <= kBurstRadius ? 1 : 0;
                }
                // line of sight is costly: only for a group that could fire (3+) or the lone enemy
                if (n > bestN && (n >= 3 || s.enemies.size() == 1) && Sees(f, e)) {
                    bestN = n;
                    center = e;
                }
            }
            const bool boss = s.enemies.size() == 1 && center && IsBoss(center);
            if (!center || (bestN < 3 && !boss)) {
                return false;
            }
            const int   elem = PickElement(center);
            const float dmg = 1.5F * AV(f, RE::ActorValue::kDestruction);
            if (dmg <= 0.0F || !g_elemSpell[elem]) {
                return false;
            }
            if (Dry(center)) {
                return true;
            }
            if (g_elemExp[elem] && !mcm::LowFlash()) {
                center->PlaceObjectAtMe(g_elemExp[elem], false);
            }
            const auto pos = center->GetPosition();
            if (const float shake = mcm::Shake(); shake > 0.0F && s.player->GetPosition().GetDistance(pos) <= 1500.0F) {
                RE::ShakeCamera(0.5F * shake / 100.0F, pos, 0.5F);
            }
            // targets first, damage after: a kill may change the actor lists
            std::vector<RE::ActorHandle> targets;
            for (auto* e : s.enemies) {
                if (e->GetPosition().GetDistance(pos) <= kBurstRadius) {
                    targets.push_back(e->GetHandle());
                }
            }
            for (auto& h : targets) {
                auto p = h.get();
                if (auto* t = p.get(); t && !t->IsDead()) {
                    DealElement(f, t, elem, dmg, "mage");
                }
            }
            spdlog::info("mage: {} {} burst on {} ({} enemies{}), {:.1f} each", NameOf(f), kElemName[elem], NameOf(center),
                targets.size(), boss ? ", boss" : "", dmg);
            Notice(boss ? kTxBurstOne : kTxBurstMany, ActorName(f), boss ? ActorName(center) : std::to_string(targets.size()),
                TextOf(kTxElem0 + elem), !boss);
            return true;  // instant: nothing to keep
        }

        bool TrySpellsword(RE::Actor* f, Follower& st, const Scene&, float dur)
        {
            auto* stt = f->AsActorState();
            auto* t = TargetOf(f);
            if (!g_bladeSpell || !stt || !stt->IsWeaponDrawn() || !t || t->IsDead() || IsAlly(t)) {
                return false;
            }
            auto* w = f->GetEquippedObject(false);
            auto* weap = w ? w->As<RE::TESObjectWEAP>() : nullptr;
            if (!weap || weap->IsBow() || weap->IsCrossbow() || weap->IsStaff() || weap->IsHandToHandMelee()) {
                return false;
            }
            // start of combat, or a new target with a known weakness (only with the Bestiary: without it there is
            // nothing to switch to, the blade keeps its element)
            const bool trigger = !st.usedThisCombat || (t->GetHandle() != st.bladeTarget && WeaknessElem(t) >= 0);
            if (!trigger) {
                return false;
            }
            if (Dry(t)) {
                return true;
            }
            Active a;
            a.cls = mcm::kSpellsword;
            a.owner = f->GetHandle();
            Cast(f, g_bladeSpell, f);
            AddApplied(a, f, g_bladeSpell, dur);
            a.bladeElem = AnyElement();  // the element of every hit when the target has no known weakness
            st.bladeTarget = t->GetHandle();
            g_active.push_back(std::move(a));
            return true;
        }

        // (1.1.5) a fallen ally of the group the Healer can lift now (in reach, the FAE's moment given); not the timer
        RE::Actor* DownToLift(RE::Actor* f, const Scene& s)
        {
            for (auto* al : s.allies) {
                if (IsDown(al) && InParty(al, s) && Dist(al, f) <= kReach) {
                    return al;
                }
            }
            return nullptr;
        }

        // (1.1.5) her circle is running and an ally fell outside it: the circle goes to them (paid already)
        void MoveCircle(Active& a, RE::Actor* f, RE::Actor* a_down, const Scene& s)
        {
            // someone to lift is inside already: the next pulse lifts them, the circle stays
            for (auto* al : s.allies) {
                if (IsDown(al) && InParty(al, s) && al->GetPosition().GetDistance(a.center) <= kHealRadius) {
                    return;
                }
            }
            if (auto ref = a.hazard.get()) {
                ref->Disable();
                ref->SetDelete(true);
            }
            a.hazard = {};
            if (g_circle) {
                if (auto ref = a_down->PlaceObjectAtMe(g_circle, false)) {
                    a.hazard = ref->GetHandle();
                }
            }
            a.center = a_down->GetPosition();
            a.end = std::max(a.end, g_now + kMoveCircleExtra);
            a.nextPulse = std::min(a.nextPulse, g_now + 1.0);
            spdlog::info("healer: {} moves her circle to {} (fallen outside it), ends in {:.1f} s", NameOf(f), NameOf(a_down), a.end - g_now);
        }

        bool TryHealer(RE::Actor* f, Follower& st, const Scene& s, float dur)
        {
            const bool canRevive = g_now >= st.reviveReady;
            // (1.1.5) the circle's cooldown is running: called only because someone is down, so only to lift them
            const bool liftOnly = g_now < st.ready;
            RE::Actor* down = canRevive ? DownToLift(f, s) : nullptr;
            RE::Actor* worst = nullptr;
            float      worstPct = 2.0F;
            int        hurt = 0;
            for (auto* al : s.allies) {
                // (1.1.1) only the player and the group: never a summon or a raised corpse (it looked like healing
                // an enemy, and a raised creature "down" is not a friend to lift)
                if (Dist(al, f) > kReach || !InParty(al, s) || IsDown(al)) {
                    continue;
                }
                const float pct = HpPct(al);
                if (pct < kHealerHp) {
                    ++hurt;
                    if (pct < worstPct) {
                        worstPct = pct;
                        worst = al;
                    }
                }
            }
            // 2+ allies under half, or (1.1.5) one ally under 30%
            const bool heal = !liftOnly && worst && (hurt >= 2 || worstPct < kHealerOneHp);
            RE::Actor* at = down ? down : (heal ? worst : nullptr);
            if (!at) {
                return false;
            }
            if (Dry(at != f ? at : nullptr)) {
                return true;
            }
            Active a;
            a.cls = mcm::kHealer;
            a.owner = f->GetHandle();
            a.center = at->GetPosition();
            a.healPerSecond = AV(f, RE::ActorValue::kRestoration) / 4.0F;
            a.nextPulse = g_now + 1.0;
            if (g_circle) {
                if (auto ref = at->PlaceObjectAtMe(g_circle, false)) {
                    a.hazard = ref->GetHandle();
                }
            }
            spdlog::info("healer: {} circle on {} ({} hurt, lowest {:.0f}%, down {}{}), {:.1f}/s for {:.0f} s", NameOf(f), NameOf(at), hurt,
                worst ? worstPct * 100.0F : 100.0F, down != nullptr, liftOnly ? ", lift only: circle cooldown running" : "", a.healPerSecond, dur);
            g_active.push_back(std::move(a));
            return true;
        }

        int CommandedBy(RE::Actor* a_owner)
        {
            int  n = 0;
            auto* pl = RE::ProcessLists::GetSingleton();
            if (!pl) {
                return 0;
            }
            for (auto& h : pl->highActorHandles) {
                auto p = h.get();
                if (auto* a = p.get(); a && !a->IsDead() && a->GetCommandingActor().get() == a_owner) {
                    ++n;
                }
            }
            return n;
        }

        bool TrySummoner(RE::Actor* f, Follower&, const Scene& s, float dur)
        {
            int enemies = 0;
            for (auto* e : s.enemies) {
                enemies += Dist(e, f) <= kReach ? 1 : 0;
            }
            int ours = 0;
            for (auto* al : s.allies) {
                ours += Dist(al, f) <= kReach ? 1 : 0;
            }
            const bool boss = s.enemies.size() == 1 && Dist(s.enemies[0], f) <= kReach && IsBoss(s.enemies[0]);
            if (enemies - ours < 2 && !boss) {
                return false;
            }
            const float conj = AV(f, RE::ActorValue::kConjuration);
            const int   tier = conj < 25.0F ? 0 : conj < 50.0F ? 1 : conj < 75.0F ? 2 : 3;
            auto*       spell = g_summons[tier];
            if (!spell) {
                return false;
            }
            if (Dry(nullptr)) {
                return true;
            }
            Active a;
            a.cls = mcm::kSummoner;
            a.owner = f->GetHandle();
            // not counted in the follower's own limit: the perk gives +1 while the marker is on
            if (g_summonPerk && g_summonMark) {
                auto* base = f->GetActorBase();
                if (base && !f->HasPerk(g_summonPerk)) {
                    // NPC perks live on the base (Actor::AddPerk does nothing on an NPC). Only this perk's entries
                    // are applied: ApplyPerksFromBase would apply the follower's other perks a second time.
                    const bool added = base->AddPerk(g_summonPerk, 1);
                    if (added) {
                        for (auto* entry : g_summonPerk->perkEntries) {
                            if (entry) {
                                entry->ApplyPerkEntry(f);
                            }
                        }
                    }
                    spdlog::info("summoner: perk on {} added {} -> has {}", NameOf(f), added, f->HasPerk(g_summonPerk));
                }
                if (Cast(f, g_summonMark, f)) {
                    AddApplied(a, f, g_summonMark, dur);
                }
                // the wolves come in two: a second slot while they last
                if (tier == 0 && g_summonMark2 && Cast(f, g_summonMark2, f)) {
                    AddApplied(a, f, g_summonMark2, dur);
                }
            }
            const int before = CommandedBy(f);
            Cast(f, spell, f);
            if (tier == 3) {
                AddAppliedGame(a, f, spell, dur);  // the game's own spell: only the effects we started
            } else {
                AddApplied(a, f, spell, dur);
            }
            spdlog::info("summoner: {} conjuration {:.0f} tier {} ({}), {} enemies vs {} ours{}, summons before {}", NameOf(f), conj, tier,
                spell->GetName(), enemies, ours, boss ? ", boss" : "", before);
            g_active.push_back(std::move(a));
            return true;
        }

        void AuraOn(Active& a, RE::Actor* f, const Scene& s)
        {
            const float left = static_cast<float>(a.end - g_now);
            if (!g_paladinSpell) {
                return;
            }
            // an aura: whoever walks away (100 u of margin against flicker) loses it, and gets it back on return
            for (auto it = a.applied.begin(); it != a.applied.end();) {
                auto tp = it->target.get();
                auto* t = tp.get();
                if (it->spell == g_paladinSpell && t && t != f && Dist(t, f) > kAuraRadius + 100.0F) {
                    DispelOurs(t, g_paladinSpell, a.owner);
                    it = a.applied.erase(it);
                } else {
                    ++it;
                }
            }
            if (left < 0.5F) {
                return;
            }
            for (auto* al : s.allies) {
                if (Dist(al, f) > kAuraRadius) {
                    continue;
                }
                const auto h = al->GetHandle();
                bool has = false;
                for (auto& ap : a.applied) {
                    if (ap.spell == g_paladinSpell && ap.target == h) {
                        has = true;
                        break;
                    }
                }
                if (!has && Cast(f, g_paladinSpell, al)) {
                    AddApplied(a, al, g_paladinSpell, left);
                }
            }
        }

        bool TryPaladin(RE::Actor* f, Follower& st, const Scene& s, float dur)
        {
            bool undead = false;
            for (auto* e : s.enemies) {
                if (g_kwUndead && e->HasKeyword(g_kwUndead) && Dist(e, f) <= kReach) {
                    undead = true;
                    break;
                }
            }
            bool anyNear = false;
            for (auto* e : s.enemies) {
                if (Dist(e, f) <= kReach) {
                    anyNear = true;
                    break;
                }
            }
            if (!anyNear || (st.usedThisCombat && !undead)) {
                return false;
            }
            if (Dry(nullptr)) {
                return true;
            }
            Active a;
            a.cls = mcm::kPaladin;
            a.owner = f->GetHandle();
            a.start = g_now;
            a.end = g_now + dur;
            if (g_stendarr && Cast(f, g_stendarr, f)) {
                AddAppliedGame(a, f, g_stendarr, dur);
            }
            AuraOn(a, f, s);
            spdlog::info("paladin: {} aura, {} allies{}", NameOf(f), std::count_if(a.applied.begin(), a.applied.end(), [](const Applied& ap) { return ap.spell == g_paladinSpell; }), undead ? ", undead near" : "");
            g_active.push_back(std::move(a));
            return true;
        }

        using TryFn = bool (*)(RE::Actor*, Follower&, const Scene&, float);
        constexpr TryFn kTry[mcm::kClassCount] = { TryTank, TryWarrior, TryArcher, TryAssassin, TryMage, TryHealer, TrySummoner,
            TryPaladin, TrySpellsword };

        bool UsesStamina(int c) { return c <= mcm::kAssassin; }

        // (1.2) the school of each class's cast (carrier): Tank, Warrior, Archer, Assassin, Mage, Healer, Summoner, Paladin,
        // Spellsword -> 0 destruction, 1 restoration, 2 conjuration, 3 alteration, 4 illusion
        constexpr int kSchool[mcm::kClassCount] = { 4, 0, 4, 4, 0, 1, 2, 1, 3 };

        // ---------------------------------------------------------- running ones
        void HealPulse(Active& a, RE::Actor* f, const Scene& s)
        {
            auto& st = g_fol[a.ownerId];
            if (a.revived) {
                auto rp = a.revived.get();
                if (auto* r = rp.get()) {
                    spdlog::info("healer: 1 s after the lift {} bleeding out {} hp {:.0f}", NameOf(r), IsDown(r), AV(r, RE::ActorValue::kHealth));
                }
                a.revived = {};
            }
            for (auto* al : s.allies) {
                if (al->GetPosition().GetDistance(a.center) > kHealRadius) {
                    continue;
                }
                auto*       o = al->AsActorValueOwner();
                const float mx = al->GetActorValueMax(RE::ActorValue::kHealth);
                const float hp = AV(al, RE::ActorValue::kHealth);
                if (IsDown(al)) {
                    if (g_now < st.reviveReady || !InParty(al, s)) {
                        continue;
                    }
                    st.reviveReady = g_now + mcm::ReviveCooldown();
                    o->RestoreActorValue(RE::ActorValue::kHealth, std::max(0.0F, kRevivePct * mx - hp));
                    // Round 5 in game: health alone does not end the bleedout (an essential teammate stays down
                    // until the fight is over, even at full health). Alive again, then the stand-up animation.
                    if (IsDown(al) && al != s.player) {
                        al->SetLifeState(RE::ACTOR_LIFE_STATE::kAlive);
                        al->NotifyAnimationGraph("BleedOutStop");
                    }
                    a.revived = al->GetHandle();
                    spdlog::info("healer: {} lifts {} hp {:.0f} -> {:.0f} (30% of {:.0f}), bleeding out now {}", NameOf(f), NameOf(al), hp,
                        AV(al, RE::ActorValue::kHealth), mx, IsDown(al));
                    Notice(kTxRevive, ActorName(f), ActorName(al));
                    mcm::SayLine(f, mcm::kLineRevive);
                    continue;
                }
                if (a.healPerSecond > 0.0F && hp < mx) {
                    o->RestoreActorValue(RE::ActorValue::kHealth, a.healPerSecond);
                }
            }
        }

        // false = ended
        bool Keep(Active& a, const Scene& s)
        {
            auto  op = a.owner.get();
            auto* f = op.get();
            const char* why = nullptr;
            if (!f || f->IsDead()) {
                why = "owner dead";
            } else if (IsDown(f) && a.cls != mcm::kSummoner) {  // the creature keeps fighting over a downed owner
                why = "owner down";
            } else if (!f->IsPlayerTeammate()) {
                why = "left the group";
            } else if (!f->Is3DLoaded() || !SamePlace(f, s.player)) {
                why = "other cell";
            } else if (!mcm::Enabled() || !mcm::ClassOn(a.cls)) {
                why = "turned off";
            } else if (!f->IsInCombat() && !(a.cls == mcm::kSummoner && IsDown(f))) {
                if (a.outOfCombatSince < 0.0) {
                    a.outOfCombatSince = g_now;
                }
                if (g_now - a.outOfCombatSince >= kOutOfCombatGrace) {
                    why = "combat over";
                }
            } else {
                a.outOfCombatSince = -1.0;
            }
            if (why) {
                Finish(a, why, true);
                return false;
            }
            // an effect that was not in the list right after the cast: set its duration once it shows up
            for (auto& ap : a.applied) {
                if (ap.timed) {
                    continue;
                }
                if (g_now - ap.added > 2.0) {
                    if (!ap.gaveUp) {
                        ap.gaveUp = true;
                        spdlog::warn("ability: {} never showed up in 2 s, the ESP duration stays", ap.spell->GetName());
                        // (1.1.2) the mark did not take (a ward, a resistance): give the cost back and let her
                        // try again in a few seconds, on whoever is strongest then
                        // (a target that died or vanished in those 2 s is not a failure: no refund, no retry)
                        auto       mt = ap.target.get();
                        const bool targetGone = !mt || mt->IsDead() || !mt->Is3DLoaded();
                        if (a.cls == mcm::kArcher && !targetGone && g_fol[a.ownerId].markRetries < kMarkRetryMax) {
                            auto& st = g_fol[a.ownerId];
                            ++st.markRetries;
                            st.markFailed = ap.target;
                            st.usedThisCombat = false;
                            st.marked = {};
                            st.markedMaxHp = 0.0F;
                            st.ready = g_now + kMarkRetrySeconds;
                            if (const float cost = mcm::Cost(a.cls); cost > 0.0F) {
                                f->AsActorValueOwner()->RestoreActorValue(UsesStamina(a.cls) ? RE::ActorValue::kStamina : RE::ActorValue::kMagicka, cost);
                            }
                            Finish(a, "mark did not take, retry", true);
                            return false;
                        }
                    }
                    continue;
                }
                auto tp = ap.target.get();
                if (auto* t = tp.get()) {
                    auto fx = EffectsOf(t, ap.spell, a.owner, !ap.ours, static_cast<float>(g_now - ap.added) + 0.5F);
                    if (SetRemaining(fx, static_cast<float>(ap.until - g_now)) > 0) {
                        ap.timed = true;
                        if (!ap.ours) {
                            ap.known = std::move(fx);
                        }
                        spdlog::info("ability: {} on {} timed late", ap.spell->GetName(), NameOf(t));
                    }
                }
            }
            switch (a.cls) {
            case mcm::kAssassin:
                if (a.invisEnd > 0.0 && g_now >= a.invisEnd) {
                    a.invisEnd = 0.0;
                    for (auto& [enemy, to] : a.redirects) {
                        proto::Unredirect(enemy, to);
                    }
                    a.redirects.clear();
                    for (auto& ap : a.applied) {
                        if (!ap.ours) {
                            DispelKnown(f, ap.known, ap.spell, a.owner);  // the invisibility
                        }
                    }
                }
                break;
            case mcm::kHealer:
                while (g_now >= a.nextPulse && a.nextPulse <= a.end + 0.001) {
                    HealPulse(a, f, s);
                    a.nextPulse += 1.0;
                }
                break;
            case mcm::kPaladin:
                AuraOn(a, f, s);
                break;
            default:
                break;
            }
            // after the per-class step: the Healer's last pulse falls on the end itself
            if (g_now >= a.end) {
                Finish(a, "time", false);
                return false;
            }
            return true;
        }
    }

    void ResolveForms()
    {
        auto* dh = RE::TESDataHandler::GetSingleton();
        if (!dh) {
            return;
        }
        auto spell = [&](RE::FormID id, std::string_view file) { return dh->LookupForm<RE::SpellItem>(id, file); };
        g_tankSpell = spell(0x862, kPlugin);
        g_warriorSpell = spell(0x865, kPlugin);
        g_archerSpell = spell(0x868, kPlugin);
        g_assassinSpell = spell(0x86A, kPlugin);
        g_paladinSpell = spell(0x86D, kPlugin);
        g_summonMark = spell(0x86F, kPlugin);
        g_summonPerk = dh->LookupForm<RE::BGSPerk>(0x870, kPlugin);
        g_markedPerk = dh->LookupForm<RE::BGSPerk>(0x8A7, kPlugin);
        g_bladeSpell = spell(0x80C, kPlugin);
        for (int i = 0; i < 5; ++i) {
            g_carrier[i] = spell(0x92E + 2 * i, kPlugin);
        }
        spdlog::info("realcast: carriers {} {} {} {} {}", g_carrier[0] != nullptr, g_carrier[1] != nullptr, g_carrier[2] != nullptr,
            g_carrier[3] != nullptr, g_carrier[4] != nullptr);
        for (int i = 0; i < 3; ++i) {
            g_elemSpell[i] = spell(0x803 + i, kPlugin);
            g_elemExp[i] = dh->LookupForm<RE::BGSExplosion>(0x806 + i, kPlugin);
        }
        int names = 0;
        for (int i = 0; i <= mcm::kLineRevive; ++i) {
            g_names[i] = dh->LookupForm<RE::BGSMessage>(0x871 + static_cast<RE::FormID>(i), kPlugin);
            names += g_names[i] != nullptr;
        }
        int texts = 0;
        for (int i = 0; i < kTxCount; ++i) {
            g_text[i] = dh->LookupForm<RE::BGSMessage>(0x8A8 + static_cast<RE::FormID>(i), kPlugin);
            texts += g_text[i] != nullptr;
        }
        spdlog::info("notice texts {}/{} (e.g. '{}')", texts, static_cast<int>(kTxCount), TextOf(kTxFury));
        g_invisibility = spell(0x027EB6, "Skyrim.esm");
        g_stendarr = spell(0x0038B5, "Dawnguard.esm");
        g_summonMark2 = spell(0x87F, kPlugin);
        g_summons[0] = spell(0x882, kPlugin);
        g_summons[1] = spell(0x884, kPlugin);
        g_summons[2] = spell(0x886, kPlugin);
        g_summons[3] = spell(0x0045B3, "Dawnguard.esm");
        int summonsFound = 0;
        for (auto* sp : g_summons) {
            summonsFound += sp != nullptr;
        }
        g_circle = dh->LookupForm<RE::BGSHazard>(0x0B62EA, "Skyrim.esm");
        g_tankAspect = dh->LookupForm<RE::TESEffectShader>(0x021734, "Dragonborn.esm");
        g_warriorSteam = dh->LookupForm<RE::TESEffectShader>(0x10FDF9, "Skyrim.esm");
        if (auto* marker = dh->LookupForm<RE::TESSound>(0x03BD26, "Dragonborn.esm")) {  // a SOUN marker: play its descriptor
            g_warriorSound = marker->descriptor;
        }
        g_tankBurst = dh->LookupForm<RE::BGSArtObject>(0x03D58E, "Dragonborn.esm");
        g_tauntMark = dh->LookupForm<RE::TESEffectShader>(0x06DE84, "Skyrim.esm");
        g_kwUndead = dh->LookupForm<RE::BGSKeyword>(0x013796, "Skyrim.esm");
        g_kwVampire = dh->LookupForm<RE::BGSKeyword>(0x0A82BB, "Skyrim.esm");
        g_raceAtroFlame = dh->LookupForm<RE::TESRace>(0x0131F5, "Skyrim.esm");
        g_raceAtroFrost = dh->LookupForm<RE::TESRace>(0x0131F6, "Skyrim.esm");
        g_bestiary = dh->LookupLoadedModByName("Dragonborns Bestiary.esp") || dh->LookupLoadedLightModByName("Dragonborns Bestiary.esp");
        spdlog::info("bestiary: {} (vampire {} atronachs {}{})", g_bestiary ? "installed, weaknesses from it" : "not installed, any element",
            g_kwVampire != nullptr, g_raceAtroFlame != nullptr, g_raceAtroFrost != nullptr);
        g_kwBoss[0] = dh->LookupForm<RE::BGSKeyword>(0x035D59, "Skyrim.esm");
        g_kwBoss[1] = dh->LookupForm<RE::BGSKeyword>(0x10E984, "Skyrim.esm");
        g_kwBoss[2] = dh->LookupForm<RE::BGSKeyword>(0x01269F, "Dawnguard.esm");
        g_lrBoss[0] = dh->LookupForm<RE::BGSLocationRefType>(0x0130F7, "Skyrim.esm");
        g_lrBoss[1] = dh->LookupForm<RE::BGSLocationRefType>(0x0206B4, "Dragonborn.esm");
        g_lrBoss[2] = dh->LookupForm<RE::BGSLocationRefType>(0x01D4CC, "Dragonborn.esm");
        g_raceBoss[0] = dh->LookupForm<RE::TESRace>(0x0131EF, "Skyrim.esm");
        g_raceBoss[1] = dh->LookupForm<RE::TESRace>(0x03911A, "Dragonborn.esm");
        g_npcBoss.clear();
        static constexpr std::pair<RE::FormID, std::string_view> kNamedBoss[] = {
            { 0x01E7D7, "Skyrim.esm" },      // Ancano
            { 0x01B07C, "Skyrim.esm" },      // Mercer Frey
            { 0x01BB28, "Skyrim.esm" },      // Jyrik Gauldurson
            { 0x0AB6FF, "Skyrim.esm" },      // Mikrul Gauldurson
            { 0x0A6842, "Skyrim.esm" },      // Sigdis Gauldurson (not his doubles)
            { 0x0C1908, "Skyrim.esm" },      // Red Eagle
            { 0x09CB66, "Skyrim.esm" },      // Malkoran
            { 0x0EBE2E, "Skyrim.esm" },      // Malkoran's shade
            { 0x045F78, "Skyrim.esm" },      // Orchendor
            { 0x028AD3, "Skyrim.esm" },      // Malyn Varen
            { 0x04D246, "Skyrim.esm" },      // the Caller
            { 0x003788, "Dawnguard.esm" },   // Vyrthur
            { 0x01A73E, "Dawnguard.esm" },   // the Soul Cairn Reaper
            { 0x015401, "Dawnguard.esm" },   // the Forgemaster and its tiers
            { 0x015C45, "Dawnguard.esm" },
            { 0x015C47, "Dawnguard.esm" },
            { 0x015C48, "Dawnguard.esm" },
            { 0x003BA7, "Dawnguard.esm" },   // Harkon and his combat forms
            { 0x00EC1C, "Dawnguard.esm" },
            { 0x00EC8A, "Dawnguard.esm" },
            { 0x01A93D, "Dawnguard.esm" },
            { 0x01FB98, "Dragonborn.esm" },  // Miraak, the last fight
            { 0x01A373, "Dragonborn.esm" },  // Haknir Death-Brand, spawned copies too
            { 0x0285C3, "Dragonborn.esm" },  // the Ebony Warrior
            { 0x019665, "Dragonborn.esm" },  // Karstaag (not the summon)
        };
        for (const auto& [id, plugin] : kNamedBoss) {
            if (auto* npc = dh->LookupForm<RE::TESNPC>(id, plugin)) {
                g_npcBoss.push_back(npc);
            }
        }
        spdlog::info("bosses: priests {}/{}, named {}/{}", g_raceBoss[0] != nullptr, g_raceBoss[1] != nullptr, g_npcBoss.size(),
            std::size(kNamedBoss));
        spdlog::info("abilities forms: tank {} warrior {} archer {} assassin {} paladin {} mark {} perk {} blade {} elems {}{}{} "
                     "names {}/10 | invis {} stendarr {} summons {}/4 mark2 {} marked perk {} fury fx {}{} circle {} aspect {} burst {} taunt mark {} undead {} boss kw {}{}{} loc {}{}{}",
            g_tankSpell != nullptr, g_warriorSpell != nullptr, g_archerSpell != nullptr, g_assassinSpell != nullptr,
            g_paladinSpell != nullptr, g_summonMark != nullptr, g_summonPerk != nullptr, g_bladeSpell != nullptr,
            g_elemSpell[0] != nullptr, g_elemSpell[1] != nullptr, g_elemSpell[2] != nullptr, names, g_invisibility != nullptr,
            g_stendarr != nullptr, summonsFound, g_summonMark2 != nullptr, g_markedPerk != nullptr, g_warriorSteam != nullptr, g_warriorSound != nullptr, g_circle != nullptr, g_tankAspect != nullptr, g_tankBurst != nullptr,
            g_tauntMark != nullptr, g_kwUndead != nullptr, g_kwBoss[0] != nullptr, g_kwBoss[1] != nullptr, g_kwBoss[2] != nullptr,
            g_lrBoss[0] != nullptr, g_lrBoss[1] != nullptr, g_lrBoss[2] != nullptr);
    }

    void Reset()
    {
        // main thread, no tick running: the redirect table is cleared by the prototype's load handler
        g_fol.clear();
        g_active.clear();
        g_lastAbility = -100.0;
        g_lastAbilityOwner = 0;
        g_lastReal = {};
        {
            std::lock_guard lock(g_hitLock);
            g_hitOwners.clear();
        }
    }

    namespace
    {
        // the ability's price and, unless a_priceOnly, the ability itself: trigger, effects, cost, cooldown, notice
        bool Commit(RE::Actor* f, Follower& st, const Scene& s, int c, bool liftNow, bool a_priceOnly, bool a_log)
        {
            // the cost is checked before the trigger work, paid only when it fires. (1.1.5, the author 11/12:
            // "Sim, 30 de magia") a circle cast only to lift someone during the circle's cooldown costs half
            const bool  liftOnlyCast = liftNow && g_now < st.ready && c == mcm::kHealer;
            const float cost = liftOnlyCast ? mcm::Cost(c) * kLiftOnlyCostScale : mcm::Cost(c);
            const auto  pool = UsesStamina(c) ? RE::ActorValue::kStamina : RE::ActorValue::kMagicka;
            const float have = AV(f, pool);
            // (1.1) a Healer or Paladin of the FAE also heals through the FAE (packages and scripts, all on
            // magicka): the ability leaves a quarter of the bar for that (half for a Paladin), except to lift a fallen ally
            float reserve = 0.0F;
            if (!UsesStamina(c) && mcm::FaeInstalled()) {
                const int role = mcm::FaeRole(f);
                if (role == mcm::kHealer || role == mcm::kPaladin) {
                    const bool someoneDown = c == mcm::kHealer &&
                                             std::any_of(s.allies.begin(), s.allies.end(), [&](RE::Actor* al) {
                                                 return IsDown(al) && InParty(al, s) && Dist(al, f) <= kReach;
                                             });
                    if (!someoneDown) {
                        // never more than the bar can hold beside the cost (a low-level follower still gets to use it)
                        const float mx = f->GetActorValueMax(RE::ActorValue::kMagicka);
                        reserve = std::clamp((role == mcm::kPaladin ? kFaePaladinReserve : kFaeHealReserve) * mx, 0.0F, std::max(0.0F, mx - cost));
                    }
                }
            }
            if (have < cost + reserve) {
                if (a_log && g_now - st.waitLogged >= 10.0) {
                    st.waitLogged = g_now;
                    spdlog::info("wait: {} class {} has {:.0f} {} of {:.0f} (+{:.0f} kept for the FAE's heals)", NameOf(f), c, have,
                        UsesStamina(c) ? "stamina" : "magicka", cost, reserve);
                }
                return false;
            }
            if (a_priceOnly) {
                return true;
            }
            const float dur = mcm::Duration(c);
            const auto  before = g_active.size();
            if (!kTry[c](f, st, s, dur)) {
                if (a_log) {
                    spdlog::info("skip: {} class {} no trigger at the cast's end (the fight changed)", NameOf(f), c);
                }
                return false;
            }
            if (g_active.size() > before) {
                auto& a = g_active.back();
                a.ownerId = f->GetFormID();
                a.start = g_now;
                // Assassin: the strike outlasts the invisibility
                a.end = g_now + (c == mcm::kAssassin ? std::max(dur, kStrikeSeconds) : dur);
            }
            if (cost > 0.0F) {
                f->AsActorValueOwner()->DamageActorValue(pool, cost);
            }
            // a lift during the circle's cooldown leaves that cooldown as it was (its own runs from the lift)
            if (g_now >= st.ready) {
                st.ready = g_now + mcm::Cooldown(c);
            }
            st.usedThisCombat = true;
            g_lastAbility = g_now;
            g_lastAbilityOwner = f->GetFormID();
            spdlog::info("ability: {} class {} (cost {:.0f} {}: {:.0f} -> {:.0f}, cooldown {:.0f} s, duration {:.0f} s)", NameOf(f), c,
                cost, UsesStamina(c) ? "stamina" : "magicka", have, AV(f, pool), mcm::Cooldown(c), dur);
            if (c == mcm::kWarrior) {
                Notice(kTxFury, ActorName(f));
            }
            mcm::SayLine(f, c);
            return true;
        }

        // (1.2) the cast is over: the fight is looked at again and the ability applied if it still holds
        void OnCastEnd(RE::FormID a_id, int a_class, bool a_liftOnly, bool a_fired)
        {
            const Scene s = Look();
            RE::Actor*  f = nullptr;
            for (auto* m : s.followers) {
                if (m->GetFormID() == a_id) {
                    f = m;
                }
            }
            if (auto it = g_fol.find(a_id); it != g_fol.end()) {
                it->second.castRetry = g_now + kCastRetrySeconds;  // cleared below once the ability is applied
            }
            if (!f || !s.player || !mcm::Enabled() || party::HoldAbilities() || IsDown(f) || (!a_fired && realcast::IsDown(f)) || !f->IsInCombat() || ActiveOf(a_id) ||
                mcm::ClassNow(f) != a_class || !mcm::ClassOn(a_class) || !SamePlace(f, s.player)) {
                spdlog::info("ability: class {} cast by {:08X} ended ({}), not applied: gone, down, out of the fight or switched", a_class,
                    a_id, a_fired ? "fired" : "timed out");
                return;
            }
            auto& st = g_fol[a_id];
            spdlog::info("ability: {} class {} cast {}", NameOf(f), a_class, a_fired ? "fired" : "timed out: applied without it");
            if (Commit(f, st, s, a_class, a_liftOnly, false, true)) {
                st.castRetry = 0.0;
            }
        }
    }

    void Update()
    {
        // clock: at most 0.5 s per step (ticks are 0.3 s) (a pause or a load between two ticks does not count)
        const auto real = std::chrono::steady_clock::now();
        if (g_lastReal.time_since_epoch().count() != 0) {
            g_now += std::min(std::chrono::duration<double>(real - g_lastReal).count(), 0.5);
        }
        g_lastReal = real;

        const Scene s = Look();
        if (!s.player) {
            return;
        }
        mcm::NewTick();
        proto::RefreshRedirects();  // the target hook reads only what this checks (no engine lock off the main thread)

        // running abilities first: they end even with the mod turned off
        for (auto it = g_active.begin(); it != g_active.end();) {
            if (Keep(*it, s)) {
                ++it;
            } else {
                it = g_active.erase(it);
            }
        }

        {  // the group in the log whenever it changes (IDs for console tests)
            static std::vector<RE::FormID> lastGroup;
            std::vector<RE::FormID>        group;
            for (auto* f : s.followers) {
                group.push_back(f->GetFormID());
            }
            std::sort(group.begin(), group.end());
            if (group != lastGroup) {
                lastGroup = group;
                std::string list;
                for (auto* f : s.followers) {
                    list += fmt::format("{}{} ({:08X})", list.empty() ? "" : ", ", f->GetDisplayFullName(), f->GetFormID());
                }
                spdlog::info("group: {}", list.empty() ? "none" : list);
            }
            // each follower's class whenever it changes, and where it came from
            static std::unordered_map<RE::FormID, int> lastClass;
            for (auto* f : s.followers) {
                const int c = mcm::ClassNow(f);
                auto [it, added] = lastClass.try_emplace(f->GetFormID(), c);
                if (added || it->second != c) {
                    it->second = c;
                    const char* from = mcm::FaeRole(f) >= 0 ? "FAE" : (c == mcm::DetectClass(f) ? "auto or MCM" : "MCM");
                    spdlog::info("class: {} ({:08X}) -> {} ({})", f->GetDisplayFullName(), f->GetFormID(), c, from);
                }
            }
            // (1.1) the FAE's plan B for an Archer out of ammo, whenever it changes
            static std::unordered_map<RE::FormID, int> lastPlan;
            for (auto* f : s.followers) {
                const int pl = mcm::ClassNow(f) == mcm::kArcher ? mcm::ArcherPlan(f) : mcm::kPlanBow;
                auto [it, added] = lastPlan.try_emplace(f->GetFormID(), pl);
                if (!added && it->second != pl) {
                    it->second = pl;
                    spdlog::info("archer plan: {} -> {}", NameOf(f), pl == mcm::kPlanSword ? "sword (melee)" :
                                                                 pl == mcm::kPlanFallBack ? "falls back" : "bow");
                }
            }
        }

        {
            static double offLogged = -100.0;
            if (!mcm::Enabled() && s.player->IsInCombat() && g_now - offLogged >= 10.0) {
                offLogged = g_now;
                spdlog::info("skip: the mod is turned off in the MCM");
            }
        }
        if (!mcm::Enabled()) {
            for (auto& [id, st] : g_fol) {
                st.inCombat = false;  // turned back on mid-fight: that fight counts as new (opening triggers fire)
            }
        } else {
            for (auto* f : s.followers) {
                auto& st = g_fol[f->GetFormID()];
                if (!f->IsInCombat()) {
                    if (s.player->IsInCombat() && g_now - st.skipLogged >= 10.0) {
                        st.skipLogged = g_now;
                        spdlog::info("skip: {} not in combat while the player is (enemies {}, down {}, hp {:.0f}%)", NameOf(f),
                            s.enemies.size(), IsDown(f), HpPct(f) * 100.0F);
                    }
                    if (st.outSince < 0.0) {
                        st.outSince = g_now;
                    }
                    if (g_now - st.outSince >= 2.0) {
                        st.inCombat = false;
                    }
                    continue;
                }
                st.outSince = -1.0;
                if (!st.inCombat) {  // a new combat (out of it for 2 s or more)
                    st.inCombat = true;
                    st.usedThisCombat = false;
                    st.marked = {};
                    st.markedMaxHp = 0.0F;
                    st.bladeTarget = {};
                    st.markRetries = 0;
                    st.markFailed = {};
                }
                const bool logSkip = g_now - st.skipLogged >= 10.0;
                auto       skip = [&](const char* why) {
                    if (logSkip) {
                        st.skipLogged = g_now;
                        spdlog::info("skip: {} class {} {} (enemies {}, hp {:.0f}%)", NameOf(f), mcm::ClassNow(f), why, s.enemies.size(),
                            HpPct(f) * 100.0F);
                    }
                };
                if (IsDown(f)) {
                    skip("down");
                    continue;
                }
                // (1.1.5) lifting a fallen ally has its own cooldown: it goes ahead of the circle's
                RE::Actor* liftNow = nullptr;
                if (mcm::ClassNow(f) == mcm::kHealer && mcm::ClassOn(mcm::kHealer) && g_now >= st.reviveReady) {
                    liftNow = DownToLift(f, s);
                }
                if (g_now < st.ready && !liftNow) {
                    skip("cooldown");
                    continue;
                }
                if (auto* run = ActiveOf(f->GetFormID())) {
                    if (liftNow && run->cls == mcm::kHealer && !party::HoldAbilities() && SamePlace(f, s.player)) {
                        MoveCircle(*run, f, liftNow, s);
                    } else {
                        skip("ability running");
                    }
                    continue;
                }
                if (!SamePlace(f, s.player)) {
                    skip("other place");
                    continue;
                }
                const int c = mcm::ClassNow(f);
                if (c < 0 || c >= mcm::kClassCount || !mcm::ClassOn(c)) {
                    skip("class off");
                    continue;
                }
                if (g_now - g_lastAbility < kGapSeconds && g_lastAbilityOwner != f->GetFormID()) {
                    continue;
                }
                if (party::HoldAbilities()) {
                    skip("hold order");
                    continue;  // order "hold"
                }
                // the price first (paid only when the ability fires)
                if (!Commit(f, st, s, c, liftNow != nullptr, true, true)) {
                    continue;
                }
                if (realcast::Busy(f)) {
                    skip("casting");
                    continue;
                }
                if (realcast::IsDown(f)) {
                    skip("down, waits to get up");  // (1.2.2) the cast and the ability wait, the price was not paid
                    continue;
                }
                if (g_now < st.castRetry) {
                    skip("last cast found nothing");
                    continue;
                }
                // (1.2) the real cast: the trigger checked dry, the carrier lent to the left hand; the ability is applied
                // when the spell leaves it (OnCastEnd), the fight looked at again then
                if (auto* carrier = g_carrier[kSchool[c]]; carrier) {
                    g_dry = true;
                    g_dryFace = nullptr;
                    const bool trig = kTry[c](f, st, s, mcm::Duration(c));
                    g_dry = false;
                    if (!trig) {
                        skip("no trigger");
                        continue;
                    }
                    const auto fid = f->GetFormID();
                    const bool liftOnly = liftNow != nullptr && g_now < st.ready && c == mcm::kHealer;
                    if (realcast::Start(f, carrier, g_dryFace, [fid, c, liftOnly](bool fired) { OnCastEnd(fid, c, liftOnly, fired); })) {
                        g_lastAbility = g_now;
                        g_lastAbilityOwner = fid;
                        spdlog::info("ability: {} class {} begins its cast ({}{}{})", NameOf(f), c, carrier->GetName(),
                            g_dryFace ? " at " : "", g_dryFace ? NameOf(g_dryFace) : "");
                        continue;
                    }
                }
                Commit(f, st, s, c, liftNow != nullptr, false, true);
            }
        }
        party::Update(g_now, s.player, s.followers, s.enemies);
        realcast::Tick(g_now);
        // a carrier left in a hand with no run (a save made mid-cast by an older build, a crash): taken away
        for (auto* f : s.followers) {
            if (realcast::Busy(f)) {
                continue;
            }
            for (bool left : { true, false }) {
                auto* o = f->GetEquippedObject(left);
                if (auto* sp = o ? o->As<RE::SpellItem>() : nullptr; sp && IsCarrier(sp->GetFormID())) {
                    f->DeselectSpell(sp);
                    static std::unordered_map<RE::FormID, double> said;
                    if (auto& t = said.try_emplace(f->GetFormID(), -1e9).first->second; g_now - t >= 10.0 || g_now < t) {
                        t = g_now;
                        spdlog::info("realcast: {} had a carrier in hand with no cast, taken away", NameOf(f));
                    }
                }
            }
        }
        spells::Update(s.followers);
        if (!party::HoldAbilities()) {
            spells::Area(g_now, s.followers, s.allies, s.enemies);  // (1.2) area spells around oneself
        }
        skills::Update(g_now, s.followers);
        RebuildHitOwners();
    }

    bool IsCarrier(RE::FormID a_spell)
    {
        return a_spell && std::any_of(std::begin(g_carrier), std::end(g_carrier), [a_spell](RE::SpellItem* c) { return c && c->GetFormID() == a_spell; });
    }

    bool WantsHit(RE::FormID a_attacker)
    {
        std::lock_guard lock(g_hitLock);
        return g_hitOwners.contains(a_attacker);
    }

    void OnWeaponHit(RE::ActorHandle a_attacker, RE::ActorHandle a_target, bool a_melee)
    {
        auto  ap = a_attacker.get();
        auto  tp = a_target.get();
        auto* f = ap.get();
        auto* t = tp.get();
        if (!f || !t) {
            return;
        }
        auto* a = ActiveOf(f->GetFormID());
        if (!a) {
            return;
        }
        if (a->cls == mcm::kAssassin && !a->strikeUsed && !t->IsDead() && !IsAlly(t) && t->IsHostileToActor(f)) {
            // the strike was this blow (the damage is already done): take it off
            a->strikeUsed = true;
            DispelOurs(f, g_assassinSpell, a->owner);
            spdlog::info("assassin: {} strike used on {}", NameOf(f), NameOf(t));
            RebuildHitOwners();
            return;
        }
        if (a->cls != mcm::kSpellsword || !a_melee || t->IsDead() || IsAlly(t) || !t->IsHostileToActor(f) || g_now >= a->end) {
            return;
        }
        // an enchanted weapon raises two hit events for one swing: one extra damage per 0.25 s per target
        const auto real = std::chrono::steady_clock::now();
        if (a->lastHitTarget == a_target && real - a->lastHit < std::chrono::milliseconds(250)) {
            return;
        }
        a->lastHitTarget = a_target;
        a->lastHit = real;
        const int w = WeaknessElem(t);
        if (w < 0) {
            a->bladeElem = NotImmune(t, a->bladeElem);  // immune to it: one other element for the rest of the blade
        }
        DealElement(f, t, w >= 0 ? w : a->bladeElem, 10.0F + AV(f, RE::ActorValue::kDestruction) / 5.0F, "blade");
    }
}
