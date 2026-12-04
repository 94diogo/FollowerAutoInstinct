#include "PCH.h"

#include "Wheel.h"

#include <Windows.h>
#include <d3d11.h>
#include <dxgi.h>

#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>

#include <atomic>
#include <cmath>
#include <string>

namespace fai::wheel
{
    namespace
    {
        // ---------------------------------------------------------------- state (main thread)
        std::atomic<bool> g_ready{ false };  // ImGui set up on the game's device
        bool              g_open = false;
        float             g_openT = 0.0F;   // 0..1 open animation (real time)
        float             g_hoverT[4] = {};  // 0..1 per slice highlight
        int               g_sel = -1;
        float             g_cx = 0.0F, g_cy = 0.0F;  // cursor, wheel units (radius 1), y down
        float             g_speedSet = 1.0F;          // the multiplier we wrote, 1 = none

        std::string g_title = "Ordens";
        std::string g_labels[4] = { "Atacar!", "Para mim!", "Segurar habilidades", "Cancelar ordens" };

        // slice centers on screen: up, down, left, right (angle in radians, screen y down)
        constexpr float kPi = 3.14159265F;
        constexpr float kAngle[4] = { -kPi / 2.0F, kPi / 2.0F, kPi, 0.0F };

        void UpdateSel()
        {
            const float len = std::sqrt(g_cx * g_cx + g_cy * g_cy);
            if (len < 0.35F) {
                return;  // keep the last pick (the stick springs back to the center)
            }
            if (std::abs(g_cy) >= std::abs(g_cx)) {
                g_sel = g_cy < 0.0F ? 0 : 1;
            } else {
                g_sel = g_cx < 0.0F ? 2 : 3;
            }
        }

        void SetSpeed(float a_mult)
        {
            auto* t = RE::BSTimer::GetSingleton();
            if (!t) {
                return;
            }
            if (a_mult < 0.999F) {
                if (std::abs(RE::BSTimer::QGlobalTimeMultiplier() - 1.0F) < 0.001F) {  // someone else's slow-mo wins
                    t->SetGlobalTimeMultiplier(a_mult, true);
                    g_speedSet = a_mult;
                }
            } else if (g_speedSet < 0.999F) {
                // ours if the current or the target value is still what we set (the change may ease)
                if (std::abs(RE::BSTimer::QGlobalTimeMultiplier() - g_speedSet) < 0.001F ||
                    std::abs(RE::BSTimer::QGlobalTimeMultiplierTarget() - g_speedSet) < 0.001F) {
                    t->SetGlobalTimeMultiplier(1.0F, true);
                }
                g_speedSet = 1.0F;
            }
        }

        // ---------------------------------------------------------------- drawing
        ImU32 Col(int r, int g, int b, float a) { return IM_COL32(r, g, b, static_cast<int>(std::clamp(a, 0.0F, 1.0F) * 255.0F)); }

        float EaseOut(float t) { return 1.0F - (1.0F - t) * (1.0F - t) * (1.0F - t); }

        // a ring segment as thin quads (no concave fill needed)
        void Segment(ImDrawList* dl, ImVec2 c, float r0, float r1, float a0, float a1, ImU32 col)
        {
            const int n = 18;
            for (int i = 0; i < n; ++i) {
                const float t0 = a0 + (a1 - a0) * static_cast<float>(i) / n;
                const float t1 = a0 + (a1 - a0) * static_cast<float>(i + 1) / n;
                const ImVec2 p0{ c.x + std::cos(t0) * r0, c.y + std::sin(t0) * r0 };
                const ImVec2 p1{ c.x + std::cos(t0) * r1, c.y + std::sin(t0) * r1 };
                const ImVec2 p2{ c.x + std::cos(t1) * r1, c.y + std::sin(t1) * r1 };
                const ImVec2 p3{ c.x + std::cos(t1) * r0, c.y + std::sin(t1) * r0 };
                dl->AddQuadFilled(p0, p1, p2, p3, col);
            }
        }

        void Arc(ImDrawList* dl, ImVec2 c, float r, float a0, float a1, ImU32 col, float th)
        {
            dl->PathClear();
            dl->PathArcTo(c, r, a0, a1, 24);
            dl->PathStroke(col, 0, th);
        }

