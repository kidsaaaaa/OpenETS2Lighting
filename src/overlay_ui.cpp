#include "overlay_ui.h"
#include "logger.h"
#include "../third_party/minhook/include/MinHook.h"
#include "../third_party/imgui/imgui.h"
#include "../third_party/imgui/backends/imgui_impl_win32.h"
#include "../third_party/imgui/backends/imgui_impl_dx11.h"
#include <algorithm>
#include <cstring>
#include <cstdio>

extern IMGUI_IMPL_API ImGuiKey ImGui_ImplWin32_KeyEventToImGuiKey(WPARAM wParam, LPARAM lParam);

namespace ol {

namespace {
using PFN_SetCursorPos = BOOL(WINAPI*)(int, int);
using PFN_ClipCursor = BOOL(WINAPI*)(const RECT*);
using PFN_ShowCursor = int(WINAPI*)(BOOL);
using PFN_GetRawInputData = UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
using PFN_PeekMessageW = BOOL(WINAPI*)(LPMSG, HWND, UINT, UINT, UINT);

PFN_SetCursorPos oSetCursorPos = nullptr;
PFN_ClipCursor oClipCursor = nullptr;
PFN_ShowCursor oShowCursor = nullptr;
PFN_GetRawInputData oGetRawInputData = nullptr;
PFN_PeekMessageW oPeekMessageW = nullptr;

void* pSetCursorPosTarget = nullptr;
void* pClipCursorTarget = nullptr;
void* pShowCursorTarget = nullptr;
void* pGetRawInputDataTarget = nullptr;
void* pPeekMessageWTarget = nullptr;

bool IsToggleMenuKey(WPARAM wParam, bool jrdevoCoop, int customKey) {
    // V22.5: Always support Home/F11 + honor user's configured cfg.toggleMenuKey (yielding VK_INSERT when JRDevo is active)
    if (wParam == VK_HOME || wParam == VK_F11) return true;
    if (customKey > 0 && (WPARAM)customKey == wParam && !(jrdevoCoop && wParam == VK_INSERT)) return true;
    return (!jrdevoCoop && wParam == VK_INSERT);
}

bool IsMouseOrKeyBlockMsg(UINT msg, WPARAM wParam) {
    switch (msg) {
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MBUTTONDBLCLK:
    case WM_XBUTTONDOWN: case WM_XBUTTONUP: case WM_XBUTTONDBLCLK:
    case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
    case WM_KEYDOWN: case WM_KEYUP:
    case WM_CHAR:
        return true;
    case WM_SYSKEYDOWN: case WM_SYSKEYUP:
        // NEVER block Alt+F4 or Alt+Tab!
        return (wParam != VK_F4 && wParam != VK_TAB);
    default:
        return false;
    }
}

bool ShouldQueueForImGui(UINT msg, WPARAM wParam, bool jrdevoCoop, int customKey) {
    // Mouse position & left/right/middle buttons are driven cleanly on the render thread via
    // GetCursorPos + GetAsyncKeyState (single source of truth -> ZERO SetCapture / double-click / reopen lockups!).
    // Queue ONLY wheel scroll and keyboard/text events (and NEVER queue menu toggle keys!).
    switch (msg) {
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
    case WM_CHAR:
        return true;
    case WM_KEYDOWN:
    case WM_KEYUP:
        return !IsToggleMenuKey(wParam, jrdevoCoop, customKey);
    default:
        return false;
    }
}

bool IsGameWindowFocused(HWND gameHwnd) {
    if (!gameHwnd) return false;
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    if (fg == gameHwnd) return true;
    DWORD pidGame = 0, pidFg = 0;
    GetWindowThreadProcessId(gameHwnd, &pidGame);
    GetWindowThreadProcessId(fg, &pidFg);
    return (pidGame != 0 && pidGame == pidFg);
}
} // namespace

OverlayUI* OverlayUI::s_instance = nullptr;

bool OverlayUI::Init(HWND hwnd, ID3D11Device* device, ID3D11DeviceContext* ctx, const std::wstring& dllDir) {
    if (m_initialized || !hwnd || !device || !ctx) return m_initialized;
    m_hwnd = hwnd;
    m_dllDir = dllDir;
    s_instance = this;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    // Keep pure mouse control (avoids stray keyboard-nav focus traps when toggling menu!)
    io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableKeyboard;
    io.MouseDrawCursor = false;

    // Load native Windows Simplified Chinese font (Dear ImGui 1.92+ dynamic glyph atlas)
    {
        const char* fontCandidates[] = {
            "C:\\Windows\\Fonts\\msyh.ttc",
            "C:\\Windows\\Fonts\\Deng.ttf",
            "C:\\Windows\\Fonts\\simhei.ttf",
            "C:\\Windows\\Fonts\\simsun.ttc"
        };
        bool fontLoaded = false;
        for (const char* fpath : fontCandidates) {
            if (GetFileAttributesA(fpath) != INVALID_FILE_ATTRIBUTES) {
                ImFontConfig fcfg;
                fcfg.OversampleH = 2;
                fcfg.OversampleV = 1;
                if (io.Fonts->AddFontFromFileTTF(fpath, 18.0f, &fcfg)) {
                    Logger::Info("OverlayUI: Loaded Chinese UI font: %s", fpath);
                    fontLoaded = true;
                    break;
                }
            }
        }
        if (!fontLoaded) {
            Logger::Warn("OverlayUI: No Windows Chinese font found, falling back to default font.");
        }
    }

    // Modern dark automotive-style theme
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 8.0f;
    style.FrameRounding = 4.0f;
    style.GrabRounding = 4.0f;
    style.TabRounding = 5.0f;
    style.WindowBorderSize = 1.0f;
    style.Colors[ImGuiCol_WindowBg] = ImVec4(0.07f, 0.08f, 0.11f, 0.90f);
    style.Colors[ImGuiCol_TitleBgActive] = ImVec4(0.14f, 0.30f, 0.48f, 1.0f);
    style.Colors[ImGuiCol_Header] = ImVec4(0.18f, 0.36f, 0.56f, 0.85f);
    style.Colors[ImGuiCol_SliderGrab] = ImVec4(0.28f, 0.62f, 0.92f, 1.0f);
    style.Colors[ImGuiCol_Button] = ImVec4(0.18f, 0.36f, 0.56f, 0.85f);
    style.Colors[ImGuiCol_ButtonHovered] = ImVec4(0.26f, 0.50f, 0.76f, 1.0f);

    if (!ImGui_ImplWin32_Init(hwnd)) {
        Logger::Error("OverlayUI: ImGui_ImplWin32_Init failed.");
        ImGui::DestroyContext();
        s_instance = nullptr;
        return false;
    }
    if (!ImGui_ImplDX11_Init(device, ctx)) {
        Logger::Error("OverlayUI: ImGui_ImplDX11_Init failed.");
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        s_instance = nullptr;
        return false;
    }

    m_origWndProc = (WNDPROC)SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)HookedWndProc);
    InstallInputHooks();

    m_initialized = true;
    Logger::Info("OverlayUI initialized (HWND=%p). Press INSERT or HOME to toggle menu & mouse mode.", hwnd);
    return true;
}

void OverlayUI::Shutdown() {
    if (!m_initialized) return;
    if (m_visible.load()) {
        m_visible.store(false);
        ApplyCursorStateOnWindowThread(false);
    }
    RemoveInputHooks();
    if (m_hwnd && m_origWndProc) {
        SetWindowLongPtrW(m_hwnd, GWLP_WNDPROC, (LONG_PTR)m_origWndProc);
        m_origWndProc = nullptr;
    }
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    m_initialized = false;
    s_instance = nullptr;
}

