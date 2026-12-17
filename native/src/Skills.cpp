#include "PCH.h"

#include "Skills.h"

#include "Mcm.h"
#include "Party.h"

#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <unordered_set>

namespace fai::skills
{
    namespace
    {
        constexpr const char* kPlugin = "FollowerAutoInstinct.esp";
        constexpr RE::FormID  kTextUp = 0x918;  // FAI_TextNoticeSkill: "%1: %2 %3"
        constexpr RE::FormID  kOnId = 0x919;    // FAI_SkillOn
        constexpr RE::FormID  kSpeedId = 0x91A; // FAI_SkillSpeed (25-200 %)
        constexpr RE::FormID  kNameFirst = 0x91B;  // FAI_TextSkill0..17

        constexpr double kWorthySeconds = 20.0;  // a fight this long counts whatever the enemy
        constexpr double kOutSeconds = 2.0;      // out of combat this long = the fight is over (a dying target flickers)
        constexpr double kMissingSeconds = 10.0; // out of 3D this long (left in another cell) = the fight is dropped
        constexpr float  kTopCap = 100.0F;

        // the game's skill order (the skills menu, and the FAE's sheet)
        constexpr RE::ActorValue kSheet[] = {
            RE::ActorValue::kIllusion, RE::ActorValue::kConjuration, RE::ActorValue::kDestruction, RE::ActorValue::kRestoration,
            RE::ActorValue::kAlteration, RE::ActorValue::kEnchanting, RE::ActorValue::kSmithing, RE::ActorValue::kHeavyArmor,
            RE::ActorValue::kBlock, RE::ActorValue::kTwoHanded, RE::ActorValue::kOneHanded, RE::ActorValue::kArchery,
            RE::ActorValue::kLightArmor, RE::ActorValue::kSneak, RE::ActorValue::kLockpicking, RE::ActorValue::kPickpocket,
            RE::ActorValue::kSpeech, RE::ActorValue::kAlchemy
        };

        struct Fight
        {
            double                   start = 0.0;
            double                   outSince = -1.0;
            double                   missingSince = -1.0;  // out of 3D (not in the tick's list) since
            bool                     worthy = false;
            // (1.2.1) what the follower really did in this fight: per skill, spells cast, weapon hits landed,
            // blows blocked and sneak attacks; and the weapon blows taken (the armor worn at the end trains)
            std::map<RE::ActorValue, int> uses;
            int                           taken = 0;
        };
        constexpr int kMaxUses = 5;  // (1.2.1) at most 5 uses of a skill a fight, so one long fight is not a jump
        // (1.2.1, review) the opening blow (a sneak attack, a first arrow, a buff) lands before the tick sees the follower
        // in combat: a teammate's uses with no fight yet wait this long, and join the fight when it starts
        constexpr double kEarlyWindow = 3.0;  // tick clock seconds (it stops in menus, as the fights do)
        struct Early
        {
            double at = -1000.0;  // the first use (not refreshed: the window does not slide)
            Fight  counts;
        };

        std::mutex                         g_lock;  // g_fights (the cast event comes from another thread)
        std::unordered_map<RE::FormID, Fight> g_fights;
        std::unordered_map<RE::FormID, Early> g_early;  // (1.2.1) uses of a teammate before their fight starts
        std::atomic<bool>                     g_any{ false };  // (1.2.1) the option is on: the events look at all
        std::atomic<double>                   g_clock{ 0.0 };  // (1.2.1) the tick clock, for the events' early counts
        // per follower and skill (co-save), under g_progLock (the MCM sheet reads it from a Papyrus thread). The gain is the FAI's own points: the level for the
        // rule and the sheet is base + gain (the permanent modifier may carry other mods' changes too)
        struct Progress
        {
            float uses = 0.0F;  // toward the next point
            float gain = 0.0F;  // points given
        };
        std::map<std::pair<RE::FormID, std::uint32_t>, Progress> g_progress;
        std::mutex                                               g_progLock;

        RE::TESGlobal*  g_on = nullptr;
        RE::TESGlobal*  g_speed = nullptr;
        RE::BGSMessage* g_text = nullptr;
        RE::BGSMessage* g_names[18] = {};  // FAI_TextSkill0..17 (kSheet order): the names in the plugin's language
        bool            g_withFae = false;  // test only (INI [Proto] SkillsWithFae=1): on even with the FAE

