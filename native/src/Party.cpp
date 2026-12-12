#include "PCH.h"

#include "Party.h"

#include "Growth.h"
#include "Mcm.h"
#include "Proto.h"
#include "Sff.h"
#include "Wheel.h"

#include <Windows.h>

#include <atomic>
#include <unordered_map>
#include <unordered_set>

namespace fai::party
{
    namespace
    {
        constexpr const char* kPlugin = "FollowerAutoInstinct.esp";

        // FollowerAutoInstinct.esp (tools/PluginGen/formids.txt, pinned)
        constexpr RE::FormID kTargetOn = 0x887;
        constexpr RE::FormID kKeyFirst = 0x888;  // attack, to me, hold, reset (keyboard); pad modifier; pad attack .. reset
        constexpr RE::FormID kBalOn = 0x891, kBalWeight = 0x892, kBalDamage = 0x893, kOutStep = 0x894, kInStep = 0x895,
                             kSpellOutStep = 0x8A5, kSpellInStep = 0x8A6;
        constexpr RE::FormID kBalPerk = 0x896;
        constexpr RE::FormID kOrderNames = 0x897;  // attack, to me, hold, reset, no target
        constexpr RE::FormID kWheelKey = 0x89C, kWheelPad = 0x89D, kDirectKeys = 0x89E, kWheelSlow = 0x89F;
        constexpr RE::FormID kWheelNames = 0x8A0;  // attack, to me, hold, reset, title
        constexpr RE::FormID kStyleOn = 0x8B0, kStyleFirst = 0x8B1;  // (1.1.3) combat style by class, 9 styles

        RE::TESGlobal* g_targetOn = nullptr;
        RE::TESGlobal*      g_styleOn = nullptr;
        RE::TESCombatStyle* g_classStyle[mcm::kClassCount] = {};
        RE::TESGlobal* g_keys[9] = {};
        RE::TESGlobal* g_balOn = nullptr;
        RE::TESGlobal* g_balWeight = nullptr;
        RE::TESGlobal* g_balDamage = nullptr;
        RE::TESGlobal* g_outStep = nullptr;
        RE::TESGlobal* g_inStep = nullptr;
        RE::TESGlobal* g_spellOutStep = nullptr;
        RE::TESGlobal* g_spellInStep = nullptr;
        RE::BGSPerk*   g_balPerk = nullptr;
        RE::BGSMessage* g_orderNames[5] = {};
        RE::TESGlobal*  g_wheelKey = nullptr;
        RE::TESGlobal*  g_wheelPad = nullptr;
        RE::TESGlobal*  g_directKeys = nullptr;
        RE::TESGlobal*  g_wheelSlow = nullptr;
        RE::BGSKeyword* g_kwUndead = nullptr;  // Skyrim 013796
        RE::BGSKeyword* g_kwDaedra = nullptr;  // Skyrim 013797

        const char* g_blocker = "";

        // defaults, same as the ESP
        constexpr float kDefKeys[9] = { 0x23, 0x2F, 0x30, 0x31, 274, 266, 267, 268, 269 };

        float Get(const RE::TESGlobal* g, float def) { return g ? g->value : def; }

        // (1.1.3) combat style by class, on the follower's base (main thread). Base forms are not in the save and
        // keep their changes across loads in one session, so the original goes back on save, on load and when the
        // follower leaves. If another mod changes the style after us, it wins: we never touch that base again.
        struct StyleState
        {
            RE::TESCombatStyle* orig = nullptr;
            RE::TESCombatStyle* set = nullptr;  // ours, while it is on the base
            bool                foreign = false;
        };
        std::unordered_map<RE::FormID, StyleState> g_style;  // NPC base -> state
        bool g_saveLent = false;  // (1.1.6) a save's lend is out (main thread), see BeginSave

        void PutBack(RE::FormID a_base, StyleState& a_st, const char* a_why)
        {
            auto* npc = RE::TESForm::LookupByID<RE::TESNPC>(a_base);
            if (npc && a_st.set && !a_st.foreign) {
                if (npc->combatStyle == a_st.set) {
                    npc->combatStyle = a_st.orig;
                    spdlog::info("style: {} back to {:08X} ({})", npc->GetName(), a_st.orig ? a_st.orig->GetFormID() : 0, a_why);
                } else {
                    a_st.foreign = true;  // another mod changed it meanwhile (e.g. during a fight): theirs stays
                    spdlog::info("style: {} changed by another mod, left alone ({})", npc->GetName(), a_why);
                }
            }
            a_st.set = nullptr;
        }

        void UpdateStyles(const std::vector<RE::Actor*>& a_followers)
        {
            const bool on = mcm::Enabled() && Get(g_styleOn, 1.0F) != 0.0F && !*g_blocker;
            std::unordered_set<RE::FormID> here, sffHere;
            for (auto* f : a_followers) {
                auto* npc = f ? f->GetActorBase() : nullptr;
                if (!npc || !npc->IsUnique() || !mcm::IsGroupMember(f)) {
                    continue;  // a shared base would change every copy of that NPC
                }
                if (sff::Member(f)) {
                    sffHere.insert(npc->GetFormID());
                    continue;  // (1.1.5) SFF puts its own style on its followers (load, its menu): ours goes back below
                }
                here.insert(npc->GetFormID());
                if (f->IsInCombat()) {
                    continue;  // the style is read when a fight starts: change it between fights
                }
                auto& st = g_style[npc->GetFormID()];
                if (st.foreign) {
                    continue;
                }
                if (st.set && npc->combatStyle != st.set) {
                    st.foreign = true;
                    st.set = nullptr;
                    spdlog::info("style: {} changed by another mod ({:08X}), left alone", f->GetDisplayFullName(),
                        npc->combatStyle ? npc->combatStyle->GetFormID() : 0);
                    continue;
                }
                const int           c = mcm::ClassNow(f);
                RE::TESCombatStyle* want = on && c >= 0 && c < mcm::kClassCount ? g_classStyle[c] : nullptr;
                if (want == st.set) {
                    continue;
                }
                if (!want) {
                    PutBack(npc->GetFormID(), st, "option off");
                    continue;
                }
                if (!st.set) {
                    st.orig = npc->combatStyle;
                }
                npc->combatStyle = want;
                st.set = want;
                spdlog::info("style: {} fights as class {} (style {:08X}, own {:08X})", f->GetDisplayFullName(), c, want->GetFormID(),
                    st.orig ? st.orig->GetFormID() : 0);
            }
            for (auto it = g_style.begin(); it != g_style.end();) {
                if (here.contains(it->first)) {
                    ++it;
                    continue;
                }
                PutBack(it->first, it->second, sffHere.contains(it->first) ? "SFF follower: its style" : "left the group");
                it = it->second.foreign ? std::next(it) : g_style.erase(it);  // keep: never fight that mod again
            }
        }