void OverlayUI::InstallInputHooks() {
    if (m_inputHooksInstalled) return;
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    if (!u32) return;

    auto hookFn = [](HMODULE mod, const char* name, void* detour, void** orig, void** targetOut) -> bool {
        void* fn = (void*)GetProcAddress(mod, name);
        if (!fn) return false;
        if (MH_CreateHook(fn, detour, orig) == MH_OK) {
            MH_EnableHook(fn);
            *targetOut = fn;
            return true;
        }
        return false;
    };

    bool h1 = hookFn(u32, "SetCursorPos",    (void*)&hkSetCursorPos,    (void**)&oSetCursorPos,    &pSetCursorPosTarget);
    bool h2 = hookFn(u32, "ClipCursor",      (void*)&hkClipCursor,      (void**)&oClipCursor,      &pClipCursorTarget);
    bool h3 = hookFn(u32, "ShowCursor",      (void*)&hkShowCursor,      (void**)&oShowCursor,      &pShowCursorTarget);
    bool h4 = hookFn(u32, "GetRawInputData", (void*)&hkGetRawInputData, (void**)&oGetRawInputData, &pGetRawInputDataTarget);
    bool h5 = hookFn(u32, "PeekMessageW",    (void*)&hkPeekMessageW,    (void**)&oPeekMessageW,    &pPeekMessageWTarget);

    m_inputHooksInstalled = true;
    Logger::Info("OverlayUI input hooks: SetCursorPos=%d ClipCursor=%d ShowCursor=%d RawInput=%d PeekMessageW=%d",
                 h1 ? 1 : 0, h2 ? 1 : 0, h3 ? 1 : 0, h4 ? 1 : 0, h5 ? 1 : 0);
}

void OverlayUI::RemoveInputHooks() {
    if (!m_inputHooksInstalled) return;
    auto unhook = [](void*& target) {
        if (target) {
            MH_DisableHook(target);
            MH_RemoveHook(target);
            target = nullptr;
        }
    };
    unhook(pSetCursorPosTarget);
    unhook(pClipCursorTarget);
    unhook(pShowCursorTarget);
    unhook(pGetRawInputDataTarget);
    unhook(pPeekMessageWTarget);
    m_inputHooksInstalled = false;
}

void OverlayUI::ApplyCursorStateOnWindowThread(bool visible) {
    if (visible) {
        if (GetClipCursor(&m_savedClipRect)) {
            RECT desk{};
            GetWindowRect(GetDesktopWindow(), &desk);
            m_hasSavedClipRect = (m_savedClipRect.left != desk.left || m_savedClipRect.top != desk.top ||
                                  m_savedClipRect.right != desk.right || m_savedClipRect.bottom != desk.bottom);
        }
        if (oClipCursor) oClipCursor(nullptr);
        else ClipCursor(nullptr);

        // Hide OS hardware cursor while ImGui renders a crisp single GPU cursor
        SetCursor(nullptr);
        ReleaseCapture();
    } else {
        if (oShowCursor && m_showCursorIncrements > 0) {
            while (m_showCursorIncrements > 0) {
                oShowCursor(FALSE);
                m_showCursorIncrements--;
            }
        }
        if (m_hasSavedClipRect) {
            if (oClipCursor) oClipCursor(&m_savedClipRect);
            else ClipCursor(&m_savedClipRect);
            m_hasSavedClipRect = false;
        }
    }
}

void OverlayUI::EnqueueInputMsg(UINT msg, WPARAM wParam, LPARAM lParam) {
    std::lock_guard<std::mutex> lock(m_msgMutex);
    if (m_queuedMsgs.size() < 256) {
        m_queuedMsgs.push_back({ msg, wParam, lParam });
    }
}

void OverlayUI::ClearQueuedMsgs() {
    std::lock_guard<std::mutex> lock(m_msgMutex);
    m_queuedMsgs.clear();
}

void OverlayUI::ToggleVisible() {
    bool next = !m_visible.load();
    if (next) m_needResetOnOpen.store(true);
    m_visible.store(next);
    m_pendingCursorApply.store(next ? 1 : -1);
    ClearQueuedMsgs();
}

// -----------------------------------------------------------------------------
// Win32 Input Hooks: unlock mouse from ETS2/ATS camera lock while menu is open
// -----------------------------------------------------------------------------
BOOL WINAPI OverlayUI::hkSetCursorPos(int X, int Y) {
    OverlayUI* self = s_instance;
    if (self && self->m_visible.load()) {
        return TRUE;
    }
    return oSetCursorPos ? oSetCursorPos(X, Y) : SetCursorPos(X, Y);
}

BOOL WINAPI OverlayUI::hkClipCursor(const RECT* lpRect) {
    OverlayUI* self = s_instance;
    if (self && self->m_visible.load() && lpRect != nullptr) {
        self->m_savedClipRect = *lpRect;
        self->m_hasSavedClipRect = true;
        return TRUE;
    }
    return oClipCursor ? oClipCursor(lpRect) : ClipCursor(lpRect);
}

int WINAPI OverlayUI::hkShowCursor(BOOL bShow) {
    OverlayUI* self = s_instance;
    if (self && self->m_visible.load() && !bShow) {
        return 0;
    }
    return oShowCursor ? oShowCursor(bShow) : ShowCursor(bShow);
}

UINT WINAPI OverlayUI::hkGetRawInputData(HRAWINPUT hRawInput, UINT uiCommand, LPVOID pData, PUINT pcbSize, UINT cbSizeHeader) {
    UINT res = oGetRawInputData ? oGetRawInputData(hRawInput, uiCommand, pData, pcbSize, cbSizeHeader) : (UINT)-1;
    OverlayUI* self = s_instance;
    if (self && self->m_visible.load() && res != (UINT)-1 && uiCommand == RID_INPUT && pData != nullptr) {
        auto* raw = static_cast<RAWINPUT*>(pData);
        if (raw->header.dwType == RIM_TYPEMOUSE) {
            raw->data.mouse.lLastX = 0;
            raw->data.mouse.lLastY = 0;
            raw->data.mouse.usButtonFlags = 0;
            raw->data.mouse.usButtonData = 0;
        }
    }
    return res;
}

BOOL WINAPI OverlayUI::hkPeekMessageW(LPMSG lpMsg, HWND hWnd, UINT wMsgFilterMin, UINT wMsgFilterMax, UINT wRemoveMsg) {
    BOOL res = oPeekMessageW ? oPeekMessageW(lpMsg, hWnd, wMsgFilterMin, wMsgFilterMax, wRemoveMsg) : FALSE;
    OverlayUI* self = s_instance;
    if (!self || !self->m_initialized) return res;

    // Apply deferred cursor clip/release strictly on the game's window thread!
    int pending = self->m_pendingCursorApply.exchange(0);
    if (pending != 0) {
        self->ApplyCursorStateOnWindowThread(pending > 0);
    }

    if (!res || !lpMsg || !(wRemoveMsg & PM_REMOVE)) return res;

    // Cleanly toggle menu on Home/F11 (and Insert when JRDevo is not loaded) KEYDOWN, swallowing KEYDOWN & KEYUP!
    // Never touch ImGui::GetIO() from this window thread!
    const bool jrCoop = self->m_jrdevoCoop.load();
    const int customKey = self->m_customToggleKey.load();
    if ((lpMsg->message == WM_KEYDOWN || lpMsg->message == WM_SYSKEYDOWN ||
         lpMsg->message == WM_KEYUP   || lpMsg->message == WM_SYSKEYUP) &&
        IsToggleMenuKey(lpMsg->wParam, jrCoop, customKey)) {
        if ((lpMsg->message == WM_KEYDOWN || lpMsg->message == WM_SYSKEYDOWN) &&
            ((lpMsg->lParam & (1L << 30)) == 0)) {
            bool next = !self->m_visible.load();
            if (next) self->m_needResetOnOpen.store(true);
            self->m_visible.store(next);
            self->ClearQueuedMsgs();
            self->ApplyCursorStateOnWindowThread(next);
        }
        lpMsg->message = WM_NULL;
        return res;
    }

    if (self->m_visible.load()) {
        if (lpMsg->message == WM_INPUT) {
            lpMsg->message = WM_NULL;
            return res;
        }
        if (IsMouseOrKeyBlockMsg(lpMsg->message, lpMsg->wParam)) {
            if (ShouldQueueForImGui(lpMsg->message, lpMsg->wParam, jrCoop, customKey)) {
                self->EnqueueInputMsg(lpMsg->message, lpMsg->wParam, lpMsg->lParam);
            }
            lpMsg->message = WM_NULL;
            return res;
        }
        if (lpMsg->message == WM_SETCURSOR) {
            SetCursor(nullptr);
            lpMsg->message = WM_NULL;
            return res;
        }
    }
    return res;
}