        const char* NameOf(RE::ActorValue a_av)
        {
            for (std::size_t i = 0; i < std::size(kSheet); ++i) {
                if (kSheet[i] == a_av && g_names[i]) {
                    if (const char* n = g_names[i]->GetFullName(); n && *n) {
                        return n;
                    }
                }
            }
            auto* info = RE::ActorValueList::GetActorValueInfo(a_av);
            const char* n = info ? info->GetFullName() : nullptr;
            return n && *n ? n : "?";
        }

        // g_progLock held by the caller
        float Gain(RE::Actor* a_actor, RE::ActorValue a_av)
        {
            auto it = g_progress.find({ a_actor->GetFormID(), static_cast<std::uint32_t>(a_av) });
            return it != g_progress.end() ? it->second.gain : 0.0F;
        }

        float Level(RE::Actor* a_actor, RE::ActorValue a_av)
        {
            return a_actor->AsActorValueOwner()->GetBaseActorValue(a_av) + Gain(a_actor, a_av);
        }

        float Cap(RE::Actor* a_actor)
        {
            return std::min(kTopCap, 15.0F + 2.0F * static_cast<float>(a_actor->GetLevel()));
        }

        float Speed()
        {
            const float s = g_speed ? g_speed->value : 100.0F;
            return std::clamp(s, 25.0F, 200.0F) / 100.0F;
        }

        void Notice(RE::Actor* a_actor, RE::ActorValue a_av, int a_level)
        {
            const char* t = g_text ? g_text->GetFullName() : nullptr;
            if (!mcm::Notices() || !t || !*t) {
                return;
            }
            std::string s = t;
            const char* who = a_actor->GetDisplayFullName();
            auto place = [&](const char* a_tag, const std::string& a_val) {
                if (auto p = s.find(a_tag); p != std::string::npos) {
                    s.replace(p, 2, a_val);
                }
            };
            place("%1", who ? who : "");
            place("%2", NameOf(a_av));
            place("%3", std::to_string(a_level));
            RE::SendHUDMessage::ShowHUDMessage(s.c_str());
        }

        // a_uses uses of a skill (the FAE's rule): a point once the uses reach 1 + level^2 / 400; one point at most a fight
        void Practice(RE::Actor* a_actor, RE::ActorValue a_av, int a_uses)
        {
            if (a_uses <= 0) {
                return;
            }
            a_uses = std::min(a_uses, kMaxUses);
            const auto  key = std::make_pair(a_actor->GetFormID(), static_cast<std::uint32_t>(a_av));
            std::scoped_lock l(g_progLock);
            const float lvl = Level(a_actor, a_av);
            const float cap = Cap(a_actor);
            // the cap also sees points given by others (an FAE used before): the higher of the two
            const float all = a_actor->AsActorValueOwner()->GetBaseActorValue(a_av) +
                              std::max(Gain(a_actor, a_av), a_actor->GetActorValueModifier(RE::ACTOR_VALUE_MODIFIER::kPermanent, a_av));
            if (lvl >= cap || all >= cap) {
                spdlog::info("skills: {} {} at the cap ({:.0f}, cap {:.0f})", a_actor->GetDisplayFullName(), NameOf(a_av), std::max(lvl, all), cap);
                if (auto it = g_progress.find(key); it != g_progress.end()) {
                    it->second.uses = 0.0F;
                }
                return;
            }
            auto& p = g_progress[key];
            float       total = p.uses + static_cast<float>(a_uses) * Speed();
            const float need = 1.0F + lvl * lvl / 400.0F;
            if (total >= need) {
                total = 0.0F;  // (review) no spare uses carried: the next point needs uses of its own
                a_actor->AsActorValueOwner()->ModActorValue(RE::ACTOR_VALUE_MODIFIER::kPermanent, a_av, 1.0F);
                p.gain += 1.0F;
                const int now = static_cast<int>(lvl + 1.0F);
                spdlog::info("skills: {} {} +1 ({}, cap {:.0f})", a_actor->GetDisplayFullName(), NameOf(a_av), now, cap);
                Notice(a_actor, a_av, now);
            } else {
                spdlog::info("skills: {} {} {:.1f} of {:.1f} uses ({:.0f})", a_actor->GetDisplayFullName(), NameOf(a_av), total, need, lvl);
            }
            p.uses = total;
        }