        int   Key(int i) { return static_cast<int>(Get(g_keys[i], kDefKeys[i])); }

        std::string NameOf(RE::Actor* a)
        {
            if (!a) {
                return "<none>";
            }
            const char* n = a->GetDisplayFullName();
            return fmt::format("{} ({:08X})", n && *n ? n : "?", a->GetFormID());
        }

        float AV(RE::Actor* a, RE::ActorValue v) { return a->AsActorValueOwner()->GetActorValue(v); }
        float Dist(RE::Actor* a, RE::Actor* b) { return a->GetPosition().GetDistance(b->GetPosition()); }
        RE::Actor* TargetOf(RE::Actor* a) { return a->GetActorRuntimeData().currentCombatTarget.get().get(); }

        float HpPct(RE::Actor* a)
        {
            const float mx = a->GetActorValueMax(RE::ActorValue::kHealth);
            return mx > 0.0F ? AV(a, RE::ActorValue::kHealth) / mx : 1.0F;
        }

        // order feedback: always shown (the player pressed a key and needs to know what it did),
        // not tied to the ability-notices option
        void Hud(RE::BGSMessage* a_msg)
        {
            if (a_msg) {
                RE::SendHUDMessage::ShowHUDMessage(a_msg->GetFullName());
            }
        }

        // ------------------------------------------------------------------ orders
        enum Order : int { kNone = 0, kAttack, kToMe, kHold, kReset };

        double          g_now = 0.0;
        RE::ActorHandle g_attackTarget;   // order "attack"
        bool            g_toMe = false;   // order "to me"
        bool            g_hold = false;   // order "hold"
        bool            g_sawCombat = false;
        double          g_noEnemiesSince = -1.0;
        double          g_attackMissingSince = -1.0;  // the attack target is not in our fight since

        std::atomic<std::uint32_t> g_playerHit{ 0 };     // native handle of the last enemy the player hit
        std::atomic<long long>     g_playerHitAt{ 0 };   // steady clock, ms

        long long NowMs()
        {
            return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        }

        bool IsEnemyOfPlayer(RE::Actor* a, RE::PlayerCharacter* p)
        {
            return a && a != p && !a->IsDead() && !a->IsPlayerTeammate() && a->IsHostileToActor(p);
        }

        // what the player is aiming at: the actor under the crosshair, else the hostile actor closest to the
        // line the player faces (within 30 degrees, 4000 units)
        RE::Actor* AimedEnemy(RE::PlayerCharacter* p)
        {
            if (auto* pick = RE::CrosshairPickData::GetSingleton()) {
                auto ref = pick->GetActiveTarget().get();
                if (auto* a = ref ? ref->As<RE::Actor>() : nullptr; IsEnemyOfPlayer(a, p)) {
                    return a;
                }
            }
            auto* pl = RE::ProcessLists::GetSingleton();
            if (!pl) {
                return nullptr;
            }
            const float  z = p->GetAngleZ();
            const RE::NiPoint3 dir{ std::sin(z), std::cos(z), 0.0F };
            const auto   pp = p->GetPosition();
            RE::Actor*   best = nullptr;
            float        bestAngle = 30.0F;
            for (auto& h : pl->highActorHandles) {
                auto ptr = h.get();
                auto* a = ptr.get();
                if (!IsEnemyOfPlayer(a, p) || !a->Is3DLoaded()) {
                    continue;
                }
                RE::NiPoint3 to = a->GetPosition() - pp;
                to.z = 0.0F;
                const float len = to.Length();
                if (len < 1.0F || len > 4000.0F) {
                    continue;
                }
                const float cosA = (to.x * dir.x + to.y * dir.y) / len;
                const float angle = std::acos(std::clamp(cosA, -1.0F, 1.0F)) * 57.2958F;
                if (angle < bestAngle) {
                    bestAngle = angle;
                    best = a;
                }
            }
            return best;
        }

        void GiveOrder(int a_order)
        {
            auto* p = RE::PlayerCharacter::GetSingleton();
            if (!p || !mcm::Enabled()) {
                return;
            }
            switch (a_order) {
            case kAttack:
                if (auto* e = AimedEnemy(p)) {
                    g_attackTarget = e->GetHandle();
                    spdlog::info("order: attack {}", NameOf(e));
                    Hud(g_orderNames[0]);
                } else {
                    spdlog::info("order: attack, no enemy in sight");
                    Hud(g_orderNames[4]);
                    return;
                }
                break;
            case kToMe:
                g_toMe = true;
                spdlog::info("order: to me");
                Hud(g_orderNames[1]);
                break;
            case kHold:
                g_hold = true;
                spdlog::info("order: hold abilities");
                Hud(g_orderNames[2]);
                break;
            case kReset:
                g_attackTarget = {};
                g_toMe = false;
                g_hold = false;
                spdlog::info("order: cancel");
                Hud(g_orderNames[3]);
                return;
            default:
                return;
            }
            g_sawCombat = false;
            g_noEnemiesSince = -1.0;
            g_attackMissingSince = -1.0;
        }

