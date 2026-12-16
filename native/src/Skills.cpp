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
            std::set<RE::ActorValue> schools;  // schools of magic cast in this fight
        };

        std::mutex                         g_lock;  // g_fights (the cast event comes from another thread)
        std::unordered_map<RE::FormID, Fight> g_fights;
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

        // one use of a skill (the FAE's rule): a point once the uses reach 1 + level^2 / 400
        void Practice(RE::Actor* a_actor, RE::ActorValue a_av)
        {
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
            float       total = p.uses + Speed();
            const float need = 1.0F + lvl * lvl / 400.0F;
            if (total >= need) {
                total -= need;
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

        // after a fight that counts: what the follower used
        void FightPractice(RE::Actor* a_actor, const std::set<RE::ActorValue>& a_schools)
        {
            if (auto* w = a_actor->GetEquippedObject(false); w && w->IsWeapon()) {
                auto* weap = w->As<RE::TESObjectWEAP>();
                if (weap->IsBow() || weap->IsCrossbow()) {
                    Practice(a_actor, RE::ActorValue::kArchery);
                } else if (weap->IsOneHandedSword() || weap->IsOneHandedDagger() || weap->IsOneHandedAxe() || weap->IsOneHandedMace()) {
                    Practice(a_actor, RE::ActorValue::kOneHanded);
                } else if (weap->IsTwoHandedSword() || weap->IsTwoHandedAxe()) {
                    Practice(a_actor, RE::ActorValue::kTwoHanded);
                }
            }
            // a shield is worn armor, not the left hand's object
            if (auto* sh = a_actor->GetWornArmor(RE::BGSBipedObjectForm::BipedObjectSlot::kShield); sh && sh->IsShield()) {
                Practice(a_actor, RE::ActorValue::kBlock);
            }
            if (auto* body = a_actor->GetWornArmor(RE::BGSBipedObjectForm::BipedObjectSlot::kBody)) {
                const auto type = body->GetArmorType();
                if (type == RE::BGSBipedObjectForm::ArmorType::kLightArmor) {
                    Practice(a_actor, RE::ActorValue::kLightArmor);
                } else if (type == RE::BGSBipedObjectForm::ArmorType::kHeavyArmor) {
                    Practice(a_actor, RE::ActorValue::kHeavyArmor);
                }
            }
            for (auto av : a_schools) {
                Practice(a_actor, av);
            }
            if (mcm::ClassOf(a_actor) == mcm::kAssassin) {
                Practice(a_actor, RE::ActorValue::kSneak);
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
        std::scoped_lock l(g_lock);
        if (auto it = g_fights.find(a_actor->GetFormID()); it != g_fights.end()) {
            it->second.schools.insert(av);
        }
    }

    void Update(double a_now, const std::vector<RE::Actor*>& a_followers)
    {
        const bool   on = On();
        const double now = a_now;
        std::vector<std::pair<RE::Actor*, std::set<RE::ActorValue>>> done;
        {
            std::scoped_lock l(g_lock);
            static int lastOn = -1;
            if (lastOn != static_cast<int>(on)) {
                lastOn = on;
                spdlog::info("skills: growth {}", on ? "on" : "off");
            }
            if (!on) {
                g_fights.clear();
                return;
            }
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
                        spdlog::info("skills: {} fight ends ({:.0f} s, worthy {}, schools {})", f->GetDisplayFullName(),
                            fight.outSince - fight.start, fight.worthy, fight.schools.size());
                        if (fight.worthy || fight.outSince - fight.start >= kWorthySeconds) {
                            done.emplace_back(f, std::move(fight.schools));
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
        for (auto& [f, schools] : done) {
            FightPractice(f, schools);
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
    }
}