        // (1.2.1) after a fight that counts: each skill by what the follower really did, like the player's
        void FightPractice(RE::Actor* a_actor, Fight& a_fight)
        {
            // blows taken train the armor worn at the end
            if (auto* body = a_actor->GetWornArmor(RE::BGSBipedObjectForm::BipedObjectSlot::kBody); body && a_fight.taken > 0) {
                const auto type = body->GetArmorType();
                if (type == RE::BGSBipedObjectForm::ArmorType::kLightArmor) {
                    a_fight.uses[RE::ActorValue::kLightArmor] += a_fight.taken;
                } else if (type == RE::BGSBipedObjectForm::ArmorType::kHeavyArmor) {
                    a_fight.uses[RE::ActorValue::kHeavyArmor] += a_fight.taken;
                }
            }
            // the Assassin keeps to the shadows even when no blow was a sneak attack
            if (mcm::ClassOf(a_actor) == mcm::kAssassin) {
                auto& s = a_fight.uses[RE::ActorValue::kSneak];
                s = std::max(s, 1);
            }
            for (const auto& [av, n] : a_fight.uses) {
                Practice(a_actor, av, n);
            }
        }
    }

    void ResolveForms()
    {
        auto* dh = RE::TESDataHandler::GetSingleton();
        if (dh) {
            g_on = dh->LookupForm<RE::TESGlobal>(kOnId, kPlugin);
            g_speed = dh->LookupForm<RE::TESGlobal>(kSpeedId, kPlugin);
            g_text = dh->LookupForm<RE::BGSMessage>(kTextUp, kPlugin);
            for (std::size_t i = 0; i < std::size(g_names); ++i) {
                g_names[i] = dh->LookupForm<RE::BGSMessage>(kNameFirst + static_cast<RE::FormID>(i), kPlugin);
            }
        }
        const auto ini = std::filesystem::absolute("Data/SKSE/Plugins/FollowerAutoInstinct.ini").string();
        g_withFae = GetPrivateProfileIntA("Proto", "SkillsWithFae", 0, ini.c_str()) != 0;
        spdlog::info("skills: option {} speed {} text {}, FAE {}{}", g_on != nullptr, g_speed != nullptr, g_text != nullptr, mcm::FaeInstalled(),
            g_withFae ? " (test: on with the FAE)" : "");
    }

    bool FaeHasIt() { return mcm::FaeInstalled() && !g_withFae; }

    bool On()
    {
        return mcm::Enabled() && g_on && g_on->value != 0.0F && !FaeHasIt() && std::strcmp(party::Blocker(), "Paths of the Companion") != 0;
    }

    void Reset()
    {
        std::scoped_lock l(g_lock);
        g_fights.clear();
        g_early.clear();
    }

    namespace
    {
        // g_lock held: where a use of this actor goes. The fight, if the tick already opened one; else, for a teammate,
        // the early counts that join the fight when it starts (the opening blow)
        Fight* Slot(RE::FormID a_id, bool a_mate)
        {
            if (auto it = g_fights.find(a_id); it != g_fights.end()) {
                return &it->second;
            }
            if (!a_mate) {
                return nullptr;
            }
            const double now = g_clock.load();
            auto&        e = g_early[a_id];
            if (now - e.at > kEarlyWindow) {
                e.counts = Fight{};  // old counts from another moment
                e.at = now;
            }
            return &e.counts;
        }
    }

    void OnCast(RE::Actor* a_actor, RE::FormID a_spell)
    {
        auto* spell = RE::TESForm::LookupByID<RE::SpellItem>(a_spell);
        if (!a_actor || !spell || spell->GetSpellType() != RE::MagicSystem::SpellType::kSpell) {
            return;  // powers, shouts, scrolls and abilities train nothing
        }
        const auto av = spell->GetAssociatedSkill();
        if (av != RE::ActorValue::kAlteration && av != RE::ActorValue::kConjuration && av != RE::ActorValue::kDestruction &&
            av != RE::ActorValue::kIllusion && av != RE::ActorValue::kRestoration) {
            return;
        }
        if (!g_any.load()) {
            return;
        }
        const bool mate = a_actor->IsPlayerTeammate();
        std::scoped_lock l(g_lock);
        if (auto* f = Slot(a_actor->GetFormID(), mate)) {
            auto& n = f->uses[av];
            n = std::min(n + 1, 1000);
        }
    }

