#pragma once

// (1.2) Skills grow with use. The game never raises a follower's skills by practice, so here, after a fight that
// counts (an enemy of at least half the follower's level, or 20 s or more), each skill trains by what the
// follower really did in it (1.2.1): weapon hits landed (one-handed, two-handed, bow; bound weapons too), blows
// blocked and shield bashes (Block), weapon blows taken (the body armor worn), sneak attacks (Sneak, and at
// least one for an Assassin) and each spell cast (its school). At most 5 uses of a skill a fight and one point
// at a time. A point costs more as the skill rises (1 + level^2 / 400 uses: about
// 2 at 20, 7 at 50, 21 at 90), times the MCM speed, and a skill stops at 15 + 2 x the follower's level (100
// at most). The point is a permanent modifier of the actor value (the game's own recalculation of a follower's
// skills keeps it); the points given and the uses toward the next one are kept in the SKSE co-save.
// Off with the FAE installed (it does the same, and two would raise a skill twice) and with Paths of the
// Companion (its own progression).
namespace fai::skills
{
    void ResolveForms();  // kDataLoaded
    void Reset();         // on load: forget the fights (the uses toward the next point stay)

    // main thread, from the tick: who fights, who is worthy, and the uses when a fight ends
    void Update(double a_now, const std::vector<RE::Actor*>& a_followers);  // a_now: the tick clock (no pause)

    // any thread (the cast event): a group member in a fight cast this spell
    void OnCast(RE::Actor* a_actor, RE::FormID a_spell);

    // any thread (the hit event): a blow dealt or taken between actors (not the player, not two followers); counts for a
    // follower in a fight, or just before one (the opening blow)
    void OnHit(RE::TESObjectREFR* a_cause, RE::TESObjectREFR* a_target, RE::FormID a_source, bool a_blocked, bool a_bash, bool a_sneak);

    bool On();          // the option, and no FAE or Paths of the Companion
    bool FaeHasIt();    // the FAE is installed: it raises the skills (the MCM says so)

    // the MCM sheet, in the game's skill order (18): the names in the game's language, and per skill the level
    // (base + the FAI's points) and the value now (with spells, gear and other changes)
    std::vector<std::string>  Names();
    std::vector<std::int32_t> Sheet(RE::Actor* a_actor);

    // SKSE co-save
    void Save(SKSE::SerializationInterface* a_intfc);
    void Load(SKSE::SerializationInterface* a_intfc, std::uint32_t a_version, std::uint32_t a_length);
    void Revert();
}
