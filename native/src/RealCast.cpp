#include "RealCast.h"

#include <array>
#include <cmath>
#include <mutex>

#undef GetObject

// The way in (the engine's own call beneath the player's press and the combat AI's casts) is
// MagicCaster's request to cast, RelocationID 33623 (SE) / 34401 (AE): caster, item, target, a flag
// the callers pass clear. Learned from Follower Tactics (Whocares66-Dev, GPL-3).

namespace fai::realcast
{
    namespace
    {
        constexpr double kPlaceSeconds = 2.5;   // the lent spell shows in the hand (the AI's own cast ends first)
        constexpr double kSettleSeconds = 0.6;  // the hand's equip animation ends before the request
        constexpr double kBeginSeconds = 1.5;   // the caster takes the request (asked again each tick)
        constexpr double kChargeSlack = 2.5;    // past the spell's own charge time
        constexpr double kFireSeconds = 2.0;    // the spell leaves the hand after the release

        enum class Step
        {
            kLend,
            kPlace,
            kBegin,
            kCharge,
            kFire,
        };

        const char* StepName(Step s)
        {
            switch (s) {
            case Step::kLend:
                return "lend";
            case Step::kPlace:
                return "place";
            case Step::kBegin:
                return "begin";
            case Step::kCharge:
                return "charge";
            default:
                return "fire";
            }
        }

        struct Run
        {
            RE::ActorHandle           actor;
            RE::FormID                actorId = 0;
            RE::SpellItem*            spell = nullptr;
            RE::ObjectRefHandle       target;
            std::function<void(bool)> onEnd;
            std::function<bool()>     check;  // asked right before the release: false = called off
            Step                      step = Step::kLend;
            double                    start = -1.0;
            double                    stepAt = -1.0;
            // what the left hand held before
            RE::TESForm*              before = nullptr;
            RE::TESObjectWEAP*        twoHanded = nullptr;  // a bow or a two-handed weapon leaves both hands
            RE::TESObjectARMO*        shield = nullptr;
            bool                      lent = false;
            bool                      drew = false;
            bool                      fired = false;  // the cast event for our spell came
            int                       castingTicks = 0;  // (1.2.2) ticks after our release with the left hand in kCasting on our spell
            bool                      requested = false;  // our own cast was asked (an AI cast before that is not ours)
            int                       highest = 0;    // the caster state reached (log)
            float                     magicka = 0.0F;
            double                    equipAt = -1.0;  // the last time the spell was put in the hand
            bool                      direct = false;  // asked without the lend (the hand already held a spell)
        };

        std::recursive_mutex g_lock;  // the cast event and the AI score may come off the tick, or from inside it
        std::vector<Run> g_runs;
        // who has a run in flight, for Busy(): its own small lock, never held across an engine call (the AI scores
        // ask it, maybe off the main thread, while the tick may be inside an equip or a cast under g_lock)
        std::mutex              g_busyLock;
        std::vector<RE::FormID> g_busy;
        void SetBusy(RE::FormID a_id, bool a_on)
        {
            std::scoped_lock l(g_busyLock);
            std::erase(g_busy, a_id);
            if (a_on) {
                g_busy.push_back(a_id);
            }
        }
        double           g_now = 0.0;

        const RE::BGSEquipSlot* LeftSlot()
        {
            auto* dom = RE::BGSDefaultObjectManager::GetSingleton();
            return dom ? dom->GetObject<RE::BGSEquipSlot>(RE::DEFAULT_OBJECT::kLeftHandEquip) : nullptr;
        }

        bool Request(RE::MagicCaster* a_caster, RE::MagicItem* a_item, RE::TESObjectREFR* a_target)
        {
            if (a_item->GetDelivery() == RE::MagicSystem::Delivery::kSelf) {
                a_target = a_caster ? a_caster->GetCasterAsActor() : a_target;  // a self spell; the target is only faced
            }
            using Fn = bool(RE::MagicCaster*, RE::MagicItem*, RE::TESObjectREFR*, bool);
            static REL::Relocation<Fn*> fn{ RELOCATION_ID(33623, 34401) };
            return fn(a_caster, a_item, a_target, false);
        }