    void OnHit(RE::TESObjectREFR* a_cause, RE::TESObjectREFR* a_target, RE::FormID a_source, bool a_blocked, bool a_bash, bool a_sneak)
    {
        if (!g_any.load() || !a_cause || !a_target || a_cause == a_target) {
            return;
        }
        // (review) a blow between actors in a real fight: not on a barrel, not the player and a follower hitting each other
        auto* cause = a_cause->As<RE::Actor>();
        auto* target = a_target->As<RE::Actor>();
        if (!cause || !target || cause->IsPlayerRef() || target->IsPlayerRef()) {
            return;
        }
        const bool causeMate = cause->IsPlayerTeammate();
        const bool targetMate = target->IsPlayerTeammate();
        if (causeMate && targetMate) {
            return;  // two followers: a stray blow, not training
        }
        // a physical blow only: a weapon (bound ones too) or an arrow; spells, poison, traps and a staff's spell train
        // no weapon or armor
        auto* weap = RE::TESForm::LookupByID<RE::TESObjectWEAP>(a_source);
        if (weap && weap->IsStaff()) {
            weap = nullptr;
        }
        std::scoped_lock l(g_lock);
        auto add = [](Fight& a_f, RE::ActorValue a_av) {
            auto& n = a_f.uses[a_av];
            n = std::min(n + 1, 1000);
        };
        if (auto* fp = Slot(cause->GetFormID(), causeMate)) {
            auto& f = *fp;
            if (a_bash) {
                add(f, RE::ActorValue::kBlock);  // a bash trains Block, as the player's does
            } else if (weap) {
                if (weap->IsBow() || weap->IsCrossbow()) {
                    add(f, RE::ActorValue::kArchery);
                } else if (weap->IsOneHandedSword() || weap->IsOneHandedDagger() || weap->IsOneHandedAxe() || weap->IsOneHandedMace()) {
                    add(f, RE::ActorValue::kOneHanded);
                } else if (weap->IsTwoHandedSword() || weap->IsTwoHandedAxe()) {
                    add(f, RE::ActorValue::kTwoHanded);
                }
                if (a_sneak) {
                    add(f, RE::ActorValue::kSneak);
                }
            }
        }
        if (!weap) {
            return;
        }
        if (auto* fp = Slot(target->GetFormID(), targetMate)) {
            if (a_blocked) {
                add(*fp, RE::ActorValue::kBlock);
            } else {
                fp->taken = std::min(fp->taken + 1, 1000);
            }
        }
    }

    void Update(double a_now, const std::vector<RE::Actor*>& a_followers)
    {
        const bool   on = On();
        const double now = a_now;
        std::vector<std::pair<RE::Actor*, Fight>> done;
        {
            std::scoped_lock l(g_lock);
            static int lastOn = -1;
            if (lastOn != static_cast<int>(on)) {
                lastOn = on;
                spdlog::info("skills: growth {}", on ? "on" : "off");
            }
            g_any.store(on);
            g_clock.store(now);
            if (!on) {
                g_fights.clear();
                g_early.clear();
                return;
            }
            std::erase_if(g_early, [&](const auto& a_e) { return now - a_e.second.at > kEarlyWindow; });
            std::unordered_set<RE::FormID> here;
            for (auto* f : a_followers) {
                if (!f || f->IsDead()) {
                    continue;
                }
                here.insert(f->GetFormID());
                auto it = g_fights.find(f->GetFormID());
                if (f->IsInCombat()) {
                    if (it == g_fights.end()) {
                        it = g_fights.emplace(f->GetFormID(), Fight{ now }).first;
                        // (1.2.1) the opening blow, if it came just before
                        if (auto e = g_early.find(f->GetFormID()); e != g_early.end()) {
                            for (const auto& [av, n] : e->second.counts.uses) {
                                it->second.uses[av] += n;
                            }
                            it->second.taken += e->second.counts.taken;
                            g_early.erase(e);
                        }
                    }
                    auto& fight = it->second;
                    fight.outSince = -1.0;
                    fight.missingSince = -1.0;
                    if (!fight.worthy) {
                        auto* foe = f->GetActorRuntimeData().currentCombatTarget.get().get();
                        fight.worthy = foe && foe->GetLevel() * 2 >= f->GetLevel();
                    }
                } else if (it != g_fights.end()) {
                    auto& fight = it->second;
                    fight.missingSince = -1.0;
                    if (fight.outSince < 0.0) {
                        fight.outSince = now;
                    } else if (now - fight.outSince >= kOutSeconds) {
                        spdlog::info("skills: {} fight ends ({:.0f} s, worthy {}, {} skills used, {} blows taken)", f->GetDisplayFullName(),
                            fight.outSince - fight.start, fight.worthy, fight.uses.size(), fight.taken);
                        if (fight.worthy || fight.outSince - fight.start >= kWorthySeconds) {
                            done.emplace_back(f, std::move(fight));
                        }
                        g_fights.erase(it);
                    }
                }
            }
            // left the group, died, or left behind (one only out of 3D for a moment, through a door, keeps the fight)
            for (auto it = g_fights.begin(); it != g_fights.end();) {
                if (here.contains(it->first)) {
                    ++it;
                    continue;
                }
                auto& fight = it->second;
                if (fight.missingSince < 0.0) {
                    fight.missingSince = now;
                }
                auto* a = RE::TESForm::LookupByID<RE::Actor>(it->first);
                if (!a || a->IsDead() || !mcm::IsGroupMember(a) || now - fight.missingSince >= kMissingSeconds) {
                    it = g_fights.erase(it);
                } else {
                    ++it;
                }
            }
        }
        for (auto& [f, fight] : done) {
            FightPractice(f, fight);
        }
    }