        // a_maxW: the text shrinks to fit (side slices are narrow at the label's radius)
        void Text(ImDrawList* dl, ImVec2 at, const std::string& s, ImU32 col, float scale, float a_maxW = FLT_MAX)
        {
            ImFont* f = ImGui::GetFont();
            float   size = ImGui::GetFontSize() * scale;
            ImVec2  ts = f->CalcTextSizeA(size, FLT_MAX, 0.0F, s.c_str());
            if (ts.x > a_maxW && ts.x > 0.0F) {
                size *= a_maxW / ts.x;
                ts = f->CalcTextSizeA(size, FLT_MAX, 0.0F, s.c_str());
            }
            const ImVec2 p{ at.x - ts.x * 0.5F, at.y - ts.y * 0.5F };
            dl->AddText(f, size, ImVec2{ p.x + 1.5F, p.y + 1.5F }, Col(0, 0, 0, ((col >> IM_COL32_A_SHIFT) & 0xFF) / 255.0F * 0.8F), s.c_str());
            dl->AddText(f, size, p, col, s.c_str());
        }

        void Draw(float dt)
        {
            g_openT = std::clamp(g_openT + (g_open ? dt / 0.16F : -dt / 0.12F), 0.0F, 1.0F);
            for (int i = 0; i < 4; ++i) {
                g_hoverT[i] = std::clamp(g_hoverT[i] + (i == g_sel && g_open ? dt / 0.10F : -dt / 0.14F), 0.0F, 1.0F);
            }
            if (g_openT <= 0.0F) {
                return;
            }
            const ImVec2 ds = ImGui::GetIO().DisplaySize;
            const ImVec2 c{ ds.x * 0.5F, ds.y * 0.5F };
            const float  e = EaseOut(g_openT);
            const float  alpha = e;
            const float  R = std::min(ds.x, ds.y) * 0.19F * (0.86F + 0.14F * e);  // grows from its center
            const float  r = R * 0.40F;
            const float  gap = 0.035F;
            auto*        dl = ImGui::GetForegroundDrawList();

            // soft shade behind (focus on the wheel), then the disk
            dl->AddCircleFilled(c, R * 1.22F, Col(8, 7, 6, 0.28F * alpha), 64);
            dl->AddCircleFilled(c, R * 1.04F, Col(14, 12, 10, 0.55F * alpha), 64);

            for (int i = 0; i < 4; ++i) {
                const float h = EaseOut(g_hoverT[i]);
                const float a0 = kAngle[i] - kPi / 4.0F + gap;
                const float a1 = kAngle[i] + kPi / 4.0F - gap;
                const float push = R * 0.05F * h;  // the picked slice steps out
                const ImVec2 cc{ c.x + std::cos(kAngle[i]) * push, c.y + std::sin(kAngle[i]) * push };
                // body: dark stone, warm ember when picked
                const int rr = static_cast<int>(38 + (150 - 38) * h);
                const int gg = static_cast<int>(34 + (86 - 34) * h);
                const int bb = static_cast<int>(30 + (40 - 30) * h);
                Segment(dl, cc, r, R, a0, a1, Col(rr, gg, bb, (0.62F + 0.20F * h) * alpha));
                // edges in bone
                Arc(dl, cc, R, a0, a1, Col(226, 214, 186, (0.30F + 0.55F * h) * alpha), 1.5F + 1.5F * h);
                Arc(dl, cc, r, a0, a1, Col(226, 214, 186, 0.18F * alpha), 1.0F);
                // label
                const float lr = (r + R) * 0.5F;
                const ImVec2 lp{ cc.x + std::cos(kAngle[i]) * lr, cc.y + std::sin(kAngle[i]) * lr };
                Text(dl, lp, g_labels[i], Col(236, 226, 200, (0.78F + 0.22F * h) * alpha), 1.0F + 0.08F * h, i >= 2 ? (R - r) * 0.9F : R * 1.1F);
            }

            // center: the picked order, else the title
            dl->AddCircleFilled(c, r * 0.86F, Col(10, 9, 8, 0.70F * alpha), 48);
            dl->AddCircle(c, r * 0.86F, Col(226, 214, 186, 0.25F * alpha), 48, 1.0F);
            if (g_sel >= 0 && g_open) {
                Text(dl, c, g_labels[g_sel], Col(244, 200, 120, alpha), 0.92F, r * 1.6F);
            } else {
                Text(dl, c, g_title, Col(226, 214, 186, 0.85F * alpha), 0.85F, r * 1.6F);
            }
            // where the cursor points (small, secondary)
            const float len = std::sqrt(g_cx * g_cx + g_cy * g_cy);
            if (g_open && len > 0.05F) {
                const float k = std::min(len, 1.0F) * r * 0.62F / len;
                dl->AddCircleFilled(ImVec2{ c.x + g_cx * k, c.y + g_cy * k }, 3.5F, Col(244, 200, 120, 0.9F * alpha), 12);
            }
        }

