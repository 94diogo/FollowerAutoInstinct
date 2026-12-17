#pragma once

#include <functional>

namespace fai::realcast
{
    // (1.2) A real cast from a follower's left hand: the spell lent to the hand, the hand's caster asked to
    // begin, released at Ready, then the hand given back. The animation, the sound and the game's cast event are
    // the engine's. a_onEnd runs on the main thread once the run is over: fired = the spell left the hand
    // (false: a step did not come in time; the caller decides whether the effect still happens).
    // Returns false when the run cannot start (one already in flight for this follower, no caster).
    // a_check (optional) is asked right before the release; false calls the cast off
    bool Start(RE::Actor* a_actor, RE::SpellItem* a_spell, RE::Actor* a_target, std::function<void(bool)> a_onEnd,
        std::function<bool()> a_check = {});

    bool Busy(const RE::Actor* a_actor);

    // (1.2.2) bleeding out, knocked down or in ragdoll: no real cast starts (the caller waits instead of applying)
    bool IsDown(RE::Actor* a_actor);

    // the combat AI's score of every item the attack-spell hooks do not cover, held at 0 for a follower whose
    // real cast is in flight: the AI must not take the hand back mid-cast (Spells.cpp holds the rest)
    void InstallHold();

    // the tick (main thread): each run a step further
    void Tick(double a_now);

    // the cast event sink: the spell has left a hand of this actor
    void OnCastEvent(RE::Actor* a_actor, RE::FormID a_spell);

    // save: every run ended now and the hands given back; load: forget them
    void EndAll(const char* a_why);
    void Reset();
}
