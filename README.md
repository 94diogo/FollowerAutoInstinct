# Follower Auto Instinct: SKSE plugin source

Source code of `FollowerAutoInstinct.dll`, the SKSE plugin of **Follower Auto Instinct** (FAI), a Skyrim Special Edition mod: each follower fights by a class (tank, warrior, archer, assassin, mage, healer, summoner, paladin, spellsword). The class gives them one ability that fires on its own, a target choice, a combat stance and a way to grow each level. On top of that: an order wheel, and a balance that makes followers share the difficulty you chose.

With Fight With Me or Paths of the Companion installed, the target choice, stance and balance step aside (with Paths, the growth too). Orders and abilities keep working.

The mod itself (installer, plugin, MCM) is on Nexus Mods. This repository holds only the DLL source, published under the GPL as its license requires.

## What is here

```text
native/
├── src/                      the plugin (C++23, CommonLibSSE-NG)
│   ├── main.cpp              SKSE entry points, messaging
│   ├── Proto.cpp/.h          combat tick, hit events, the enemies' target hook
│   ├── Abilities.cpp/.h      the class abilities
│   ├── Party.cpp/.h          orders, wheel input, target by class, stance, difficulty balance, Fight With Me / Paths detection
│   ├── Growth.cpp/.h         grow by class (health, magicka and stamina per level)
│   ├── Sff.cpp/.h            no friendly fire inside the group (damage and spell hooks), SLOP Follower Framework support
│   ├── Wheel.cpp/.h          the order wheel (Dear ImGui on the game's D3D11 device)
│   └── Mcm.cpp/.h            settings read from the plugin's globals, class detection and the FAE role, Papyrus natives
├── FAI_Native.psc            Papyrus side of the native functions
├── CMakeLists.txt, CMakePresets.json, vcpkg.json
└── licenses (GPL-3.0, third-party notices, CommonLibSSE-NG exceptions)
extern/CommonLibSSE-NG        submodule, alandtse fork, tag v16.12.0
```

## Build

Requirements: Visual Studio 2022 Build Tools (C++ workload), CMake 3.21+, Ninja and vcpkg with `VCPKG_ROOT` set.

```powershell
git clone --recurse-submodules https://github.com/94diogo/FollowerAutoInstinct
cd FollowerAutoInstinct\native
cmake --preset release
cmake --build build/release
```

Run it from a "x64 Native Tools" / VS developer shell. The DLL lands in `native\build\release\FollowerAutoInstinct.dll`. Tested only on AE 1.6.1170; untested on SE 1.5.97 and other versions, so it may not work there.

The DLL does nothing without `FollowerAutoInstinct.esp` from the Nexus download.

## License

GPL-3.0-or-later (`LICENSE`), because the plugin links CommonLibSSE-NG. Third-party notices (spdlog, fmt, Dear ImGui and others) are in `native/FollowerAutoInstinct-THIRD-PARTY.txt`.

Author: SirTanejo.