        // any menu that pauses or shows a cursor (dialogue, console, inventory...) closes the wheel
        bool MenuOpen()
        {
            auto* ui = RE::UI::GetSingleton();
            if (!ui) {
                return true;
            }
            if (ui->GameIsPaused()) {
                return true;
            }
            for (auto& m : ui->menuStack) {
                // kUpdateUsesCursor: dialogue/crafting drop kUsesCursor on a gamepad, still close the wheel
                if (m && (m->PausesGame() || m->UsesCursor() ||
                             m->menuFlags.any(RE::UI_MENU_FLAGS::kUpdateUsesCursor))) {
                    return true;
                }
            }
            return false;
        }

        // ---------------------------------------------------------------- hooks
        ID3D11Device*        g_device = nullptr;
        ID3D11DeviceContext* g_context = nullptr;
        IDXGISwapChain*      g_swap = nullptr;

        void SetupImGui()
        {
            auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
            if (!renderer) {
                spdlog::warn("wheel: no renderer, the wheel stays off");
                return;
            }
            auto& data = renderer->GetRuntimeData();
            auto* swap = reinterpret_cast<IDXGISwapChain*>(data.renderWindows[0].swapChain);
            g_device = reinterpret_cast<ID3D11Device*>(data.forwarder);
            g_context = reinterpret_cast<ID3D11DeviceContext*>(data.context);
            if (!swap || !g_device || !g_context) {
                spdlog::warn("wheel: no swap chain/device, the wheel stays off");
                return;
            }
            DXGI_SWAP_CHAIN_DESC sd{};
            g_swap = swap;
            if (FAILED(swap->GetDesc(&sd))) {
                spdlog::warn("wheel: swap chain desc failed, the wheel stays off");
                return;
            }
            IMGUI_CHECKVERSION();
            ImGui::CreateContext();
            auto& io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.LogFilename = nullptr;
            io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange | ImGuiConfigFlags_NoMouse;
            io.MouseDrawCursor = false;
            if (!ImGui_ImplWin32_Init(sd.OutputWindow) || !ImGui_ImplDX11_Init(g_device, g_context)) {
                spdlog::warn("wheel: ImGui init failed, the wheel stays off");
                return;
            }
            RECT rc{};
            GetClientRect(sd.OutputWindow, &rc);
            const float h = static_cast<float>(std::max<LONG>(rc.bottom - rc.top, 720));
            const float size = std::round(h * 0.024F);
            ImFont* font = nullptr;
            char    win[MAX_PATH]{};
            if (GetWindowsDirectoryA(win, MAX_PATH)) {
                for (const char* name : { "\\Fonts\\seguisb.ttf", "\\Fonts\\segoeuib.ttf", "\\Fonts\\segoeui.ttf" }) {
                    const std::string path = std::string(win) + name;
                    if (GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
                        font = io.Fonts->AddFontFromFileTTF(path.c_str(), size, nullptr, io.Fonts->GetGlyphRangesDefault());
                        if (font) {
                            break;
                        }
                    }
                }
            }
            if (!font) {
                ImFontConfig cfg;
                cfg.SizePixels = size;
                io.Fonts->AddFontDefault(&cfg);
            }
            g_ready.store(true);
            spdlog::info("wheel: ready ({}x{}, font {:.0f} px{})", rc.right - rc.left, rc.bottom - rc.top, size, font ? "" : ", default");
        }

