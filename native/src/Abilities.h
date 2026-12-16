#pragma once

// The real class abilities (HABILIDADES.md): automatic triggers, cooldowns, durations and costs from
// the MCM. Runs from the 0.3 s tick on the main thread. State is memory only: cooldowns start over on
// every load; the timed effects themselves are spells of the ESP, kept and saved by the engine.
namespace fai::abilities
{
    void ResolveForms();  // kDataLoaded
    void Update();        // main thread, from the tick, only while the game is not paused
    bool IsCarrier(RE::FormID a_spell);  // (1.2) one of the real-cast carriers (no school training)
    void Reset();         // on load: forget every cooldown and running ability (nothing is dispelled)

    // hit sink side: any thread
    bool WantsHit(RE::FormID a_attacker);
    // main thread
    void OnWeaponHit(RE::ActorHandle a_attacker, RE::ActorHandle a_target, bool a_melee);
}