        RE::MagicCaster* LeftCaster(RE::Actor* a)
        {
            return a ? a->GetMagicCaster(RE::MagicSystem::CastingSource::kLeftHand) : nullptr;
        }

        bool Has(RE::Actor* a, RE::TESBoundObject* o)
        {
            if (!a || !o) {
                return false;
            }
            const auto counts = a->GetInventoryCounts([o](RE::TESBoundObject& b) { return &b == o; });
            const auto it = counts.find(o);
            return it != counts.end() && it->second > 0;
        }

        bool Idle(const RE::MagicCaster* c)
        {
            return c && !c->currentSpell && c->state.get() == RE::MagicCaster::State::kNone;
        }

        // (1.2.1) Follower Auto Equip lends its own show spells to a hand for its heals (FAE 2.19, FAE_HealShowSelf and
        // FAE_HealShowOther): never ours to keep. Only these two: the FAE's real heals a Healer knows stay normal spells
        bool FaeLent(const RE::TESForm* a_form)
        {
            static const std::array<RE::SpellItem*, 2> shows = [] {
                auto* dh = RE::TESDataHandler::GetSingleton();
                return std::array<RE::SpellItem*, 2>{ dh ? dh->LookupForm<RE::SpellItem>(0xDAB, "FollowerAutoEquip.esp") : nullptr,
                    dh ? dh->LookupForm<RE::SpellItem>(0xDAC, "FollowerAutoEquip.esp") : nullptr };
            }();
            return a_form && (a_form == shows[0] || a_form == shows[1]);
        }

        // (1.2.2) bleeding out, knocked down or in ragdoll: the hand never gets Ready, the weapon would only be off for nothing
        bool Down(RE::Actor* a)
        {
            const auto* st = a ? a->AsActorState() : nullptr;
            return !st || st->IsBleedingOut() || st->GetKnockState() != RE::KNOCK_STATE_ENUM::kNormal || a->IsInRagdollState();
        }

        // (1.2.1) the FAE's own real cast running on this actor (its DLL's export, FAE 2.19 and later; none = never)
        bool FaeBusy(RE::FormID a_id)
        {
            using Fn = bool (*)(std::uint32_t);
            static const Fn fn = [] {
                const HMODULE m = GetModuleHandleA("FollowerAutoEquip.dll");
                return m ? reinterpret_cast<Fn>(GetProcAddress(m, "FAE_RealCastBusy")) : nullptr;
            }();
            return fn && fn(a_id);
        }

        void Lend(RE::Actor* a, Run& r)
        {
            r.before = a->GetEquippedObject(true);
            if (FaeLent(r.before)) {
                r.before = nullptr;  // (1.2.1) not given back after our cast: the FAE takes its own back
            }
            if (auto* rw = a->GetEquippedObject(false); rw) {
                if (auto* w = rw->As<RE::TESObjectWEAP>(); w && (w->IsBow() || w->IsCrossbow() || w->IsTwoHandedSword() || w->IsTwoHandedAxe())) {
                    r.twoHanded = w;
                    if (r.before == w) {
                        r.before = nullptr;
                    }
                }
            }
            r.shield = a->GetWornArmor(RE::BGSBipedObjectForm::BipedObjectSlot::kShield);
            if (r.shield && !r.shield->IsShield()) {
                r.shield = nullptr;
            }
            if (auto* mgr = RE::ActorEquipManager::GetSingleton()) {
                mgr->EquipSpell(a, r.spell, LeftSlot());
                r.lent = true;
                r.equipAt = g_now;
            }
        }

