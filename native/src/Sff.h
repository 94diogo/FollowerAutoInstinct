#pragma once

// (1.1.5) SLOP Follower Framework (SFF, Nexus 200253) and friendly fire.
// SFF keeps its followers as teammates (they stay in FAI's group), runs follow, potions and protection, and puts its
// own combat style on each member: FAI's stance stays off for them. SFF has no API: membership is its faction
// (SFF.esp 0x801, rank 0) and its options are read from Data/SKSE/Plugins/SFF.ini (on every load).
// Friendly fire: hits and hostile spells from the player, a follower or a summon of theirs on a follower (or on a
// summon of theirs) are undone, and a fight inside the group is stopped. While SFF's own friendly fire protection is
// on, SFF's followers are left to it (its per-follower setting); the others and the fights stay with FAI.
namespace fai::sff
{
    void ResolveForms();  // kDataLoaded
    void Install();       // kDataLoaded: the friendly fire hooks (they do nothing while the option is off)
    void ReadIni();       // on every load

    bool        Loaded();
    bool        Member(RE::Actor* a_actor);  // main thread
    bool        FriendlyFireBySff();         // SFF's own protection is on: its followers follow it
    int         EssentialMode();             // SFF [Protection] EssentialStatus (0 default, 1 essential, 2 protected, 3 mortal)

    // main thread, every tick: who is in the group, the option, fights inside the group
    void Update(double a_now, RE::PlayerCharacter* a_player, const std::vector<RE::Actor*>& a_followers);
    bool FriendlyOn();  // FAI's protection is active now
    bool Covers(RE::FormID a_id);
    // (1.2) this follower's hostile effects do not reach the player for a while (its area spell around itself)
    void ShieldPlayer(RE::FormID a_caster, double a_seconds);  // (1.2) FAI's protection is on and covers this member (not left to SFF's own)

    // test keys only (FollowerAutoInstinct.ini [Proto] TestKeys=1)
    void            DevLog(bool a_on);           // log every hit and spell the protection undoes
    void            HoldStops(double a_seconds);  // fights inside the group are left alone for a while
    RE::TESFaction* Faction();                   // SFF's follower faction (null without SFF)
}
