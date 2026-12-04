#pragma once

// The order wheel: one key opens it, the mouse / right stick / arrow keys pick a slice, release or a
// second press gives the order. Drawn with Dear ImGui on the game's own D3D11 device (the per-frame
// present call, the same hook point other wheel mods use; every hook here checks it is a CALL first
// and chains the previous target, so they live together).
namespace fai::wheel
{
    void InstallRender();  // plugin load: before the renderer is created

    // labels (UTF-8, from the ESP's messages): title and the four slices (up, down, left, right =
    // attack, to me, hold, cancel orders)
    void SetLabels(const char* a_title, const char* const (&a_slices)[4]);

    // main thread (input hook / present)
    bool IsOpen();
    void Open(float a_gameSpeed);  // 0.1 .. 1.0
    void Close();                  // no order
    int  Selected();               // -1, or 0..3 (same order as the labels)
    void AimMouse(int a_dx, int a_dy);
    void AimStick(float a_x, float a_y);
    void AimDir(int a_slice);  // arrow keys
}