        // the left hand back: the shield, the spell or the weapon it held; our spell never stays in the hand
        void Restore(RE::Actor* a, Run& r)
        {
            auto* mgr = RE::ActorEquipManager::GetSingleton();
            if (!a || !mgr || !r.lent) {
                return;
            }
            r.lent = false;
            if (r.twoHanded && Has(a, r.twoHanded)) {
                mgr->EquipObject(a, r.twoHanded, nullptr, 1, nullptr, false, false, false, false);
                if (a->GetEquippedObject(true) == r.spell) {
                    a->DeselectSpell(r.spell);
                }
            } else if (r.shield && Has(a, r.shield)) {
                mgr->EquipObject(a, r.shield, nullptr, 1, nullptr, false, false, false, false);
            } else if (auto* sp = r.before ? r.before->As<RE::SpellItem>() : nullptr) {
                mgr->EquipSpell(a, sp, LeftSlot());
            } else if (auto* w = r.before ? r.before->As<RE::TESObjectWEAP>() : nullptr; w && Has(a, w)) {
                mgr->EquipObject(a, w, nullptr, 1, LeftSlot(), false, false, false, false);
            }
            // whatever happened above (an empty hand, a torch or scroll, a weapon no longer in the bag): our spell
            // never stays in the hand, or the AI keeps casting it
            if (r.before != r.spell && a->GetEquippedObject(true) == r.spell) {
                a->DeselectSpell(r.spell);
            }
        }

        void Finish(RE::Actor* a, Run& r, const char* a_why)
        {
            if (a) {
                if (auto* c = LeftCaster(a); c && !Idle(c) && !r.fired) {
                    c->InterruptCast(false);
                }
                Restore(a, r);
                auto* now = a->GetEquippedObject(true);
                spdlog::info("realcast: {} left hand had {}, holds {}", a->GetDisplayFullName(),
                    r.shield ? r.shield->GetName() : (r.before ? r.before->GetName() : "nothing"), now ? now->GetName() : "nothing");
                if (r.drew) {
                    a->DrawWeaponMagicHands(false);
                }
            }
            const float now = a ? a->AsActorValueOwner()->GetActorValue(RE::ActorValue::kMagicka) : -1.0F;
            if (auto tp = r.target.get(); tp && tp.get() != a) {
                if (auto* ta = tp->As<RE::Actor>()) {
                    spdlog::info("realcast: target {} health {:.0f} at the end (heading of the caster {:.2f}, to target {:.2f})",
                        ta->GetDisplayFullName(), ta->AsActorValueOwner()->GetActorValue(RE::ActorValue::kHealth),
                        a ? a->GetAngleZ() : 0.0F,
                        a ? std::atan2(ta->GetPosition().x - a->GetPosition().x, ta->GetPosition().y - a->GetPosition().y) : 0.0F);
                }
            }
            spdlog::info("realcast: {} {} {} after {:.1f} s ({}; at {}, caster state {}, magicka {:.0f} -> {:.0f})",
                a ? a->GetDisplayFullName() : "?", r.spell ? r.spell->GetName() : "?", r.fired ? "cast" : "not cast",
                g_now - r.start, a_why, StepName(r.step), r.highest, r.magicka, now);
        }

        // an aimed spell leaves the hand the way the caster faces: turn to the target and look at its chest
        void Face(RE::Actor* a, Run& r)
        {
            auto  ptr = r.target.get();
            auto* t = ptr.get();
            if (!t || t == a) {
                return;
            }
            const auto from = a->GetPosition();
            auto       to = t->GetPosition();
            a->SetHeading(std::atan2(to.x - from.x, to.y - from.y));
            to.z += t->GetHeight() * 0.7F;
            if (auto* proc = a->GetActorRuntimeData().currentProcess) {
                proc->SetHeadtrackTarget(a, to);
            }
        }

        void Go(Run& r, Step s)
        {
            r.step = s;
            r.stepAt = g_now;
        }