LRESULT CALLBACK OverlayUI::HookedWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    OverlayUI* self = s_instance;
    if (self && self->m_initialized) {
        // On Alt+F4 / WM_CLOSE / WM_DESTROY: immediately release menu, cursor & input hooks so ETS2 closes cleanly!
        if (msg == WM_CLOSE || msg == WM_DESTROY || (msg == WM_SYSCOMMAND && (wParam & 0xFFF0) == SC_CLOSE)) {
            if (self->m_visible.load()) {
                self->m_visible.store(false);
                self->ApplyCursorStateOnWindowThread(false);
            }
            if (msg == WM_DESTROY) {
                self->RemoveInputHooks();
            }
            return self->m_origWndProc ? CallWindowProcW(self->m_origWndProc, hwnd, msg, wParam, lParam)
                                       : DefWindowProcW(hwnd, msg, wParam, lParam);
        }
        // Fallback hotkey path if app uses GetMessageW instead of PeekMessageW
        const bool jrCoopW = self->m_jrdevoCoop.load();
        const int customKeyW = self->m_customToggleKey.load();
        if (!oPeekMessageW && (msg == WM_KEYDOWN || msg == WM_KEYUP) && IsToggleMenuKey(wParam, jrCoopW, customKeyW)) {
            if (msg == WM_KEYDOWN && ((lParam & (1L << 30)) == 0)) {
                bool next = !self->m_visible.load();
                if (next) self->m_needResetOnOpen.store(true);
                self->m_visible.store(next);
                self->ClearQueuedMsgs();
                self->ApplyCursorStateOnWindowThread(next);
            }
            return 0;
        }
        if (self->m_visible.load()) {
            if (msg == WM_SETCURSOR) {
                SetCursor(nullptr);
                return TRUE;
            }
            if (msg == WM_INPUT) {
                return 0;
            }
            if (IsMouseOrKeyBlockMsg(msg, wParam)) {
                if (ShouldQueueForImGui(msg, wParam, jrCoopW, customKeyW)) {
                    self->EnqueueInputMsg(msg, wParam, lParam);
                }
                return 0;
            }
        }
    }
    if (self && self->m_origWndProc) {
        return CallWindowProcW(self->m_origWndProc, hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void OverlayUI::RenderCaptureBanner(ID3D11DeviceContext* ctx,
                                    ID3D11RenderTargetView* backbufferRTV,
                                    const WeatherCapture& weatherCap) {
    if (!m_initialized || !ctx || !backbufferRTV || !weatherCap.IsActive()) return;
    ImGui::GetIO().MouseDrawCursor = false;
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, 22.0f), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.78f);
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                             ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove |
                             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoInputs;
    if (ImGui::Begin("##WeatherCapBanner", nullptr, flags)) {
        ImGui::TextColored(ImVec4(0.35f, 0.96f, 0.65f, 1.0f),
                           "全天候自动截图进行中: %s   (按 Esc 随时取消)",
                           weatherCap.GetProgressText().c_str());
    }
    ImGui::End();

    ImGui::Render();
    ctx->OMSetRenderTargets(1, &backbufferRTV, nullptr);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
}

