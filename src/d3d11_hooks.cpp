#include "d3d11_hooks.h"
#include "logger.h"
#include "config.h"
#include "shader_tracker.h"
#include "stage3_gi.h"
#include "dlss_engine.h"
#include "dxr_engine.h"
#include "render_pipeline.h"
#include "overlay_ui.h"
#include "weather_capture.h"
#include "../third_party/minhook/include/MinHook.h"
#include <mutex>
#include <atomic>
#include <chrono>
#include <cmath>
#include <vector>
#include <unordered_map>
#include <windows.h>

namespace ol {

namespace {

std::wstring g_dllDir;
LightingConfig g_config;
ShaderTracker g_tracker;
Stage3GI g_stage3GI;
DlssEngine g_dlssEngine;
DxrEngine g_dxrEngine;
RenderPipeline g_pipeline;
OverlayUI g_overlay;
WeatherCapture g_weatherCapture;

std::mutex g_hookMutex;
bool g_mhInitialized = false;
bool g_swapChainHooked = false;
bool g_deviceHooked = false;
bool g_contextHooked = false;
bool g_pipelineReady = false;

IDXGISwapChain* g_mainSwapChain = nullptr;
ID3D11Device* g_device = nullptr;
ID3D11DeviceContext* g_context = nullptr;
ID3D11DeviceContext1* g_context1 = nullptr;
ID3D11RenderTargetView* g_bbRTV = nullptr;
HWND g_hwnd = nullptr;

uint32_t g_frameNumber = 0;
bool g_injectedThisFrame = false;
std::chrono::steady_clock::time_point g_lastFrameTime;
std::chrono::steady_clock::time_point g_startTime = std::chrono::steady_clock::now();
float g_smoothedFps = 60.0f;
float g_lastFrameDt = 1.0f / 60.0f;

thread_local bool g_inInternalCall = false;

// Original function pointers
using PFN_CreateSwapChain = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
using PFN_CreateSwapChainForHwnd = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**);
using PFN_Present = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using PFN_Present1 = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
using PFN_ResizeBuffers = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using PFN_CreateInputLayout = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const D3D11_INPUT_ELEMENT_DESC*, UINT, const void*, SIZE_T, ID3D11InputLayout**);
using PFN_CreateVertexShader = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11VertexShader**);
using PFN_CreatePixelShader = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11PixelShader**);
using PFN_PSSetShader = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11PixelShader*, ID3D11ClassInstance* const*, UINT);
using PFN_PSSetSamplers = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, ID3D11SamplerState* const*);
using PFN_OMSetRenderTargets = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, ID3D11RenderTargetView* const*, ID3D11DepthStencilView*);
using PFN_OMSetBlendState = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11BlendState*, const FLOAT[4], UINT);
using PFN_RSSetViewports = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, const D3D11_VIEWPORT*);
using PFN_DrawIndexed = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, INT);
using PFN_Draw = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT);
using PFN_Map = HRESULT(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT, D3D11_MAP, UINT, D3D11_MAPPED_SUBRESOURCE*);
using PFN_UpdateSubresource = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT, const D3D11_BOX*, const void*, UINT, UINT);
using PFN_UpdateSubresource1 = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext1*, ID3D11Resource*, UINT, const D3D11_BOX*, const void*, UINT, UINT, UINT);
using PFN_DiscardResource = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext1*, ID3D11Resource*);
using PFN_DiscardView = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext1*, ID3D11View*);
using PFN_DiscardView1 = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext1*, ID3D11View*, const D3D11_RECT*, UINT);
using PFN_DrawIndexedInstanced = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT, INT, UINT);
using PFN_ClearDepthStencilView = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11DepthStencilView*, UINT, FLOAT, UINT8);

PFN_CreateSwapChain oCreateSwapChain = nullptr;
PFN_CreateSwapChainForHwnd oCreateSwapChainForHwnd = nullptr;
PFN_Present oPresent = nullptr;
PFN_Present1 oPresent1 = nullptr;
PFN_ResizeBuffers oResizeBuffers = nullptr;
PFN_CreateInputLayout oCreateInputLayout = nullptr;
PFN_CreateVertexShader oCreateVertexShader = nullptr;
PFN_CreatePixelShader oCreatePixelShader = nullptr;
PFN_PSSetShader oPSSetShader = nullptr;
PFN_PSSetSamplers oPSSetSamplers = nullptr;
PFN_OMSetRenderTargets oOMSetRenderTargets = nullptr;
PFN_OMSetBlendState oOMSetBlendState = nullptr;
PFN_RSSetViewports oRSSetViewports = nullptr;
PFN_DrawIndexed oDrawIndexed = nullptr;
PFN_Draw oDraw = nullptr;
PFN_Map oMap = nullptr;
PFN_UpdateSubresource oUpdateSubresource = nullptr;
PFN_UpdateSubresource1 oUpdateSubresource1 = nullptr;
PFN_DiscardResource oDiscardResource = nullptr;
PFN_DiscardView oDiscardView = nullptr;
PFN_DiscardView1 oDiscardView1 = nullptr;
PFN_DrawIndexedInstanced oDrawIndexedInstanced = nullptr;
PFN_ClearDepthStencilView oClearDepthStencilView = nullptr;

// Main 3D G-Buffer / Tonemap / Backbuffer / DLSS Viewport Jitter & Negative Mip LOD Bias state (render-thread only)
bool g_isMainGBufferBound = false;
bool g_isTonemapTargetBound = false;
bool g_isBackbufferBound = false;
void* g_bbTexPtr = nullptr;
uint32_t g_bbW = 0, g_bbH = 0;
DXGI_FORMAT g_bbFmt = DXGI_FORMAT_UNKNOWN;
void* g_sceneDepthTexPtr = nullptr;
uint32_t g_sceneRenderW = 0, g_sceneRenderH = 0;
uint32_t g_prevMainRenderW = 0, g_prevMainRenderH = 0;
int g_smallerGbufFrames = 0;
bool g_sawMainGBufThisFrame = false;
bool g_sawSmaller4RtvThisFrame = false;
bool g_isMainGBufferJitterPass = false;
bool g_isMainGBufferObjMvBound = false;
bool g_isMainSceneJitterPass = false;
bool g_currentIsObjMvPS = false;
bool g_jitterAppliedThisFrame = false;