        // ------------------------------------------------------------------- input
        // SKSE key codes: keyboard = DirectInput scan code, controller = 266 + button (the XInput mask
        // the game sends converted the way SKSE does).
        int PadCode(std::uint32_t a_mask)
        {
            switch (a_mask) {
            case 0x0001: return 266;  // D-pad up
            case 0x0002: return 267;  // down
            case 0x0004: return 268;  // left
            case 0x0008: return 269;  // right
            case 0x0010: return 270;  // Start
            case 0x0020: return 271;  // Back
            case 0x0040: return 272;  // left stick
            case 0x0080: return 273;  // right stick
            case 0x0100: return 274;  // LB
            case 0x0200: return 275;  // RB
            case 0x1000: return 276;  // A
            case 0x2000: return 277;  // B
            case 0x4000: return 278;  // X
            case 0x8000: return 279;  // Y
            case 0x0009: return 280;  // LT
            case 0x000A: return 281;  // RT
            default: return -1;
            }
        }

        // The modifier counts as held only while the game keeps sending its held events (one per frame):
        // a release lost to alt-tab or a menu can't leave it stuck. Main thread (input).
        long long g_padModAt = 0;  // ms of the last event with the modifier pressed
        bool      g_inputHooked = false;

        bool PadModHeld() { return g_padModAt != 0 && NowMs() - g_padModAt < 250; }

        // the order wheel: the key that opened it, when, and whether a quick tap left it open
        int       g_wheelCode = -1;
        long long g_wheelAt = 0;
        bool      g_wheelToggle = false;

        int  WheelKeyCode() { return static_cast<int>(Get(g_wheelKey, 0x22)); }
        int  WheelPadCode() { return static_cast<int>(Get(g_wheelPad, 266)); }
        bool DirectKeys() { return Get(g_directKeys, 0.0F) != 0.0F; }

        // Codes whose PRESS was kept from the game: their held and release events are kept too, and only
        // those (a press the game saw is never cut off halfway, so favorites can't get stuck).
        std::unordered_set<int> g_blocked;

        int CodeOf(RE::ButtonEvent* b)
        {
            const auto id = b->GetIDCode();
            switch (b->GetDevice()) {
            case RE::INPUT_DEVICES::kKeyboard: return static_cast<int>(id);
            case RE::INPUT_DEVICES::kMouse: return id < 8 ? 256 + static_cast<int>(id) : -1;  // wheel is not a key
            case RE::INPUT_DEVICES::kGamepad: return PadCode(id);
            default: return -1;
            }
        }

        // the modifier first: pressed in the same frame as an order button, it comes after the D-pad in the list
        void ReadModifier(RE::InputEvent* a_list)
        {
            const int mod = Key(4);
            if (mod <= 0) {
                return;
            }
            for (auto* e = a_list; e; e = e->next) {
                auto* b = e->GetEventType() == RE::INPUT_EVENT_TYPE::kButton ? e->AsButtonEvent() : nullptr;
                if (b && CodeOf(b) == mod) {
                    g_padModAt = b->IsPressed() ? NowMs() : 0;
                }
            }
        }

        bool InputAllowed()
        {
            auto* ui = RE::UI::GetSingleton();
            return ui && !ui->GameIsPaused() && !ui->IsMenuOpen(RE::Console::MENU_NAME) && !ui->IsMenuOpen(RE::DialogueMenu::MENU_NAME) &&
                   RE::PlayerCharacter::GetSingleton();
        }

        void Queue(int a_order)
        {
            SKSE::GetTaskInterface()->AddTask([a_order] { GiveOrder(a_order); });
        }

        void ConfirmWheel()
        {
            const int sel = wheel::Selected();
            wheel::Close();
            g_wheelToggle = false;
            if (sel >= 0) {
                Queue(kAttack + sel);
            }
        }

