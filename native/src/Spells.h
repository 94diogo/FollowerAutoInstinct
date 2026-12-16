#pragma once

// (1.2) The group's own attack spells, as the engine's combat AI picks them. The AI scores every entry of a
// follower's combat inventory about once a second and takes the best, with no chance in it, so a follower
// casts the same spell all fight long. Here, on the score of a follower's attack spells only (heals, wards,
// buffs, summons and weapons keep the engine's figure): each spell's score times a draw held a few seconds,
// times a penalty for the last spells cast.
// Credits: engine notes from Follower Tactics (Whocares66-Dev, GPL-3).
namespace fai::spells
{
    void ResolveForms();  // kDataLoaded
    void Install();       // kDataLoaded: the score hooks and the cast sink
    void Reset();         // on load: forget every follower's draws and casts

    // main thread, from the tick: the option and who is in the group
    void Update(const std::vector<RE::Actor*>& a_followers);

    // (1.2) main thread, from the tick: a follower's own area spell around itself (Fire Storm and the like) is cast
    // by FAI with the real cast (the engine's AI never picks them): enemies in the ring, the player and every ally
    // FAI's friendly fire does not cover out of it. Only while that protection is on.
    void Area(double a_now, const std::vector<RE::Actor*>& a_followers, const std::vector<RE::Actor*>& a_allies,
        const std::vector<RE::Actor*>& a_enemies);
}