// V23.0 O(1) RT4 Write-Mask BlendState Fix Cache (prevents IndependentBlendEnable=TRUE from silently dropping SV_Target4 o4!)
struct Rt4BlendEntry {
    ID3D11BlendState* orig  = nullptr;
    ID3D11BlendState* fixed = nullptr;
    bool needsFix = false;
};
std::unordered_map<ID3D11BlendState*, Rt4BlendEntry> g_rt4BlendMap;
bool g_swappedRt4BlendState = false;
ID3D11BlendState* g_savedOrigBlendState = nullptr;
FLOAT g_savedBlendFactor[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
UINT  g_savedSampleMask = 0xFFFFFFFFu;

void ClearRt4BlendCache() {
    if (g_savedOrigBlendState) { g_savedOrigBlendState->Release(); g_savedOrigBlendState = nullptr; }
    g_swappedRt4BlendState = false;
    for (auto& kv : g_rt4BlendMap) {
        if (kv.second.fixed && kv.second.fixed != kv.second.orig) kv.second.fixed->Release();
        if (kv.second.orig) kv.second.orig->Release();
    }
    g_rt4BlendMap.clear();
}

ID3D11BlendState* GetOrCreateRt4BlendState(ID3D11BlendState* orig) {
    if (!orig || !g_device) return orig;
    auto it = g_rt4BlendMap.find(orig);
    if (it != g_rt4BlendMap.end()) {
        return it->second.needsFix ? it->second.fixed : orig;
    }
    if (g_rt4BlendMap.size() >= 256u) return orig;
    D3D11_BLEND_DESC bd{};
    orig->GetDesc(&bd);
    Rt4BlendEntry entry{};
    entry.orig = orig;
    orig->AddRef();
    if (bd.IndependentBlendEnable && bd.RenderTarget[4].RenderTargetWriteMask == 0 && !bd.RenderTarget[4].BlendEnable) {
        bd.RenderTarget[4].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        ID3D11BlendState* fixed = nullptr;
        if (SUCCEEDED(g_device->CreateBlendState(&bd, &fixed)) && fixed) {
            entry.fixed = fixed;
            entry.needsFix = true;
        }
    }
    g_rt4BlendMap[orig] = entry;
    return entry.needsFix ? entry.fixed : orig;
}

void RestoreRt4BlendStateIfSwapped(ID3D11DeviceContext* ctx) {
    if (!g_swappedRt4BlendState || !ctx || !oOMSetBlendState) return;
    oOMSetBlendState(ctx, g_savedOrigBlendState, g_savedBlendFactor, g_savedSampleMask);
    if (g_savedOrigBlendState) { g_savedOrigBlendState->Release(); g_savedOrigBlendState = nullptr; }
    g_swappedRt4BlendState = false;
}
bool g_dlssFinalBlitAttempted = false;
D3D11_VIEWPORT g_gameVPs[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
UINT g_gameVPCount = 0;
bool g_vpCurrentlyShifted = false;
float g_vpCurShiftX = 0.0f, g_vpCurShiftY = 0.0f;

// V22.5 O(1) Negative Texture Mip LOD Bias Sampler Cache + Exit-Restore Guard (zero leak to UI/post/mirrors!)
struct BiasedSamplerEntry {
    ID3D11SamplerState* orig = nullptr;
    ID3D11SamplerState* biased = nullptr;
    bool eligible = false;
};
std::unordered_map<ID3D11SamplerState*, BiasedSamplerEntry> g_samplerBiasMap;
std::unordered_map<ID3D11SamplerState*, ID3D11SamplerState*> g_biasedToOrigMap;
float g_activeMipLodBias = 0.0f;
float g_cachedMipLodBias = 0.0f;
bool  g_loggedMipBias = false;
bool  g_usedBiasedSamplerThisPass = false;

void ClearBiasedSamplerCache() {
    for (auto& kv : g_samplerBiasMap) {
        if (kv.second.biased) kv.second.biased->Release();
        if (kv.second.orig)   kv.second.orig->Release();
    }
    g_samplerBiasMap.clear();
    g_biasedToOrigMap.clear();
    g_cachedMipLodBias = 0.0f;
    g_usedBiasedSamplerThisPass = false;
}

void RestoreUnbiasedPSSamplers(ID3D11DeviceContext* ctx) {
    if (!ctx || !oPSSetSamplers || !g_usedBiasedSamplerThisPass || g_biasedToOrigMap.empty()) {
        g_usedBiasedSamplerThisPass = false;
        return;
    }
    ID3D11SamplerState* cur[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT] = {};
    ctx->PSGetSamplers(0, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, cur);
    bool anyRestored = false;
    ID3D11SamplerState* restored[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT] = {};
    for (UINT i = 0; i < D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT; ++i) {
        restored[i] = cur[i];
        if (cur[i]) {
            auto it = g_biasedToOrigMap.find(cur[i]);
            if (it != g_biasedToOrigMap.end() && it->second) {
                restored[i] = it->second;
                anyRestored = true;
            }
        }
    }
    if (anyRestored) {
        oPSSetSamplers(ctx, 0, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, restored);
    }
    for (UINT i = 0; i < D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT; ++i) {
        if (cur[i]) cur[i]->Release();
    }
    g_usedBiasedSamplerThisPass = false;
}

bool IsMipBiasEligibleFilter(D3D11_FILTER f) {
    return f == D3D11_FILTER_MIN_MAG_MIP_LINEAR ||
           f == D3D11_FILTER_ANISOTROPIC ||
           f == D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT ||
           f == D3D11_FILTER_MIN_LINEAR_MAG_POINT_MIP_LINEAR;
}

ID3D11SamplerState* GetOrCreateBiasedSampler(ID3D11SamplerState* orig, float bias) {
    if (!orig || !g_device || bias >= -0.05f) return orig;
    if (std::fabs(bias - g_cachedMipLodBias) > 0.01f || g_samplerBiasMap.size() > 256) {
        ClearBiasedSamplerCache();
        g_cachedMipLodBias = bias;
    }
    auto it = g_samplerBiasMap.find(orig);
    if (it != g_samplerBiasMap.end()) {
        return (it->second.eligible && it->second.biased) ? it->second.biased : orig;
    }
    D3D11_SAMPLER_DESC sd{};
    orig->GetDesc(&sd);
    BiasedSamplerEntry entry{};
    entry.orig = orig;
    orig->AddRef();
    entry.eligible = IsMipBiasEligibleFilter(sd.Filter) && (sd.MaxLOD > 0.0f);
    if (entry.eligible) {
        sd.MipLODBias = std::max(-4.0f, std::min(0.0f, sd.MipLODBias + bias));
        g_inInternalCall = true;
        if (FAILED(g_device->CreateSamplerState(&sd, &entry.biased))) {
            entry.biased = nullptr;
            entry.eligible = false;
        }
        g_inInternalCall = false;
    }
    g_samplerBiasMap[orig] = entry;
    if (entry.eligible && entry.biased) {
        g_biasedToOrigMap[entry.biased] = orig;
        if (!g_loggedMipBias) {
            g_loggedMipBias = true;
            Logger::Info("DlssEngine V22.5: Texture Negative Mip LOD Bias ACTIVE (bias=%.3f for %ux%u -> %ux%u) — razor-sharp upscaled textures!",
                         bias, g_sceneRenderW, g_sceneRenderH, g_bbW, g_bbH);
        }
    }
    return (entry.eligible && entry.biased) ? entry.biased : orig;
}

bool IsMainWindowFocused() {
    if (!g_hwnd) return true;
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    if (fg == g_hwnd) return true;
    DWORD pidGame = 0, pidFg = 0;
    GetWindowThreadProcessId(g_hwnd, &pidGame);
    GetWindowThreadProcessId(fg, &pidFg);
    return (pidGame != 0 && pidGame == pidFg);
}

// Stage-2/3 Real-Time Native Shader Parameter Buffer (bound to register(b13) on all ETS2 overrides!)
struct alignas(16) Stage2Constants {
    float p0[4]; // x=sunKeyBoost, y=ambientFill, z=skyIBLStrength, w=albedoDepth
    float p1[4]; // x=contactAO, y=specIBL, z=clearcoat, w=wetRoadDarken
    float p2[4]; // x=exposure, y=bloomScale, z=highlightShoulder, w=contrast
    float p3[4]; // x=saturation, y=temperature, z=tint, w=foliageNatural
    float p4[4]; // x=fogClear, y=sunScatter, z=stage3Active, w=splitPos
    float p5[4]; // x=useTonyMcMapface, y=useUE5Atmo, z=useVBGI, w=0.0f (reserved; never collides with stale disk overrides!)
    float p6[4]; // x=hasWorldCamPos (0/1), y=liveRainLevel (0..1), z=p2TruckCoatQuality, w=p2RoadMicroNormal
    float p7[4]; // x=p2FoliageVolume, y=elapsedSec (for G-Buffer raindrop ripples), z=hasRoadWorldMatrix (0/1), w=p2WaterGlassQuality
    float p8[4]; // V24.0: x=liveSunFraction, y=validFlag(1.0), z=s2MirrorBalance, w=s2NightExposure
    float p9[4]; // V24.0: x=s2Shadows, y=s2Highlights, z=s2Whites, w=s2Vibrance
    float p10[4];// V24.0: x=liveWetDeposit(0..1), y=liveDaylight(0..1), z=s2DynamicContrast, w=p2WetGlossAA(1.0)
    float p11[4];// V25.3: x=s2Clarity(0..1), y=s2ColorProfile(0..3), z=liveRain(0..1), w=liveSunElevNorm(0..1)
    float p12[4];// V27.4: x=dlssJitterPxX, y=dlssJitterPxY, z=dlssJitterActive(0/1), w=s2FoliageVitality(0..1.5)
};
ID3D11Buffer* g_stage2CB = nullptr;
bool g_loggedPreAAInject = false;
bool g_jrdevoDetected = false;
bool g_jrdevoCheckedLate = false;

bool DetectExternalDLAAProxy(const std::wstring& /*dllDir*/) {
    // V22.0: Our own dxgi.dll now loads nvngx_dlss.dll directly!
    // Only detect an external non-System32 dinput8.dll (e.g., JRDevo standalone proxy) so we yield cleanly if left on disk.
    if (HMODULE hDi = GetModuleHandleW(L"dinput8.dll")) {
        if (GetProcAddress(hDi, "OpenETS2_BootstrapMarker") == nullptr) {
            wchar_t path[MAX_PATH] = {};
            if (GetModuleFileNameW(hDi, path, MAX_PATH) > 0) {
                std::wstring low(path);
                for (auto& ch : low) ch = (wchar_t)towlower(ch);
                if (low.find(L"\\system32\\") == std::wstring::npos &&
                    low.find(L"\\syswow64\\") == std::wstring::npos) {
                    return true;
                }
            }
        }
    }
    return false;
}

void UpdateJRDevoCoopState() {
    bool found = DetectExternalDLAAProxy(g_dllDir);
    if (found && !g_jrdevoDetected) {
        g_jrdevoDetected = true;
        g_activeMipLodBias = 0.0f;
        g_dlssEngine.Shutdown();
        g_overlay.SetJRDevoCoop(true);
        g_stage3GI.SetExternalJitterActive(true);
        Logger::Warn("V22.4: External dinput8.dll (JRDevo standalone proxy) detected — shut down built-in DLSS to prevent double-NGX conflict! Remove dinput8.dll (keep nvngx_dlss.dll) to enable V22.4 single-DLL fusion.");
    }
}

bool IsDlssWorkAllowed() {
    if (g_jrdevoDetected || g_stage3GI.RanPreAAPrevFrame()) return false;
    return g_dlssEngine.CanRun(g_config, g_sceneRenderW, g_sceneRenderH, g_bbW, g_bbH);
}

bool ShouldApplyDlssJitter() {
    if (!IsDlssWorkAllowed()) return false;
    if (g_sceneRenderW < 640 || g_sceneRenderH < 360 || g_bbW < 640 || g_bbH < 360) return false;
    // V22.5: >100% scaling now automatically engages Multi-Tap Karis SSAA + 6-DOF TAA, so keep jitter active!
    return true;
}

void ReconcileDlssViewports(ID3D11DeviceContext* ctx, bool gameJustSet, bool forceUnshift = false) {
    if (!ctx || !oRSSetViewports || g_gameVPCount == 0) return;
    const bool wantShift = !forceUnshift && g_isMainSceneJitterPass && ShouldApplyDlssJitter() &&
                           (UINT)g_gameVPs[0].Width == g_sceneRenderW && (UINT)g_gameVPs[0].Height == g_sceneRenderH &&
                           g_gameVPs[0].TopLeftX == 0.0f && g_gameVPs[0].TopLeftY == 0.0f;
    const float jx = std::max(-0.49f, std::min(0.49f, g_dlssEngine.GetJitterX()));
    const float jy = std::max(-0.49f, std::min(0.49f, g_dlssEngine.GetJitterY()));
    if (!gameJustSet && wantShift == g_vpCurrentlyShifted &&
        (!wantShift || (g_vpCurShiftX == jx && g_vpCurShiftY == jy))) {
        return;
    }
    if (wantShift) {
        D3D11_VIEWPORT v[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
        std::memcpy(v, g_gameVPs, g_gameVPCount * sizeof(D3D11_VIEWPORT));
        // V22.5: Pure sub-pixel translation (|jx|,|jy| <= 0.49 < 0.50 keeps pixel centers 0.5 and W-0.5 strictly
        // inside [jx, jx+W] under D3D11 top-left fill rule with ZERO +0.5..+1.0px stretch vs deferred/Stage-3/HUD!)
        v[0].TopLeftX += jx;
        v[0].TopLeftY += jy;
        oRSSetViewports(ctx, g_gameVPCount, v);
        g_vpCurrentlyShifted = true;
        g_jitterAppliedThisFrame = true;
        g_vpCurShiftX = jx;
        g_vpCurShiftY = jy;
    } else {
        oRSSetViewports(ctx, g_gameVPCount, g_gameVPs);
        g_vpCurrentlyShifted = false;
    }
}

struct ScopedFsUnshiftGuard {
    ID3D11DeviceContext* ctx = nullptr;
    bool unshifted = false;
    ScopedFsUnshiftGuard(ID3D11DeviceContext* c, UINT vertexCount) : ctx(c) {
        // V22.3: Only unshift fullscreen non-indexed fog triangles (Draw verts=3 or 4, depth 0..1)!
        // NEVER unshift DrawIndexed(6) which can be 2-triangle 3D cabin screens/signs!
        if (ctx && (vertexCount == 3u || vertexCount == 4u) && g_vpCurrentlyShifted &&
            g_gameVPCount > 0 && g_gameVPs[0].MinDepth == 0.0f && g_gameVPs[0].MaxDepth == 1.0f) {
            ReconcileDlssViewports(ctx, false, true);
            unshifted = true;
        }
    }
    ~ScopedFsUnshiftGuard() {
        if (unshifted && ctx) {
            ReconcileDlssViewports(ctx, false, false);
        }
    }
};

MvpClass g_currentMvpClass = MvpClass::Generic;

inline void RecordMvpForDlssIfNeeded(ID3D11DeviceContext* ctx, UINT indexCount, UINT startIndex, INT baseVertex) {
    const bool wantObjMv = g_isMainGBufferObjMvBound && g_currentIsObjMvPS;
    if (!g_isMainGBufferJitterPass || !g_context1 || g_gameVPCount == 0 || indexCount < 12u || !IsDlssWorkAllowed()) {
        if (wantObjMv) {
            g_inInternalCall = true;
            g_dlssEngine.BindObjIdCB(ctx, g_context1, 0u);
            g_inInternalCall = false;
        }
        return;
    }
    const int layer = (g_gameVPs[0].MinDepth >= 0.85f) ? 1 : 0;
    const MvpClass cls = (layer == 1) ? MvpClass::Generic : g_currentMvpClass;
    const bool wantCamMvp = g_dlssEngine.CanRecordMvp(layer, cls);
    const bool wantDynObj = wantObjMv && (layer == 0);
    if (!wantCamMvp && !wantDynObj) {
        if (wantObjMv) {
            g_inInternalCall = true;
            g_dlssEngine.BindObjIdCB(ctx, g_context1, 0u);
            g_inInternalCall = false;
        }
        return;
    }
    ID3D11Buffer* cb = nullptr;
    UINT first = 0, num = 0;
    g_context1->VSGetConstantBuffers1(0, 1, &cb, &first, &num);
    if (!cb) {
        if (wantObjMv) {
            g_inInternalCall = true;
            g_dlssEngine.BindObjIdCB(ctx, g_context1, 0u);
            g_inInternalCall = false;
        }
        return;
    }
    const UINT byteOff = first * 16u + 64u;
    D3D11_BUFFER_DESC bd{};
    cb->GetDesc(&bd);
    uint32_t assignedObjId = 0u;
    if (num >= 8u && byteOff + 64u <= bd.ByteWidth) {
        MvpDrawKey key{};
        ID3D11Buffer* ib = nullptr; DXGI_FORMAT ibFmt = DXGI_FORMAT_UNKNOWN; UINT ibOff = 0;
        ID3D11Buffer* vb = nullptr; UINT vbStride = 0, vbOff = 0;
        ctx->IAGetIndexBuffer(&ib, &ibFmt, &ibOff);
        ctx->IAGetVertexBuffers(0, 1, &vb, &vbStride, &vbOff);
        key.ib = ib; key.vb = vb; key.ibOffset = ibOff; key.vbOffset = vbOff;
        key.indexCount = indexCount; key.startIndex = startIndex; key.baseVertex = baseVertex;
        key.ComputeHash();
        if (ib) ib->Release();
        if (vb) vb->Release();
        g_inInternalCall = true;
        if (wantCamMvp) {
            g_dlssEngine.RecordMvpCandidate(ctx, layer, cls, cb, byteOff, key);
        }
        if (wantDynObj) {
            assignedObjId = g_dlssEngine.RecordDynamicObjectMvp(ctx, (cls == MvpClass::Vehicle), cb, byteOff, key);
        }
        g_inInternalCall = false;
    }
    cb->Release();
    if (wantObjMv) {
        g_inInternalCall = true;
        g_dlssEngine.BindObjIdCB(ctx, g_context1, assignedObjId);
        g_inInternalCall = false;
    }
}

enum class PSRole : int {
    None = 0,
    MainComposeRainy = 1,
    MainComposeSunny = 2,
    MainComposeNonPlanarRain = 3,
    MainFog = 4,
    MainTonemap = 5,
    FoliageWorld = 6,
    AutoTonemap = 7,
    PreAAPrepare = 8,
    P2GbufferMaterial = 9,
    P2RoadRipple = 10,
    FinalScaleBlit = 11
};
PSRole g_currentPSRole = PSRole::None;
bool   g_loggedRoadVSCB = false;

// V21.2 Zero-Latency Current-Draw Road VS CB0 Forwarder (RAII restores previous PS b11, ZERO QueryInterface!)
struct ScopedRoadVSCBGuard {
    ID3D11DeviceContext*  ctx = nullptr;
    ID3D11DeviceContext1* ctx1 = nullptr;
    ID3D11Buffer*         prevPS11 = nullptr;
    UINT                  prevFirst = 0;
    UINT                  prevNum = 0;
    bool                  bound = false;

    ScopedRoadVSCBGuard(ID3D11DeviceContext* c, bool active) : ctx(c), ctx1(g_context1) {
        if (!active || !ctx) return;
        ID3D11Buffer* vsCB0 = nullptr;
        UINT vsFirst = 0, vsNum = 4096;
        if (ctx1) {
            ctx1->VSGetConstantBuffers1(0, 1, &vsCB0, &vsFirst, &vsNum);
        } else {
            ctx->VSGetConstantBuffers(0, 1, &vsCB0);
        }
        if (!vsCB0) return;
        if (ctx1) {
            ctx1->PSGetConstantBuffers1(11, 1, &prevPS11, &prevFirst, &prevNum);
            UINT bindNum = (vsNum >= 16) ? vsNum : 4096;
            ctx1->PSSetConstantBuffers1(11, 1, &vsCB0, &vsFirst, &bindNum);
        } else {
            ctx->PSGetConstantBuffers(11, 1, &prevPS11);
            ctx->PSSetConstantBuffers(11, 1, &vsCB0);
        }
        if (!g_loggedRoadVSCB) {
            g_loggedRoadVSCB = true;
            Logger::Info("Stage3GI V21.2: Zero-Latency Road VS CB0 forwarded to PS b11 (FirstConst=%u, NumConsts=%u, RAII restored)!",
                         vsFirst, vsNum);
        }
        vsCB0->Release();
        bound = true;
    }

    ~ScopedRoadVSCBGuard() {
        if (!bound || !ctx) return;
        if (ctx1) {
            UINT n = prevPS11 ? ((prevNum >= 16) ? prevNum : 4096) : 0;
            UINT f = prevPS11 ? prevFirst : 0;
            ctx1->PSSetConstantBuffers1(11, 1, &prevPS11, &f, &n);
        } else {
            ctx->PSSetConstantBuffers(11, 1, &prevPS11);
        }
        if (prevPS11) prevPS11->Release();
    }
};

// V19.3 Universal Linear HDR SRV scanner for auto-discovered def.tonemap permutations (e.g. wet-windshield / DOF)
ID3D11ShaderResourceView* FindMainHDRInputSRV(ID3D11DeviceContext* ctx, uint32_t capW, uint32_t capH, UINT& outSlot) {
    outSlot = 0;
    if (!ctx || capW < 640 || capH < 360) return nullptr;
    ID3D11ShaderResourceView* srvs[4] = {};
    ctx->PSGetShaderResources(0, 4, srvs);
    ID3D11ShaderResourceView* found = nullptr;
    for (UINT i = 0; i < 4; ++i) {
        if (!srvs[i]) continue;
        if (!found) {
            ID3D11Resource* res = nullptr;
            srvs[i]->GetResource(&res);
            if (res) {
                ID3D11Texture2D* t2 = nullptr;
                if (SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t2)) && t2) {
                    D3D11_TEXTURE2D_DESC td{};
                    t2->GetDesc(&td);
                    const bool isHDRFmt = (td.Format == DXGI_FORMAT_R16G16B16A16_FLOAT ||
                                           td.Format == DXGI_FORMAT_R11G11B10_FLOAT ||
                                           td.Format == DXGI_FORMAT_R32G32B32A32_FLOAT);
                    if (td.SampleDesc.Count == 1 && td.Width == capW && td.Height == capH && isHDRFmt) {
                        found = srvs[i];
                        outSlot = i;
                        srvs[i] = nullptr; // transfer ownership to caller
                    }
                    t2->Release();
                }
                res->Release();
            }
        }
        if (srvs[i]) srvs[i]->Release();
    }
    return found;
}

void RecordAutoDiscoveredTonemapPS(ID3D11DeviceContext* ctx, UINT hdrSlot, uint32_t w, uint32_t h) {
    ID3D11PixelShader* ps = nullptr;
    ID3D11VertexShader* vs = nullptr;
    ctx->PSGetShader(&ps, nullptr, nullptr);
    ctx->VSGetShader(&vs, nullptr, nullptr);
    if (ps && g_tracker.RegisterAutoTonemapPS(ps)) {
        std::string psHash = g_tracker.GetShaderHash(ps);
        std::string vsHash = vs ? g_tracker.GetShaderHash(vs) : "none";
        Logger::Info("Stage3GI V19.3: Auto-discovered & locked extra def.tonemap PS=%s VS=%s (hdrSlot=t%u, %ux%u)!",
                     psHash.c_str(), vsHash.c_str(), hdrSlot, w, h);
        g_tracker.DumpSingleShaderToDisk(ps, "auto_tonemap_ps_");
        if (vs) g_tracker.DumpSingleShaderToDisk(vs, "auto_tonemap_vs_");
    }
    if (ps) ps->Release();
    if (vs) vs->Release();
}

void UpdateStage2ConstantBuffer(ID3D11DeviceContext* ctx) {
    if (!ctx || !g_stage2CB) return;
    Stage2Constants sc{};
    sc.p0[0] = g_config.s2SunKeyBoost;
    sc.p0[1] = g_config.s2AmbientFill;
    sc.p0[2] = g_config.s2SkyIBLStrength;
    sc.p0[3] = g_config.s2AlbedoDepth;
    sc.p1[0] = g_config.s2ContactAO;
    sc.p1[1] = g_config.s2SpecIBL;
    sc.p1[2] = g_config.s2Clearcoat;
    sc.p1[3] = g_config.s2WetRoadDarken;
    sc.p2[0] = g_config.s2Exposure;
    sc.p2[1] = g_config.s2BloomScale;
    sc.p2[2] = g_config.s2HighlightShoulder;
    sc.p2[3] = g_config.s2Contrast;
    sc.p3[0] = g_config.s2Saturation;
    sc.p3[1] = g_config.s2Temperature;
    sc.p3[2] = g_config.s2Tint;
    sc.p3[3] = g_config.s2FoliageNatural;
    sc.p4[0] = g_config.s3FogClear;
    sc.p4[1] = g_config.s3SunScatter;
    sc.p4[2] = (g_config.enableStage3GI && g_stage3GI.IsReady()) ? 1.0f : 0.0f;
    sc.p4[3] = g_config.splitScreenCompare ? g_config.splitPosition : 0.0f;
    // V27.1 ol_p5.x DRT engine selector: 3.0 = GT7 ICtCp (MIT), 2.0 = ARRI REVEAL V27.1, 1.0 = Tony 3D LUT, 0.0 = Cinema AgX
    sc.p5[0] = (g_config.s2TonemapEngine == 3) ? 3.0f :
               ((g_config.s2TonemapEngine == 0) ? 2.0f :
               ((g_config.s2TonemapEngine == 1) ? 1.0f : 0.0f));
    sc.p5[1] = g_config.s3UseUE5Atmo ? 1.0f : 0.0f;
    sc.p5[2] = g_config.s3UseVBGI ? 1.0f : 0.0f;
    sc.p5[3] = std::max(0.0f, std::min(1.0f, g_config.s2BlackPoint));
    sc.p6[0] = g_stage3GI.HasFreshCamPosCB() ? 1.0f : 0.0f;
    sc.p6[1] = (g_config.enableP2GbufferMaterials && g_config.enableStage3GI && g_stage3GI.IsReady()) ? g_stage3GI.GetLiveRainLevel() : 0.0f;
    sc.p6[2] = g_config.enableP2GbufferMaterials ? g_config.p2TruckCoatQuality : 0.0f;
    sc.p6[3] = g_config.enableP2GbufferMaterials ? g_config.p2RoadMicroNormal  : 0.0f;
    const double nowSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_startTime).count();
    sc.p7[0] = g_config.enableP2GbufferMaterials ? g_config.p2FoliageVolume : 0.0f;
    sc.p7[1] = static_cast<float>(std::fmod(nowSec > 0.0 ? nowSec : 0.0, 3600.0));
    sc.p7[2] = g_config.enableP2GbufferMaterials ? 1.0f : 0.0f;
    sc.p7[3] = g_config.enableP2GbufferMaterials ? g_config.p2WaterGlassQuality : 0.0f;
    const bool s3Ready = g_config.enableStage3GI && g_stage3GI.IsReady();
    sc.p8[0]  = s3Ready ? g_stage3GI.GetLiveSunFraction() : 1.0f;
    sc.p8[1]  = 1.0f;
    sc.p8[2]  = std::max(0.70f, std::min(1.30f, g_config.s2MirrorBalance));
    sc.p8[3]  = std::max(0.50f, std::min(2.00f, g_config.s2NightExposure));
    sc.p9[0]  = std::max(-0.50f, std::min(0.50f, g_config.s2Shadows));
    sc.p9[1]  = std::max(-0.50f, std::min(0.50f, g_config.s2Highlights));
    sc.p9[2]  = std::max(-0.50f, std::min(0.50f, g_config.s2Whites));
    sc.p9[3]  = std::max(0.50f, std::min(1.50f, g_config.s2Vibrance));
    sc.p10[0] = (g_config.enableP2GbufferMaterials && s3Ready) ? g_stage3GI.GetLiveWetDeposit() : 0.0f;
    sc.p10[1] = s3Ready ? g_stage3GI.GetLiveDaylight() : 1.0f;
    sc.p10[2] = std::max(0.0f, std::min(1.0f, g_config.s2DynamicContrast));
    sc.p10[3] = 1.0f;
    sc.p11[0] = std::max(0.0f, std::min(1.0f, g_config.s2Clarity));
    sc.p11[1] = (float)std::max(0, std::min(4, g_config.s2ColorProfile));
    sc.p11[2] = s3Ready ? g_stage3GI.GetLiveRainLevel() : 0.0f;
    sc.p11[3] = s3Ready ? std::max(0.0f, std::min(1.0f, g_stage3GI.GetLiveSunElevDeg() / 60.0f)) : 0.60f;
    const bool dlssJitNow = (!g_jrdevoDetected && ShouldApplyDlssJitter());
    sc.p12[0] = dlssJitNow ? std::max(-0.49f, std::min(0.49f, g_dlssEngine.GetJitterX())) : 0.0f;
    sc.p12[1] = dlssJitNow ? std::max(-0.49f, std::min(0.49f, g_dlssEngine.GetJitterY())) : 0.0f;
    sc.p12[2] = dlssJitNow ? 1.0f : 0.0f;
    sc.p12[3] = std::max(0.0f, std::min(1.50f, g_config.s2FoliageVitality));

    D3D11_MAPPED_SUBRESOURCE ms{};
    if (SUCCEEDED(ctx->Map(g_stage2CB, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        std::memcpy(ms.pData, &sc, sizeof(sc));
        ctx->Unmap(g_stage2CB, 0);
    }
}

bool g_factoryHooked = false;
bool g_factory2Hooked = false;
thread_local bool g_inPresent = false;

void* GetVTableEntry(void* obj, size_t index) {
    if (!obj) return nullptr;
    void** vtbl = *reinterpret_cast<void***>(obj);
    return vtbl ? vtbl[index] : nullptr;
}

void ReleaseBackbufferRTV() {
    if (g_bbRTV) {
        g_bbRTV->Release();
        g_bbRTV = nullptr;
    }
}

bool EnsureBackbufferRTV(IDXGISwapChain* sc, ID3D11Texture2D** outBBTex) {
    if (!sc || !g_device) return false;
    ID3D11Texture2D* bb = nullptr;
    if (FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb)) || !bb) return false;
    // V22.5: Recreate g_bbRTV if swapchain backbuffer resource pointer changed (e.g. Flip-model buffer rotation/recreate)!
    if (g_bbRTV && g_bbTexPtr != nullptr && g_bbTexPtr != (void*)bb) {
        ReleaseBackbufferRTV();
    }
    {
        D3D11_TEXTURE2D_DESC bd{};
        bb->GetDesc(&bd);
        g_bbTexPtr = (void*)bb;
        g_bbW      = bd.Width;
        g_bbH      = bd.Height;
        g_bbFmt    = bd.Format;
    }
    if (!g_bbRTV) {
        if (FAILED(g_device->CreateRenderTargetView(bb, nullptr, &g_bbRTV))) {
            bb->Release();
            return false;
        }
    }
    if (outBBTex) *outBBTex = bb;
    else bb->Release();
    return true;
}

