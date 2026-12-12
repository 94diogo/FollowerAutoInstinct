#pragma once

// (1.1.4) Growth by class. A level-scaled follower with auto-calculated stats gains 10 health/magicka/stamina
// points per level above 1 (iAVDhmsLevelUp), split by its class's weights (CLAS). Each FAI class has its own
// weights (MCM, 6 in total) and the follower gets the difference between the two splits, through constant
// abilities of FollowerAutoInstinct.esp in powers of 2. Same total; removing the mod removes the abilities.
namespace fai::growth
{
    void ResolveForms();  // kDataLoaded
    void Reset();         // on load: the applied amounts are read again from the abilities

    // main thread, from party::Update: puts each follower's difference on, out of combat
    void Update(const std::vector<RE::Actor*>& a_followers);

    // (1.1.6) kSaveGame: the abilities off for the write, back on by the next tick (kept by the few down, away or badly hurt)
    void BeforeSave();

    // MCM preview for a class with the given weights: pairs of strings (label, value), one pair per
    // follower of that class ("Lydia (30)", "438 / 50 / 147"); with none, the gain at the player's level.
    std::vector<std::string> Preview(int a_class, int a_health, int a_magicka, int a_stamina);
}