        struct D3DInitHook
        {
            static void thunk()
            {
                func();
                SetupImGui();
            }
            static inline REL::Relocation<decltype(thunk)> func;
        };

        struct PresentHook
        {
            static void thunk(std::uint32_t a_p1)
            {
                func(a_p1);
                if (!g_ready.load() || (!g_open && g_openT <= 0.0F)) {
                    return;
                }
                // a menu or a pause closes the wheel (no order)
                if (g_open && MenuOpen()) {
                    Close();
                }
                ImGui_ImplDX11_NewFrame();
                ImGui_ImplWin32_NewFrame();
                // the back buffer, not the window (resolution scaling / upscalers can make them differ)
                if (DXGI_SWAP_CHAIN_DESC sd{}; g_swap && SUCCEEDED(g_swap->GetDesc(&sd)) && sd.BufferDesc.Width && sd.BufferDesc.Height) {
                    ImGui::GetIO().DisplaySize = ImVec2{ static_cast<float>(sd.BufferDesc.Width), static_cast<float>(sd.BufferDesc.Height) };
                }
                ImGui::NewFrame();
                Draw(std::min(ImGui::GetIO().DeltaTime, 0.05F));
                ImGui::EndFrame();
                ImGui::Render();
                ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
            }
            static inline REL::Relocation<decltype(thunk)> func;
        };

        bool IsCall(REL::Relocation<std::uintptr_t>& a_site, const char* a_name)
        {
            const auto op = *reinterpret_cast<const std::uint8_t*>(a_site.address());
            if (op != 0xE8) {
                spdlog::warn("wheel: {} site byte {:02X}, not a CALL: the wheel stays off", a_name, op);
                return false;
            }
            return true;
        }
    }

    void InstallRender()
    {
        REL::Relocation<std::uintptr_t> init{ RELOCATION_ID(75595, 77226), REL::Relocate(0x9, 0x275) };
        REL::Relocation<std::uintptr_t> present{ RELOCATION_ID(75461, 77246), 0x9 };
        // both or none: an init without the present would open an invisible wheel
        if (IsCall(init, "d3d init") && IsCall(present, "present")) {
            auto& t = SKSE::GetTrampoline();
            D3DInitHook::func = t.write_call<5>(init.address(), D3DInitHook::thunk);
            PresentHook::func = t.write_call<5>(present.address(), PresentHook::thunk);
            spdlog::info("wheel: render hooks installed");
        }
    }

    void SetLabels(const char* a_title, const char* const (&a_slices)[4])
    {
        if (a_title && *a_title) {
            g_title = a_title;
        }
        for (int i = 0; i < 4; ++i) {
            if (a_slices[i] && *a_slices[i]) {
                g_labels[i] = a_slices[i];
            }
        }
    }

    bool IsOpen() { return g_open; }

    void Open(float a_gameSpeed)
    {
        if (!g_ready.load() || g_open) {
            return;
        }
        g_open = true;
        g_sel = -1;
        g_cx = g_cy = 0.0F;
        SetSpeed(std::clamp(a_gameSpeed, 0.1F, 1.0F));
    }

    void Close()
    {
        if (!g_open) {
            return;
        }
        g_open = false;
        SetSpeed(1.0F);
    }

    int Selected() { return g_open ? g_sel : -1; }

    void AimMouse(int a_dx, int a_dy)
    {
        g_cx += a_dx / 140.0F;
        g_cy += a_dy / 140.0F;
        const float len = std::sqrt(g_cx * g_cx + g_cy * g_cy);
        if (len > 1.0F) {  // a circle, not a square: turning to another slice is a short move
            g_cx /= len;
            g_cy /= len;
        }
        UpdateSel();
    }

    void AimStick(float a_x, float a_y)
    {
        g_cx = a_x;
        g_cy = -a_y;  // stick up is +y, screen up is -y
        UpdateSel();
    }

    void AimDir(int a_slice)
    {
        static constexpr float kX[4] = { 0.0F, 0.0F, -1.0F, 1.0F };
        static constexpr float kY[4] = { -1.0F, 1.0F, 0.0F, 0.0F };
        if (a_slice >= 0 && a_slice < 4) {
            g_cx = kX[a_slice];
            g_cy = kY[a_slice];
            UpdateSel();
        }
    }
}