bool TryExecuteDlssFinalBlit(ID3D11DeviceContext* ctx) {
    if (!IsDlssWorkAllowed() || g_dlssEngine.RanThisFrame() || g_dlssFinalBlitAttempted) {
        return false;
    }
    if (g_stage3GI.RanPreAAThisFrame() || g_stage3GI.RanPreAAPrevFrame()) {
        return false; // Game native TAA is active — do not stack DLSS/TAA on top!
    }
    if (!g_dlssEngine.HasHwDepthThisFrame()) {
        return false;
    }
    if (g_currentPSRole == PSRole::MainTonemap || g_currentPSRole == PSRole::AutoTonemap) {
        return false;
    }

    ID3D11RenderTargetView* rtv0 = nullptr;
    ctx->OMGetRenderTargets(1, &rtv0, nullptr);
    if (!rtv0) return false;

    D3D11_RENDER_TARGET_VIEW_DESC rvd{};
    rtv0->GetDesc(&rvd);
    ID3D11Resource* rtRes = nullptr;
    rtv0->GetResource(&rtRes);
    if (!rtRes) { rtv0->Release(); return false; }

    // V22.4: Require exact backbuffer texture identity when known (prevents hijacking 100%-scale SMAA intermediate RTs!)
    bool isBB = (g_bbTexPtr != nullptr) ? ((void*)rtRes == g_bbTexPtr) : false;
    uint32_t outW = g_bbW, outH = g_bbH;
    if (!isBB && g_bbTexPtr == nullptr) {
        ID3D11Texture2D* rtTex = nullptr;
        if (SUCCEEDED(rtRes->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&rtTex)) && rtTex) {
            D3D11_TEXTURE2D_DESC bd{};
            rtTex->GetDesc(&bd);
            rtTex->Release();
            if (g_bbW > 0 && bd.Width == g_bbW && bd.Height == g_bbH &&
                bd.Format == g_bbFmt && bd.SampleDesc.Count == 1) {
                isBB = true;
                outW = bd.Width;
                outH = bd.Height;
            }
        }
    }
    // V22.5 Fullscreen Viewport Guard: never intercept subrect preview / PiP / UI quad blits!
    const bool vpFull = (g_gameVPCount > 0) &&
                        (std::fabs(g_gameVPs[0].TopLeftX) < 0.5f) &&
                        (std::fabs(g_gameVPs[0].TopLeftY) < 0.5f) &&
                        ((UINT)std::lround(g_gameVPs[0].Width) == outW) &&
                        ((UINT)std::lround(g_gameVPs[0].Height) == outH);
    if (!isBB || !vpFull || outW < 640 || outH < 360) {
        rtRes->Release();
        rtv0->Release();
        return false;
    }

    ID3D11ShaderResourceView* srcSRV = nullptr;
    ctx->PSGetShaderResources(0, 1, &srcSRV);
    if (!srcSRV) {
        rtRes->Release();
        rtv0->Release();
        return false;
    }
    ID3D11Resource* srcRes = nullptr;
    srcSRV->GetResource(&srcRes);
    bool srcOK = false;
    if (srcRes && (void*)srcRes != (void*)rtRes) {
        ID3D11Texture2D* st = nullptr;
        if (SUCCEEDED(srcRes->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&st)) && st) {
            D3D11_TEXTURE2D_DESC sd{};
            st->GetDesc(&sd);
            st->Release();
            srcOK = (sd.SampleDesc.Count == 1 &&
                     sd.Width == g_dlssEngine.GetSceneDepthW() &&
                     sd.Height == g_dlssEngine.GetSceneDepthH());
        }
    }
    if (srcRes) srcRes->Release();
    rtRes->Release();

    bool executed = false;
    if (srcOK) {
        // Latch attempted once we hit the actual scene->backbuffer blit so HUD/UI quads never churn COM calls!
        g_dlssFinalBlitAttempted = true;
        g_inInternalCall = true;
        executed = g_dlssEngine.ExecuteAtFinalBlit(ctx, g_context1, srcSRV, rtv0, outW, outH,
                                                   rvd.Format, g_stage3GI, g_config, g_frameNumber,
                                                   g_lastFrameDt, g_jitterAppliedThisFrame);
        g_inInternalCall = false;
    }
    srcSRV->Release();
    rtv0->Release();
    return executed;
}

void RunLightingPipelineOnSwapChain(IDXGISwapChain* sc, float dt) {
    if (!g_pipelineReady || !g_context || !sc) return;

    // V22.4 Lazy Stage-1 HDR + Optional CAS (legacy GTAO/IBL/post-TAA/FXAA removed; 0 MB VRAM & 0 ms when off!)
    LightingConfig effCfg = g_config;
    if (g_dlssEngine.RanThisFrame() && g_config.dlssSharpness > 0.005f) {
        effCfg.enableCAS = false; // Avoid double-sharpening over DLSS/TAA RCAS
    }
    const bool anyPostNeeded = effCfg.enabled &&
        (effCfg.enableHDRTonemap || effCfg.enableCAS ||
         (effCfg.splitScreenCompare && !effCfg.enableStage3GI) ||
         (effCfg.debugView == 5));
    if (!anyPostNeeded) {
        // Still allow lazy pipeline to release HDR/CAS VRAM immediately if user turned them off
        g_inInternalCall = true;
        g_pipeline.Execute(g_context, nullptr, nullptr, nullptr, effCfg, dt);
        g_inInternalCall = false;
        return;
    }

    ID3D11Texture2D* bb = nullptr;
    if (!EnsureBackbufferRTV(sc, &bb) || !bb) return;

    g_inInternalCall = true;
    g_pipeline.Execute(g_context, bb, g_bbRTV, nullptr, effCfg, dt);
    g_inInternalCall = false;

    bb->Release();
}

void TrackDrawCall(ID3D11DeviceContext* ctx, uint32_t elemCount) {
    if (g_inInternalCall || ctx != g_context) return;

    const bool capturing = g_tracker.IsCapturingThisFrame();
    const bool needMidInject = (!g_injectedThisFrame && !g_config.injectBeforePSHash.empty());

    // ZERO-COST FAST PATH: Return immediately with ZERO D3D11 state queries, COM RefCounts, or mutex locks!
    if (!capturing && !needMidInject) return;

    {
        ID3D11RenderTargetView* rtvs[8] = {};
        ID3D11DepthStencilView* dsv = nullptr;
        ctx->OMGetRenderTargets(8, rtvs, &dsv);

        ID3D11VertexShader* vs = nullptr;
        ID3D11PixelShader* ps = nullptr;
        ctx->VSGetShader(&vs, nullptr, nullptr);
        ctx->PSGetShader(&ps, nullptr, nullptr);

        // Optional ETS2/ATS mid-frame injection right before HUD/UI PixelShader hash!
        if (needMidInject && ps && g_mainSwapChain) {
            std::string psHash = g_tracker.GetShaderHash(ps);
            if (!psHash.empty() && psHash == g_config.injectBeforePSHash) {
                g_injectedThisFrame = true;
                RunLightingPipelineOnSwapChain(g_mainSwapChain, 1.0f / std::max(10.0f, g_smoothedFps));
            }
        }

        if (capturing) {
            uint32_t numRTVs = 0, rtW = 0, rtH = 0;
            DXGI_FORMAT rtFmt = DXGI_FORMAT_UNKNOWN;
            for (int i = 0; i < 8; ++i) {
                if (rtvs[i]) {
                    numRTVs++;
                    if (rtW == 0) {
                        ID3D11Resource* res = nullptr;
                        rtvs[i]->GetResource(&res);
                        if (res) {
                            ID3D11Texture2D* t2 = nullptr;
                            if (SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t2)) && t2) {
                                D3D11_TEXTURE2D_DESC td{};
                                t2->GetDesc(&td);
                                rtW = td.Width; rtH = td.Height; rtFmt = td.Format;
                                t2->Release();
                            }
                            res->Release();
                        }
                    }
                }
            }
            uint32_t dsvW = 0, dsvH = 0;
            if (dsv) {
                ID3D11Resource* res = nullptr;
                dsv->GetResource(&res);
                if (res) {
                    ID3D11Texture2D* t2 = nullptr;
                    if (SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t2)) && t2) {
                        D3D11_TEXTURE2D_DESC td{};
                        t2->GetDesc(&td);
                        dsvW = td.Width; dsvH = td.Height;
                        t2->Release();
                    }
                    res->Release();
                }
            }
            g_tracker.RecordDraw(vs, ps, elemCount, numRTVs, rtW, rtH, rtFmt, dsv != nullptr, dsvW, dsvH);
        }

        if (vs) vs->Release();
        if (ps) ps->Release();
        for (auto* r : rtvs) if (r) r->Release();
        if (dsv) dsv->Release();
    }
}

