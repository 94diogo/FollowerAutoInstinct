#pragma once

// Prototype of the three FAI risks (BASE-DLL.md) and the shared core:
//   1. switching an enemy's combat target (the target hook; used by the Taunt and the Assassin),
//   2. a follower casting a spell through CastSpellImmediate,
//   3. the 0.3 s tick: own thread paces, one AddTask per step (runs abilities::Update).
// The test keys (F6-F11) only work with TestKeys=1 in FollowerAutoInstinct.ini. Nothing is saved.
namespace fai::proto
{
    void OnDataLoaded();
    void OnPreLoad();
    void OnGameLoaded();

    // for the abilities (main thread)
    bool HookReady();
    void Redirect(RE::ActorHandle a_enemy, RE::ActorHandle a_to);    // the enemy's target choice becomes a_to
    void Unredirect(RE::ActorHandle a_enemy, RE::ActorHandle a_to);  // only if it still points to a_to
    bool FightsWith(RE::Actor* a_enemy, RE::ActorHandle a_who);      // a_who is among the enemy's combat targets
    void RefreshRedirects();                                         // each tick: re-checks the redirects against the combat groups
    void StopShader(RE::ActorHandle a_actor, RE::TESEffectShader* a_shader);
}