        // Reads one event. Returns true to keep it from the game (a D-pad press that made an order).
        bool Read(RE::InputEvent* e, bool a_canBlock)
        {
            const auto type = e->GetEventType();
            if (wheel::IsOpen()) {  // the wheel takes the look input (mouse, right stick)
                if (type == RE::INPUT_EVENT_TYPE::kMouseMove) {
                    if (auto* m = e->AsMouseMoveEvent()) {
                        wheel::AimMouse(m->mouseInputX, m->mouseInputY);
                    }
                    return a_canBlock;
                }
                if (type == RE::INPUT_EVENT_TYPE::kThumbstick) {
                    auto* t = e->AsThumbstickEvent();
                    if (t && t->IsRight()) {
                        wheel::AimStick(t->xValue, t->yValue);
                        return a_canBlock;
                    }
                    return false;
                }
            }
            if (type != RE::INPUT_EVENT_TYPE::kButton) {
                return false;
            }
            auto* b = e->AsButtonEvent();
            if (!b) {
                return false;
            }
            // the SkyUI keymap takes any device in any slot: compare SKSE codes
            // (keyboard = scan code, mouse = 256 + button, controller = 266..281)
            const int code = CodeOf(b);
            if (code <= 0) {
                return false;
            }
            if (!b->IsDown() && code == g_wheelCode && !b->IsPressed()) {  // the wheel key let go
                g_wheelCode = -1;
                if (wheel::IsOpen() && !g_wheelToggle) {
                    if (NowMs() - g_wheelAt >= 300) {
                        ConfirmWheel();  // held: release gives the order
                    } else {
                        g_wheelToggle = true;  // quick tap: stays open until the next press
                    }
                }
            }
            if (!b->IsDown()) {  // held or released: kept from the game only if its press was
                const bool blocked = g_blocked.contains(code);
                if (!b->IsPressed()) {
                    g_blocked.erase(code);
                }
                return a_canBlock && blocked;
            }
            g_blocked.erase(code);  // a new press starts clean (a lost release can't block a press the game sees)
            auto keep = [&] {
                if (a_canBlock) {
                    g_blocked.insert(code);
                }
                return a_canBlock;
            };
            // the wheel: its key (keyboard / mouse) or its controller button with the modifier held
            {
                const int  wmod = Key(4);
                // with direct keys on, a controller button that is also an order key gives the order (the wheel
                // still opens from the keyboard key)
                bool padOrder = false;
                if (DirectKeys() && !wheel::IsOpen()) {
                    for (int i = 5; i < 9; ++i) {
                        padOrder = padOrder || code == Key(i);
                    }
                }
                const bool wheelPress = code == WheelKeyCode() || (!padOrder && code == WheelPadCode() && (wmod <= 0 || PadModHeld() || wheel::IsOpen()));
                if (wheel::IsOpen()) {
                    if (wheelPress || code == 256 || code == 276) {  // the key again, left click, A: give it
                        ConfirmWheel();
                        return keep();
                    }
                    // right click, B, Esc, Tab: close without an order (and keep the menu key from the game)
                    if (code == 257 || code == 277 || code == 0x01 || code == 0x0F) {
                        wheel::Close();
                        g_wheelToggle = false;
                        return keep();
                    }
                    constexpr int kArrows[4] = { 0xC8, 0xD0, 0xCB, 0xCD };  // up, down, left, right
                    for (int i = 0; i < 4; ++i) {
                        if (code == kArrows[i]) {
                            wheel::AimDir(i);
                            return keep();
                        }
                    }
                } else if (wheelPress && a_canBlock && InputAllowed()) {  // needs the hook: the look input must stay away
                    wheel::Open(std::clamp(Get(g_wheelSlow, 10.0F), 10.0F, 100.0F) / 100.0F);
                    if (!wheel::IsOpen()) {  // no renderer: leave the key to the game
                        return false;
                    }
                    g_wheelCode = code;
                    g_wheelAt = NowMs();
                    g_wheelToggle = false;
                    return keep();
                }
            }
            if (!DirectKeys() || wheel::IsOpen() || code == WheelKeyCode()) {
                return false;
            }
            // first set: the key alone
            for (int i = 0; i < 4; ++i) {
                if (code == Key(i)) {
                    if (b->IsDown() && InputAllowed()) {
                        Queue(kAttack + i);
                    }
                    return false;
                }
            }
            // second set: with the modifier held, or alone if the modifier is "none"
            const int mod = Key(4);
            if (mod > 0 && code == mod) {  // tracked by ReadModifier
                return false;
            }
            if (mod > 0 && !PadModHeld()) {
                return false;
            }
            for (int i = 0; i < 4; ++i) {
                if (code == Key(5 + i)) {
                    if (!InputAllowed()) {
                        return false;
                    }
                    Queue(kAttack + i);
                    // the press, the hold and the release of an order button stay away from the game
                    // (the D-pad's favorites)
                    return keep();
                }
            }
            return false;
        }