// -----------------------------------------------------------------------------
// Hooked D3D11 Device & Context methods
// -----------------------------------------------------------------------------
HRESULT STDMETHODCALLTYPE hkCreateInputLayout(ID3D11Device* dev, const D3D11_INPUT_ELEMENT_DESC* pDescs, UINT NumElements,
                                              const void* pBytecode, SIZE_T BytecodeLen, ID3D11InputLayout** ppLayout) {
    HRESULT hr = oCreateInputLayout(dev, pDescs, NumElements, pBytecode, BytecodeLen, ppLayout);
    if (!g_inInternalCall && SUCCEEDED(hr) && ppLayout && *ppLayout && pDescs && NumElements > 0) {
        g_dxrEngine.RegisterInputLayout(*ppLayout, pDescs, NumElements);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE hkCreateVertexShader(ID3D11Device* dev, const void* pBytecode, SIZE_T len,
                                               ID3D11ClassLinkage* pLink, ID3D11VertexShader** ppVS) {
    if (g_inInternalCall) return oCreateVertexShader(dev, pBytecode, len, pLink, ppVS);

    std::string hash = ShaderTracker::ComputeDXBCHash(pBytecode, len);
    ID3DBlob* overrideBlob = nullptr;
    bool overridden = false;
    if (g_config.enableShaderOverrides && g_tracker.CheckAndCompileOverride(hash, ShaderStage::Vertex, &overrideBlob)) {
        overridden = true;
    }

    HRESULT hr = oCreateVertexShader(dev,
                                     overridden ? overrideBlob->GetBufferPointer() : pBytecode,
                                     overridden ? overrideBlob->GetBufferSize() : len,
                                     pLink, ppVS);
    if (overrideBlob) overrideBlob->Release();

    if (SUCCEEDED(hr) && ppVS && *ppVS) {
        g_tracker.RegisterShader(*ppVS, ShaderStage::Vertex, pBytecode, len, overridden);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE hkCreatePixelShader(ID3D11Device* dev, const void* pBytecode, SIZE_T len,
                                              ID3D11ClassLinkage* pLink, ID3D11PixelShader** ppPS) {
    if (g_inInternalCall) return oCreatePixelShader(dev, pBytecode, len, pLink, ppPS);

    // Always create the original PS for ETS2, and compile our override PS side-by-side so F10 toggles Vanilla <-> Photorealistic live!
    HRESULT hr = oCreatePixelShader(dev, pBytecode, len, pLink, ppPS);
    if (SUCCEEDED(hr) && ppPS && *ppPS) {
        std::string hash = ShaderTracker::ComputeDXBCHash(pBytecode, len);
        ID3D11PixelShader* overridePS = nullptr;
        ID3DBlob* overrideBlob = nullptr;
        if (g_config.enableShaderOverrides && g_tracker.CheckAndCompileOverride(hash, ShaderStage::Pixel, &overrideBlob) && overrideBlob) {
            g_inInternalCall = true;
            HRESULT ohr = oCreatePixelShader(dev, overrideBlob->GetBufferPointer(), overrideBlob->GetBufferSize(), pLink, &overridePS);
            g_inInternalCall = false;
            overrideBlob->Release();
            if (FAILED(ohr)) overridePS = nullptr;
        }
        g_tracker.RegisterShader(*ppPS, ShaderStage::Pixel, pBytecode, len, overridePS != nullptr, overridePS);
    }
    return hr;
}

void STDMETHODCALLTYPE hkPSSetShader(ID3D11DeviceContext* ctx, ID3D11PixelShader* pPixelShader,
                                     ID3D11ClassInstance* const* ppClassInstances, UINT NumClassInstances) {
    if (!g_inInternalCall && ctx == g_context) {
        if (g_tracker.IsMainComposeRainyPS(pPixelShader)) {
            g_currentPSRole = PSRole::MainComposeRainy;
        } else if (g_tracker.IsMainComposeSunnyPS(pPixelShader)) {
            g_currentPSRole = PSRole::MainComposeSunny;
        } else if (g_tracker.IsMainComposeNonPlanarRainPS(pPixelShader)) {
            g_currentPSRole = PSRole::MainComposeNonPlanarRain;
        } else if (g_tracker.IsMainFogPS(pPixelShader)) {
            g_currentPSRole = PSRole::MainFog;
        } else if (g_tracker.IsMainTonemapPS(pPixelShader)) {
            g_currentPSRole = PSRole::MainTonemap;
        } else if (g_tracker.IsAutoTonemapPS(pPixelShader)) {
            g_currentPSRole = PSRole::AutoTonemap;
        } else if (g_tracker.IsFoliageWorldPS(pPixelShader)) {
            g_currentPSRole = PSRole::FoliageWorld;
        } else if (g_tracker.IsPreAAPreparePS(pPixelShader)) {
            g_currentPSRole = PSRole::PreAAPrepare;
        } else if (g_tracker.IsFinalScaleBlitPS(pPixelShader)) {
            g_currentPSRole = PSRole::FinalScaleBlit;
        } else if (g_tracker.IsRoadRipplePS(pPixelShader)) {
            g_currentPSRole = PSRole::P2RoadRipple;
        } else if (g_tracker.IsP2GbufferMaterialPS(pPixelShader)) {
            g_currentPSRole = PSRole::P2GbufferMaterial;
        } else {
            g_currentPSRole = PSRole::None;
        }
        // V22.5 Lock-Free 3-Tier MVP Shader Classification + V23.0 Per-Object 3D MV Tagging
        if (g_tracker.IsStaticWorldPS(pPixelShader)) {
            g_currentMvpClass = MvpClass::StaticWorld;
        } else if (g_tracker.IsVehiclePS(pPixelShader)) {
            g_currentMvpClass = MvpClass::Vehicle;
        } else {
            g_currentMvpClass = MvpClass::Generic;
        }
        g_currentIsObjMvPS = g_tracker.IsObjMvPS(pPixelShader);
    }
    if (!g_inInternalCall && pPixelShader && g_config.enabled && g_config.enableShaderOverrides) {
        const bool isP2 = (ctx == g_context)
            ? (g_currentPSRole == PSRole::P2GbufferMaterial || g_currentPSRole == PSRole::P2RoadRipple)
            : (g_tracker.IsP2GbufferMaterialPS(pPixelShader) || g_tracker.IsRoadRipplePS(pPixelShader));
        if (g_config.enableP2GbufferMaterials || !isP2) {
            if (ID3D11PixelShader* ov = g_tracker.GetOverridePSFast(pPixelShader)) {
                if (g_stage2CB) {
                    ctx->PSSetConstantBuffers(13, 1, &g_stage2CB);
                }
                if (ctx == g_context &&
                    (g_currentPSRole == PSRole::MainComposeRainy || g_currentPSRole == PSRole::MainComposeNonPlanarRain)) {
                    g_stage3GI.BindWorldCamCBToSlot(ctx, 12);
                }
                oPSSetShader(ctx, ov, ppClassInstances, NumClassInstances);
                return;
            }
        }
    }
    oPSSetShader(ctx, pPixelShader, ppClassInstances, NumClassInstances);
}

void STDMETHODCALLTYPE hkPSSetSamplers(ID3D11DeviceContext* ctx, UINT StartSlot, UINT NumSamplers,
                                       ID3D11SamplerState* const* ppSamplers) {
    // V22.4: Apply negative Texture Mip LOD Bias ONLY during upscaled main 3D scene pass (0.5ns fast bypass at 100% scale!)
    if (!g_inInternalCall && ctx == g_context && g_isMainSceneJitterPass &&
        g_activeMipLodBias < -0.05f && ppSamplers && NumSamplers > 0 && NumSamplers <= D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT) {
        ID3D11SamplerState* swapped[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT];
        bool changed = false;
        for (UINT i = 0; i < NumSamplers; ++i) {
            ID3D11SamplerState* s = ppSamplers[i];
            ID3D11SamplerState* b = s ? GetOrCreateBiasedSampler(s, g_activeMipLodBias) : nullptr;
            swapped[i] = b;
            if (b != s) changed = true;
        }
        if (changed) {
            g_usedBiasedSamplerThisPass = true;
            oPSSetSamplers(ctx, StartSlot, NumSamplers, swapped);
            return;
        }
    }
    oPSSetSamplers(ctx, StartSlot, NumSamplers, ppSamplers);
}

void STDMETHODCALLTYPE hkRSSetViewports(ID3D11DeviceContext* ctx, UINT NumViewports, const D3D11_VIEWPORT* pViewports) {
    if (!g_inInternalCall && ctx == g_context) {
        UINT n = (pViewports && NumViewports > 0)
               ? std::min(NumViewports, (UINT)D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE)
               : 0u;
        g_gameVPCount = n;
        if (n > 0) {
            if (n == 1) g_gameVPs[0] = pViewports[0];
            else std::memcpy(g_gameVPs, pViewports, n * sizeof(D3D11_VIEWPORT));
            if (g_isMainSceneJitterPass || g_vpCurrentlyShifted) {
                ReconcileDlssViewports(ctx, true, false);
                return;
            }
        } else {
            g_vpCurrentlyShifted = false;
        }
    }
    oRSSetViewports(ctx, NumViewports, pViewports);
}

void STDMETHODCALLTYPE hkOMSetBlendState(ID3D11DeviceContext* ctx, ID3D11BlendState* pBlendState,
                                         const FLOAT BlendFactor[4], UINT SampleMask) {
    if (!g_inInternalCall && ctx == g_context) {
        if (g_isMainGBufferObjMvBound && pBlendState) {
            ID3D11BlendState* fixed = GetOrCreateRt4BlendState(pBlendState);
            if (fixed != pBlendState) {
                if (g_savedOrigBlendState) g_savedOrigBlendState->Release();
                g_savedOrigBlendState = pBlendState;
                g_savedOrigBlendState->AddRef();
                if (BlendFactor) std::memcpy(g_savedBlendFactor, BlendFactor, sizeof(g_savedBlendFactor));
                else { g_savedBlendFactor[0] = g_savedBlendFactor[1] = g_savedBlendFactor[2] = g_savedBlendFactor[3] = 1.0f; }
                g_savedSampleMask = SampleMask;
                g_swappedRt4BlendState = true;
                oOMSetBlendState(ctx, fixed, BlendFactor, SampleMask);
                return;
            }
        }
        if (g_swappedRt4BlendState) {
            if (g_savedOrigBlendState) { g_savedOrigBlendState->Release(); g_savedOrigBlendState = nullptr; }
            g_swappedRt4BlendState = false;
        }
    }
    oOMSetBlendState(ctx, pBlendState, BlendFactor, SampleMask);
}

void STDMETHODCALLTYPE hkOMSetRenderTargets(ID3D11DeviceContext* ctx, UINT NumViews,
                                            ID3D11RenderTargetView* const* ppRenderTargetViews,
                                            ID3D11DepthStencilView* pDepthStencilView) {
    if (!g_inInternalCall && ctx == g_context) {
        bool isGBuf = false;
        bool isGBufJitter = false;
        bool isObjMvBound = false;
        bool isJitterPass = false;
        bool isBB = false;
        bool isTonemapRT = false;
        ID3D11RenderTargetView* objIdRtv = nullptr;

        const bool needDlss = IsDlssWorkAllowed();
        // V22.5: On non-NGX / AMD / Intel GPUs with dlssMode 1/2, probe 4-RTV G-Buffer dims so >100% SSAA+TAA auto-activates!
        const bool probeSsaa = (!needDlss && !g_jrdevoDetected && !g_stage3GI.RanPreAAPrevFrame() &&
                                g_config.dlssMode > 0 && g_dlssEngine.IsReady() &&
                                g_bbW >= 640 && g_bbH >= 360);
        const bool needTonemapCheck = g_config.enabled && g_config.enableStage3GI &&
                                      g_stage3GI.HasCapturedGBuffer() && !g_stage3GI.RanThisFrame();
        const bool needDXR = g_config.enableHardwareDXR && g_dxrEngine.IsHardwareDXRReady();

        // Fast-skip shadow passes (NumViews==0) and 2-RTV without scene DSV with ZERO COM calls!
        const bool check2RtvGlass = (NumViews == 2 && pDepthStencilView != nullptr && needDlss && g_sceneDepthTexPtr != nullptr);
        if (NumViews > 0 && (NumViews != 2 || check2RtvGlass) && ppRenderTargetViews && ppRenderTargetViews[0] &&
            (needDlss || probeSsaa || needTonemapCheck || needDXR)) {

            if (NumViews == 4 && pDepthStencilView != nullptr && (needDlss || probeSsaa || needDXR)) {
                // Main 3D G-Buffer candidate (~3-4 binds/frame!)
                ID3D11Resource* r0 = nullptr;
                ppRenderTargetViews[0]->GetResource(&r0);
                if (r0) {
                    ID3D11Texture2D* t2 = nullptr;
                    if (SUCCEEDED(r0->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t2)) && t2) {
                        D3D11_TEXTURE2D_DESC td{};
                        t2->GetDesc(&td);
                        t2->Release();
                        if (td.SampleDesc.Count == 1 && td.Width >= 640 && td.Height >= 360 &&
                            !(td.Width <= 1024 && td.Height <= 1024 && td.Width == td.Height)) {
                            if (needDlss || (probeSsaa && (td.Width > g_bbW || td.Height > g_bbH))) {
                                const uint64_t area = (uint64_t)td.Width * (uint64_t)td.Height;
                                const uint64_t curArea = (uint64_t)g_dlssEngine.GetSceneDepthW() * (uint64_t)g_dlssEngine.GetSceneDepthH();
                                // V22.4 Mirror/Rain-Reflection Guard: reject smaller 4-RTV passes when previous frame's main scene was larger
                                // (allows real live scaling downgrade after 2 consecutive frames without full-size G-Buffer)
                                const bool smallerThanPrevMain = (g_prevMainRenderW >= 640 && g_prevMainRenderH >= 360) &&
                                                                 (td.Width < g_prevMainRenderW || td.Height < g_prevMainRenderH) &&
                                                                 (g_smallerGbufFrames < 2);
                                if (smallerThanPrevMain) {
                                    g_sawSmaller4RtvThisFrame = true;
                                } else if (curArea == 0 || area >= curArea) {
                                    ID3D11Resource* dRes = nullptr;
                                    pDepthStencilView->GetResource(&dRes);
                                    if (dRes) {
                                        g_sceneDepthTexPtr = (void*)dRes;
                                        ID3D11Texture2D* dTex = nullptr;
                                        if (SUCCEEDED(dRes->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&dTex)) && dTex) {
                                            g_dlssEngine.NotifySceneDepth(dTex);
                                            dTex->Release();
                                        }
                                        dRes->Release();
                                    }
                                    g_sceneRenderW = td.Width;
                                    g_sceneRenderH = td.Height;
                                    g_sawMainGBufThisFrame = true;
                                    isGBufJitter = true;
                                    isJitterPass = true;
                                    // V23.0 Attach 5th G-Buffer RTV o4 (R32G32_FLOAT: objId, svPos.z) for zero-VS-override per-object 3D MV!
                                    if (g_context1 && g_config.enabled && g_config.enableShaderOverrides &&
                                        g_config.enableP2GbufferMaterials && g_dlssEngine.IsObjMvReady()) {
                                        g_inInternalCall = true;
                                        objIdRtv = g_dlssEngine.BeginGBufferObjIdPass(ctx, td.Width, td.Height);
                                        g_inInternalCall = false;
                                        if (objIdRtv) isObjMvBound = true;
                                    }
                                }
                            }
                            if (needDXR) {
                                uint32_t mainW = g_stage3GI.GetFullWidth();
                                uint32_t mainH = g_stage3GI.GetFullHeight();
                                isGBuf = (mainW >= 640 && mainH >= 360)
                                    ? (td.Width == mainW && td.Height == mainH) : true;
                            }
                        }
                    }
                    r0->Release();
                }
            } else if ((NumViews == 1 || NumViews == 2) && pDepthStencilView != nullptr) {
                // Forward & 2-RTV 3D glass MRT pass check: compare DSV pointer first before touching RTV0!
                if (needDlss && g_sceneDepthTexPtr != nullptr) {
                    ID3D11Resource* dRes = nullptr;
                    pDepthStencilView->GetResource(&dRes);
                    if (dRes) {
                        const bool sameDepth = ((void*)dRes == g_sceneDepthTexPtr);
                        dRes->Release();
                        if (sameDepth) {
                            ID3D11Resource* r0 = nullptr;
                            ppRenderTargetViews[0]->GetResource(&r0);
                            if (r0) {
                                ID3D11Texture2D* t2 = nullptr;
                                if (SUCCEEDED(r0->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t2)) && t2) {
                                    D3D11_TEXTURE2D_DESC td{};
                                    t2->GetDesc(&td);
                                    t2->Release();
                                    const bool fmtOK = (td.Format == DXGI_FORMAT_R16G16B16A16_FLOAT ||
                                                        td.Format == DXGI_FORMAT_R11G11B10_FLOAT ||
                                                        (NumViews == 2 && (td.Format == DXGI_FORMAT_R8G8B8A8_UNORM ||
                                                                           td.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)));
                                    if (td.SampleDesc.Count == 1 &&
                                        td.Width == g_sceneRenderW && td.Height == g_sceneRenderH && fmtOK) {
                                        isJitterPass = true;
                                    }
                                }
                                r0->Release();
                            }
                        }
                    }
                }
            } else if (NumViews == 1 && pDepthStencilView == nullptr) {
                if (needTonemapCheck || (needDlss && !g_dlssEngine.RanThisFrame() && !g_dlssFinalBlitAttempted && g_dlssEngine.HasHwDepthThisFrame())) {
                    // Only inspect 1-RTV DSV=null binds in the tiny post-G-Buffer pre-HUD window!
                    ID3D11Resource* r0 = nullptr;
                    ppRenderTargetViews[0]->GetResource(&r0);
                    if (r0) {
                        if (g_bbTexPtr != nullptr && (void*)r0 == g_bbTexPtr) {
                            isBB = true;
                        } else if (needTonemapCheck || (needDlss && g_bbTexPtr == nullptr)) {
                            ID3D11Texture2D* t2 = nullptr;
                            if (SUCCEEDED(r0->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t2)) && t2) {
                                D3D11_TEXTURE2D_DESC td{};
                                t2->GetDesc(&td);
                                t2->Release();
                                if (td.SampleDesc.Count == 1) {
                                    if (needDlss && g_bbTexPtr == nullptr && g_bbW > 0 &&
                                        td.Width == g_bbW && td.Height == g_bbH && td.Format == g_bbFmt) {
                                        isBB = true;
                                    }
                                    if (needTonemapCheck &&
                                        td.Width == g_stage3GI.GetCapturedWidth() && td.Height == g_stage3GI.GetCapturedHeight()) {
                                        isTonemapRT = (td.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
                                                       td.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
                                                       td.Format == DXGI_FORMAT_R8G8B8A8_UNORM ||
                                                       td.Format == DXGI_FORMAT_B8G8R8A8_UNORM);
                                    }
                                }
                            }
                        }
                        r0->Release();
                    }
                }
            }
        }
        const bool wasJitterPass  = g_isMainSceneJitterPass;
        const bool wasObjMvBound  = g_isMainGBufferObjMvBound;
        g_isMainGBufferBound      = isGBuf;
        g_isMainGBufferJitterPass = isGBufJitter;
        g_isMainGBufferObjMvBound = isObjMvBound;
        g_isMainSceneJitterPass   = isJitterPass;
        g_isBackbufferBound       = isBB;
        g_isTonemapTargetBound    = isTonemapRT;

        if (isObjMvBound && objIdRtv && NumViews == 4 && ppRenderTargetViews) {
            ID3D11RenderTargetView* rtvs5[5] = {
                ppRenderTargetViews[0], ppRenderTargetViews[1],
                ppRenderTargetViews[2], ppRenderTargetViews[3],
                objIdRtv
            };
            oOMSetRenderTargets(ctx, 5, rtvs5, pDepthStencilView);
            // Ensure active BlendState allows writing to RT4 (fixes IndependentBlendEnable=TRUE with RT4 mask==0!)
            if (oOMSetBlendState) {
                ID3D11BlendState* curBS = nullptr;
                FLOAT curBF[4] = {};
                UINT curSM = 0xFFFFFFFFu;
                ctx->OMGetBlendState(&curBS, curBF, &curSM);
                if (curBS) {
                    ID3D11BlendState* fixedBS = GetOrCreateRt4BlendState(curBS);
                    if (fixedBS != curBS) {
                        if (g_savedOrigBlendState) g_savedOrigBlendState->Release();
                        g_savedOrigBlendState = curBS; // transfer AddRef
                        std::memcpy(g_savedBlendFactor, curBF, sizeof(g_savedBlendFactor));
                        g_savedSampleMask = curSM;
                        g_swappedRt4BlendState = true;
                        oOMSetBlendState(ctx, fixedBS, curBF, curSM);
                    } else {
                        curBS->Release();
                    }
                }
            }
        } else {
            oOMSetRenderTargets(ctx, NumViews, ppRenderTargetViews, pDepthStencilView);
            if (wasObjMvBound) {
                RestoreRt4BlendStateIfSwapped(ctx);
            }
        }
        if (wasJitterPass && !isJitterPass) {
            RestoreUnbiasedPSSamplers(ctx);
        }
        if (isJitterPass || g_vpCurrentlyShifted) {
            ReconcileDlssViewports(ctx, false, false);
        }
        return;
    }
    oOMSetRenderTargets(ctx, NumViews, ppRenderTargetViews, pDepthStencilView);
}

