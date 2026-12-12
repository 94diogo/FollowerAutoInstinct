#pragma once

// The group layer (DESIGN-ALVO-ORDENS-EQUILIBRIO.md): each follower's target picked by its class,
// the player's group orders (keyboard and controller, keys from the MCM) and the group balance
// (a perk on the followers whose step Globals the DLL keeps up to date). Memory only, like the rest.
namespace fai::party
{
    void ResolveForms();  // kDataLoaded
    void InstallInput();  // kDataLoaded: the input hook (falls back to a plain sink)
    void Reset();         // on load

    // main thread, from abilities::Update (only while the game runs)
    void Update(double a_now, RE::PlayerCharacter* a_player, const std::vector<RE::Actor*>& a_followers,
        const std::vector<RE::Actor*>& a_enemies);
    bool HoldAbilities();  // order "hold": no class abilities until the fight is over

    // main thread: every follower's own combat style back (on load)
    void RestoreStyles(const char* a_why);
    bool BeginSave();   // (1.1.6) kSaveGame: false while a lend from another save is still out
    void EndSave();     // queues the end after the lend tasks
    void SaveStyles();  // (1.1.6) kSaveGame: the original for the write, ours back right after

    // any thread
    void OnPlayerHit(RE::ActorHandle a_target);

    // "" or the mod that already scales and targets (Fight With Me): FAI's balance and targets stay off
    const char* Blocker();
}