        // The game's input dispatch (the call that sends the frame's input events to every sink).
        // Same call site the controller-menu mods use. Checked to be a CALL before writing.
        struct InputHook
        {
            static void thunk(RE::BSTEventSource<RE::InputEvent*>* a_source, RE::InputEvent* const* a_events)
            {
                if (!mcm::Enabled()) {
                    g_blocked.clear();  // mod off: nothing is kept from the game
                    wheel::Close();
                }
                if (!a_events || !*a_events || !mcm::Enabled()) {
                    func(a_source, a_events);
                    return;
                }
                RE::InputEvent* head = *a_events;
                ReadModifier(head);
                RE::InputEvent* prev = nullptr;
                for (auto* e = head; e;) {
                    auto* next = e->next;
                    if (Read(e, true)) {
                        if (prev) {
                            prev->next = next;
                        } else {
                            head = next;
                        }
                    } else {
                        prev = e;
                    }
                    e = next;
                }
                RE::InputEvent* const list = head;
                func(a_source, &list);
            }
            static inline REL::Relocation<decltype(thunk)> func;
        };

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
                if (a_event && mcm::Enabled()) {
                    ReadModifier(*a_event);
                    for (auto* e = *a_event; e; e = e->next) {
                        Read(e, false);
                    }
                }
                return RE::BSEventNotifyControl::kContinue;
            }
        };

        // ----------------------------------------------------------------- targets
        struct Pick
        {
            RE::ActorHandle self;  // the follower (kept: the redirect is keyed by it, even if the ref is deleted)
            RE::ActorHandle to;
        };
        std::unordered_map<RE::FormID, Pick> g_picks;  // follower -> target the FAI keeps for it

        bool Ranged(RE::Actor* e)
        {
            for (bool left : { false, true }) {
                auto* o = e->GetEquippedObject(left);
                if (!o) {
                    continue;
                }
                if (auto* w = o->As<RE::TESObjectWEAP>(); w && (w->IsBow() || w->IsCrossbow() || w->IsStaff())) {
                    return true;
                }
                if (auto* s = o->As<RE::SpellItem>(); s && s->IsHostile()) {
                    return true;
                }
            }
            return false;
        }

        bool HasShield(RE::Actor* e)
        {
            auto* o = e->GetEquippedObject(true);
            auto* a = o ? o->As<RE::TESObjectARMO>() : nullptr;
            return a && a->IsShield();
        }

        bool HeavyArmor(RE::Actor* e)
        {
            auto* body = e->GetWornArmor(RE::BGSBipedObjectForm::BipedObjectSlot::kBody);
            return body && body->IsHeavyArmor();
        }

        bool Fragile(RE::Actor* a, RE::PlayerCharacter* p)
        {
            if (!a) {
                return false;
            }
            if (a == p) {
                return true;
            }
            if (!mcm::IsGroupMember(a)) {
                return false;
            }
            const int c = mcm::ClassNow(a);
            if (c == mcm::kArcher && mcm::ArcherPlan(a) == mcm::kPlanSword) {
                return false;  // (1.1) out of ammo with the kit's sword: a melee fighter, the Tank doesn't cover her
            }
            return c == mcm::kArcher || c == mcm::kMage || c == mcm::kHealer || c == mcm::kSummoner;
        }

        RE::Actor* PlayerTarget(RE::PlayerCharacter* p)
        {
            if (NowMs() - g_playerHitAt.load() < 10000) {
                const auto raw = g_playerHit.load();
                if (raw) {
                    auto ptr = RE::Actor::LookupByHandle(raw);
                    if (auto* a = ptr.get(); a && !a->IsDead()) {
                        return a;
                    }
                }
            }
            if (auto* pick = RE::CrosshairPickData::GetSingleton()) {
                auto ref = pick->GetActiveTarget().get();
                if (auto* a = ref ? ref->As<RE::Actor>() : nullptr; IsEnemyOfPlayer(a, p)) {
                    return a;
                }
            }
            return nullptr;
        }

        float Score(RE::Actor* f, int c, RE::Actor* e, RE::PlayerCharacter* p, RE::Actor* playerTarget, float maxHpAll,
            const std::unordered_map<RE::Actor*, int>& onIt)
        {
            const float d = Dist(f, e);
            float       s = 0.0F;
            auto*       et = TargetOf(e);
            if (g_attackTarget && e->GetHandle() == g_attackTarget) {
                s += 1000.0F;
            }
            if (g_toMe && et == p) {
                s += 500.0F;
            }
            if (et == f) {
                s += 40.0F;  // defend yourself
            }
            if (TargetOf(f) == e) {
                s += 25.0F;  // stay on it
            }
            if (auto it = onIt.find(e); it != onIt.end()) {
                s -= 15.0F * static_cast<float>(it->second);  // others already on it: spread out
            }
            // (1.1) an Archer on her sword (FAE plan B) picks like a melee fighter
            const bool archerSword = c == mcm::kArcher && mcm::ArcherPlan(f) == mcm::kPlanSword;
            const bool farIsBetter = (c == mcm::kArcher && !archerSword) || c == mcm::kMage || c == mcm::kSummoner;
            if (farIsBetter) {
                s += std::min(40.0F, 0.02F * d);
            } else {
                s -= std::min(100.0F, 0.04F * d) * (c == mcm::kWarrior ? 2.0F : 1.0F);
            }
            switch (c) {
            case mcm::kTank:
                s += maxHpAll > 0.0F ? 40.0F * e->GetActorValueMax(RE::ActorValue::kHealth) / maxHpAll : 0.0F;
                if (et != f && Fragile(et, p)) {
                    s += 30.0F;
                }
                break;
            case mcm::kWarrior:
                if (e == playerTarget) {
                    s += 35.0F;
                }
                break;
            case mcm::kPaladin:
                if (et == p) {
                    s += 30.0F;
                }
                if ((g_kwUndead && e->HasKeyword(g_kwUndead)) || (g_kwDaedra && e->HasKeyword(g_kwDaedra))) {
                    s += 25.0F;
                }
                break;
            case mcm::kSpellsword:
                if (HpPct(e) < 0.5F) {
                    s += 20.0F;
                }
                if (!HasShield(e)) {
                    s += 15.0F;
                }
                break;
            case mcm::kArcher:
                if (!archerSword && Ranged(e)) {
                    s += 35.0F;
                }
                break;
            case mcm::kMage:
            case mcm::kSummoner:
                if (Ranged(e)) {
                    s += 35.0F;
                }
                if (HeavyArmor(e)) {
                    s += 15.0F;
                }
                break;
            case mcm::kAssassin:
                s += (1.0F - HpPct(e)) * 50.0F;
                if (et != f) {
                    s += 25.0F;
                }
                break;
            case mcm::kHealer:
                if (g_kwUndead && e->HasKeyword(g_kwUndead)) {
                    s += 40.0F;
                }
                if (e->AsActorValueOwner()->GetBaseActorValue(RE::ActorValue::kRestoration) >= 40.0F) {
                    s += 30.0F;
                }
                break;
            default:
                break;
            }
            return s;
        }

        void DropPick(Pick& a_pick)
        {
            if (a_pick.to) {
                proto::Unredirect(a_pick.self, a_pick.to);
                a_pick.to = {};
            }
        }

        void DropAllPicks()
        {
            for (auto& [id, pick] : g_picks) {
                DropPick(pick);
            }
            g_picks.clear();
        }

        void UpdateTargets(RE::PlayerCharacter* p, const std::vector<RE::Actor*>& fs, const std::vector<RE::Actor*>& es)
        {
            // class picking (MCM, off when another mod already picks targets); the attack/to-me orders
            // work either way, with only their own weight
            const bool byClass = Get(g_targetOn, 1.0F) != 0.0F && !*g_blocker;
            const bool ordered = g_attackTarget || g_toMe;
            const bool on = mcm::Enabled() && proto::HookReady() && (byClass || ordered);
            if (!on || es.empty()) {
                if (!g_picks.empty()) {
                    DropAllPicks();
                }
                return;
            }
            float maxHpAll = 0.0F;
            for (auto* e : es) {
                maxHpAll = std::max(maxHpAll, e->GetActorValueMax(RE::ActorValue::kHealth));
            }
            RE::Actor* playerTarget = PlayerTarget(p);
            std::unordered_set<RE::FormID> seen;
            for (auto* f : fs) {
                const auto id = f->GetFormID();
                seen.insert(id);
                auto& pick = g_picks[id];
                pick.self = f->GetHandle();
                auto* st = f->AsActorState();
                if (!f->IsInCombat() || (st && st->IsBleedingOut())) {
                    DropPick(pick);
                    continue;
                }
                // who the other followers are on (their kept pick, else the game's)
                std::unordered_map<RE::Actor*, int> onIt;
                for (auto* o : fs) {
                    if (o == f) {
                        continue;
                    }
                    RE::Actor* t = nullptr;
                    if (auto it = g_picks.find(o->GetFormID()); it != g_picks.end() && it->second.to) {
                        auto tp = it->second.to.get();
                        t = tp.get();
                    }
                    if (!t) {
                        t = TargetOf(o);
                    }
                    if (t) {
                        ++onIt[t];
                    }
                }
                const int  c = byClass ? mcm::ClassNow(f) : -1;  // -1: no class preferences
                // (1.1) an Archer falling back (FAE plan B: no ammo, no sword) is left alone, orders included
                if (mcm::ClassNow(f) == mcm::kArcher && mcm::ArcherPlan(f) == mcm::kPlanFallBack) {
                    DropPick(pick);
                    continue;
                }
                RE::Actor* cur = nullptr;
                if (pick.to) {
                    auto cp = pick.to.get();
                    cur = cp.get();
                }
                if (cur && (cur->IsDead() || std::find(es.begin(), es.end(), cur) == es.end())) {
                    cur = nullptr;
                }
                if (!cur) {
                    cur = TargetOf(f);
                }
                RE::Actor* best = nullptr;
                float      bestS = -1e9F;
                float      curS = -1e9F;
                for (auto* e : es) {
                    if (Dist(f, e) > 4000.0F || !proto::FightsWith(f, e->GetHandle())) {
                        continue;  // the hook only takes someone in the follower's own fight
                    }
                    const float sc = Score(f, c, e, p, playerTarget, maxHpAll, onIt);
                    if (e == cur) {
                        curS = sc;
                    }
                    if (sc > bestS) {
                        bestS = sc;
                        best = e;
                    }
                }
                // without class picking only an order moves a follower: no order weight on the best, no pick
                if (!best || (!byClass && bestS < 400.0F)) {
                    DropPick(pick);
                    continue;
                }
                RE::Actor* want = (cur && curS > -1e8F && bestS < curS + 20.0F) ? cur : best;  // switch margin
                if (!pick.to || pick.to != want->GetHandle()) {
                    if (pick.to) {
                        proto::Unredirect(f->GetHandle(), pick.to);
                    }
                    pick.to = want->GetHandle();
                    proto::Redirect(f->GetHandle(), pick.to);
                    spdlog::info("target: {} (class {}) -> {} (score {:.0f}, was {} {:.0f})", NameOf(f), c, NameOf(want),
                        want == best ? bestS : curS, NameOf(cur), curS > -1e8F ? curS : 0.0F);
                }
            }
            for (auto it = g_picks.begin(); it != g_picks.end();) {
                if (!seen.contains(it->first)) {
                    DropPick(it->second);
                    it = g_picks.erase(it);
                } else {
                    ++it;
                }
            }
        }

        // ----------------------------------------------------------------- balance
        std::unordered_set<RE::FormID> g_perked;  // bases given the perk this session (not saved)
        int                            g_lastSpellOut = -1;
        int                            g_lastSpellIn = -1;

        float DiffSetting(const char* a_base, int a_diff)
        {
            static const char* kSuffix[6] = { "VE", "E", "N", "H", "VH", "L" };
            auto* gs = RE::GameSettingCollection::GetSingleton();
            const std::string name = fmt::format("{}{}", a_base, kSuffix[std::clamp(a_diff, 0, 5)]);
            auto* s = gs ? gs->GetSetting(name.c_str()) : nullptr;
            return s ? s->GetFloat() : 1.0F;
        }

        void GivePerk(RE::Actor* f)
        {
            if (!g_balPerk || f->HasPerk(g_balPerk)) {
                return;
            }
            auto* base = f->GetActorBase();
            if (!base) {
                return;
            }
            const bool added = base->AddPerk(g_balPerk, 1);
            if (added) {
                for (auto* entry : g_balPerk->perkEntries) {
                    if (entry) {
                        entry->ApplyPerkEntry(f);
                    }
                }
            }
            g_perked.insert(base->GetFormID());
            spdlog::info("balance: perk on {} added {} -> has {}", NameOf(f), added, f->HasPerk(g_balPerk));
        }

        // geometric spell steps (PluginGen Geo): 0.1 * 10^(k/48), k 0..100, 1.0 at k 48
        int GeoStep(float a_value)
        {
            const float v = std::clamp(a_value, 0.1F, 12.0F);
            return std::clamp(static_cast<int>(std::lround(48.0 * std::log10(v / 0.1F))), 0, 100);
        }

        void UpdateBalance(RE::PlayerCharacter* p, const std::vector<RE::Actor*>& fs, const std::vector<RE::Actor*>& /*es*/)
        {
            if (!g_outStep || !g_inStep || !g_spellOutStep || !g_spellInStep) {
                return;
            }
            for (auto* f : fs) {
                GivePerk(f);
            }
            float out = 1.0F;
            float in = 1.0F;
            float spellOut = 1.0F;
            float spellIn = 1.0F;
            int   diff = 2;
            // each member hits like one member: the group is stronger by having more hands, not harder
            // hits, so the size of the fight does not change anyone's damage. Only the difficulty does.
            const bool on = mcm::Enabled() && Get(g_balOn, 1.0F) != 0.0F && !*g_blocker;
            if (on) {
                diff = p->GetGameStatsData().difficulty;
                const float dealt = DiffSetting("fDiffMultHPByPC", diff);
                const float taken = DiffSetting("fDiffMultHPToPC", diff);
                const float w = std::clamp(Get(g_balWeight, 100.0F), 0.0F, 100.0F) / 100.0F;
                const float s = std::clamp(Get(g_balDamage, 100.0F), 50.0F, 150.0F) / 100.0F;
                out = s * (1.0F + w * (dealt - 1.0F));
                in = 1.0F + w * (taken - 1.0F);
                // every hit between NPCs, weapon or spell, already carries the game's x"dealt" (measured 04/12
                // on Legendary: a guard's sword on a wolf 16 -> 4, 30 fire 30 -> 7.5, follower or not), both
                // ways: divide it out so the follower lands where the player does
                const float vanilla = std::max(dealt, 0.01F);
                spellOut = out / vanilla;
                spellIn = in / vanilla;
            }
            // weapons and spells share the geometric steps; the old linear globals stay neutral
            const int sOutI = GeoStep(spellOut);
            const int sInI = GeoStep(spellIn);
            g_outStep->value = 18.0F;
            g_inStep->value = 10.0F;
            g_spellOutStep->value = static_cast<float>(sOutI);
            g_spellInStep->value = static_cast<float>(sInI);
            if (sOutI != g_lastSpellOut || sInI != g_lastSpellIn) {
                g_lastSpellOut = sOutI;
                g_lastSpellIn = sInI;
                spdlog::info("balance: {} difficulty {} | {} followers | target x{:.2f} dealt, x{:.2f} taken | perk dealt x{:.2f} (step {}), "
                             "taken x{:.2f} (step {})",
                    on ? "on" : (*g_blocker ? g_blocker : "off"), diff, fs.size(), out, in, 0.1 * std::pow(10.0, sOutI / 48.0), sOutI,
                    0.1 * std::pow(10.0, sInI / 48.0), sInI);
            }
        }
    }

    void ResolveForms()
    {
        auto* dh = RE::TESDataHandler::GetSingleton();
        if (!dh) {
            return;
        }
        auto glob = [&](RE::FormID id) { return dh->LookupForm<RE::TESGlobal>(id, kPlugin); };
        g_targetOn = glob(kTargetOn);
        g_styleOn = glob(kStyleOn);
        int styles = 0;
        for (int c = 0; c < mcm::kClassCount; ++c) {
            g_classStyle[c] = dh->LookupForm<RE::TESCombatStyle>(kStyleFirst + static_cast<RE::FormID>(c), kPlugin);
            styles += g_classStyle[c] != nullptr;
        }
        spdlog::info("party forms: style option {} styles {}/9", g_styleOn != nullptr, styles);
        int keys = 0;
        for (int i = 0; i < 9; ++i) {
            g_keys[i] = glob(kKeyFirst + static_cast<RE::FormID>(i));
            keys += g_keys[i] != nullptr;
        }
        g_balOn = glob(kBalOn);
        g_balWeight = glob(kBalWeight);
        g_balDamage = glob(kBalDamage);
        g_outStep = glob(kOutStep);
        g_inStep = glob(kInStep);
        g_spellOutStep = glob(kSpellOutStep);
        g_spellInStep = glob(kSpellInStep);
        g_balPerk = dh->LookupForm<RE::BGSPerk>(kBalPerk, kPlugin);
        int names = 0;
        for (int i = 0; i < 5; ++i) {
            g_orderNames[i] = dh->LookupForm<RE::BGSMessage>(kOrderNames + static_cast<RE::FormID>(i), kPlugin);
            names += g_orderNames[i] != nullptr;
        }
        g_wheelKey = glob(kWheelKey);
        g_wheelPad = glob(kWheelPad);
        g_directKeys = glob(kDirectKeys);
        g_wheelSlow = glob(kWheelSlow);
        {
            const char* w[5] = {};
            for (int i = 0; i < 5; ++i) {
                auto* m = dh->LookupForm<RE::BGSMessage>(kWheelNames + static_cast<RE::FormID>(i), kPlugin);
                w[i] = m ? m->GetFullName() : nullptr;
                names += m != nullptr;
            }
            const char* const slices[4] = { w[0], w[1], w[2], w[3] };
            wheel::SetLabels(w[4], slices);
        }
        g_kwUndead = dh->LookupForm<RE::BGSKeyword>(0x013796, "Skyrim.esm");
        g_kwDaedra = dh->LookupForm<RE::BGSKeyword>(0x013797, "Skyrim.esm");
        if (GetModuleHandleA("FightWithMePaths.dll")) {
            g_blocker = "Paths of the Companion";
        } else if (GetModuleHandleA("FightWithMe.dll")) {
            g_blocker = "Fight With Me";
        }
        spdlog::info("party forms: target {} keys {}/9 balance {} {} {} steps {} {} perk {} order names {}/10 wheel {}{}{}{} | blocker '{}'", g_targetOn != nullptr,
            keys, g_balOn != nullptr, g_balWeight != nullptr, g_balDamage != nullptr, g_outStep != nullptr, g_inStep != nullptr,
            g_balPerk != nullptr, names, g_wheelKey != nullptr, g_wheelPad != nullptr, g_directKeys != nullptr, g_wheelSlow != nullptr,
            g_blocker);
        growth::ResolveForms();  // after the blocker: growth gives way to Paths of the Companion
    }

    void InstallInput()
    {
        // SE 67315 / AE 68617, +0x7B: the call that hands the frame's input events to the sinks
        REL::Relocation<std::uintptr_t> site{ RELOCATION_ID(67315, 68617), 0x7B };
        const auto opcode = *reinterpret_cast<const std::uint8_t*>(site.address());
        if (opcode == 0xE8) {
            InputHook::func = SKSE::GetTrampoline().write_call<5>(site.address(), InputHook::thunk);
            g_inputHooked = true;
            spdlog::info("input: hook installed (orders can keep the D-pad from the game)");
        } else if (auto* input = RE::BSInputDeviceManager::GetSingleton()) {
            input->AddEventSink(InputSink::Get());
            spdlog::warn("input: call site byte {:02X}, not a CALL: plain sink (the D-pad also opens favorites)", opcode);
        }
    }

    void Reset()
    {
        g_picks.clear();  // the redirect table itself is cleared by the prototype's load handler
        g_attackTarget = {};
        g_toMe = false;
        g_hold = false;
        g_sawCombat = false;
        g_noEnemiesSince = -1.0;
        g_attackMissingSince = -1.0;
        g_padModAt = 0;
        g_blocked.clear();
        wheel::Close();
        g_wheelCode = -1;
        g_wheelToggle = false;
        g_lastSpellOut = -1;
        g_lastSpellIn = -1;
        g_playerHit.store(0);
        growth::Reset();
    }

    void Update(double a_now, RE::PlayerCharacter* a_player, const std::vector<RE::Actor*>& a_followers, const std::vector<RE::Actor*>& a_enemies)
    {
        g_now = a_now;
        // orders last until the fight is over (2 s without enemies after there were some)
        if (g_attackTarget) {
            auto tp = g_attackTarget.get();
            if (!tp || tp->IsDead()) {
                spdlog::info("order: attack target gone");
                g_attackTarget = {};
            } else if (std::find(a_enemies.begin(), a_enemies.end(), tp.get()) == a_enemies.end()) {
                // aimed at someone outside our fight (e.g. an unaware enemy): 5 s to join it, else the order ends
                if (g_attackMissingSince < 0.0) {
                    g_attackMissingSince = a_now;
                } else if (a_now - g_attackMissingSince >= 5.0) {
                    spdlog::info("order: attack target not in our fight for 5 s, order dropped");
                    g_attackTarget = {};
                    g_attackMissingSince = -1.0;
                }
            } else {
                g_attackMissingSince = -1.0;
            }
        }
        if (g_attackTarget || g_toMe || g_hold) {
            if (!a_enemies.empty()) {
                g_sawCombat = true;
                g_noEnemiesSince = -1.0;
            } else if (g_sawCombat) {
                if (g_noEnemiesSince < 0.0) {
                    g_noEnemiesSince = a_now;
                } else if (a_now - g_noEnemiesSince >= 2.0) {
                    spdlog::info("order: fight over, orders cleared");
                    g_attackTarget = {};
                    g_toMe = false;
                    g_hold = false;
                    g_sawCombat = false;
                    g_noEnemiesSince = -1.0;
                }
            }
        }
        UpdateTargets(a_player, a_followers, a_enemies);
        UpdateBalance(a_player, a_followers, a_enemies);
        if (!g_saveLent) {
            UpdateStyles(a_followers);
            growth::Update(a_followers);
        }
        sff::Update(a_now, a_player, a_followers);
    }

    void RestoreStyles(const char* a_why)
    {
        // the entries stay (only the "another mod" ones matter after this): the next tick sees the followers again
        for (auto it = g_style.begin(); it != g_style.end();) {
            // (1.1.6) a load before a save's task: the original is already on, not another mod's
            if (auto* npc = RE::TESForm::LookupByID<RE::TESNPC>(it->first);
                g_saveLent && npc && it->second.set && !it->second.foreign && npc->combatStyle == it->second.orig) {
                it = g_style.erase(it);
                continue;
            }
            PutBack(it->first, it->second, a_why);
            it = it->second.foreign ? std::next(it) : g_style.erase(it);
        }
    }

    // (1.1.6) on save: the original style for the write and ours back by a task right after. Before, the entries
    // were dropped and the tick skips anyone fighting, so a save mid-fight (autosave too) cost the class style
    // until the fight ended.
    void SaveStyles()
    {
        std::vector<std::pair<RE::FormID, RE::TESCombatStyle*>> lent;
        for (auto& [id, st] : g_style) {
            auto* npc = RE::TESForm::LookupByID<RE::TESNPC>(id);
            if (npc && st.set && !st.foreign && npc->combatStyle == st.set) {
                npc->combatStyle = st.orig;
                lent.emplace_back(id, st.orig);
            }
        }
        auto*      tasks = SKSE::GetTaskInterface();
        const auto n = lent.size();
        if (lent.empty() || !tasks) {
            return;
        }
        tasks->AddTask([lent = std::move(lent)] {
            for (const auto& [id, orig] : lent) {
                auto  it = g_style.find(id);
                auto* npc = RE::TESForm::LookupByID<RE::TESNPC>(id);
                // still ours to put back: not dropped by a load meanwhile, and nobody else changed it
                if (it != g_style.end() && npc && it->second.set && !it->second.foreign && npc->combatStyle == orig) {
                    npc->combatStyle = it->second.set;
                }
            }
        });
        spdlog::info("style: {} original style(s) for the save, ours back after", n);
    }

    // (1.1.6) between the save's lend and its tasks: no style or growth change (a tick queued before the save would
    // read the lent state), and a second save in that time lends nothing
    bool BeginSave()
    {
        if (g_saveLent || !SKSE::GetTaskInterface()) {
            return false;
        }
        g_saveLent = true;
        return true;
    }

    void EndSave()
    {
        if (auto* tasks = SKSE::GetTaskInterface()) {
            tasks->AddTask([] { g_saveLent = false; });  // after the lend tasks (FIFO)
        } else {
            g_saveLent = false;
        }
    }

    bool HoldAbilities() { return g_hold; }

    void OnPlayerHit(RE::ActorHandle a_target)
    {
        g_playerHit.store(a_target.native_handle());
        g_playerHitAt.store(NowMs());
    }

    const char* Blocker() { return g_blocker; }
}