HRESULT STDMETHODCALLTYPE hkMap(ID3D11DeviceContext* ctx, ID3D11Resource* pResource, UINT Subresource,
                                D3D11_MAP MapType, UINT MapFlags, D3D11_MAPPED_SUBRESOURCE* pMappedResource) {
    if (!g_inInternalCall && ctx == g_context &&
        (MapType == D3D11_MAP_WRITE_DISCARD || MapType == D3D11_MAP_WRITE) &&
        g_config.enabled && g_config.enableHardwareDXR && g_dxrEngine.IsHardwareDXRReady()) {
        g_inInternalCall = true;
        g_dxrEngine.OnBeforeMapDiscard(ctx, pResource);
        g_inInternalCall = false;
    }
    return oMap(ctx, pResource, Subresource, MapType, MapFlags, pMappedResource);
}

void STDMETHODCALLTYPE hkUpdateSubresource(ID3D11DeviceContext* ctx, ID3D11Resource* pDstResource, UINT DstSubresource,
                                           const D3D11_BOX* pDstBox, const void* pSrcData, UINT SrcRowPitch, UINT SrcDepthPitch) {
    if (!g_inInternalCall && ctx == g_context && pDstResource &&
        g_config.enabled && g_config.enableHardwareDXR && g_dxrEngine.IsHardwareDXRReady()) {
        g_inInternalCall = true;
        g_dxrEngine.OnBeforeMapDiscard(ctx, pDstResource);
        g_inInternalCall = false;
    }
    oUpdateSubresource(ctx, pDstResource, DstSubresource, pDstBox, pSrcData, SrcRowPitch, SrcDepthPitch);
}

void STDMETHODCALLTYPE hkUpdateSubresource1(ID3D11DeviceContext1* ctx, ID3D11Resource* pDstResource, UINT DstSubresource,
                                            const D3D11_BOX* pDstBox, const void* pSrcData, UINT SrcRowPitch, UINT SrcDepthPitch, UINT CopyFlags) {
    if (!g_inInternalCall && (ID3D11DeviceContext*)ctx == g_context && pDstResource &&
        (CopyFlags & D3D11_COPY_NO_OVERWRITE) == 0 &&
        g_config.enabled && g_config.enableHardwareDXR && g_dxrEngine.IsHardwareDXRReady()) {
        g_inInternalCall = true;
        g_dxrEngine.OnBeforeMapDiscard(g_context, pDstResource);
        g_inInternalCall = false;
    }
    oUpdateSubresource1(ctx, pDstResource, DstSubresource, pDstBox, pSrcData, SrcRowPitch, SrcDepthPitch, CopyFlags);
}

// V22.3: Snapshot hardware scene depth BEFORE ETS2 calls DiscardResource/DiscardView/DiscardView1!
// Eliminates NVIDIA Ada/Ampere 8x8 hardware Z-compression garbage speckle (white stars on dark cabin when driving!).
inline void TrySnapshotDlssDepthBeforeDiscard(ID3D11DeviceContext* ctx, ID3D11Resource* res, const char* tag) {
    if (g_inInternalCall || !ctx || ctx != g_context || !res) return;
    if (!IsDlssWorkAllowed()) return;
    if (g_dlssEngine.HasHwDepthSnapThisFrame()) return;
    if ((void*)res == g_sceneDepthTexPtr || g_dlssEngine.IsSceneDepthResource(res)) {
        g_inInternalCall = true;
        g_dlssEngine.SnapshotHwDepth(ctx, tag);
        g_inInternalCall = false;
    }
}

void STDMETHODCALLTYPE hkDiscardResource(ID3D11DeviceContext1* ctx, ID3D11Resource* pResource) {
    if (!g_inInternalCall && (ID3D11DeviceContext*)ctx == g_context && pResource) {
        TrySnapshotDlssDepthBeforeDiscard(g_context, pResource, "DiscardResource");
        if (g_config.enabled && g_config.enableHardwareDXR && g_dxrEngine.IsHardwareDXRReady()) {
            g_inInternalCall = true;
            g_dxrEngine.OnBeforeMapDiscard(g_context, pResource);
            g_inInternalCall = false;
        }
    }
    oDiscardResource(ctx, pResource);
}

void STDMETHODCALLTYPE hkDiscardView(ID3D11DeviceContext1* ctx, ID3D11View* pResourceView) {
    if (!g_inInternalCall && (ID3D11DeviceContext*)ctx == g_context && pResourceView &&
        IsDlssWorkAllowed() &&
        !g_dlssEngine.HasHwDepthSnapThisFrame() && g_dlssEngine.HasHwDepthThisFrame()) {
        ID3D11Resource* res = nullptr;
        pResourceView->GetResource(&res);
        if (res) {
            TrySnapshotDlssDepthBeforeDiscard(g_context, res, "DiscardView");
            res->Release();
        }
    }
    oDiscardView(ctx, pResourceView);
}

void STDMETHODCALLTYPE hkDiscardView1(ID3D11DeviceContext1* ctx, ID3D11View* pResourceView,
                                      const D3D11_RECT* pRects, UINT NumRects) {
    if (!g_inInternalCall && (ID3D11DeviceContext*)ctx == g_context && pResourceView &&
        IsDlssWorkAllowed() &&
        !g_dlssEngine.HasHwDepthSnapThisFrame() && g_dlssEngine.HasHwDepthThisFrame()) {
        ID3D11Resource* res = nullptr;
        pResourceView->GetResource(&res);
        if (res) {
            TrySnapshotDlssDepthBeforeDiscard(g_context, res, "DiscardView1");
            res->Release();
        }
    }
    oDiscardView1(ctx, pResourceView, pRects, NumRects);
}

void STDMETHODCALLTYPE hkDrawIndexed(ID3D11DeviceContext* ctx, UINT IndexCount, UINT StartIndexLocation, INT BaseVertexLocation) {
    const bool needStage3  = g_config.enabled && g_config.enableStage3GI;
    const bool needStage2  = g_config.enabled && g_config.enableShaderOverrides;
    const bool needDlss    = IsDlssWorkAllowed();
    if (!g_inInternalCall && ctx == g_context && (needStage3 || needStage2 || needDlss)) {
        // V22.4 Final Scale Blit -> Built-in NVIDIA DLAA / DLSS 4 / 6-DOF TAA + RCAS direct output to SwapChain Backbuffer!
        if (needDlss && !g_dlssEngine.RanThisFrame() && !g_dlssFinalBlitAttempted &&
            (g_currentPSRole == PSRole::FinalScaleBlit || (g_isBackbufferBound && (IndexCount == 3 || IndexCount == 4 || IndexCount == 6))) &&
            TryExecuteDlssFinalBlit(ctx)) {
            return;
        }
        const bool isFallbackTonemap = needStage3 && !g_stage3GI.RanThisFrame() &&
                                       ((g_currentPSRole == PSRole::AutoTonemap) ||
                                        (g_currentPSRole != PSRole::MainTonemap && g_isTonemapTargetBound &&
                                         (IndexCount == 3 || IndexCount == 4 || IndexCount == 6) &&
                                         g_stage3GI.HasCapturedGBuffer()));
        if (g_currentPSRole == PSRole::MainComposeRainy ||
            g_currentPSRole == PSRole::MainComposeSunny ||
            g_currentPSRole == PSRole::MainComposeNonPlanarRain) {
            if (needStage3) {
                const Stage3GI::ComposeMode cm =
                    (g_currentPSRole == PSRole::MainComposeSunny) ? Stage3GI::ComposeMode::Sunny :
                    (g_currentPSRole == PSRole::MainComposeNonPlanarRain) ? Stage3GI::ComposeMode::NonPlanarRain :
                                                                             Stage3GI::ComposeMode::PlanarRain;
                g_inInternalCall = true;
                g_stage3GI.CaptureGBufferAtMainCompose(ctx, cm);
                g_inInternalCall = false;
            }
            if (g_vpCurrentlyShifted) {
                ReconcileDlssViewports(ctx, false, true);
                TrackDrawCall(ctx, IndexCount);
                oDrawIndexed(ctx, IndexCount, StartIndexLocation, BaseVertexLocation);
                ReconcileDlssViewports(ctx, false, false);
                return;
            }
        } else if (g_currentPSRole == PSRole::FoliageWorld && (needStage3 || needStage2) && !g_stage3GI.HasCapturedCamPosThisFrame()) {
            g_inInternalCall = true;
            g_stage3GI.CaptureWorldCameraAtFoliage(ctx);
            g_inInternalCall = false;
        } else if (g_currentPSRole == PSRole::P2RoadRipple) {
            if (needDlss) RecordMvpForDlssIfNeeded(ctx, IndexCount, StartIndexLocation, BaseVertexLocation);
            if (needStage3 && !g_stage3GI.HasCapturedRoadViewThisFrame() && IndexCount >= 120u) {
                g_inInternalCall = true;
                g_stage3GI.CaptureRoadViewMatrixOnce(ctx, IndexCount);
                g_inInternalCall = false;
            }
            const bool wantRoadRip = needStage2 && g_config.enableP2GbufferMaterials &&
                                     (g_config.p2RoadMicroNormal > 0.005f) && (g_stage3GI.GetLiveRainLevel() > 0.005f);
            ScopedRoadVSCBGuard roadGuard(ctx, wantRoadRip);
            if (g_isMainGBufferBound && needStage3 && g_config.enableHardwareDXR && g_dxrEngine.IsHardwareDXRReady()) {
                g_inInternalCall = true;
                g_dxrEngine.OnGBufferDrawIndexed(ctx, IndexCount, StartIndexLocation, BaseVertexLocation);
                g_inInternalCall = false;
            }
            if (g_dxrEngine.IsDumpingThisFrame()) {
                g_inInternalCall = true;
                g_dxrEngine.InspectDrawForDump(ctx, g_tracker, IndexCount, 1, StartIndexLocation, BaseVertexLocation);
                g_inInternalCall = false;
            }
            TrackDrawCall(ctx, IndexCount);
            oDrawIndexed(ctx, IndexCount, StartIndexLocation, BaseVertexLocation);
            return;
        } else if (g_currentPSRole == PSRole::MainFog) {
            if (needStage3) {
                g_inInternalCall = true;
                g_stage3GI.CaptureFrustumAtMainFog(ctx);
                g_inInternalCall = false;
            }
            if (g_vpCurrentlyShifted) {
                ReconcileDlssViewports(ctx, false, true);
                TrackDrawCall(ctx, IndexCount);
                oDrawIndexed(ctx, IndexCount, StartIndexLocation, BaseVertexLocation);
                ReconcileDlssViewports(ctx, false, false);
                return;
            }
        } else if (g_currentPSRole == PSRole::PreAAPrepare) {
            // V22.4: Always mark game native TAA active so built-in DLSS/TAA never double-stacks!
            g_stage3GI.MarkRanPreAAThisFrame();
            if (needStage3 && g_stage3GI.HasCapturedGBuffer() && !g_stage3GI.RanThisFrame()) {
                ID3D11ShaderResourceView* origHdr = nullptr;
                ctx->PSGetShaderResources(0, 1, &origHdr);
                if (origHdr) {
                    g_inInternalCall = true;
                    ID3D11ShaderResourceView* enhanced = g_stage3GI.ExecuteBeforeTonemap(ctx, origHdr, g_config, g_frameNumber, &g_dxrEngine, g_bbW, g_bbH);
                    g_inInternalCall = false;
                    if (enhanced) {
                        if (!g_loggedPreAAInject) {
                            g_loggedPreAAInject = true;
                            Logger::Info("Stage3GI V20.1: Pre-AA Stage-3 injection ACTIVE at a7d091c8 (BEFORE SMAA + Native TAA!) — Zero Foliage/Lamp/Fence Shimmer!");
                        }
                        ctx->PSSetShaderResources(0, 1, &enhanced);
                    }
                    TrackDrawCall(ctx, IndexCount);
                    oDrawIndexed(ctx, IndexCount, StartIndexLocation, BaseVertexLocation);
                    if (enhanced) {
                        ctx->PSSetShaderResources(0, 1, &origHdr);
                    }
                    origHdr->Release();
                    return;
                }
            }
        } else if (g_currentPSRole == PSRole::MainTonemap || isFallbackTonemap) {
            const bool isKnownOvTonemap = (g_currentPSRole == PSRole::MainTonemap);
            UINT hdrSlot = 0;
            ID3D11ShaderResourceView* origHdr = nullptr;
            if (isKnownOvTonemap) {
                ctx->PSGetShaderResources(0, 1, &origHdr);
            } else {
                origHdr = FindMainHDRInputSRV(ctx, g_stage3GI.GetCapturedWidth(), g_stage3GI.GetCapturedHeight(), hdrSlot);
            }
            if (isKnownOvTonemap || origHdr) {
                if (!isKnownOvTonemap && g_currentPSRole != PSRole::AutoTonemap) {
                    RecordAutoDiscoveredTonemapPS(ctx, hdrSlot, g_stage3GI.GetCapturedWidth(), g_stage3GI.GetCapturedHeight());
                }
                ID3D11ShaderResourceView* enhanced = nullptr;
                if (needDlss) {
                    g_inInternalCall = true;
                    g_dlssEngine.SnapshotHwDepth(ctx);
                    g_inInternalCall = false;
                }
                if (needStage3 && origHdr) {
                    g_inInternalCall = true;
                    enhanced = g_stage3GI.ExecuteBeforeTonemap(ctx, origHdr, g_config, g_frameNumber, &g_dxrEngine, g_bbW, g_bbH);
                    g_inInternalCall = false;
                }

                // Bind Official MIT Tony McMapface 48^3 3D LUT at t15 / s15 when Stage-2 lighting is enabled!
                ID3D11ShaderResourceView* origT15 = nullptr;
                ID3D11SamplerState*       origS15 = nullptr;
                ID3D11ShaderResourceView* tonySRV = (isKnownOvTonemap && g_config.enabled) ? g_stage3GI.GetTonyLUTSRV() : nullptr;
                ID3D11SamplerState*       tonySmp = (isKnownOvTonemap && g_config.enabled) ? g_stage3GI.GetLinearClampSampler() : nullptr;
                if (tonySRV && tonySmp) {
                    ctx->PSGetShaderResources(15, 1, &origT15);
                    ctx->PSGetSamplers(15, 1, &origS15);
                    ctx->PSSetShaderResources(15, 1, &tonySRV);
                    ctx->PSSetSamplers(15, 1, &tonySmp);
                }
                if (enhanced) {
                    ctx->PSSetShaderResources(hdrSlot, 1, &enhanced);
                }
                TrackDrawCall(ctx, IndexCount);
                oDrawIndexed(ctx, IndexCount, StartIndexLocation, BaseVertexLocation);
                if (enhanced) {
                    ctx->PSSetShaderResources(hdrSlot, 1, &origHdr);
                }
                if (tonySRV && tonySmp) {
                    ctx->PSSetShaderResources(15, 1, &origT15);
                    ctx->PSSetSamplers(15, 1, &origS15);
                    if (origT15) origT15->Release();
                    if (origS15) origS15->Release();
                }
                if (origHdr) origHdr->Release();
                return;
            }
        }
    }
    if (!g_inInternalCall && ctx == g_context) {
        if (needDlss || g_isMainGBufferObjMvBound) {
            RecordMvpForDlssIfNeeded(ctx, IndexCount, StartIndexLocation, BaseVertexLocation);
        }
        if (g_isMainGBufferBound && g_config.enabled && g_config.enableStage3GI && g_config.enableHardwareDXR && g_dxrEngine.IsHardwareDXRReady()) {
            g_inInternalCall = true;
            g_dxrEngine.OnGBufferDrawIndexed(ctx, IndexCount, StartIndexLocation, BaseVertexLocation);
            g_inInternalCall = false;
        }
        if (g_dxrEngine.IsDumpingThisFrame()) {
            g_inInternalCall = true;
            g_dxrEngine.InspectDrawForDump(ctx, g_tracker, IndexCount, 1, StartIndexLocation, BaseVertexLocation);
            g_inInternalCall = false;
        }
    }
    TrackDrawCall(ctx, IndexCount);
    oDrawIndexed(ctx, IndexCount, StartIndexLocation, BaseVertexLocation);
}