        // one step; the reason the run is over, or null while it goes on
        const char* Advance(RE::Actor* a, Run& r)
        {
            if (!a || a->IsDead() || !a->Is3DLoaded()) {
                return "the caster is dead or gone";
            }
            auto* caster = LeftCaster(a);
            if (!caster) {
                return "no left caster";
            }
            if (!r.fired && r.step != Step::kFire && Down(a)) {
                return "the caster went down";  // (1.2.2) after the release, the spell may already be out: kFire decides
            }
            const double in = g_now - r.stepAt;
            const auto   state = caster->state.get();
            r.highest = (std::max)(r.highest, static_cast<int>(state));
            if (r.step != Step::kLend && !r.fired) {
                Face(a, r);
            }
            switch (r.step) {
            case Step::kLend:
                // (1.2.1) the FAE's heal took a hand since Start: leave the hand to it (ours applies without the cast)
                if (FaeLent(a->GetEquippedObject(true)) || FaeLent(a->GetEquippedObject(false))) {
                    return "the FAE's heal holds a hand";
                }
                r.magicka = a->AsActorValueOwner()->GetActorValue(RE::ActorValue::kMagicka);
                Lend(a, r);
                if (!a->AsActorState()->IsWeaponDrawn()) {
                    a->DrawWeaponMagicHands(true);
                    r.drew = true;
                }
                Go(r, Step::kPlace);
                return nullptr;
            case Step::kPlace:
                if (state != RE::MagicCaster::State::kNone) {
                    return in > kPlaceSeconds + kSettleSeconds ? "the hand stayed busy" : nullptr;  // the AI's cast ends first
                }
                if (a->GetEquippedObject(true) == r.spell && a->AsActorState()->IsWeaponDrawn() && in >= kSettleSeconds) {
                    auto* target = r.target.get().get();
                    r.requested = true;
                    const bool ok = Request(caster, r.spell, target ? target : a);
                    spdlog::info("realcast: {} asked the left hand for {} at {} ({})", a->GetDisplayFullName(), r.spell->GetName(),
                        target ? target->GetDisplayFullName() : "self", ok ? "begun" : "turned away");
                    Go(r, Step::kBegin);
                    return nullptr;
                }
                // in a fight the combat AI holds the hand: when it already holds a spell, ask the caster for ours
                // straight away; otherwise put ours in again now and then
                if (auto* held = a->GetEquippedObject(true); held && held != r.spell && held->Is(RE::FormType::Spell) &&
                                                             a->AsActorState()->IsWeaponDrawn() && in >= kSettleSeconds) {
                    auto* target = r.target.get().get();
                    r.requested = true;
                    const bool ok = Request(caster, r.spell, target ? target : a);
                    spdlog::info("realcast: {} asked the left hand (holding {}) for {} directly ({})", a->GetDisplayFullName(),
                        held->GetName(), r.spell->GetName(), ok ? "begun" : "turned away");
                    r.direct = true;
                    Go(r, Step::kBegin);
                    return nullptr;
                }
                if (g_now - r.equipAt >= 0.5) {
                    if (auto* mgr = RE::ActorEquipManager::GetSingleton()) {
                        mgr->EquipSpell(a, r.spell, LeftSlot());
                        r.equipAt = g_now;
                    }
                }
                return in > kPlaceSeconds + kSettleSeconds ? "the spell never showed in the hand" : nullptr;
            case Step::kBegin:
                if (r.fired) {
                    return "fired";  // the engine let it go early
                }
                if (state == RE::MagicCaster::State::kReady) {
                    Go(r, Step::kCharge);
                    return Advance(a, r);
                }
                if (state != RE::MagicCaster::State::kNone) {
                    Go(r, Step::kCharge);
                    return nullptr;
                }
                if (in > kBeginSeconds) {
                    return "the caster never began";
                }
                {
                    auto* target = r.target.get().get();
                    r.requested = true;
                    Request(caster, r.spell, target ? target : a);  // asked again
                }
                return nullptr;
            case Step::kCharge:
                if (r.fired) {
                    return "fired";
                }
                if (state == RE::MagicCaster::State::kReady) {
                    if (r.check && !r.check()) {
                        return "called off before the release";
                    }
                    const bool taken = RE::CombatAnimation::Execute(a, RE::CombatAnimation::ANIM::kActionLeftRelease);
                    spdlog::info("realcast: {} released at Ready ({})", a->GetDisplayFullName(), taken ? "taken" : "turned away");
                    Go(r, Step::kFire);
                    return nullptr;
                }
                if (state == RE::MagicCaster::State::kNone && !caster->currentSpell) {
                    return "the charge ended before Ready";
                }
                return in > r.spell->GetChargeTime() + kChargeSlack ? "never Ready" : nullptr;
            case Step::kFire:
                if (r.fired) {
                    return "fired";
                }
                if (state == RE::MagicCaster::State::kCasting && caster->currentSpell == r.spell) {
                    ++r.castingTicks;
                }
                if (in > kFireSeconds) {
                    // (1.2.2) no cast event, but the left hand held our spell in kCasting for more than one tick after the
                    // release: it went out and the event came late or not at all. Decided only here, at the end, so the
                    // hand is never swapped back while the spell may still be leaving it
                    if (r.castingTicks >= 2) {
                        r.fired = true;
                        return "fired (seen leaving the hand)";
                    }
                    return "no cast event after the release";
                }
                return nullptr;
            }
            return "?";
        }
    }

