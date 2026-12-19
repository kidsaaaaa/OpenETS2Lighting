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

bool IsToggleMenuKey(WPARAM wParam) {
    return (wParam == VK_HOME || wParam == VK_INSERT);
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

bool ShouldQueueForImGui(UINT msg, WPARAM wParam) {
    // Mouse position & left/right/middle buttons are driven cleanly on the render thread via
    // GetCursorPos + GetAsyncKeyState (single source of truth -> ZERO SetCapture / double-click / reopen lockups!).
    // Queue ONLY wheel scroll and keyboard/text events (and NEVER queue VK_HOME/VK_INSERT!).
    switch (msg) {
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
    case WM_CHAR:
        return true;
    case WM_KEYDOWN:
    case WM_KEYUP:
        return !IsToggleMenuKey(wParam);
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
        return false;
    }
    if (!ImGui_ImplDX11_Init(device, ctx)) {
        Logger::Error("OverlayUI: ImGui_ImplDX11_Init failed.");
        ImGui_ImplWin32_Shutdown();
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

    // Cleanly toggle menu on Home/Insert KEYDOWN (ignoring key auto-repeat) and swallow BOTH KEYDOWN & KEYUP!
    // Never touch ImGui::GetIO() from this window thread!
    if ((lpMsg->message == WM_KEYDOWN || lpMsg->message == WM_SYSKEYDOWN ||
         lpMsg->message == WM_KEYUP   || lpMsg->message == WM_SYSKEYUP) &&
        IsToggleMenuKey(lpMsg->wParam)) {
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
            if (ShouldQueueForImGui(lpMsg->message, lpMsg->wParam)) {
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
        if (!oPeekMessageW && (msg == WM_KEYDOWN || msg == WM_KEYUP) && IsToggleMenuKey(wParam)) {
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
                if (ShouldQueueForImGui(msg, wParam)) {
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

void OverlayUI::Render(ID3D11Device* device,
                       ID3D11DeviceContext* ctx,
                       ID3D11RenderTargetView* backbufferRTV,
                       LightingConfig& cfg,
                       ShaderTracker& tracker,
                       DepthCapture& depthCap,
                       Stage3GI& stage3,
                       DxrEngine& dxr,
                       RenderPipeline& pipeline,
                       float fps) {
    if (!m_initialized || !m_visible.load() || !ctx || !backbufferRTV) return;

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

    // Sync string buffers once if empty
    if (m_hdrPathBuf[0] == '\0' && !cfg.customSkyHdrPath.empty()) {
        snprintf(m_hdrPathBuf, sizeof(m_hdrPathBuf), "%s", cfg.customSkyHdrPath.c_str());
    }
    if (m_injectHashBuf[0] == '\0' && !cfg.injectBeforePSHash.empty()) {
        snprintf(m_injectHashBuf, sizeof(m_injectHashBuf), "%s", cfg.injectBeforePSHash.c_str());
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
    if (ImGui::Begin("OpenETS2Lighting 真实光影引擎  [Home/Insert: 隐藏 | F9: 热重载 | F10: 原版对比]###MainWin", &windowOpen)) {
        // 顶部总开关与状态栏
        ImGui::Checkbox("启用光影总开关 (F10)", &cfg.enabled);
        ImGui::SameLine();
        ImGui::Checkbox("引擎原生着色器", &cfg.enableShaderOverrides);
        ImGui::SameLine();
        ImGui::Checkbox("V14 时域路径追踪", &cfg.enableStage3GI);

        ImGui::Checkbox("左右分屏对比 (左=原版 | 右=V14 路径追踪)", &cfg.splitScreenCompare);
        if (cfg.splitScreenCompare) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(140);
            ImGui::SliderFloat("##SplitTop", &cfg.splitPosition, 0.05f, 0.95f, "分界 %.2f");
        }

        size_t ovCount = tracker.GetOverrideCount();
        if (cfg.enabled && cfg.enableStage3GI && stage3.RanThisFrame()) {
            ImGui::TextColored(stage3.IsFrustumValid() ? ImVec4(0.25f, 1.00f, 0.68f, 1.0f) : ImVec4(1.00f, 0.35f, 0.35f, 1.0f),
                               "V21.0 P2.5全材质+G-Buffer水波+隧道镜面 (注入=%s | P2.5=%zu | Tony=%s | UE5=%s | 大地锁=%s)",
                               stage3.RanPreAAThisFrame() ? "Pre-AA(TAA同步)" : "Tonemap回退",
                               cfg.enableP2GbufferMaterials ? tracker.GetP2GbufferCount() : 0u,
                               (cfg.s2UseTonyMcMapface && stage3.IsV19TonyReady()) ? "48^3" : "AgX",
                               (cfg.s3UseUE5Atmo && stage3.IsV19UE5Ready()) ? "4-LUT" : "关",
                               stage3.HasCapturedCamPosCB() ? "已锁" : "旋锁");
        } else if (cfg.enabled && cfg.enableShaderOverrides && ovCount > 0) {
            ImGui::TextColored(ImVec4(0.45f, 0.90f, 0.95f, 1.0f),
                               "阶段二 原生光照已激活 (%zu 个着色器) | ReSTIR SSPT 等待主场景 G-Buffer...", ovCount);
        } else {
            ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.35f, 1.0f),
                               "原生着色器替换: %zu 个 (请确认着色器已放入 open_lighting\\overrides\\)", ovCount);
        }

        ImGui::Text("帧率: %.1f FPS | 画面: %ux%u | 内部HDR: %ux%u | 引擎: 纯 DX11 零跨桥",
                    fps, pipeline.GetWidth(), pipeline.GetHeight(),
                    stage3.GetFullWidth(), stage3.GetFullHeight());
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
            m_selectedPreset = 0;
            m_statusToast = "已恢复默认写实参数 (即时生效)";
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
                m_statusToast = std::string("已应用实时预设: ") + presets[m_selectedPreset];
            }
        }

        if (!m_statusToast.empty()) {
            ImGui::TextColored(ImVec4(0.4f, 0.9f, 0.55f, 1.0f), "%s", m_statusToast.c_str());
        }

        ImGui::Separator();

        if (ImGui::BeginTabBar("MainTabs")) {
            // =====================================================================
            // 标签页 1: V14 纯 DX11 时域路径追踪 (ReSTIR SSPT + SVGF + 物理天空)
            // =====================================================================
            if (ImGui::BeginTabItem("V19 次时代核心 (AAA)")) {
                ImGui::TextColored(ImVec4(0.28f, 1.00f, 0.68f, 1.0f), "【V19 三大开源 AAA 实时渲染新技术 (纯 DX11 Compute Shader + 3D LUT)】");
                ImGui::Checkbox("Tony McMapface 48^3 3D LUT 实拍色调映射 (MIT, 关=电影AgX对比)", &cfg.s2UseTonyMcMapface);
                ImGui::Checkbox("UE5 Hillaire 2020 物理大气 4-LUT + 32^3 3D 体积空气透视 (MIT)", &cfg.s3UseUE5Atmo);
                ImGui::Checkbox("Intel XeGTAO 弯曲法线 + Therrien 2023 32位有限厚度位掩码 GI (MIT CS)", &cfg.s3UseVBGI);
                ImGui::Separator();
                ImGui::TextColored(ImVec4(1.00f, 0.86f, 0.36f, 1.0f), "【V21.0 P2.5 原生全材质引擎 (30核心材质 / 2500+rfx) — 视差路/水波法线/水体/车窗/标线】");
                ImGui::Checkbox("启用 P2.5 原生全材质引擎 (30 材质，含 G-Buffer 雨滴涟漪/水体/玻璃/路标，关=原版)", &cfg.enableP2GbufferMaterials);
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
                ImGui::SliderFloat("干燥柏油路面微光泽", &cfg.s3SSRRoadGloss, 0.00f, 1.50f, "%.2f");
                ImGui::SliderFloat("驾驶室内饰自然天光补光与皮革质感", &cfg.s3CabinLight, 0.00f, 2.00f, "%.2f");
                ImGui::SliderFloat("夜间车灯/霓虹灯实时 SSPT 弹射", &cfg.s3NightBounce, 0.00f, 2.50f, "%.2f");
                ImGui::SliderFloat("光学镜头车灯/阳光晕光 (Halation)", &cfg.s3OpticalGlare, 0.00f, 1.50f, "%.2f");
                const char* s3Dbg[] = {
                    "0: 最终融合画面 (V19 Tony3D + UE5 4-LUT + XeGTAO 弯曲法线 + VBGI)",
                    "1: 仅看 32位 Visibility Bitmask 多反弹间接光 (VBGI)",
                    "2: 仅看 SVGF 时域 GGX 镜面与 2.55x 湿路倒影",
                    "3: 仅看有限厚度天光可见度 / XeGTAO",
                    "4: 仅看近景+360m 远距离屏幕空间太阳阴影",
                    "5: 仅看实时体积光 / 丁达尔光柱",
                    "6: SVGF 时域收敛热力图 (红=运动重置 | 蓝=深度收敛)",
                    "7: 地形流动云影透视图 (验证360度转视角零漂移)",
                    "8: [V19] Intel XeGTAO 3D 弯曲法线 (Bent Normals) 透视",
                    "9: [V19] UE5 Hillaire 32^3 3D 物理大气空气透视体积表"
                };
                ImGui::Combo("V19 AAA 渲染管线透视检查", &cfg.s3DebugView, s3Dbg, 10);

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
                ImGui::TextColored(ImVec4(0.55f, 0.85f, 1.0f, 1.0f), "【HDR 曝光、云层防过曝与电影 AgX 调色】");
                ImGui::SliderFloat("HDR 全局曝光倍率", &cfg.s2Exposure, 0.45f, 1.80f, "%.2f");
                ImGui::SliderFloat("云层防过曝肩部压缩", &cfg.s2HighlightShoulder, 4.0f, 50.0f, "%.1f");
                ImGui::SliderFloat("原生 HDR 泛光强度 (Bloom)", &cfg.s2BloomScale, 0.00f, 1.50f, "%.2f");
                ImGui::SliderFloat("电影反差力度 (Contrast)", &cfg.s2Contrast, 0.85f, 1.50f, "%.2f");
                ImGui::SliderFloat("自然色彩饱和度", &cfg.s2Saturation, 0.50f, 1.60f, "%.2f");
                ImGui::SliderFloat("色温 (冷蓝 <-> 暖阳)", &cfg.s2Temperature, -0.40f, 0.40f, "%.2f");
                ImGui::SliderFloat("色调 (偏绿 <-> 偏洋红)", &cfg.s2Tint, -0.30f, 0.30f, "%.2f");
                ImGui::Checkbox("AMD FidelityFX CAS 清晰锐化", &cfg.enableCAS);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(200);
                ImGui::SliderFloat("锐化", &cfg.casSharpness, 0.0f, 1.0f, "%.2f");
                ImGui::EndTabItem();
            }

            // =====================================================================
            // 标签页 2: 抗锯齿与画面对比调试
            // =====================================================================
            if (ImGui::BeginTabItem("抗锯齿与调试")) {
                ImGui::Checkbox("左右分屏对比 (仅对比后期通道; 对比原生光影请按 F10)", &cfg.splitScreenCompare);
                if (cfg.splitScreenCompare) {
                    ImGui::SliderFloat("分屏位置", &cfg.splitPosition, 0.05f, 0.95f, "%.2f");
                }
                ImGui::Separator();
                ImGui::Checkbox("启用 FXAA 3.11 边缘抗锯齿 (若游戏已开 SMAA/TAA 建议关闭)", &cfg.enableFXAA);
                ImGui::SliderFloat("FXAA 质量", &cfg.fxaaQuality, 0.0f, 1.0f, "%.2f");
                ImGui::Separator();
                ImGui::Checkbox("启用后置时域 AA (若游戏已开原生 TAA 请关闭，避免拖影)", &cfg.enableTAA);
                ImGui::SliderFloat("时域混合权重", &cfg.taaFeedback, 0.0f, 0.90f, "%.2f");
                ImGui::SliderFloat("方差防拖影裁剪", &cfg.taaVarianceClamp, 0.5f, 2.5f, "%.2f");
                ImGui::Separator();
                const char* debugViews[] = {
                    "0: 正常最终画面",
                    "1: 线性深度缓冲 (兼容模式)",
                    "2: 视图法线重建 (兼容模式)",
                    "3: 旧版屏幕 GTAO 遮蔽图",
                    "4: 旧版 HDR + IBL 中间图",
                    "5: 旧版 Bloom 泛光图"
                };
                ImGui::Combo("调试视图", &cfg.debugView, debugViews, 6);
                ImGui::Checkbox("后备缓冲为 sRGB 色彩空间", &cfg.inputIsSRGB);
                ImGui::EndTabItem();
            }

            // =====================================================================
            // 标签页 3: 兼容后期模式（旧版 Stage-1 屏幕滤镜，默认全关，避免与阶段二叠加或产生鬼影）
            // =====================================================================
            if (ImGui::BeginTabItem("兼容后期模式 (旧版)")) {
                ImGui::TextColored(ImVec4(1.0f, 0.80f, 0.35f, 1.0f),
                                   "说明: 阶段二原生光影已激活时，无需开启本页旧版屏幕后期！");
                ImGui::TextDisabled("开启旧版屏幕 GTAO/IBL 会额外拷贝深度缓冲并略微降帧，且屏幕后置 AO 会叠在 UI 上。");
                ImGui::TextDisabled("如需调整车底阴影，请直接用第一页的【车底/轮胎原生接触 AO】滑块（零鬼影、不穿帮）。");
                ImGui::Separator();

                if (ImGui::CollapsingHeader("旧版屏幕 GTAO (已默认关闭时域拖尾防鬼影)")) {
                    ImGui::Checkbox("启用旧版屏幕后置 GTAO", &cfg.enableGTAO);
                    ImGui::SliderFloat("驾驶室分界 (米)", &cfg.aoCabinDistance, 0.8f, 6.0f);
                    ImGui::SliderFloat("驾驶室 AO 半径", &cfg.aoCabinRadius, 0.05f, 1.0f);
                    ImGui::SliderFloat("驾驶室 AO 强度", &cfg.aoCabinIntensity, 0.0f, 2.5f);
                    ImGui::SliderFloat("车外 AO 半径", &cfg.aoExteriorRadius, 0.3f, 4.0f);
                    ImGui::SliderFloat("车外 AO 强度", &cfg.aoExteriorIntensity, 0.0f, 2.5f);
                    ImGui::SliderFloat("时域平滑 (0=纯空间零鬼影)", &cfg.aoTemporalBlend, 0.0f, 0.85f);
                    ImGui::SliderInt("采样步数", &cfg.aoSamples, 2, 10);
                    ImGui::Checkbox("反转深度 Reversed-Z", &cfg.reversedZ);

                    ImGui::Text("深度通道选择:");
                    if (ImGui::RadioButton("自动选择主场景深度", cfg.depthPassOverride == -1)) {
                        cfg.depthPassOverride = -1;
                    }
                    auto depthPasses = depthCap.GetLastFramePasses();
                    for (const auto& dp : depthPasses) {
                        char label[160];
                        snprintf(label, sizeof(label), "通道 #%d: %ux%u | %u 绘制 | %s%s",
                                 dp.passIndex, dp.width, dp.height, dp.drawCalls,
                                 dp.clearedMidFrame ? "中途清空" : "保留至呈现",
                                 dp.selected ? " [当前]" : "");
                        if (ImGui::RadioButton(label, cfg.depthPassOverride == dp.passIndex)) {
                            cfg.depthPassOverride = dp.passIndex;
                        }
                    }
                }

                if (ImGui::CollapsingHeader("旧版屏幕后置 IBL 与自定义天空")) {
                    ImGui::Checkbox("启用旧版屏幕后置 PBR + IBL", &cfg.enableIBL);
                    ImGui::SliderFloat("漫反射补光", &cfg.iblDiffuseStrength, 0.0f, 1.0f);
                    ImGui::SliderFloat("镜面反射", &cfg.iblSpecularStrength, 0.0f, 1.2f);
                    ImGui::SliderFloat("太阳高度角", &cfg.skySunElevation, -15.0f, 85.0f);
                    ImGui::SliderFloat("太阳方位角", &cfg.skySunAzimuth, 0.0f, 360.0f);
                    ImGui::InputText("自定义 .hdr 天空路径", m_hdrPathBuf, sizeof(m_hdrPathBuf));
                    if (ImGui::Button("加载 HDR 天空")) cfg.customSkyHdrPath = m_hdrPathBuf;
                    ImGui::SameLine();
                    if (ImGui::Button("恢复程序化天空")) { m_hdrPathBuf[0] = '\0'; cfg.customSkyHdrPath.clear(); }
                }

                if (ImGui::CollapsingHeader("旧版屏幕后置 HDR 调色")) {
                    ImGui::Checkbox("启用旧版屏幕后置 HDR 调色", &cfg.enableHDRTonemap);
                    ImGui::SliderFloat("旧版曝光补偿", &cfg.exposureBias, -1.5f, 1.5f);
                    ImGui::Checkbox("旧版后置 Bloom", &cfg.enableBloom);
                    ImGui::SliderFloat("旧版 Bloom 强度", &cfg.bloomIntensity, 0.0f, 1.0f);
                    ImGui::SliderFloat("旧版对比度", &cfg.contrast, 0.7f, 1.4f);
                    ImGui::SliderFloat("旧版饱和度", &cfg.saturation, 0.5f, 1.5f);
                }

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