void STDMETHODCALLTYPE hkDraw(ID3D11DeviceContext* ctx, UINT VertexCount, UINT StartVertexLocation) {
    const bool needStage3 = g_config.enabled && g_config.enableStage3GI;
    const bool needStage2 = g_config.enabled && g_config.enableShaderOverrides;
    const bool needDlss   = IsDlssWorkAllowed();
    if (!g_inInternalCall && ctx == g_context && (needStage3 || needStage2 || needDlss)) {
        // V22.4 Final Scale Blit -> Built-in NVIDIA DLAA / DLSS 4 / 6-DOF TAA + RCAS direct output to SwapChain Backbuffer!
        if (needDlss && !g_dlssEngine.RanThisFrame() && !g_dlssFinalBlitAttempted &&
            (g_currentPSRole == PSRole::FinalScaleBlit || (g_isBackbufferBound && (VertexCount == 3 || VertexCount == 4 || VertexCount == 6))) &&
            TryExecuteDlssFinalBlit(ctx)) {
            return;
        }
        const bool isFallbackTonemap = needStage3 && !g_stage3GI.RanThisFrame() &&
                                       ((g_currentPSRole == PSRole::AutoTonemap) ||
                                        (g_currentPSRole != PSRole::MainTonemap && g_isTonemapTargetBound &&
                                         (VertexCount == 3 || VertexCount == 4 || VertexCount == 6) &&
                                         g_stage3GI.HasCapturedGBuffer()));
        if (g_currentPSRole == PSRole::MainComposeRainy ||
            g_currentPSRole == PSRole::MainComposeSunny ||
            g_currentPSRole == PSRole::MainComposeNonPlanarRain) {
            if (needStage3) {
                const Stage3GI::ComposeMode cm =
                    (g_currentPSRole == PSRole::MainComposeSunny) ? Stage3GI::ComposeMode::Sunny :
                    (g_currentPSRole == PSRole::MainComposeNonPlanarRain) ? Stage3GI::ComposeMode::NonPlanarRain :
                                                                             Stage3GI::ComposeMode::PlanarRain;
                g_inInternalCall = true;
                g_stage3GI.CaptureGBufferAtMainCompose(ctx, cm);
                g_inInternalCall = false;
            }
            if (g_vpCurrentlyShifted) {
                ReconcileDlssViewports(ctx, false, true);
                TrackDrawCall(ctx, VertexCount);
                oDraw(ctx, VertexCount, StartVertexLocation);
                ReconcileDlssViewports(ctx, false, false);
                return;
            }
        } else if (g_currentPSRole == PSRole::FoliageWorld && (needStage3 || needStage2) && !g_stage3GI.HasCapturedCamPosThisFrame()) {
            g_inInternalCall = true;
            g_stage3GI.CaptureWorldCameraAtFoliage(ctx);
            g_inInternalCall = false;
        } else if (g_currentPSRole == PSRole::P2RoadRipple) {
            if (needStage3 && !g_stage3GI.HasCapturedRoadViewThisFrame() && VertexCount >= 120u) {
                g_inInternalCall = true;
                g_stage3GI.CaptureRoadViewMatrixOnce(ctx, VertexCount);
                g_inInternalCall = false;
            }
            const bool wantRoadRip = needStage2 && g_config.enableP2GbufferMaterials &&
                                     (g_config.p2RoadMicroNormal > 0.005f) && (g_stage3GI.GetLiveRainLevel() > 0.005f);
            ScopedRoadVSCBGuard roadGuard(ctx, wantRoadRip);
            TrackDrawCall(ctx, VertexCount);
            oDraw(ctx, VertexCount, StartVertexLocation);
            return;
        } else if (g_currentPSRole == PSRole::MainFog) {
            if (needStage3) {
                g_inInternalCall = true;
                g_stage3GI.CaptureFrustumAtMainFog(ctx);
                g_inInternalCall = false;
            }
            if (g_vpCurrentlyShifted) {
                ReconcileDlssViewports(ctx, false, true);
                TrackDrawCall(ctx, VertexCount);
                oDraw(ctx, VertexCount, StartVertexLocation);
                ReconcileDlssViewports(ctx, false, false);
                return;
            }
        } else if (g_currentPSRole == PSRole::PreAAPrepare) {
            g_stage3GI.MarkRanPreAAThisFrame();
            if (needStage3 && g_stage3GI.HasCapturedGBuffer() && !g_stage3GI.RanThisFrame()) {
                ID3D11ShaderResourceView* origHdr = nullptr;
                ctx->PSGetShaderResources(0, 1, &origHdr);
                if (origHdr) {
                    g_inInternalCall = true;
                    ID3D11ShaderResourceView* enhanced = g_stage3GI.ExecuteBeforeTonemap(ctx, origHdr, g_config, g_frameNumber, &g_dxrEngine, g_bbW, g_bbH);
                    g_inInternalCall = false;
                    if (enhanced) {
                        if (!g_loggedPreAAInject) {
                            g_loggedPreAAInject = true;
                            Logger::Info("Stage3GI V20.1: Pre-AA Stage-3 injection ACTIVE at a7d091c8 (BEFORE SMAA + Native TAA!) — Zero Foliage/Lamp/Fence Shimmer!");
                        }
                        ctx->PSSetShaderResources(0, 1, &enhanced);
                    }
                    TrackDrawCall(ctx, VertexCount);
                    oDraw(ctx, VertexCount, StartVertexLocation);
                    if (enhanced) {
                        ctx->PSSetShaderResources(0, 1, &origHdr);
                    }
                    origHdr->Release();
                    return;
                }
            }
        } else if (g_currentPSRole == PSRole::MainTonemap || isFallbackTonemap) {
            const bool isKnownOvTonemap = (g_currentPSRole == PSRole::MainTonemap);
            UINT hdrSlot = 0;
            ID3D11ShaderResourceView* origHdr = nullptr;
            if (isKnownOvTonemap) {
                ctx->PSGetShaderResources(0, 1, &origHdr);
            } else {
                origHdr = FindMainHDRInputSRV(ctx, g_stage3GI.GetCapturedWidth(), g_stage3GI.GetCapturedHeight(), hdrSlot);
            }
            if (isKnownOvTonemap || origHdr) {
                if (!isKnownOvTonemap && g_currentPSRole != PSRole::AutoTonemap) {
                    RecordAutoDiscoveredTonemapPS(ctx, hdrSlot, g_stage3GI.GetCapturedWidth(), g_stage3GI.GetCapturedHeight());
                }
                ID3D11ShaderResourceView* enhanced = nullptr;
                if (needDlss) {
                    g_inInternalCall = true;
                    g_dlssEngine.SnapshotHwDepth(ctx);
                    g_inInternalCall = false;
                }
                if (needStage3 && origHdr) {
                    g_inInternalCall = true;
                    enhanced = g_stage3GI.ExecuteBeforeTonemap(ctx, origHdr, g_config, g_frameNumber, &g_dxrEngine, g_bbW, g_bbH);
                    g_inInternalCall = false;
                }

                ID3D11ShaderResourceView* origT15 = nullptr;
                ID3D11SamplerState*       origS15 = nullptr;
                ID3D11ShaderResourceView* tonySRV = (isKnownOvTonemap && g_config.enabled) ? g_stage3GI.GetTonyLUTSRV() : nullptr;
                ID3D11SamplerState*       tonySmp = (isKnownOvTonemap && g_config.enabled) ? g_stage3GI.GetLinearClampSampler() : nullptr;
                if (tonySRV && tonySmp) {
                    ctx->PSGetShaderResources(15, 1, &origT15);
                    ctx->PSGetSamplers(15, 1, &origS15);
                    ctx->PSSetShaderResources(15, 1, &tonySRV);
                    ctx->PSSetSamplers(15, 1, &tonySmp);
                }
                if (enhanced) {
                    ctx->PSSetShaderResources(hdrSlot, 1, &enhanced);
                }
                TrackDrawCall(ctx, VertexCount);
                oDraw(ctx, VertexCount, StartVertexLocation);
                if (enhanced) {
                    ctx->PSSetShaderResources(hdrSlot, 1, &origHdr);
                }
                if (tonySRV && tonySmp) {
                    ctx->PSSetShaderResources(15, 1, &origT15);
                    ctx->PSSetSamplers(15, 1, &origS15);
                    if (origT15) origT15->Release();
                    if (origS15) origS15->Release();
                }
                if (origHdr) origHdr->Release();
                return;
            }
        }
    }
    ScopedFsUnshiftGuard fsUnshift((!g_inInternalCall && ctx == g_context) ? ctx : nullptr, VertexCount);
    TrackDrawCall(ctx, VertexCount);
    oDraw(ctx, VertexCount, StartVertexLocation);
}

void STDMETHODCALLTYPE hkDrawIndexedInstanced(ID3D11DeviceContext* ctx, UINT IndexCountPerInstance, UINT InstanceCount,
                                              UINT StartIndexLocation, INT BaseVertexLocation, UINT StartInstanceLocation) {
    const bool needStage3 = g_config.enabled && g_config.enableStage3GI;
    const bool needStage2 = g_config.enabled && g_config.enableShaderOverrides;
    if (!g_inInternalCall && ctx == g_context && (needStage3 || needStage2)) {
        if (g_currentPSRole == PSRole::FoliageWorld && !g_stage3GI.HasCapturedCamPosThisFrame()) {
            g_inInternalCall = true;
            g_stage3GI.CaptureWorldCameraAtFoliage(ctx);
            g_inInternalCall = false;
        } else if (g_currentPSRole == PSRole::P2RoadRipple) {
            const UINT totalElems = IndexCountPerInstance * InstanceCount;
            if (needStage3 && !g_stage3GI.HasCapturedRoadViewThisFrame() && totalElems >= 120u) {
                g_inInternalCall = true;
                g_stage3GI.CaptureRoadViewMatrixOnce(ctx, totalElems);
                g_inInternalCall = false;
            }
            const bool wantRoadRip = needStage2 && g_config.enableP2GbufferMaterials &&
                                     (g_config.p2RoadMicroNormal > 0.005f) && (g_stage3GI.GetLiveRainLevel() > 0.005f);
            ScopedRoadVSCBGuard roadGuard(ctx, wantRoadRip);
            if (g_dxrEngine.IsDumpingThisFrame()) {
                g_inInternalCall = true;
                g_dxrEngine.InspectDrawForDump(ctx, g_tracker, IndexCountPerInstance, InstanceCount, StartIndexLocation, BaseVertexLocation);
                g_inInternalCall = false;
            }
            TrackDrawCall(ctx, totalElems);
            oDrawIndexedInstanced(ctx, IndexCountPerInstance, InstanceCount, StartIndexLocation, BaseVertexLocation, StartInstanceLocation);
            return;
        }
    }
    if (!g_inInternalCall && ctx == g_context) {
        if (g_isMainGBufferObjMvBound && g_currentIsObjMvPS) {
            // V23.0: Instanced draws do not carry per-instance MVP in CB0 -> tag objId=0 cleanly!
            g_inInternalCall = true;
            g_dlssEngine.BindObjIdCB(ctx, g_context1, 0u);
            g_inInternalCall = false;
        }
        if (g_dxrEngine.IsDumpingThisFrame()) {
            g_inInternalCall = true;
            g_dxrEngine.InspectDrawForDump(ctx, g_tracker, IndexCountPerInstance, InstanceCount, StartIndexLocation, BaseVertexLocation);
            g_inInternalCall = false;
        }
    }
    TrackDrawCall(ctx, IndexCountPerInstance * InstanceCount);
    oDrawIndexedInstanced(ctx, IndexCountPerInstance, InstanceCount, StartIndexLocation, BaseVertexLocation, StartInstanceLocation);
}