void OverlayUI::Render(ID3D11Device* device,
                       ID3D11DeviceContext* ctx,
                       ID3D11RenderTargetView* backbufferRTV,
                       LightingConfig& cfg,
                       ShaderTracker& tracker,
                       Stage3GI& stage3,
                       DlssEngine& dlss,
                       DxrEngine& dxr,
                       RenderPipeline& pipeline,
                       WeatherCapture& weatherCap,
                       float fps) {
    if (!m_initialized || !m_visible.load() || !ctx || !backbufferRTV) return;
    if (cfg.toggleMenuKey > 0) {
        m_customToggleKey.store(cfg.toggleMenuKey);
    }

    ImGuiIO& io = ImGui::GetIO();

    // Fresh open (1st, 2nd, Nth time!): reset ALL ImGui input & focus state cleanly!
    const bool justOpened = m_needResetOnOpen.exchange(false);
    if (justOpened) {
        m_prevMouseBtn[0] = m_prevMouseBtn[1] = m_prevMouseBtn[2] = false;
        ClearQueuedMsgs();
        io.ClearEventsQueue();
        io.ClearInputKeys();
        io.ClearInputMouse();
        io.AddFocusEvent(true);
        if (oClipCursor) oClipCursor(nullptr);
    }

    // Drain ONLY scroll wheel & keyboard text events (never mouse buttons/SetCapture!)
    {
        std::vector<QueuedInputMsg> localMsgs;
        {
            std::lock_guard<std::mutex> lock(m_msgMutex);
            localMsgs.swap(m_queuedMsgs);
        }
        for (const auto& m : localMsgs) {
            if (m.msg == WM_MOUSEWHEEL) {
                io.AddMouseWheelEvent(0.0f, (float)GET_WHEEL_DELTA_WPARAM(m.wParam) / (float)WHEEL_DELTA);
            } else if (m.msg == WM_MOUSEHWHEEL) {
                io.AddMouseWheelEvent((float)GET_WHEEL_DELTA_WPARAM(m.wParam) / (float)WHEEL_DELTA, 0.0f);
            } else if (m.msg == WM_CHAR) {
                if (m.wParam > 0 && m.wParam < 0x10000) {
                    io.AddInputCharacterUTF16((unsigned short)m.wParam);
                }
            } else if (m.msg == WM_KEYDOWN || m.msg == WM_KEYUP) {
                ImGuiKey key = ImGui_ImplWin32_KeyEventToImGuiKey(m.wParam, m.lParam);
                if (key != ImGuiKey_None) {
                    io.AddKeyEvent(key, m.msg == WM_KEYDOWN);
                }
            }
        }
    }

    // Sync inject hash buffer once on initial load so user can cleanly clear it
    if (!m_injectHashSynced) {
        m_injectHashSynced = true;
        if (!cfg.injectBeforePSHash.empty()) {
            snprintf(m_injectHashBuf, sizeof(m_injectHashBuf), "%s", cfg.injectBeforePSHash.c_str());
        }
    }

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();

    // CRITICAL: Clamp DeltaTime so reopening the menu after 30+ seconds NEVER corrupts ImGui click/drag timers!
    if (justOpened || io.DeltaTime <= 0.0f || io.DeltaTime > 0.1f) {
        io.DeltaTime = 1.0f / 60.0f;
    }

    // Single authoritative mouse input on render thread (works reliably on 1st, 2nd, and 100th open!)
    io.MouseDrawCursor = true;
    io.AddFocusEvent(true);
    if (IsGameWindowFocused(m_hwnd)) {
        POINT pt{};
        if (GetCursorPos(&pt) && ScreenToClient(m_hwnd, &pt)) {
            io.AddMouseSourceEvent(ImGuiMouseSource_Mouse);
            io.AddMousePosEvent((float)pt.x, (float)pt.y);
        }
        bool curBtn[3] = {
            (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0,
            (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0,
            (GetAsyncKeyState(VK_MBUTTON) & 0x8000) != 0
        };
        for (int b = 0; b < 3; ++b) {
            if (justOpened) {
                // Ignore any button already held down during the frame the menu opens
                io.AddMouseButtonEvent(b, false);
                m_prevMouseBtn[b] = curBtn[b];
            } else if (curBtn[b] != m_prevMouseBtn[b]) {
                io.AddMouseButtonEvent(b, curBtn[b]);
                m_prevMouseBtn[b] = curBtn[b];
            }
        }
    }

    ImGui::NewFrame();

    ImGui::SetNextWindowSize(ImVec2(590, 720), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(28, 28), ImGuiCond_FirstUseEver);

    bool windowOpen = true;
    const bool jrCoopUI = m_jrdevoCoop.load();
    const char* winTitle = jrCoopUI
        ? "OpenETS2Lighting V27.6 ARRI REVEAL + 实拍叶绿素翠绿 + 零黑树零频闪  [F11/Home: 隐藏 | F7: 全天候]###MainWin"
        : "OpenETS2Lighting V27.6 ARRI REVEAL + 实拍叶绿素翠绿 + 零黑树零频闪  [F11/Home/Insert: 隐藏 | F7: 全天候]###MainWin";
    if (ImGui::Begin(winTitle, &windowOpen)) {
        if (jrCoopUI) {
            ImGui::TextColored(ImVec4(1.00f, 0.72f, 0.25f, 1.0f),
                               "检测到外部 dinput8.dll (旧版独立 JRDevo 代理) — 已自动让步避免双 NGX 冲突!");
            ImGui::TextColored(ImVec4(0.95f, 0.90f, 0.65f, 1.0f),
                               "请删除游戏目录中的 dinput8.dll (保留 nvngx_dlss.dll)，重启即可解锁 V22.4 单DLL内置 DLSS 4 满血提帧!");
            ImGui::Separator();
        }
        // 顶部总开关与状态栏
        ImGui::Checkbox("启用光影总开关 (F10)", &cfg.enabled);
        ImGui::SameLine();
        bool prevOv = cfg.enableShaderOverrides;
        if (ImGui::Checkbox("引擎原生着色器", &cfg.enableShaderOverrides)) {
            if (!prevOv && cfg.enableShaderOverrides && tracker.GetOverrideCount() == 0 && device) {
                int nOv = tracker.ReloadPixelOverrides(device);
                char msg[128];
                snprintf(msg, sizeof(msg), "已即时加载 %d 个原生着色器覆盖", nOv);
                m_statusToast = msg;
            }
        }
        ImGui::SameLine();
        ImGui::Checkbox("V14 时域路径追踪", &cfg.enableStage3GI);

        ImGui::Checkbox("左右分屏对比 (左=原版 | 右=V22 光影)", &cfg.splitScreenCompare);
        if (cfg.splitScreenCompare) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(140);
            ImGui::SliderFloat("##SplitTop", &cfg.splitPosition, 0.05f, 0.95f, "分界 %.2f");
        }

        size_t ovCount = tracker.GetOverrideCount();
        if (cfg.enabled && cfg.enableStage3GI && stage3.RanThisFrame()) {
            const char* tierTag = (cfg.s3PerfTier == 0) ? "极致" : (cfg.s3PerfTier == 1 ? "均衡提帧" : "电竞流畅");
            ImGui::TextColored(stage3.IsFrustumValid() ? ImVec4(0.25f, 1.00f, 0.68f, 1.0f) : ImVec4(1.00f, 0.35f, 0.35f, 1.0f),
                               "V24.0 PBR引擎 (档位=%s | 实影t10=%s 日照=%.0f%% 积水=%.0f%% | PBR-IBL=%s | 逐物MV=%d/%d)",
                               tierTag,
                               stage3.HasCapturedLightDiffThisFrame() ? "已锁" : "回退",
                               stage3.GetLiveSunFraction() * 100.0f,
                               stage3.GetLiveWetDeposit() * 100.0f,
                               (cfg.s3UsePbrIBL && stage3.IsV24PbrIblReady()) ? "5级GGX" : "关",
                               dlss.GetLastDynMatches(), dlss.GetLastDynCount());
        } else if (cfg.enabled && cfg.enableShaderOverrides && ovCount > 0) {
            ImGui::TextColored(ImVec4(0.45f, 0.90f, 0.95f, 1.0f),
                               "阶段二 原生光照已激活 (%zu 个着色器) | ReSTIR SSPT 等待主场景 G-Buffer...", ovCount);
        } else {
            ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.35f, 1.0f),
                               "原生着色器替换: %zu 个 (请确认着色器已放入 open_lighting\\overrides\\)", ovCount);
        }

        ImGui::Text("帧率: %.1f FPS | 显示: %ux%u | 渲染: %ux%u | GI/SSR: %ux%u | 抗锯齿/超分: %s",
                    fps, pipeline.GetWidth(), pipeline.GetHeight(),
                    stage3.GetCapturedWidth() ? stage3.GetCapturedWidth() : stage3.GetFullWidth(),
                    stage3.GetCapturedHeight() ? stage3.GetCapturedHeight() : stage3.GetFullHeight(),
                    stage3.GetHalfWidth(), stage3.GetHalfHeight(),
                    jrCoopUI ? "外部代理" : (dlss.RanThisFrame() ? dlss.GetQualityName() : (cfg.dlssMode > 0 ? "就绪" : "关闭")));

        if (!jrCoopUI) {
            if (stage3.RanPreAAPrevFrame() && cfg.dlssMode > 0) {
                ImGui::TextColored(ImVec4(1.00f, 0.48f, 0.25f, 1.0f),
                                   "提示: 检测到游戏自带 TAA 已开启！请将游戏【抗锯齿】设为【禁用】以解锁内置 DLSS/自研TAA 完整清晰度与帧数！");
            } else if (dlss.RanThisFrame() && dlss.RanSsaaThisFrame()) {
                ImGui::TextColored(ImVec4(0.28f, 0.96f, 1.00f, 1.0f),
                                   "Karis SSAA + 6-DOF TAA 超采样已自动接管: %ux%u -> %ux%u (静态路锁%d/世界%d/车内%d | 彻底消除300%%/200%%锯齿!)",
                                   dlss.GetRenderW(), dlss.GetRenderH(), dlss.GetOutW(), dlss.GetOutH(),
                                   dlss.GetLastStaticMatches(), dlss.GetLastWorldMatches(), dlss.GetLastCabinMatches());
            } else if (dlss.RanThisFrame() && dlss.IsUpscaling()) {
                double savePct = 100.0 * (1.0 - ((double)dlss.GetRenderW() * (double)dlss.GetRenderH()) /
                                                std::max(1.0, (double)dlss.GetOutW() * (double)dlss.GetOutH()));
                ImGui::TextColored(ImVec4(0.28f, 1.00f, 0.55f, 1.0f),
                                   "%s已生效: %ux%u -> %ux%u (像素 -%.0f%% | %s | 6DOF-MV锁定: 静路%d/世界%d/车内%d)",
                                   dlss.RanTaaThisFrame() ? "自研 6-DOF TAAU 超分" : "NVIDIA DLSS 超分",
                                   dlss.GetRenderW(), dlss.GetRenderH(), dlss.GetOutW(), dlss.GetOutH(),
                                   savePct, dlss.GetPresetName(),
                                   dlss.GetLastStaticMatches(), dlss.GetLastWorldMatches(), dlss.GetLastCabinMatches());
                if (dlss.IsAnisotropic1DScale()) {
                    ImGui::TextColored(ImVec4(1.00f, 0.78f, 0.25f, 1.0f),
                                       "提帧提示: 游戏内75%%仅缩宽度(%ux%u，像素仅少%.0f%%)！把 config.cfg 改为 r_scale_x 0.67 + r_scale_y 0.67 可像素直降55%%暴涨帧数！",
                                       dlss.GetRenderW(), dlss.GetRenderH(), savePct);
                }
            } else if (dlss.RanThisFrame() && !dlss.IsUpscaling()) {
                ImGui::TextColored(ImVec4(0.38f, 0.96f, 0.80f, 1.0f),
                                   "当前 100%% %s (%ux%u | 6DOF-MV锁定: 静路%d/世界%d/车内%d)%s",
                                   dlss.RanTaaThisFrame() ? "自研 6-DOF TAA (~0.4ms极速无损)" : "NVIDIA DLAA",
                                   dlss.GetRenderW(), dlss.GetRenderH(),
                                   dlss.GetLastStaticMatches(), dlss.GetLastWorldMatches(), dlss.GetLastCabinMatches(),
                                   dlss.RanTaaThisFrame() ? "" : " — 如需大幅提帧，请改 config.cfg r_scale_x/y=0.67 或切到自研TAA!");
            } else if (cfg.dlssMode > 0) {
                ImGui::TextColored(ImVec4(0.70f, 0.88f, 1.00f, 1.0f),
                                   "内置抗锯齿/超分状态: %s", dlss.GetStatusText());
            }
        }
        if (stage3.RanThisFrame()) {
            if (stage3.GetLiveRainLevel() > 0.02f) {
                ImGui::TextColored(ImVec4(0.55f, 0.85f, 1.0f, 1.0f),
                                   "实时天气: 雨天模式 (雨量 %.0f%% | 同心水波涟漪 + 纵拉湿路倒影已激活) | 驾驶室占比: %.0f%%",
                                   stage3.GetLiveRainLevel() * 100.0f, stage3.GetLiveCabinRatio() * 100.0f);
            } else if (stage3.HasLiveSun()) {
                bool inFront = (stage3.GetLiveSunForward() > -0.10f);
                ImGui::TextColored(inFront ? ImVec4(1.0f, 0.86f, 0.35f, 1.0f) : ImVec4(0.65f, 0.72f, 0.80f, 1.0f),
                                   "实时太阳: %s | 仰角: %.1f° (%s) | 驾驶室占比: %.0f%%",
                                   inFront ? "位于视野前方" : "位于身后/背光",
                                   stage3.GetLiveSunElevDeg(),
                                   inFront ? "丁达尔体积光已激活" : "转身面向太阳即可看到丁达尔光柱",
                                   stage3.GetLiveCabinRatio() * 100.0f);
            } else {
                ImGui::TextColored(ImVec4(0.65f, 0.75f, 0.88f, 1.0f),
                                   "实时天气: 阴天模式 | 驾驶室占比: %.0f%%",
                                   stage3.GetLiveCabinRatio() * 100.0f);
            }
        }

        // 快捷操作按钮
        if (ImGui::Button("保存配置 (Save INI)")) {
            cfg.SaveToFile(m_dllDir + L"\\open_lighting.ini");
            m_statusToast = "已保存到 open_lighting.ini";
        }
        ImGui::SameLine();
        if (ImGui::Button("恢复写实默认")) {
            cfg.ResetStage2Defaults();
            stage3.ResetHistory();
            m_selectedPreset = 0;
            m_statusToast = "已恢复默认写实参数 (保留超分/性能档位)";
        }
        ImGui::SameLine();
        if (ImGui::Button("热重载着色器 (F9)")) {
            pipeline.ReloadAllShaders();
            stage3.ReloadShaders();
            int nOv = tracker.ReloadPixelOverrides(device);
            char msg[160];
            snprintf(msg, sizeof(msg), "热重载完成: SSGI+SSR OK | 原生着色器重载 %d 个", nOv);
            m_statusToast = msg;
        }
        ImGui::SameLine();
        const char* presets[] = { "实拍行车记录仪(Weather 3.x)", "落日黄金时刻", "北欧阴雨微湿", "高反差夜景", "自定义" };
        ImGui::SetNextItemWidth(140);
        if (ImGui::Combo("实时预设", &m_selectedPreset, presets, 5)) {
            if (m_selectedPreset < 4) {
                cfg.ApplyPreset((PresetMode)m_selectedPreset);
                stage3.ResetHistory();
                m_statusToast = std::string("已应用实时预设: ") + presets[m_selectedPreset];
            }
        }

        if (!m_statusToast.empty()) {
            ImGui::TextColored(ImVec4(0.4f, 0.9f, 0.55f, 1.0f), "%s", m_statusToast.c_str());
        }

        ImGui::Separator();

        if (ImGui::BeginTabBar("MainTabs")) {
            // =====================================================================
            // 标签页 1: V22.0 DLSS 4 超分提帧 + 次时代光影核心
            // =====================================================================
            if (ImGui::BeginTabItem("V22 超分与核心")) {
                if (!jrCoopUI) {
                    ImGui::TextColored(ImVec4(0.30f, 0.98f, 0.76f, 1.0f), "【V22.4 单DLL内置抗锯齿与超分 (NVIDIA DLAA/DLSS 4 + 自研极速 6-DOF TAA/TAAU + 负Mip锐化, End 键切换)】");
                    const char* dlssModes[] = {
                        "0: 关闭内置抗锯齿/超分",
                        "1: NVIDIA DLAA 原生抗锯齿 (RTX显卡, 100%缩放)",
                        "2: NVIDIA DLSS 4 智能超分提帧 (RTX显卡, 配合 67%/58% 真2D缩放)",
                        "3: 自研 6-DOF TAA / TAAU 超分 (0.4ms极速零降帧 · 全显卡通用 · 锐利无拖影!)"
                    };
                    if (ImGui::Combo("抗锯齿 / 超分模式 [End]", &cfg.dlssMode, dlssModes, 4)) {
                        dlss.ResetHistory();
                    }
                    if (cfg.dlssMode == 1 || cfg.dlssMode == 2) {
                        const char* dlssPresets[] = {
                            "0: 驱动自动选择",
                            "1: Preset K - DLSS 4 Transformer 画质优先 (较吃显卡)",
                            "2: Preset J - Transformer 极低拖影",
                            "3: Preset E - 经典 CNN 极速高帧 (提帧2倍 推荐!)",
                            "4: Preset M - 性能优先模型"
                        };
                        ImGui::Combo("DLSS 神经网络模型", &cfg.dlssPreset, dlssPresets, 5);
                    } else if (cfg.dlssMode == 3) {
                        ImGui::SliderFloat("自研 TAA 时域稳定度 (越低越防拖影 / 越高越稳细电线)", &cfg.taaStability, 0.50f, 0.95f, "%.2f");
                    }
                    ImGui::SliderFloat("AMD RCAS 防振铃锐化 (弥补抗锯齿/超分清晰度)", &cfg.dlssSharpness, 0.00f, 1.00f, "%.2f");
                    ImGui::SliderFloat("边缘遮蔽保护 (Sharpen Edges，防远景树梢/电线白边)", &cfg.dlssEdgeProtect, 0.00f, 1.00f, "%.2f");
                    ImGui::SliderFloat("移动 AI 车辆防拖影掩码 (Reactive Bias)", &cfg.dlssReactiveBias, 0.00f, 1.00f, "%.2f");
                    ImGui::TextDisabled("画质建议: 游戏内【抗锯齿】设禁用，config.cfg 设 g_rain_reflection 3 / g_reflection 3 效果最佳");
                }
                const char* perfTiers[] = {
                    "0: 极致画质 (V21.4 全量2级A-Trous+双轴SSR，适合追求极限画质)",
                    "1: 均衡提帧 (1级A-Trous+智能SSR提速~30%，画质几乎无损，推荐!)",
                    "2: 电竞流畅 (精简GI/SSR像素量提速~55%，拉满帧数!)"
                };
                ImGui::Combo("Stage-3 光影性能档位", &cfg.s3PerfTier, perfTiers, 3);
                ImGui::Separator();

                ImGui::TextColored(ImVec4(0.28f, 1.00f, 0.68f, 1.0f), "【V27.2 电影级物理感知 DRT 与四大开源 AAA 实时渲染核心 (纯 DX11)】");
                const char* drtEngines[] = {
                    "0: ARRI REVEAL 物理感知 DRT (V27.2 推荐 - 零锁柔光暗部 / 减法色彩密度 / 丝滑高光)",
                    "1: Tony McMapface 48^3 3D LUT (V25.5/V26 经典风格)",
                    "2: Cinema AgX (电影柔和防过曝)",
                    "3: GT7 感知 ICtCp 混合引擎 (SIGGRAPH 2025 MIT - 专攻金属车漆与车灯零偏色!)"
                };
                if (ImGui::Combo("色调映射引擎 (DRT)", &cfg.s2TonemapEngine, drtEngines, 4)) {
                    cfg.s2UseTonyMcMapface = (cfg.s2TonemapEngine == 1);
                }
                if (ImGui::Button("一键验证 8 种 DRT 引擎 & 色彩风格 (同帧 2x4 拼图 + 像素差报告，约5秒)", ImVec2(-1, 28))) {
                    weatherCap.StartSuite(CaptureSuiteMode::DrtMatrix, cfg, true, false, true, 0.35f, 0.45f);
                }
                if (ImGui::Button("一键逐帧频闪诊断 (连拍8帧 + 频闪热力图 + 7模块自动隔离定位，约4秒) [Ctrl+F7]", ImVec2(-1, 28))) {
                    weatherCap.StartSuite(CaptureSuiteMode::FlickerDiag, cfg, true, false, true, 0.28f, 0.45f);
                }
                ImGui::Checkbox("V24 Split-Sum PBR 预滤波环境球 (5级GGX高光+辐照度+BRDF，车漆/镀铬零噪点)", &cfg.s3UsePbrIBL);
                ImGui::Checkbox("UE5 Hillaire 2020 物理大气 4-LUT + 32^3 3D 体积空气透视 (MIT)", &cfg.s3UseUE5Atmo);
                ImGui::Checkbox("Intel XeGTAO 弯曲法线 + Therrien 2023 32位有限厚度位掩码 GI (MIT CS)", &cfg.s3UseVBGI);
                ImGui::Separator();
                ImGui::TextColored(ImVec4(1.00f, 0.86f, 0.36f, 1.0f), "【V21.2 P2.5 原生全材质引擎 (32核心材质 / 2500+rfx) — 零延迟水波/视差路/水体/车窗】");
                ImGui::Checkbox("启用 P2.5 原生全材质引擎 (32 材质，含零延迟 G-Buffer 雨滴涟漪/水体/玻璃/路标，关=原版)", &cfg.enableP2GbufferMaterials);
                if (cfg.enableP2GbufferMaterials) {
                    ImGui::SliderFloat("卡车 & NPC 双层汽车清漆与边角抗锯齿", &cfg.p2TruckCoatQuality, 0.00f, 2.00f, "%.2f");
                    ImGui::SliderFloat("柏油/新DLC视差路微法线与 G-Buffer 雨滴涟漪", &cfg.p2RoadMicroNormal, 0.00f, 2.00f, "%.2f");
                    ImGui::SliderFloat("原生树叶 (eut2.leaves) 3D 体积厚度与高光AA", &cfg.p2FoliageVolume, 0.00f, 2.00f, "%.2f");
                    ImGui::SliderFloat("水体/车窗物理菲涅尔与雨路标线融合", &cfg.p2WaterGlassQuality, 0.00f, 2.00f, "%.2f");
                }
                ImGui::Separator();
                ImGui::TextColored(ImVec4(0.45f, 0.90f, 1.00f, 1.0f), "【ReSTIR VBGI + SVGF 时空降噪 + GGX 湿路纵拉倒影】");
                ImGui::SliderFloat("SSPT 多反弹全局光照强度", &cfg.s3SSGIIntensity, 0.00f, 3.00f, "%.2f");
                ImGui::SliderFloat("SSPT 无限多弹射反馈增益", &cfg.s3MultiBounce, 0.00f, 1.35f, "%.2f");
                ImGui::SliderFloat("SVGF 时空降噪收敛稳定度", &cfg.s3SVGFTemporal, 0.00f, 0.94f, "%.2f");
                ImGui::SliderFloat("路径追踪大尺度天光遮蔽深度", &cfg.s3SSGIOcclusion, 0.00f, 1.60f, "%.2f");
                ImGui::SliderFloat("近景接触软阴影 (车轮/车底/驾驶室)", &cfg.s3ContactShadows, 0.00f, 1.50f, "%.2f");
                ImGui::SliderFloat("远距离屏幕空间阴影 (360m 树林/建筑/桥梁)", &cfg.s3DistanceShadows, 0.00f, 1.50f, "%.2f");
                ImGui::SliderFloat("Hi-Z 光线追踪距离 (米)", &cfg.s3SSGIRadius, 4.0f, 36.0f, "%.1f m");
                ImGui::SliderFloat("SVGF 实时 GGX 车漆/水面反射", &cfg.s3SSRIntensity, 0.00f, 2.50f, "%.2f");
                ImGui::SliderFloat("雨天真实积水清晰倒影与湿润反差 (Wet Puddle SSR)", &cfg.s3WetPuddleSSR, 0.00f, 1.50f, "%.2f");
                ImGui::SliderFloat("干燥柏油路面微光泽", &cfg.s3SSRRoadGloss, 0.00f, 1.50f, "%.2f");
                ImGui::SliderFloat("驾驶室内饰皮革雕刻与天光柔箱", &cfg.s3CabinLight, 0.00f, 2.00f, "%.2f");
                ImGui::SliderFloat("驾驶室独立亮度 (Lighting Interior，与室外解耦)", &cfg.s3CabinExposure, 0.50f, 2.20f, "%.2f");
                ImGui::SliderFloat("后视镜独立亮度平衡 (Mirror Balance)", &cfg.s2MirrorBalance, 0.70f, 1.30f, "%.2f");
                ImGui::SliderFloat("夜间车灯/霓虹灯实时 SSPT 弹射", &cfg.s3NightBounce, 0.00f, 2.50f, "%.2f");
                ImGui::SliderFloat("光学镜头车灯/阳光晕光 (Halation)", &cfg.s3OpticalGlare, 0.00f, 1.50f, "%.2f");
                const char* s3Dbg[] = {
                    "0: 最终融合画面 (V24 Split-Sum PBR + Tony3D + UE5 4-LUT + XeGTAO)",
                    "1: 仅看 32位 Visibility Bitmask 多反弹间接光 (VBGI)",
                    "2: 仅看 SVGF 时域 GGX 镜面与 2.55x 湿路倒影",
                    "3: 仅看有限厚度天光可见度 / XeGTAO",
                    "4: 仅看近景+360m 远距离屏幕空间太阳阴影",
                    "5: 仅看实时体积光 / 丁达尔光柱",
                    "6: SVGF 时域收敛热力图 (红=运动重置 | 蓝=深度收敛)",
                    "7: 地形流动云影透视图 (验证360度转视角零漂移)",
                    "8: [V19] Intel XeGTAO 3D 弯曲法线 (Bent Normals) 透视",
                    "9: [V19] UE5 Hillaire 32^3 3D 物理大气空气透视体积表",
                    "10: [V24] Split-Sum PBR 预滤波 5 级 GGX 环境球透视"
                };
                ImGui::Combo("V24 AAA 渲染管线透视检查", &cfg.s3DebugView, s3Dbg, 11);

                ImGui::Separator();
                ImGui::TextColored(ImVec4(0.55f, 0.85f, 1.0f, 1.0f), "【V17 Weather 3.x 真实天空保留、雨雾山脉空气透视与流动云影】");
                ImGui::SliderFloat("原版天空云层立体雕刻 (100%保留原版天空贴图)", &cfg.s3VolumetricClouds, 0.00f, 1.60f, "%.2f");
                ImGui::SliderFloat("地形/山脉流动云影强度 (转视角绝对锁定地形)", &cfg.s3CloudShadows, 0.00f, 1.60f, "%.2f");
                ImGui::SliderFloat("地面云影覆盖率 (0.15晴朗 ~ 0.50破云光斑 ~ 0.85浓云)", &cfg.s3CloudCoverage, 0.15f, 0.85f, "%.2f");
                const char* moods[] = {
                    "0: 真实实拍全天候 (ARRI 推荐)",
                    "1: 电影级黄金时刻 (强化暖金落日云)",
                    "2: 北欧冷峻阴雨大片 (高级冷钢蓝)",
                    "3: 血月赤红异象 (Blood Moon)",
                    "4: 赛博霓虹雨夜 (强化车灯/霓虹弹射)"
                };
                ImGui::Combo("实时大气氛围主题", &cfg.s3AtmoMood, moods, 5);
                ImGui::Checkbox("24小时太阳高度自适应光影 (正午/落日金光/蓝调凌晨)", &cfg.s3Auto24h);
                ImGui::SliderFloat("实时体积光 / 丁达尔阳光光柱", &cfg.s3GodRays, 0.00f, 2.00f, "%.2f");
                ImGui::SliderFloat("瑞利深蓝天空与云层立体感", &cfg.s3SkyVividness, 0.00f, 1.80f, "%.2f");
                ImGui::SliderFloat("远景青灰雾浓度 (越小越通透)", &cfg.s3FogClear, 0.20f, 1.20f, "%.2f");
                ImGui::SliderFloat("阳光大气米氏暖散射光晕", &cfg.s3SunScatter, 0.00f, 1.50f, "%.2f");

                ImGui::Separator();
                ImGui::TextColored(ImVec4(0.55f, 0.85f, 1.0f, 1.0f), "【直射阳光、材质深实度与汽车清漆】");
                ImGui::SliderFloat("阳光直射强度 (Key Light)", &cfg.s2SunKeyBoost, 0.70f, 3.00f, "%.2f");
                ImGui::SliderFloat("日间阴影环境亮度 (Fill)", &cfg.s2AmbientFill, 0.20f, 1.30f, "%.2f");
                ImGui::SliderFloat("柏油/树林去发灰深度", &cfg.s2AlbedoDepth, 0.95f, 1.50f, "%.2f");
                ImGui::SliderFloat("植被去荧光绿校正", &cfg.s2FoliageNatural, 0.00f, 1.00f, "%.2f");
                ImGui::SliderFloat("车底/轮胎近景接触 AO", &cfg.s2ContactAO, 0.00f, 2.00f, "%.2f");
                ImGui::SliderFloat("卡车车漆清漆环境反光", &cfg.s2Clearcoat, 0.30f, 3.00f, "%.2f");
                ImGui::SliderFloat("雨天湿路面深色吸光", &cfg.s2WetRoadDarken, 0.00f, 1.60f, "%.2f");

                ImGui::Separator();
                ImGui::TextColored(ImVec4(0.55f, 0.92f, 1.0f, 1.0f), "【V27.2 四大电影/相机级色彩美学预设 + 温润光学微反差】");
                const char* colorProfNames[] = {
                    "0: 欧洲深邃电影 (Euro Depth - 扎实影调+深翠林)",
                    "1: 纯净日光相机 (Pure Daylight - 哈苏HNCS 6500K敞亮通透/零染色)",
                    "2: 柯达 2383 胶片印片 (Kodak 2383 - 暖金高光+青蓝暗部/高密度胶片感)",
                    "3: 北欧纪实阴雨 (Nordic Leica - 徕卡/Classic Chrome冷峻青灰画报感)",
                    "4: ARRI REVEAL 经典自然 (V27.2 推荐 - 零锁柔光暗部/丝滑轮胎层次/真实耐看)"
                };
                ImGui::Combo("色彩科学风格 (Color Profile)", &cfg.s2ColorProfile, colorProfNames, 5);
                ImGui::SliderFloat("树木草地生机度 (Foliage Vitality，零荧光绿保护)", &cfg.s2FoliageVitality, 0.00f, 1.50f, "%.2f");
                ImGui::TextDisabled("  0.00=克制纪实 | 0.75=实拍叶绿素翠绿(推荐) | 1.20~1.50=春夏深翠浓郁(滤除树叶灰蓝雾，全引擎生效)");
                ImGui::SliderFloat("局部微反差清晰度 (Local Clarity，零白边)", &cfg.s2Clarity, 0.00f, 1.00f, "%.2f");
                ImGui::SliderFloat("HDR 白昼全局曝光倍率", &cfg.s2Exposure, 0.45f, 1.80f, "%.2f");
                ImGui::SliderFloat("独立夜间曝光倍率 (NightExp，零影响白昼)", &cfg.s2NightExposure, 0.50f, 2.00f, "%.2f");
                ImGui::SliderFloat("云层防过曝肩部压缩", &cfg.s2HighlightShoulder, 4.0f, 50.0f, "%.1f");
                ImGui::SliderFloat("原生 HDR 泛光强度 (Bloom)", &cfg.s2BloomScale, 0.00f, 1.50f, "%.2f");
                ImGui::SliderFloat("电影反差力度 (Contrast)", &cfg.s2Contrast, 0.85f, 1.50f, "%.2f");
                ImGui::SliderFloat("动态中灰微反差 (Dynamic Contrast)", &cfg.s2DynamicContrast, 0.00f, 1.00f, "%.2f");
                ImGui::SliderFloat("暗部黑位锚点 (Blacks，夜景防压死)", &cfg.s2BlackPoint, 0.00f, 1.00f, "%.2f");
                ImGui::SliderFloat("阴影提拉/加深 (Shadows)", &cfg.s2Shadows, -0.50f, 0.50f, "%.2f");
                ImGui::SliderFloat("高光压制/提亮 (Highlights)", &cfg.s2Highlights, -0.50f, 0.50f, "%.2f");
                ImGui::SliderFloat("白色色阶通透度 (Whites)", &cfg.s2Whites, -0.50f, 0.50f, "%.2f");
                ImGui::SliderFloat("自然鲜艳度 (Vibrance，护植被防过爆)", &cfg.s2Vibrance, 0.50f, 1.50f, "%.2f");
                ImGui::SliderFloat("全局色彩饱和度 (Saturation)", &cfg.s2Saturation, 0.50f, 1.60f, "%.2f");
                ImGui::SliderFloat("色温 (冷蓝 <-> 暖阳)", &cfg.s2Temperature, -0.40f, 0.40f, "%.2f");
                ImGui::SliderFloat("色调 (偏绿 <-> 偏洋红)", &cfg.s2Tint, -0.30f, 0.30f, "%.2f");
                ImGui::Checkbox("AMD FidelityFX CAS 清晰锐化", &cfg.enableCAS);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(200);
                ImGui::SliderFloat("锐化", &cfg.casSharpness, 0.0f, 1.0f, "%.2f");
                ImGui::EndTabItem();
            }

            // =====================================================================
            // 标签页 2: 屏幕后置 HDR 调色与泛光 (按需零开销，关闭时占 0 MB 显存)
            // =====================================================================
            if (ImGui::BeginTabItem("HDR 后期调色")) {
                ImGui::TextColored(ImVec4(0.45f, 0.90f, 1.00f, 1.0f),
                                   "【轻量按需 HDR 后期管线 — 已彻底移除旧版 GTAO/IBL/后置TAA/FXAA】");
                ImGui::TextDisabled("状态: %s (关闭时 0 MB 显存 / 0 帧耗时；仅在需要额外后期 Bloom 或 ACES/AgX 调色时开启)",
                                    pipeline.GetLastCompileStatus().c_str());
                ImGui::Separator();

                ImGui::Checkbox("启用屏幕后置 HDR 色调映射与调色", &cfg.enableHDRTonemap);
                if (cfg.enableHDRTonemap) {
                    const char* tmModes[] = { "0: ACES Filmic (电影胶片)", "1: AgX (柔和防过曝)", "2: PBR Neutral (自然直出)", "3: Reinhard (经典)" };
                    int tmMode = (int)cfg.tonemapMode;
                    if (ImGui::Combo("色调映射曲线", &tmMode, tmModes, 4)) {
                        cfg.tonemapMode = (TonemapMode)tmMode;
                    }
                    ImGui::Checkbox("自动曝光适应 (Auto Exposure)", &cfg.enableAutoExposure);
                    ImGui::SliderFloat("曝光补偿 (EV)", &cfg.exposureBias, -1.5f, 1.5f, "%.2f");
                    if (cfg.enableAutoExposure) {
                        if (ImGui::SliderFloat("最小曝光下限", &cfg.autoExposureMin, 0.1f, 1.5f, "%.2f")) {
                            if (cfg.autoExposureMax < cfg.autoExposureMin) cfg.autoExposureMax = cfg.autoExposureMin;
                        }
                        if (ImGui::SliderFloat("最大曝光上限", &cfg.autoExposureMax, 1.0f, 4.0f, "%.2f")) {
                            if (cfg.autoExposureMin > cfg.autoExposureMax) cfg.autoExposureMin = cfg.autoExposureMax;
                        }
                        ImGui::SliderFloat("曝光适应速度", &cfg.autoExposureSpeed, 0.2f, 5.0f, "%.2f");
                    }
                    ImGui::SliderFloat("后期对比度", &cfg.contrast, 0.7f, 1.4f, "%.2f");
                    ImGui::SliderFloat("后期饱和度", &cfg.saturation, 0.5f, 1.5f, "%.2f");
                    ImGui::SliderFloat("后期色温", &cfg.temperature, -0.5f, 0.5f, "%.2f");
                    ImGui::SliderFloat("后期色调", &cfg.tint, -0.5f, 0.5f, "%.2f");
                    ImGui::Separator();
                    ImGui::Checkbox("启用 Karis 多级 HDR 泛光 (Bloom)", &cfg.enableBloom);
                    if (cfg.enableBloom) {
                        ImGui::SliderFloat("泛光阈值 (Threshold)", &cfg.bloomThreshold, 0.30f, 2.00f, "%.2f");
                        ImGui::SliderFloat("泛光强度 (Intensity)", &cfg.bloomIntensity, 0.00f, 1.00f, "%.2f");
                        ImGui::SliderFloat("柔光膝部 (Soft Knee)", &cfg.bloomKnee, 0.10f, 1.00f, "%.2f");
                        ImGui::SliderFloat("泛光扩散半径", &cfg.bloomRadius, 0.50f, 2.00f, "%.2f");
                    }
                }
                ImGui::Separator();
                ImGui::Checkbox("AMD FidelityFX CAS 后期清晰锐化 (独立按需)", &cfg.enableCAS);
                if (cfg.enableCAS) {
                    ImGui::SliderFloat("CAS 锐化强度", &cfg.casSharpness, 0.0f, 1.0f, "%.2f");
                }
                ImGui::Separator();
                const char* hdrDbg[] = {
                    "0: 正常最终画面",
                    "5: 仅看 HDR Bloom 泛光提取层"
                };
                int dbgSel = (cfg.debugView == 5) ? 1 : 0;
                if (ImGui::Combo("HDR 调试视图", &dbgSel, hdrDbg, 2)) {
                    cfg.debugView = (dbgSel == 1) ? 5 : 0;
                }
                ImGui::Checkbox("后备缓冲为 sRGB 色彩空间", &cfg.inputIsSRGB);
                ImGui::EndTabItem();
            }

            // =====================================================================
            // 标签页 4: ETS2/ATS 引擎管线探测与着色器替换
            // =====================================================================
            if (ImGui::BeginTabItem("ETS2 引擎探测")) {
                ImGui::Text("已追踪原生着色器: %zu 个 | 已激活原生替换: %zu 个",
                            tracker.GetTrackedShaderCount(), tracker.GetOverrideCount());
                ImGui::TextDisabled("替换目录: bin\\win_x64\\open_lighting\\overrides\\<哈希>.hlsl");

                if (ImGui::Button("抓取下一帧全部 Pass")) {
                    tracker.RequestCaptureNextFrame();
                    m_statusToast = "正在抓取下一帧渲染管线...";
                }
                ImGui::SameLine();
                if (ImGui::Button("导出 Pass 列表与反汇编")) {
                    if (tracker.DumpCapturedFrameToDisk()) {
                        m_statusToast = "已导出到 open_lighting\\dump\\";
                    } else {
                        m_statusToast = "请先点击左侧抓帧按钮";
                    }
                }

                ImGui::InputText("指定 PS 哈希前注入后期", m_injectHashBuf, sizeof(m_injectHashBuf));
                if (ImGui::Button("应用哈希")) cfg.injectBeforePSHash = m_injectHashBuf;
                ImGui::SameLine();
                if (ImGui::Button("清空哈希")) { m_injectHashBuf[0] = '\0'; cfg.injectBeforePSHash.clear(); }

                ImGui::Separator();
                auto passes = tracker.GetLastCapturedPasses();
                ImGui::Text("最近抓取 DrawCall Pass (%zu 条):", passes.size());
                if (ImGui::BeginChild("PassList", ImVec2(0, 260), true)) {
                    for (size_t i = 0; i < passes.size() && i < 250; ++i) {
                        const auto& p = passes[i];
                        ImGui::Text("#%04u 顶点=%u RT=%ux%u(x%u) DSV=%u | PS=%s",
                                    p.drawIndex, p.indexOrVertexCount, p.rtWidth, p.rtHeight,
                                    p.numRTVs, p.hasDSV ? 1u : 0u, p.psHash.c_str());
                    }
                }
                ImGui::EndChild();
                ImGui::EndTabItem();
            }

            // =====================================================================
            // 标签页 5: 一键全天候原版对比截图 (自动切换时间/天气 + 拼图 + 报告)
            // =====================================================================
            if (ImGui::BeginTabItem("全天候一键截图")) {
                ImGui::TextWrapped("自动按顺序切换游戏时间与天气，分别截取【原版画质 (F10关)】与【V27.2光影 (F10开)】，自动生成左原版/右光影高清对比图、总览拼图 (SUMMARY_CONTACT_SHEET.jpg) 以及像素亮度/帧率/像素差体检报告 (report.txt)。");
                ImGui::Separator();

                ImGui::TextColored(weatherCap.IsConsoleReady() ? ImVec4(0.30f, 0.96f, 0.58f, 1.0f)
                                                               : ImVec4(1.00f, 0.68f, 0.25f, 1.0f),
                                   "控制台检测: %s", weatherCap.GetConfigCheckNote().c_str());
                ImGui::SameLine();
                if (ImGui::SmallButton("重新检测")) {
                    weatherCap.RefreshConsoleConfigStatus();
                }
                if (!weatherCap.IsConsoleReady()) {
                    ImGui::TextColored(ImVec4(1.0f, 0.80f, 0.45f, 1.0f),
                                       "提示: 若要自动切天气，请在 文档\\Euro Truck Simulator 2\\config.cfg 中设置 g_developer \"1\" 与 g_console \"1\" 并重启游戏；下方【仅拍当前画面】无需控制台即可直接使用。");
                }
                ImGui::Separator();

                ImGui::Checkbox("同时截取原版画质对比 (生成左原版 / 右光影拼图)", &m_capIncludeVanilla);
                ImGui::Checkbox("保留原版与光影原分辨率单图 (_MOD.jpg + _VANILLA.jpg)", &m_capSaveSingles);
                ImGui::SliderFloat("切换天气后等待稳定时间", &m_capSettleWeatherSec, 1.0f, 5.0f, "%.1f 秒");
                ImGui::SliderFloat("切换原版对比等待时间", &m_capSettleVanSec, 0.4f, 2.5f, "%.2f 秒");
                ImGui::TextDisabled("按真实秒数计时 (高帧率也不会抢拍)，雨天会自动额外确认雨势切换到位；按 Esc 可随时中止。");
                ImGui::Separator();

                if (ImGui::Button("一键截取 6 组全天候对比 (推荐，约25秒) [F7]", ImVec2(-1, 34))) {
                    weatherCap.StartSuite(CaptureSuiteMode::Quick6, cfg, true,
                                          m_capIncludeVanilla, m_capSaveSingles, m_capSettleWeatherSec, m_capSettleVanSec);
                }
                ImGui::TextDisabled("包含: 正午晴天(12:00) / 白天暴雨(12:00) / 清晨逆光(06:30) / 黄昏日落(18:30) / 阴雨黄昏(19:30) / 午夜雨夜(23:30)");

                if (ImGui::Button("一键截取 10 组深度全天候对比 (约45秒)", ImVec2(-1, 30))) {
                    weatherCap.StartSuite(CaptureSuiteMode::Full10, cfg, true,
                                          m_capIncludeVanilla, m_capSaveSingles, m_capSettleWeatherSec, m_capSettleVanSec);
                }
                ImGui::TextDisabled("额外增加: 上午晴天(09:00) / 午后强光(15:30) / 清晨小雨(06:30) / 午夜晴夜(23:30)");

                if (ImGui::Button("仅拍当前画面 原版 vs 光影 即刻对比 (无需控制台，约1.5秒)", ImVec2(-1, 30))) {
                    weatherCap.StartSuite(CaptureSuiteMode::CurrentOnly, cfg, true,
                                          true, m_capSaveSingles, 0.6f, m_capSettleVanSec);
                }
                ImGui::TextDisabled("适合驾驶室内饰、隧道、货场、后视镜等当前角度直接拍对比图!");

                if (ImGui::Button("一键验证全部 8 种 DRT 引擎 & 色彩风格 (同帧 2x4 拼图 + 像素差报告，约5秒)", ImVec2(-1, 32))) {
                    weatherCap.StartSuite(CaptureSuiteMode::DrtMatrix, cfg, true,
                                          false, m_capSaveSingles, 0.35f, m_capSettleVanSec);
                }
                ImGui::TextDisabled("无需控制台! 自动连拍: 原版 / ARRI经典 / 柯达2383 / 北欧徕卡 / 哈苏HNCS / GT7 ICtCp / Tony / AgX，并写入精确像素差 MAE!");

                if (ImGui::Button("一键逐帧频闪诊断 (连拍8帧 + 频闪热力图 + 7模块自动隔离定位，约4秒) [Ctrl+F7]", ImVec2(-1, 32))) {
                    weatherCap.StartSuite(CaptureSuiteMode::FlickerDiag, cfg, true,
                                          false, m_capSaveSingles, 0.28f, m_capSettleVanSec);
                }
                ImGui::TextDisabled("停车对准频闪远处按 Ctrl+F7 即可! 自动输出: 连续4帧原图 + 3倍热点逐帧放大图 + 7级隔离热力图(直接锁定罪魁祸首模块)!");

                if (!weatherCap.GetLastResultText().empty()) {
                    ImGui::Separator();
                    ImGui::TextColored(ImVec4(0.35f, 0.98f, 0.65f, 1.0f), "%s", weatherCap.GetLastResultText().c_str());
                }
                if (!weatherCap.GetLastOutputDirUtf8().empty()) {
                    ImGui::TextWrapped("输出目录: %s", weatherCap.GetLastOutputDirUtf8().c_str());
                    if (ImGui::Button("复制截图目录路径")) {
                        ImGui::SetClipboardText(weatherCap.GetLastOutputDirUtf8().c_str());
                        m_statusToast = "已复制截图目录路径到剪贴板";
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("在资源管理器打开目录")) {
                        std::wstring cmd = L"explorer.exe \"" + weatherCap.GetLastOutputDirW() + L"\"";
                        STARTUPINFOW si{}; si.cb = sizeof(si);
                        PROCESS_INFORMATION pi{};
                        if (CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
                            CloseHandle(pi.hProcess);
                            CloseHandle(pi.hThread);
                        }
                    }
                }
                ImGui::EndTabItem();
            }

            ImGui::EndTabBar();
        }
    }
    ImGui::End();

    // If user clicked the ImGui window's X close button, cleanly restore game mouse control!
    if (!windowOpen) {
        ToggleVisible();
    }

    ImGui::Render();
    ctx->OMSetRenderTargets(1, &backbufferRTV, nullptr);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
}

} // namespace ol