    std::vector<std::string> Names()
    {
        std::vector<std::string> out;
        for (auto av : kSheet) {
            out.emplace_back(NameOf(av));
        }
        return out;
    }

    std::vector<std::int32_t> Sheet(RE::Actor* a_actor)
    {
        std::vector<std::int32_t> out;
        if (!a_actor) {
            return out;
        }
        std::scoped_lock l(g_progLock);
        for (auto av : kSheet) {
            out.push_back(static_cast<std::int32_t>(Level(a_actor, av)));
            out.push_back(static_cast<std::int32_t>(a_actor->AsActorValueOwner()->GetActorValue(av)));
        }
        return out;
    }

    // ---------------------------------------------------------------- co-save: 'SKPR' v1 = count, then
    // (FormID, actor value, uses, gain) per entry
    constexpr std::uint32_t kRecord = 'SKPR';
    constexpr std::uint32_t kRecordVersion = 1;

    void Save(SKSE::SerializationInterface* a_intfc)
    {
        if (!a_intfc->OpenRecord(kRecord, kRecordVersion)) {
            spdlog::warn("skills: co-save record not opened");
            return;
        }
        std::scoped_lock l(g_progLock);
        const auto       count = static_cast<std::uint32_t>(g_progress.size());
        a_intfc->WriteRecordData(count);
        for (const auto& [key, p] : g_progress) {
            a_intfc->WriteRecordData(key.first);
            a_intfc->WriteRecordData(key.second);
            a_intfc->WriteRecordData(p.uses);
            a_intfc->WriteRecordData(p.gain);
        }
    }

    void Load(SKSE::SerializationInterface* a_intfc, std::uint32_t a_version, std::uint32_t)
    {
        if (a_version != kRecordVersion) {
            return;
        }
        std::uint32_t count = 0;
        if (!a_intfc->ReadRecordData(count)) {
            return;
        }
        std::scoped_lock l(g_progLock);
        std::size_t      kept = 0;
        for (std::uint32_t i = 0; i < count; ++i) {
            RE::FormID    id = 0;
            std::uint32_t av = 0;
            Progress      p;
            if (!a_intfc->ReadRecordData(id) || !a_intfc->ReadRecordData(av) || !a_intfc->ReadRecordData(p.uses) || !a_intfc->ReadRecordData(p.gain)) {
                break;
            }
            RE::FormID now = 0;
            if (a_intfc->ResolveFormID(id, now) && (p.uses > 0.0F || p.gain > 0.0F) && av < static_cast<std::uint32_t>(RE::ActorValue::kTotal)) {
                g_progress[{ now, av }] = p;
                ++kept;
            }
        }
        spdlog::info("skills: co-save {} of {} kept", kept, count);
    }

    void Revert()
    {
        {
            std::scoped_lock l(g_progLock);
            g_progress.clear();
        }
        std::scoped_lock l(g_lock);
        g_fights.clear();
        g_early.clear();
    }
}