void STDMETHODCALLTYPE hkClearDepthStencilView(ID3D11DeviceContext* ctx, ID3D11DepthStencilView* pDSV,
                                               UINT ClearFlags, FLOAT Depth, UINT8 Stencil) {
    if (!g_inInternalCall && ctx == g_context && pDSV) {
        // V22.5: If scene depth was already drawn to this frame and is about to be cleared, snapshot it first!
        if (IsDlssWorkAllowed() &&
            !g_dlssEngine.HasHwDepthSnapThisFrame() && g_dlssEngine.HasRecordedAnyMvpThisFrame() &&
            (ClearFlags & D3D11_CLEAR_DEPTH)) {
            ID3D11Resource* dRes = nullptr;
            pDSV->GetResource(&dRes);
            if (dRes) {
                TrySnapshotDlssDepthBeforeDiscard(ctx, dRes, "ClearDSV");
                dRes->Release();
            }
        }
    }
    oClearDepthStencilView(ctx, pDSV, ClearFlags, Depth, Stencil);
}

// -----------------------------------------------------------------------------
// Hooked SwapChain Present & ResizeBuffers
// -----------------------------------------------------------------------------
void InitGraphicsForSwapChain(IDXGISwapChain* sc) {
    if (g_pipelineReady || !sc) return;

    // V22.5: Reject tiny or windowless helper swapchains (overlays / CEF / launchers) so they never steal g_mainSwapChain!
    DXGI_SWAP_CHAIN_DESC preDesc{};
    if (FAILED(sc->GetDesc(&preDesc)) || !preDesc.OutputWindow ||
        preDesc.BufferDesc.Width < 320u || preDesc.BufferDesc.Height < 240u) {
        return;
    }

    ID3D11Device* dev = nullptr;
    if (FAILED(sc->GetDevice(__uuidof(ID3D11Device), (void**)&dev)) || !dev) {
        return;
    }
    ID3D11DeviceContext* ctx = nullptr;
    dev->GetImmediateContext(&ctx);
    if (!ctx) {
        dev->Release();
        return;
    }

    g_mainSwapChain = sc;
    g_device = dev;
    g_context = ctx;
    if (g_context1) { g_context1->Release(); g_context1 = nullptr; }
    g_context->QueryInterface(__uuidof(ID3D11DeviceContext1), (void**)&g_context1);

    DXGI_SWAP_CHAIN_DESC desc{};
    sc->GetDesc(&desc);
    g_hwnd = desc.OutputWindow;
    g_bbW = desc.BufferDesc.Width;
    g_bbH = desc.BufferDesc.Height;
    g_bbFmt = desc.BufferDesc.Format;
    {
        ID3D11Texture2D* bbInit = nullptr;
        if (SUCCEEDED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bbInit)) && bbInit) {
            D3D11_TEXTURE2D_DESC bd{};
            bbInit->GetDesc(&bd);
            g_bbTexPtr = (void*)bbInit;
            g_bbW = bd.Width; g_bbH = bd.Height; g_bbFmt = bd.Format;
            bbInit->Release();
        }
    }

    g_inInternalCall = true;

    // Create dynamic constant buffer for real-time Stage-2 Home menu sliders (bound at register(b13))
    {
        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = sizeof(Stage2Constants);
        cbd.Usage = D3D11_USAGE_DYNAMIC;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (SUCCEEDED(g_device->CreateBuffer(&cbd, nullptr, &g_stage2CB))) {
            UpdateStage2ConstantBuffer(g_context);
        }
    }

    if (g_pipeline.Init(g_device, g_context, g_dllDir)) {
        g_pipeline.OnResize(desc.BufferDesc.Width, desc.BufferDesc.Height, desc.BufferDesc.Format);
        g_pipelineReady = true;
    }
    g_stage3GI.Init(g_device, g_dllDir);
    UpdateJRDevoCoopState();
    if (!g_jrdevoDetected) {
        g_dlssEngine.Init(g_device, g_dllDir);
    }
    if (g_config.enableHardwareDXR) {
        g_dxrEngine.Init(g_device, g_context, g_dllDir);
    } else {
        Logger::Info("V14 Pure DX11 Temporal Path Tracing (ReSTIR SSPT + SVGF) mode active — D3D12 interop skipped for maximum stability & FPS.");
    }
    if (g_hwnd) {
        g_overlay.SetToggleMenuKey(g_config.toggleMenuKey);
        g_overlay.Init(g_hwnd, g_device, g_context, g_dllDir);
    }
    UpdateJRDevoCoopState();
    g_inInternalCall = false;

    // Hook Device & Context vtables if not already hooked
    std::lock_guard<std::mutex> lock(g_hookMutex);
    if (!g_deviceHooked) {
        void* pCreateIL = GetVTableEntry(g_device, 11);
        void* pCreateVS = GetVTableEntry(g_device, 12);
        void* pCreatePS = GetVTableEntry(g_device, 15);
        if (g_config.enableHardwareDXR && pCreateIL && MH_CreateHook(pCreateIL, (void*)&hkCreateInputLayout, (void**)&oCreateInputLayout) == MH_OK) {
            MH_EnableHook(pCreateIL);
        }
        if (pCreateVS && MH_CreateHook(pCreateVS, (void*)&hkCreateVertexShader, (void**)&oCreateVertexShader) == MH_OK) {
            MH_EnableHook(pCreateVS);
        }
        if (pCreatePS && MH_CreateHook(pCreatePS, (void*)&hkCreatePixelShader, (void**)&oCreatePixelShader) == MH_OK) {
            MH_EnableHook(pCreatePS);
        }
        g_deviceHooked = true;
        Logger::Info("Hooked ID3D11Device Shader creation (Pure DX11 low-overhead).");
    }
    if (!g_contextHooked) {
        void* pPSSet = GetVTableEntry(g_context, 9);
        void* pPSSetSamp = GetVTableEntry(g_context, 10);
        void* pDrawIdx = GetVTableEntry(g_context, 12);
        void* pDraw = GetVTableEntry(g_context, 13);
        void* pDrawIdxInst = GetVTableEntry(g_context, 20);
        void* pOMSetRT = GetVTableEntry(g_context, 33);
        void* pOMSetBS = GetVTableEntry(g_context, 35);
        void* pRSSetVP = GetVTableEntry(g_context, 44);
        void* pClearDSV = GetVTableEntry(g_context, 53);
        if (pPSSet && MH_CreateHook(pPSSet, (void*)&hkPSSetShader, (void**)&oPSSetShader) == MH_OK) MH_EnableHook(pPSSet);
        if (pPSSetSamp && MH_CreateHook(pPSSetSamp, (void*)&hkPSSetSamplers, (void**)&oPSSetSamplers) == MH_OK) MH_EnableHook(pPSSetSamp);
        if (pDrawIdx && MH_CreateHook(pDrawIdx, (void*)&hkDrawIndexed, (void**)&oDrawIndexed) == MH_OK) MH_EnableHook(pDrawIdx);
        if (pDraw && MH_CreateHook(pDraw, (void*)&hkDraw, (void**)&oDraw) == MH_OK) MH_EnableHook(pDraw);
        if (pDrawIdxInst && MH_CreateHook(pDrawIdxInst, (void*)&hkDrawIndexedInstanced, (void**)&oDrawIndexedInstanced) == MH_OK) MH_EnableHook(pDrawIdxInst);
        if (pOMSetRT && MH_CreateHook(pOMSetRT, (void*)&hkOMSetRenderTargets, (void**)&oOMSetRenderTargets) == MH_OK) MH_EnableHook(pOMSetRT);
        if (pOMSetBS && MH_CreateHook(pOMSetBS, (void*)&hkOMSetBlendState, (void**)&oOMSetBlendState) == MH_OK) MH_EnableHook(pOMSetBS);
        if (pRSSetVP && MH_CreateHook(pRSSetVP, (void*)&hkRSSetViewports, (void**)&oRSSetViewports) == MH_OK) MH_EnableHook(pRSSetVP);
        if (pClearDSV && MH_CreateHook(pClearDSV, (void*)&hkClearDepthStencilView, (void**)&oClearDepthStencilView) == MH_OK) MH_EnableHook(pClearDSV);

        // V22.3: ALWAYS hook ID3D11DeviceContext1 DiscardResource(117) / DiscardView(118) / DiscardView1(133)
        // (~3 calls/frame, 0.000ms overhead) so hardware depth is ALWAYS snapshotted BEFORE ETS2 discards it!
        {
            ID3D11DeviceContext1* ctx1 = nullptr;
            if (SUCCEEDED(g_context->QueryInterface(__uuidof(ID3D11DeviceContext1), (void**)&ctx1)) && ctx1) {
                void* pDiscardRes   = GetVTableEntry(ctx1, 117);
                void* pDiscardView  = GetVTableEntry(ctx1, 118);
                void* pDiscardView1 = GetVTableEntry(ctx1, 133);
                if (pDiscardRes   && MH_CreateHook(pDiscardRes,   (void*)&hkDiscardResource, (void**)&oDiscardResource) == MH_OK) MH_EnableHook(pDiscardRes);
                if (pDiscardView  && MH_CreateHook(pDiscardView,  (void*)&hkDiscardView,     (void**)&oDiscardView)     == MH_OK) MH_EnableHook(pDiscardView);
                if (pDiscardView1 && MH_CreateHook(pDiscardView1, (void*)&hkDiscardView1,    (void**)&oDiscardView1)    == MH_OK) MH_EnableHook(pDiscardView1);

                // Only hook Map/UpdateSubresource/UpdateSubresource1 if legacy Hardware DXR is explicitly enabled!
                if (g_config.enableHardwareDXR) {
                    void* pMap = GetVTableEntry(g_context, 14);
                    void* pUpdateSub = GetVTableEntry(g_context, 48);
                    void* pUpdateSub1 = GetVTableEntry(ctx1, 116);
                    if (pMap && MH_CreateHook(pMap, (void*)&hkMap, (void**)&oMap) == MH_OK) MH_EnableHook(pMap);
                    if (pUpdateSub && MH_CreateHook(pUpdateSub, (void*)&hkUpdateSubresource, (void**)&oUpdateSubresource) == MH_OK) MH_EnableHook(pUpdateSub);
                    if (pUpdateSub1 && MH_CreateHook(pUpdateSub1, (void*)&hkUpdateSubresource1, (void**)&oUpdateSubresource1) == MH_OK) MH_EnableHook(pUpdateSub1);
                    Logger::Info("Hooked ID3D11DeviceContext1 with Pre-Discard Depth + legacy Hardware DXR hooks.");
                } else {
                    Logger::Info("Hooked ID3D11DeviceContext1 minimal Pure-DX11 path (PSSetShader/Draw/OMSetRT/ClearDSV/Discard* — ZERO CB hook overhead!).");
                }
                ctx1->Release();
            } else {
                Logger::Warn("ID3D11DeviceContext1 unavailable — DiscardView pre-snapshot hook skipped.");
            }
        }
        g_contextHooked = true;
    }

    g_lastFrameTime = std::chrono::steady_clock::now();
    Logger::Info("Graphics initialized for SwapChain %p (%ux%u, fmt=%d, hwnd=%p)",
                 sc, desc.BufferDesc.Width, desc.BufferDesc.Height, (int)desc.BufferDesc.Format, g_hwnd);
}

