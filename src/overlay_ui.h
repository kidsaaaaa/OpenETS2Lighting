#pragma once
#include "config.h"
#include "shader_tracker.h"
#include "stage3_gi.h"
#include "dlss_engine.h"
#include "dxr_engine.h"
#include "render_pipeline.h"
#include "weather_capture.h"
#include <d3d11.h>
#include <windows.h>
#include <atomic>
#include <mutex>
#include <vector>

namespace ol {

class OverlayUI {
public:
    bool Init(HWND hwnd, ID3D11Device* device, ID3D11DeviceContext* ctx, const std::wstring& dllDir);
    void Shutdown();

    void ToggleVisible();
    void SetVisible(bool visible) {
        if (m_visible.load() != visible) ToggleVisible();
    }
    bool IsVisible() const { return m_visible.load(); }
    void SetJRDevoCoop(bool active) { m_jrdevoCoop.store(active); }
    bool IsJRDevoCoop() const { return m_jrdevoCoop.load(); }
    void SetToggleMenuKey(int vk) { if (vk > 0) m_customToggleKey.store(vk); }

    void Render(ID3D11Device* device,
                ID3D11DeviceContext* ctx,
                ID3D11RenderTargetView* backbufferRTV,
                LightingConfig& cfg,
                ShaderTracker& tracker,
                Stage3GI& stage3,
                DlssEngine& dlss,
                DxrEngine& dxr,
                RenderPipeline& pipeline,
                WeatherCapture& weatherCap,
                float fps);

    // Non-intrusive top-center progress pill shown during automated all-weather capture (drawn AFTER backbuffer readback!)
    void RenderCaptureBanner(ID3D11DeviceContext* ctx,
                             ID3D11RenderTargetView* backbufferRTV,
                             const WeatherCapture& weatherCap);

private:
    struct QueuedInputMsg {
        UINT msg;
        WPARAM wParam;
        LPARAM lParam;
    };

    void InstallInputHooks();
    void RemoveInputHooks();
    void ApplyCursorStateOnWindowThread(bool visible);
    void EnqueueInputMsg(UINT msg, WPARAM wParam, LPARAM lParam);
    void ClearQueuedMsgs();

    static LRESULT CALLBACK HookedWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static BOOL WINAPI hkSetCursorPos(int X, int Y);
    static BOOL WINAPI hkClipCursor(const RECT* lpRect);
    static int  WINAPI hkShowCursor(BOOL bShow);
    static UINT WINAPI hkGetRawInputData(HRAWINPUT hRawInput, UINT uiCommand, LPVOID pData, PUINT pcbSize, UINT cbSizeHeader);
    static BOOL WINAPI hkPeekMessageW(LPMSG lpMsg, HWND hWnd, UINT wMsgFilterMin, UINT wMsgFilterMax, UINT wRemoveMsg);

    HWND m_hwnd = nullptr;
    WNDPROC m_origWndProc = nullptr;
    std::wstring m_dllDir;
    bool m_initialized = false;
    bool m_inputHooksInstalled = false;
    std::atomic<bool> m_visible{ false };
    std::atomic<bool> m_jrdevoCoop{ false };
    std::atomic<int>  m_customToggleKey{ VK_INSERT };
    std::atomic<bool> m_needResetOnOpen{ true };
    std::atomic<int> m_pendingCursorApply{ 0 }; // 0=none, 1=unlock cursor, -1=restore cursor

    // Render-thread only mouse button edge tracker
    bool m_prevMouseBtn[3] = { false, false, false };

    bool m_hasSavedClipRect = false;
    RECT m_savedClipRect{};
    int m_showCursorIncrements = 0;

    std::mutex m_msgMutex;
    std::vector<QueuedInputMsg> m_queuedMsgs;

    int m_selectedPreset = 0;
    char m_injectHashBuf[64] = {};
    bool m_injectHashSynced = false;
    std::string m_statusToast;
    bool  m_capIncludeVanilla = true;
    bool  m_capSaveSingles = true;
    float m_capSettleWeatherSec = 2.0f;
    float m_capSettleVanSec = 0.65f;

    static OverlayUI* s_instance;
};

} // namespace ol