    namespace
    {
        using ScoreFn = float (*)(RE::CombatInventoryItem*, RE::CombatController*);
        constexpr std::size_t kHoldTables = 15;
        std::array<ScoreFn, kHoldTables> g_holdScore{};

        bool HeldBy(RE::CombatController* a_controller)
        {
            if (!a_controller) {
                return false;
            }
            auto ptr = a_controller->attackerHandle.get();
            return ptr && Busy(ptr.get());
        }

        template <std::size_t I>
        struct HoldHook
        {
            static float Score(RE::CombatInventoryItem* a_entry, RE::CombatController* a_controller)
            {
                const float engine = g_holdScore[I](a_entry, a_controller);
                return HeldBy(a_controller) ? 0.0F : engine;
            }
            static void Install(REL::VariantID a_table)
            {
                REL::Relocation<std::uintptr_t> vtbl{ a_table };
                g_holdScore[I] = reinterpret_cast<ScoreFn>(vtbl.write_vfunc(0x0C, Score));
            }
        };
    }

    void InstallHold()
    {
        using namespace RE;
        HoldHook<0>::Install(VTABLE_CombatInventoryItemMagicT_CombatInventoryItemMagic_CombatMagicCasterArmor_[0]);
        HoldHook<1>::Install(VTABLE_CombatInventoryItemMagicT_CombatInventoryItemMagic_CombatMagicCasterBoundItem_[0]);
        HoldHook<2>::Install(VTABLE_CombatInventoryItemMagicT_CombatInventoryItemMagic_CombatMagicCasterCloak_[0]);
        HoldHook<3>::Install(VTABLE_CombatInventoryItemMagicT_CombatInventoryItemMagic_CombatMagicCasterInvisibility_[0]);
        HoldHook<4>::Install(VTABLE_CombatInventoryItemMagicT_CombatInventoryItemMagic_CombatMagicCasterLight_[0]);
        HoldHook<5>::Install(VTABLE_CombatInventoryItemMagicT_CombatInventoryItemMagic_CombatMagicCasterReanimate_[0]);
        HoldHook<6>::Install(VTABLE_CombatInventoryItemMagicT_CombatInventoryItemMagic_CombatMagicCasterRestore_[0]);
        HoldHook<7>::Install(VTABLE_CombatInventoryItemMagicT_CombatInventoryItemMagic_CombatMagicCasterSummon_[0]);
        HoldHook<8>::Install(VTABLE_CombatInventoryItemMagicT_CombatInventoryItemMagic_CombatMagicCasterWard_[0]);
        HoldHook<9>::Install(VTABLE_CombatInventoryItemMelee[0]);
        HoldHook<10>::Install(VTABLE_CombatInventoryItemRanged[0]);
        HoldHook<11>::Install(VTABLE_CombatInventoryItemShield[0]);
        HoldHook<12>::Install(VTABLE_CombatInventoryItemOneHandedBlock[0]);
        HoldHook<13>::Install(VTABLE_CombatInventoryItemTorch[0]);
        HoldHook<14>::Install(VTABLE_CombatInventoryItemStaff[0]);
        spdlog::info("realcast: hold hooks installed ({} entry classes)", kHoldTables);
    }