void HandleFramePresent(IDXGISwapChain* sc, UINT Flags) {
    if (!g_pipelineReady) {
        InitGraphicsForSwapChain(sc);
    }

    if (g_pipelineReady && sc == g_mainSwapChain && !(Flags & DXGI_PRESENT_TEST)) {
        auto now = std::chrono::steady_clock::now();
        float dt = std::chrono::duration<float>(now - g_lastFrameTime).count();
        g_lastFrameTime = now;
        if (dt > 0.0005f && dt < 0.5f) {
            g_lastFrameDt = dt;
            g_smoothedFps = g_smoothedFps * 0.9f + (1.0f / dt) * 0.1f;
        }

        // V22.4: Gate global hotkeys strictly on game window foreground focus!
        const bool winFocused = IsMainWindowFocused();

        // V24.2 Hotkey F7: One-Click All-Weather Vanilla vs Mod Benchmark Capture (6 scenarios; falls back to CurrentOnly if console off!)
        // V27.3 Hotkey Ctrl+F7: Consecutive-Frame Flicker Capture + Heatmap + 7-Stage Module Isolation (~4s, no console!)
        static bool f7DownPrev = false;
        bool f7Down = winFocused && ((GetAsyncKeyState(VK_F7) & 0x8000) != 0);
        if (f7Down && !f7DownPrev && !g_weatherCapture.IsActive()) {
            const bool ctrlHeld = ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0);
            if (ctrlHeld) {
                g_weatherCapture.StartSuite(CaptureSuiteMode::FlickerDiag, g_config, g_overlay.IsVisible(), false, true, 0.28f, 0.45f);
            } else {
                g_weatherCapture.RefreshConsoleConfigStatus();
                const CaptureSuiteMode mode = g_weatherCapture.IsConsoleReady()
                    ? CaptureSuiteMode::Quick6 : CaptureSuiteMode::CurrentOnly;
                g_weatherCapture.StartSuite(mode, g_config, g_overlay.IsVisible(), true, true, 2.0f, 0.65f);
            }
        }
        f7DownPrev = f7Down;

        // Hotkey F8: Phase-1 DXR 1-frame 3D G-Buffer geometry + Vertex Shader + Matrix dumper!
        static bool f8DownPrev = false;
        bool f8Down = winFocused && ((GetAsyncKeyState(VK_F8) & 0x8000) != 0);
        if (f8Down && !f8DownPrev) {
            g_dxrEngine.RequestGeometryDump();
        }
        f8DownPrev = f8Down;

        // Hotkey F9: live reload BOTH post-pipeline shaders AND native ETS2 overrides/*.hlsl!
        static bool f9DownPrev = false;
        bool f9Down = winFocused && ((GetAsyncKeyState(VK_F9) & 0x8000) != 0);
        if (f9Down && !f9DownPrev) {
            g_inInternalCall = true;
            g_pipeline.ReloadAllShaders();
            g_stage3GI.ReloadShaders();
            g_tracker.ReloadPixelOverrides(g_device);
            g_inInternalCall = false;
        }
        f9DownPrev = f9Down;

        // Hotkey F10: quick master enable toggle (instant before/after comparison)
        static bool f10DownPrev = false;
        bool f10Down = winFocused && ((GetAsyncKeyState(VK_F10) & 0x8000) != 0);
        if (f10Down && !f10DownPrev) {
            g_config.enabled = !g_config.enabled;
        }
        f10DownPrev = f10Down;

        // Hotkey End (when external JRDevo dinput8.dll is NOT present): cycle Off -> DLAA -> DLSS -> Built-in 6-DOF TAA/TAAU!
        if (!g_jrdevoDetected) {
            static bool endDownPrev = false;
            bool endDown = winFocused && ((GetAsyncKeyState(VK_END) & 0x8000) != 0);
            if (endDown && !endDownPrev) {
                g_config.dlssMode = (g_config.dlssMode + 1) % 4;
                g_dlssEngine.ResetHistory();
                Logger::Info("V22.4 Hotkey [End]: Built-in AA/Upscale mode -> %d (0=Off, 1=DLAA, 2=DLSS, 3=6-DOF TAA/TAAU)", g_config.dlssMode);
            }
            endDownPrev = endDown;
        }

        if (!g_jrdevoCheckedLate && g_frameNumber >= 30u) {
            g_jrdevoCheckedLate = true;
            UpdateJRDevoCoopState();
        }

        // Restore unshifted viewport, RT4 blend state & unbiased PS samplers before post-process/overlay
        RestoreRt4BlendStateIfSwapped(g_context);
        if (g_usedBiasedSamplerThisPass) {
            RestoreUnbiasedPSSamplers(g_context);
        }
        if (g_vpCurrentlyShifted) {
            ReconcileDlssViewports(g_context, false, true);
        }

        // Refresh backbuffer identity for next frame's Final Scale Blit detector
        if (EnsureBackbufferRTV(sc, nullptr)) {
            // (g_bbTexPtr / g_bbW / g_bbH / g_bbFmt refreshed)
        }

        // Run optional lazy HDR/CAS pipeline if enabled
        if (!g_injectedThisFrame) {
            RunLightingPipelineOnSwapChain(sc, dt);
        }

        // V24.2 All-Weather Auto Benchmark Capture runs BEFORE OverlayUI::Render so ImGui NEVER appears in screenshots!
        if (g_weatherCapture.IsActive()) {
            if (g_weatherCapture.ShouldHideMainOverlay() && g_overlay.IsVisible()) {
                g_overlay.SetVisible(false);
            }
            g_inInternalCall = true;
            g_weatherCapture.TickFrame(g_device, g_context, sc, g_hwnd, g_config, g_stage3GI, g_dlssEngine, g_smoothedFps);
            g_inInternalCall = false;
            if (!g_weatherCapture.IsActive() && g_weatherCapture.ConsumeWantRestoreOverlay() && !g_overlay.IsVisible()) {
                g_overlay.SetVisible(true);
            }
        }

        // Render ImGui overlay (or subtle top progress banner during auto-capture — never captured into JPEG!)
        if (EnsureBackbufferRTV(sc, nullptr)) {
            if (g_weatherCapture.IsActive()) {
                g_inInternalCall = true;
                g_overlay.RenderCaptureBanner(g_context, g_bbRTV, g_weatherCapture);
                g_inInternalCall = false;
            } else if (g_overlay.IsVisible()) {
                g_inInternalCall = true;
                g_overlay.Render(g_device, g_context, g_bbRTV, g_config, g_tracker, g_stage3GI, g_dlssEngine, g_dxrEngine, g_pipeline, g_weatherCapture, g_smoothedFps);
                g_inInternalCall = false;
            }
        }

        // Track previous frame's main scene G-Buffer dimensions for mirror/rain-reflection guard
        // V22.5: Only advance g_smallerGbufFrames when a smaller 4-RTV pass actually ran (pauses/menus never corrupt it!)
        if (g_sawMainGBufThisFrame && g_sceneRenderW >= 640 && g_sceneRenderH >= 360) {
            g_prevMainRenderW = g_sceneRenderW;
            g_prevMainRenderH = g_sceneRenderH;
            g_smallerGbufFrames = 0;
        } else if (g_sawSmaller4RtvThisFrame) {
            g_smallerGbufFrames = std::min(g_smallerGbufFrames + 1, 10);
        }
        g_sawMainGBufThisFrame = false;
        g_sawSmaller4RtvThisFrame = false;

        // Advance frame trackers & push latest Home menu sliders to Stage-2/3 native shaders (b13) for next frame!
        g_inInternalCall = true;
        if (g_config.enableHardwareDXR) {
            g_dxrEngine.EndFrame();
        }
        // V22.5: Release Stage-3 frame refs FIRST so cleared telemetry/flags immediately propagate to b13!
        g_stage3GI.EndFrameReleaseRefs();
        g_isTonemapTargetBound    = false;
        g_isBackbufferBound       = false;
        g_isMainGBufferJitterPass = false;
        g_isMainGBufferObjMvBound = false;
        g_isMainSceneJitterPass   = false;
        g_vpCurrentlyShifted      = false;
        g_jitterAppliedThisFrame  = false;
        g_dlssFinalBlitAttempted  = false;
        g_sceneDepthTexPtr        = nullptr;
        if (!g_jrdevoDetected) {
            if (g_stage3GI.RanPreAAPrevFrame()) {
                g_dlssEngine.ReleaseTargetsIfIdle();
            }
            g_dlssEngine.BeginFrame(g_config, g_context, g_context1);
        }
        const bool dlssJit = ShouldApplyDlssJitter();
        g_activeMipLodBias = (!g_jrdevoDetected && dlssJit)
            ? g_dlssEngine.GetDesiredMipLodBias(g_config, g_sceneRenderW, g_sceneRenderH, g_bbW, g_bbH)
            : 0.0f;
        if (g_activeMipLodBias >= -0.05f && !g_samplerBiasMap.empty()) {
            ClearBiasedSamplerCache();
        }
        g_stage3GI.SetExternalJitterActive(g_jrdevoDetected || dlssJit);
        g_stage3GI.SetSubpixelJitter(dlssJit ? g_dlssEngine.GetJitterX() : 0.0f,
                                     dlssJit ? g_dlssEngine.GetJitterY() : 0.0f,
                                     dlssJit ? g_dlssEngine.GetPrevJitterX() : 0.0f,
                                     dlssJit ? g_dlssEngine.GetPrevJitterY() : 0.0f);
        // V27.3: Update Stage-2 b13 AFTER BeginFrame so ol_p12.xy carries the EXACT current frame's Halton jitter!
        UpdateStage2ConstantBuffer(g_context);
        g_frameNumber++;
        if (g_config.enableHardwareDXR) {
            g_dxrEngine.BeginFrame(g_frameNumber);
        }
        g_inInternalCall = false;

        g_injectedThisFrame = false;
        g_tracker.BeginFrame(g_frameNumber);
    }
}

HRESULT STDMETHODCALLTYPE hkPresent(IDXGISwapChain* sc, UINT SyncInterval, UINT Flags) {
    if (!g_inPresent) {
        g_inPresent = true;
        HandleFramePresent(sc, Flags);
        HRESULT hr = oPresent(sc, SyncInterval, Flags);
        g_inPresent = false;
        return hr;
    }
    return oPresent(sc, SyncInterval, Flags);
}

HRESULT STDMETHODCALLTYPE hkPresent1(IDXGISwapChain1* sc, UINT SyncInterval, UINT PresentFlags, const DXGI_PRESENT_PARAMETERS* pParams) {
    if (!g_inPresent) {
        g_inPresent = true;
        HandleFramePresent(sc, PresentFlags);
        HRESULT hr = oPresent1(sc, SyncInterval, PresentFlags, pParams);
        g_inPresent = false;
        return hr;
    }
    return oPresent1(sc, SyncInterval, PresentFlags, pParams);
}

HRESULT STDMETHODCALLTYPE hkResizeBuffers(IDXGISwapChain* sc, UINT BufferCount, UINT Width, UINT Height,
                                          DXGI_FORMAT NewFormat, UINT SwapChainFlags) {
    if (sc == g_mainSwapChain) {
        g_inInternalCall = true;
        if (g_context) {
            RestoreRt4BlendStateIfSwapped(g_context);
            RestoreUnbiasedPSSamplers(g_context);
            g_context->OMSetRenderTargets(0, nullptr, nullptr);
        }
        g_isMainGBufferObjMvBound = false;
        g_stage3GI.EndFrameReleaseRefs();
        g_dlssEngine.ReleaseTargetsIfIdle();
        ClearBiasedSamplerCache();
        ReleaseBackbufferRTV();
        g_inInternalCall = false;
    }

    HRESULT hr = oResizeBuffers(sc, BufferCount, Width, Height, NewFormat, SwapChainFlags);

    if (SUCCEEDED(hr) && sc == g_mainSwapChain && g_pipelineReady) {
        DXGI_SWAP_CHAIN_DESC desc{};
        sc->GetDesc(&desc);
        g_bbW = desc.BufferDesc.Width;
        g_bbH = desc.BufferDesc.Height;
        g_bbFmt = desc.BufferDesc.Format;
        g_bbTexPtr = nullptr;
        {
            ID3D11Texture2D* bbNew = nullptr;
            if (SUCCEEDED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bbNew)) && bbNew) {
                D3D11_TEXTURE2D_DESC bd{};
                bbNew->GetDesc(&bd);
                g_bbTexPtr = (void*)bbNew;
                g_bbW = bd.Width; g_bbH = bd.Height; g_bbFmt = bd.Format;
                bbNew->Release();
            }
        }
        g_sceneDepthTexPtr = nullptr;
        g_sceneRenderW = g_sceneRenderH = 0;
        g_prevMainRenderW = g_prevMainRenderH = 0;
        g_smallerGbufFrames = 0;
        g_vpCurrentlyShifted = false;
        g_gameVPCount = 0;
        g_activeMipLodBias = 0.0f;
        g_inInternalCall = true;
        g_stage3GI.ResetHistory();
        g_dlssEngine.ResetHistory();
        g_pipeline.OnResize(desc.BufferDesc.Width, desc.BufferDesc.Height, desc.BufferDesc.Format);
        g_inInternalCall = false;
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE hkCreateSwapChain(IDXGIFactory* fac, IUnknown* pDevice, DXGI_SWAP_CHAIN_DESC* pDesc, IDXGISwapChain** ppSwapChain) {
    HRESULT hr = oCreateSwapChain(fac, pDevice, pDesc, ppSwapChain);
    if (SUCCEEDED(hr) && ppSwapChain && *ppSwapChain) {
        D3D11Hooks::OnSwapChainCreated(*ppSwapChain, pDevice);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE hkCreateSwapChainForHwnd(IDXGIFactory2* fac, IUnknown* pDevice, HWND hWnd,
                                                   const DXGI_SWAP_CHAIN_DESC1* pDesc,
                                                   const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFsDesc,
                                                   IDXGIOutput* pRestrict, IDXGISwapChain1** ppSwapChain) {
    HRESULT hr = oCreateSwapChainForHwnd(fac, pDevice, hWnd, pDesc, pFsDesc, pRestrict, ppSwapChain);
    if (SUCCEEDED(hr) && ppSwapChain && *ppSwapChain) {
        D3D11Hooks::OnSwapChainCreated(*ppSwapChain, pDevice);
    }
    return hr;
}

} // namespace

bool D3D11Hooks::Initialize(const std::wstring& dllDir) {
    std::lock_guard<std::mutex> lock(g_hookMutex);
    g_dllDir = dllDir;
    g_config.LoadFromFile(dllDir + L"\\open_lighting.ini");
    g_tracker.Init(dllDir);
    g_weatherCapture.Init(dllDir);

    if (!g_mhInitialized) {
        if (MH_Initialize() != MH_OK) {
            Logger::Error("MinHook initialization failed.");
            return false;
        }
        g_mhInitialized = true;
    }
    Logger::Info("D3D11Hooks core initialized.");
    return true;
}

void D3D11Hooks::Shutdown() {
    std::lock_guard<std::mutex> lock(g_hookMutex);
    g_weatherCapture.Shutdown();
    g_overlay.Shutdown();
    if (g_mhInitialized) {
        MH_DisableHook(MH_ALL_HOOKS);
        MH_Uninitialize();
        g_mhInitialized = false;
    }
    ClearRt4BlendCache();
    ClearBiasedSamplerCache();
    ReleaseBackbufferRTV();
    if (g_stage2CB) { g_stage2CB->Release(); g_stage2CB = nullptr; }
    g_dxrEngine.Shutdown();
    g_dlssEngine.Shutdown();
    g_stage3GI.Shutdown();
    g_pipeline.Shutdown();
    g_tracker.Shutdown();
    if (g_context1) { g_context1->Release(); g_context1 = nullptr; }
    if (g_context) { g_context->Release(); g_context = nullptr; }
    if (g_device) { g_device->Release(); g_device = nullptr; }
    g_mainSwapChain = nullptr;
    g_pipelineReady = false;
}

void D3D11Hooks::HookFactory(IDXGIFactory* factory) {
    if (!factory) return;
    std::lock_guard<std::mutex> lock(g_hookMutex);
    if (!g_factoryHooked && g_mhInitialized) {
        void* pCreateSC = GetVTableEntry(factory, 10);
        if (pCreateSC && MH_CreateHook(pCreateSC, (void*)&hkCreateSwapChain, (void**)&oCreateSwapChain) == MH_OK) {
            MH_EnableHook(pCreateSC);
            g_factoryHooked = true;
            Logger::Info("Hooked IDXGIFactory::CreateSwapChain (%p)", pCreateSC);
        }
    }
    IDXGIFactory2* fac2 = nullptr;
    if (SUCCEEDED(factory->QueryInterface(__uuidof(IDXGIFactory2), (void**)&fac2)) && fac2) {
        if (!g_factory2Hooked && g_mhInitialized) {
            void* pCreateSCHwnd = GetVTableEntry(fac2, 15);
            if (pCreateSCHwnd && MH_CreateHook(pCreateSCHwnd, (void*)&hkCreateSwapChainForHwnd, (void**)&oCreateSwapChainForHwnd) == MH_OK) {
                MH_EnableHook(pCreateSCHwnd);
                g_factory2Hooked = true;
                Logger::Info("Hooked IDXGIFactory2::CreateSwapChainForHwnd (%p)", pCreateSCHwnd);
            }
        }
        fac2->Release();
    }
}

void D3D11Hooks::HookFactory2(IDXGIFactory2* factory2) {
    if (!factory2) return;
    HookFactory(factory2);
}

void D3D11Hooks::OnSwapChainCreated(IDXGISwapChain* swapChain, IUnknown* deviceOrQueue) {
    if (!swapChain) return;

    // Also hook ID3D11Device early right at swapchain creation so early shaders are tracked!
    if (deviceOrQueue) {
        ID3D11Device* dev = nullptr;
        if (SUCCEEDED(deviceOrQueue->QueryInterface(__uuidof(ID3D11Device), (void**)&dev)) && dev) {
            std::lock_guard<std::mutex> lock(g_hookMutex);
            if (!g_deviceHooked && g_mhInitialized) {
                void* pCreateIL = GetVTableEntry(dev, 11);
                void* pCreateVS = GetVTableEntry(dev, 12);
                void* pCreatePS = GetVTableEntry(dev, 15);
                if (g_config.enableHardwareDXR && pCreateIL && MH_CreateHook(pCreateIL, (void*)&hkCreateInputLayout, (void**)&oCreateInputLayout) == MH_OK) MH_EnableHook(pCreateIL);
                if (pCreateVS && MH_CreateHook(pCreateVS, (void*)&hkCreateVertexShader, (void**)&oCreateVertexShader) == MH_OK) MH_EnableHook(pCreateVS);
                if (pCreatePS && MH_CreateHook(pCreatePS, (void*)&hkCreatePixelShader, (void**)&oCreatePixelShader) == MH_OK) MH_EnableHook(pCreatePS);
                g_deviceHooked = true;
                Logger::Info("Early-hooked ID3D11Device InputLayout + Shader creation at SwapChain birth.");
            }
            dev->Release();
        }
    }

    std::lock_guard<std::mutex> lock(g_hookMutex);
    if (!g_swapChainHooked && g_mhInitialized) {
        void* pPresent = GetVTableEntry(swapChain, 8);
        void* pResize = GetVTableEntry(swapChain, 13);
        if (pPresent && MH_CreateHook(pPresent, (void*)&hkPresent, (void**)&oPresent) == MH_OK) {
            MH_EnableHook(pPresent);
        }
        if (pResize && MH_CreateHook(pResize, (void*)&hkResizeBuffers, (void**)&oResizeBuffers) == MH_OK) {
            MH_EnableHook(pResize);
        }
        IDXGISwapChain1* sc1 = nullptr;
        if (SUCCEEDED(swapChain->QueryInterface(__uuidof(IDXGISwapChain1), (void**)&sc1)) && sc1) {
            void* pPresent1 = GetVTableEntry(sc1, 22);
            if (pPresent1 && MH_CreateHook(pPresent1, (void*)&hkPresent1, (void**)&oPresent1) == MH_OK) {
                MH_EnableHook(pPresent1);
                Logger::Info("Hooked IDXGISwapChain1::Present1 (%p)", pPresent1);
            }
            sc1->Release();
        }
        g_swapChainHooked = true;
        Logger::Info("Hooked IDXGISwapChain::Present (%p) and ResizeBuffers (%p)", pPresent, pResize);
    }
}

} // namespace ol
