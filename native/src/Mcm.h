#pragma once

// MCM side of the FAI: the options (Globals of FollowerAutoInstinct.esp, written by FAI_MCM.psc),
// the class of each follower (the FAE's role, else picked by hand = rank in FAI_ClassFaction, else detected),
// the ability lines (FAI_Say* topics, said through FAI_Native.Say) and the Papyrus natives.
namespace fai::mcm
{
    inline constexpr const char* kVersion = "1.1.3";  // log and MCM

    // class order everywhere: the FAE's
    enum Class : int
    {
        kTank, kWarrior, kArcher, kAssassin, kMage, kHealer, kSummoner, kPaladin, kSpellsword, kClassCount
    };
    // line topics: one per class, then the Healer's revive
    constexpr int kLineRevive = 9;

    void ResolveForms();                 // kDataLoaded
    bool RegisterNatives(RE::BSScript::IVirtualMachine* a_vm);

    // options; a missing Global (plugin not active) gives the default
    bool  Enabled();
    bool  Notices();
    bool  Lines();
    float Shake();     // 0-100
    bool  LowFlash();
    bool  ClassOn(int a_class);
    float Cooldown(int a_class);
    float Duration(int a_class);
    float Cost(int a_class);
    float ReviveCooldown();

    int DetectClass(RE::Actor* a_actor);  // from skills, the FAE's rules
    int FaeRole(RE::Actor* a_actor);      // the role the FAE gives it (FAE_Role0..8 faction), else -1
    int ClassOf(RE::Actor* a_actor);      // the FAE's role, else picked by hand, else detected
    int ClassNow(RE::Actor* a_actor);     // ClassOf, worked out once per tick (main thread, tick code only)
    void NewTick();                       // forgets the ClassNow answers (start of each tick)

    // FAE 2.14.3+: an Archer out of ammo. The FAE sets the rank of her role faction: 0 bow, 1 the kit's sword
    // drawn (fights in melee), 2 no ammo and no sword (falls back). 0 when the FAE doesn't say (or older FAE).
    enum ArcherPlanRank { kPlanBow = 0, kPlanSword = 1, kPlanFallBack = 2 };
    int ArcherPlan(RE::Actor* a_actor);

    bool FaeInstalled();  // FollowerAutoEquip.esp loaded (its role factions found)

    // A follower of the group: a living teammate of its own (not summoned, raised or commanded), enabled, and not
    // a temporary copy made at runtime (a raised corpse from a perk or a spell) unless it was recruited.
    bool IsGroupMember(RE::Actor* a_actor);

    // Main thread. Says the line if Lines() is on and no ability line played in the group in the
    // last 2 s. Returns whether it was said.
    bool SayLine(RE::Actor* a_actor, int a_line);
    void ResetLines();  // on load
}