    bool Start(RE::Actor* a_actor, RE::SpellItem* a_spell, RE::Actor* a_target, std::function<void(bool)> a_onEnd,
        std::function<bool()> a_check)
    {
        if (!a_actor || !a_spell || !LeftCaster(a_actor)) {
            return false;
        }
        // (1.2.1) a hand busy with the FAE's own cast (its lent heal spell): wait, so neither takes the other's hand
        if (Down(a_actor) || FaeLent(a_actor->GetEquippedObject(true)) || FaeLent(a_actor->GetEquippedObject(false)) ||
            FaeBusy(a_actor->GetFormID())) {
            return false;
        }
        std::scoped_lock l(g_lock);
        for (auto& r : g_runs) {
            if (r.actorId == a_actor->GetFormID()) {
                return false;
            }
        }
        Run r;
        r.actor = a_actor->GetHandle();
        r.actorId = a_actor->GetFormID();
        r.spell = a_spell;
        r.target = a_target ? a_target->GetHandle() : RE::ObjectRefHandle();
        r.onEnd = std::move(a_onEnd);
        r.check = std::move(a_check);
        r.start = g_now;
        r.stepAt = g_now;
        g_runs.push_back(std::move(r));
        SetBusy(a_actor->GetFormID(), true);
        return true;
    }

    bool IsDown(RE::Actor* a_actor)
    {
        return Down(a_actor);
    }

    bool Busy(const RE::Actor* a_actor)
    {
        if (!a_actor) {
            return false;
        }
        std::scoped_lock l(g_busyLock);
        return std::find(g_busy.begin(), g_busy.end(), a_actor->GetFormID()) != g_busy.end();
    }

    void OnCastEvent(RE::Actor* a_actor, RE::FormID a_spell)
    {
        if (!a_actor) {
            return;
        }
        std::scoped_lock l(g_lock);
        for (auto& r : g_runs) {
            if (r.actorId == a_actor->GetFormID() && r.spell && r.spell->GetFormID() == a_spell && r.requested &&
                (r.step == Step::kFire || (LeftCaster(a_actor) && LeftCaster(a_actor)->currentSpell == r.spell))) {
                // ours: after our release, or while our left hand holds it (not the same spell from the right hand)
                r.fired = true;
            }
        }
    }

    void Tick(double a_now)
    {
        g_now = a_now;
        std::vector<std::pair<std::function<void(bool)>, bool>> done;
        {
            std::scoped_lock l(g_lock);
            for (auto it = g_runs.begin(); it != g_runs.end();) {
                if (it->start < 0.0) {
                    it->start = it->stepAt = g_now;
                }
                auto  ptr = it->actor.get();
                auto* a = ptr.get();
                if (const char* over = Advance(a, *it)) {
                    Finish(a, *it, over);
                    done.emplace_back(std::move(it->onEnd), it->fired);
                    SetBusy(it->actorId, false);
                    it = g_runs.erase(it);
                } else {
                    ++it;
                }
            }
        }
        for (auto& [fn, fired] : done) {
            if (fn) {
                fn(fired);
            }
        }
    }

    void EndAll(const char* a_why)
    {
        std::scoped_lock l(g_lock);
        for (auto& r : g_runs) {
            auto ptr = r.actor.get();
            Finish(ptr.get(), r, a_why);
        }
        g_runs.clear();  // the callbacks are dropped: their effects belong to the game being left
        std::scoped_lock b(g_busyLock);
        g_busy.clear();
    }

    void Reset()
    {
        std::scoped_lock l(g_lock);
        g_runs.clear();
        std::scoped_lock b(g_busyLock);
        g_busy.clear();
    }
}

// (1.2.1) for Follower Auto Equip's DLL: our real cast is running on this actor (its own waits while ours does)
extern "C" __declspec(dllexport) bool FAI_RealCastBusy(std::uint32_t a_formID)
{
    auto* a = RE::TESForm::LookupByID<RE::Actor>(a_formID);
    return a && fai::realcast::Busy(a);
}
