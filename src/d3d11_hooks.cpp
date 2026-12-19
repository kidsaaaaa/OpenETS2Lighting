#include "d3d11_hooks.h"
#include "logger.h"
#include "config.h"
#include "shader_tracker.h"
#include "depth_capture.h"
#include "stage3_gi.h"
#include "dxr_engine.h"
#include "render_pipeline.h"
#include "overlay_ui.h"
#include "../third_party/minhook/include/MinHook.h"
#include <mutex>
#include <atomic>
#include <chrono>
#include <cmath>
#include <windows.h>

namespace ol {

namespace {

std::wstring g_dllDir;
LightingConfig g_config;
ShaderTracker g_tracker;
DepthCapture g_depthCap;
Stage3GI g_stage3GI;
DxrEngine g_dxrEngine;
RenderPipeline g_pipeline;
OverlayUI g_overlay;

std::mutex g_hookMutex;
bool g_mhInitialized = false;
bool g_swapChainHooked = false;
bool g_deviceHooked = false;
bool g_contextHooked = false;
bool g_pipelineReady = false;

IDXGISwapChain* g_mainSwapChain = nullptr;
ID3D11Device* g_device = nullptr;
ID3D11DeviceContext* g_context = nullptr;
ID3D11RenderTargetView* g_bbRTV = nullptr;
HWND g_hwnd = nullptr;

uint32_t g_frameNumber = 0;
bool g_injectedThisFrame = false;
std::chrono::steady_clock::time_point g_lastFrameTime;
std::chrono::steady_clock::time_point g_startTime = std::chrono::steady_clock::now();
float g_smoothedFps = 60.0f;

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
using PFN_OMSetRenderTargets = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, ID3D11RenderTargetView* const*, ID3D11DepthStencilView*);
using PFN_DrawIndexed = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, INT);
using PFN_Draw = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT);
using PFN_Map = HRESULT(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT, D3D11_MAP, UINT, D3D11_MAPPED_SUBRESOURCE*);
using PFN_UpdateSubresource = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT, const D3D11_BOX*, const void*, UINT, UINT);
using PFN_UpdateSubresource1 = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext1*, ID3D11Resource*, UINT, const D3D11_BOX*, const void*, UINT, UINT, UINT);
using PFN_DiscardResource = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext1*, ID3D11Resource*);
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
PFN_OMSetRenderTargets oOMSetRenderTargets = nullptr;
PFN_DrawIndexed oDrawIndexed = nullptr;
PFN_Draw oDraw = nullptr;
PFN_Map oMap = nullptr;
PFN_UpdateSubresource oUpdateSubresource = nullptr;
PFN_UpdateSubresource1 oUpdateSubresource1 = nullptr;
PFN_DiscardResource oDiscardResource = nullptr;
PFN_DrawIndexedInstanced oDrawIndexedInstanced = nullptr;
PFN_ClearDepthStencilView oClearDepthStencilView = nullptr;

// Cached currently bound DSV & Main 3D G-Buffer / Tonemap pass state (updated only ~30x/frame in OMSetRenderTargets!)
ID3D11DepthStencilView* g_cachedBoundDSV = nullptr;
bool g_isMainGBufferBound = false;
bool g_isTonemapTargetBound = false;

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
};
ID3D11Buffer* g_stage2CB = nullptr;
bool g_loggedPreAAInject = false;

enum class PSRole : int {
    None = 0,
    MainComposeRainy = 1,
    MainComposeSunny = 2,
    MainFog = 3,
    MainTonemap = 4,
    FoliageWorld = 5,
    AutoTonemap = 6,
    PreAAPrepare = 7,
    P2GbufferMaterial = 8
};
PSRole g_currentPSRole = PSRole::None;

// V19.3 Universal Linear HDR SRV scanner for auto-discovered def.tonemap permutations (e.g. wet-windshield / DOF)
ID3D11ShaderResourceView* FindMainHDRInputSRV(ID3D11DeviceContext* ctx, uint32_t capW, uint32_t capH, UINT& outSlot) {
    outSlot = 0;
    if (!ctx || capW < 1024 || capH < 576) return nullptr;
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
    sc.p5[0] = g_config.s2UseTonyMcMapface ? 1.0f : 0.0f;
    sc.p5[1] = g_config.s3UseUE5Atmo ? 1.0f : 0.0f;
    sc.p5[2] = g_config.s3UseVBGI ? 1.0f : 0.0f;
    sc.p5[3] = 0.0f;
    sc.p6[0] = g_stage3GI.HasCapturedCamPosCB() ? 1.0f : 0.0f;
    sc.p6[1] = (g_config.enableP2GbufferMaterials && g_stage3GI.IsReady()) ? g_stage3GI.GetLiveRainLevel() : 0.0f;
    sc.p6[2] = g_config.enableP2GbufferMaterials ? g_config.p2TruckCoatQuality : 0.0f;
    sc.p6[3] = g_config.enableP2GbufferMaterials ? g_config.p2RoadMicroNormal  : 0.0f;
    const double nowSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_startTime).count();
    sc.p7[0] = g_config.enableP2GbufferMaterials ? g_config.p2FoliageVolume : 0.0f;
    sc.p7[1] = static_cast<float>(std::fmod(nowSec > 0.0 ? nowSec : 0.0, 3600.0));
    sc.p7[2] = (g_config.enableP2GbufferMaterials && g_stage3GI.HasCapturedRainComposeCB()) ? 1.0f : 0.0f;
    sc.p7[3] = g_config.enableP2GbufferMaterials ? g_config.p2WaterGlassQuality : 0.0f;

    D3D11_MAPPED_SUBRESOURCE ms{};
    if (SUCCEEDED(ctx->Map(g_stage2CB, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        std::memcpy(ms.pData, &sc, sizeof(sc));
        ctx->Unmap(g_stage2CB, 0);
    }
}

bool NeedsStage1DepthCapture() {
    if (!g_config.enabled) return false;
    return g_config.enableIBL || g_config.enableGTAO ||
           (g_config.debugView == 1 || g_config.debugView == 2 || g_config.debugView == 3);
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

void RunLightingPipelineOnSwapChain(IDXGISwapChain* sc, float dt) {
    if (!g_pipelineReady || !g_context || !sc) return;
    ID3D11Texture2D* bb = nullptr;
    if (!EnsureBackbufferRTV(sc, &bb) || !bb) return;

    g_inInternalCall = true;
    ID3D11ShaderResourceView* depthSRV = nullptr;
    if (NeedsStage1DepthCapture()) {
        g_depthCap.CaptureBestAtPresent(g_context);
        depthSRV = g_depthCap.HasValidDepth() ? g_depthCap.GetDepthSRV() : nullptr;
    }
    g_pipeline.Execute(g_context, bb, g_bbRTV, depthSRV, g_config, dt);
    g_inInternalCall = false;

    bb->Release();
}

void TrackDrawCall(ID3D11DeviceContext* ctx, uint32_t elemCount) {
    if (g_inInternalCall || ctx != g_context) return;

    const bool capturing = g_tracker.IsCapturingThisFrame();
    const bool needMidInject = (!g_injectedThisFrame && !g_config.injectBeforePSHash.empty());
    const bool needDepth = NeedsStage1DepthCapture();

    // ZERO-COST FAST PATH: When Stage-2 native shaders are running and Stage-1 depth capture isn't needed,
    // return immediately with ZERO D3D11 state queries, ZERO COM RefCounts, and ZERO mutex locks!
    if (!capturing && !needMidInject && !needDepth) return;

    if (needDepth && g_cachedBoundDSV) {
        g_depthCap.OnDrawWithDSV(ctx, g_cachedBoundDSV, elemCount);
    }

    if (capturing || needMidInject) {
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
        } else if (g_tracker.IsP2GbufferMaterialPS(pPixelShader)) {
            g_currentPSRole = PSRole::P2GbufferMaterial;
        } else {
            g_currentPSRole = PSRole::None;
        }
    }
    if (!g_inInternalCall && pPixelShader && g_config.enabled && g_config.enableShaderOverrides) {
        const bool skipP2 = (!g_config.enableP2GbufferMaterials && g_tracker.IsP2GbufferMaterialPS(pPixelShader));
        if (!skipP2) {
            if (ID3D11PixelShader* ov = g_tracker.GetOverridePSFast(pPixelShader)) {
                if (g_stage2CB) {
                    ctx->PSSetConstantBuffers(13, 1, &g_stage2CB);
                }
                if (g_currentPSRole == PSRole::MainComposeRainy) {
                    g_stage3GI.BindWorldCamCBToSlot(ctx, 12);
                } else if (g_currentPSRole == PSRole::P2GbufferMaterial && g_stage3GI.GetLiveRainLevel() > 0.005f) {
                    g_stage3GI.BindComposeCBToSlot(ctx, 11);
                    g_stage3GI.BindWorldCamCBToSlot(ctx, 12);
                }
                oPSSetShader(ctx, ov, ppClassInstances, NumClassInstances);
                return;
            }
        }
    }
    oPSSetShader(ctx, pPixelShader, ppClassInstances, NumClassInstances);
}

void STDMETHODCALLTYPE hkOMSetRenderTargets(ID3D11DeviceContext* ctx, UINT NumViews,
                                            ID3D11RenderTargetView* const* ppRenderTargetViews,
                                            ID3D11DepthStencilView* pDepthStencilView) {
    if (!g_inInternalCall && ctx == g_context) {
        g_cachedBoundDSV = pDepthStencilView;
        if (g_config.enableHardwareDXR && g_dxrEngine.IsHardwareDXRReady()) {
            bool isGBuf = false;
            if (NumViews >= 3 && pDepthStencilView != nullptr && ppRenderTargetViews != nullptr && ppRenderTargetViews[0] != nullptr) {
                ID3D11Resource* r = nullptr;
                ppRenderTargetViews[0]->GetResource(&r);
                if (r) {
                    ID3D11Texture2D* t2 = nullptr;
                    if (SUCCEEDED(r->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t2)) && t2) {
                        D3D11_TEXTURE2D_DESC td{};
                        t2->GetDesc(&td);
                        uint32_t mainW = g_stage3GI.GetFullWidth();
                        uint32_t mainH = g_stage3GI.GetFullHeight();
                        bool sizeMatch = (mainW >= 1024 && mainH >= 576)
                            ? (td.Width == mainW && td.Height == mainH)
                            : (td.Width >= 1024 && td.Height >= 576);
                        isGBuf = (sizeMatch && td.SampleDesc.Count == 1);
                        t2->Release();
                    }
                    r->Release();
                }
            }
            g_isMainGBufferBound = isGBuf;
        } else {
            g_isMainGBufferBound = false;
        }

        // V19.3 Universal def.tonemap Target Detector (catches wet-windshield / DOF / extra ETS2 tonemap permutations!):
        // Runs ONLY in the tiny ~8-call window between G-Buffer capture and Stage-3 execution -> near-zero CPU overhead!
        bool isTonemapRT = false;
        if (g_config.enabled && g_config.enableStage3GI &&
            g_stage3GI.HasCapturedGBuffer() && !g_stage3GI.RanThisFrame() &&
            NumViews == 1 && ppRenderTargetViews && ppRenderTargetViews[0]) {
            ID3D11Resource* r = nullptr;
            ppRenderTargetViews[0]->GetResource(&r);
            if (r) {
                ID3D11Texture2D* t2 = nullptr;
                if (SUCCEEDED(r->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t2)) && t2) {
                    D3D11_TEXTURE2D_DESC td{};
                    t2->GetDesc(&td);
                    const bool isSRGB = (td.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
                                         td.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
                    const bool isSDR  = (td.Format == DXGI_FORMAT_R8G8B8A8_UNORM ||
                                         td.Format == DXGI_FORMAT_B8G8R8A8_UNORM);
                    isTonemapRT = (td.SampleDesc.Count == 1 &&
                                   td.Width  == g_stage3GI.GetCapturedWidth() &&
                                   td.Height == g_stage3GI.GetCapturedHeight() &&
                                   (isSRGB || (isSDR && pDepthStencilView == nullptr)));
                    t2->Release();
                }
                r->Release();
            }
        }
        g_isTonemapTargetBound = isTonemapRT;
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

void STDMETHODCALLTYPE hkDiscardResource(ID3D11DeviceContext1* ctx, ID3D11Resource* pResource) {
    if (!g_inInternalCall && (ID3D11DeviceContext*)ctx == g_context && pResource &&
        g_config.enabled && g_config.enableHardwareDXR && g_dxrEngine.IsHardwareDXRReady()) {
        g_inInternalCall = true;
        g_dxrEngine.OnBeforeMapDiscard(g_context, pResource);
        g_inInternalCall = false;
    }
    oDiscardResource(ctx, pResource);
}

void STDMETHODCALLTYPE hkDrawIndexed(ID3D11DeviceContext* ctx, UINT IndexCount, UINT StartIndexLocation, INT BaseVertexLocation) {
    if (!g_inInternalCall && ctx == g_context && g_config.enabled && g_config.enableStage3GI) {
        const bool isFallbackTonemap = !g_stage3GI.RanThisFrame() &&
                                       ((g_currentPSRole == PSRole::AutoTonemap) ||
                                        (g_currentPSRole != PSRole::MainTonemap && g_isTonemapTargetBound &&
                                         (IndexCount == 3 || IndexCount == 4 || IndexCount == 6) &&
                                         g_stage3GI.HasCapturedGBuffer()));
        if (g_currentPSRole == PSRole::MainComposeRainy || g_currentPSRole == PSRole::MainComposeSunny) {
            g_inInternalCall = true;
            g_stage3GI.CaptureGBufferAtMainCompose(ctx, g_currentPSRole == PSRole::MainComposeSunny);
            g_inInternalCall = false;
        } else if (g_currentPSRole == PSRole::FoliageWorld && !g_stage3GI.HasCapturedCamPosThisFrame()) {
            g_inInternalCall = true;
            g_stage3GI.CaptureWorldCameraAtFoliage(ctx);
            g_inInternalCall = false;
        } else if (g_currentPSRole == PSRole::P2GbufferMaterial && g_config.enableP2GbufferMaterials && g_stage2CB) {
            ctx->PSSetConstantBuffers(13, 1, &g_stage2CB);
            if (g_stage3GI.GetLiveRainLevel() > 0.005f) {
                g_stage3GI.BindComposeCBToSlot(ctx, 11);
                g_stage3GI.BindWorldCamCBToSlot(ctx, 12);
            }
        } else if (g_currentPSRole == PSRole::MainFog) {
            g_inInternalCall = true;
            g_stage3GI.CaptureFrustumAtMainFog(ctx);
            g_inInternalCall = false;
        } else if (g_currentPSRole == PSRole::PreAAPrepare && g_stage3GI.HasCapturedGBuffer() && !g_stage3GI.RanThisFrame()) {
            // V20.1 PRE-AA STAGE-3 INJECTION (BEFORE ETS2 SMAA + NATIVE TAA!):
            // Guarantees 100% sub-pixel jitter alignment with G-Buffer AND lets ETS2 SMAA + 3D Motion-Vector TAA
            // temporally anti-alias ALL foliage, streetlamps, wire fences, GI, shadows & reflections!
            ID3D11ShaderResourceView* origHdr = nullptr;
            ctx->PSGetShaderResources(0, 1, &origHdr);
            if (origHdr) {
                g_inInternalCall = true;
                ID3D11ShaderResourceView* enhanced = g_stage3GI.ExecuteBeforeTonemap(ctx, origHdr, g_config, g_frameNumber, &g_dxrEngine);
                g_inInternalCall = false;
                if (enhanced) {
                    g_stage3GI.MarkRanPreAAThisFrame();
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
                g_inInternalCall = true;
                ID3D11ShaderResourceView* enhanced = g_stage3GI.ExecuteBeforeTonemap(ctx, origHdr, g_config, g_frameNumber, &g_dxrEngine);
                g_inInternalCall = false;

                // V19.7: Bind Official MIT Tony McMapface 48^3 3D LUT at t15 / s15 (avoids collision with t14 g_albedoAO in fafa556a!)
                ID3D11ShaderResourceView* origT15 = nullptr;
                ID3D11SamplerState*       origS15 = nullptr;
                ID3D11ShaderResourceView* tonySRV = isKnownOvTonemap ? g_stage3GI.GetTonyLUTSRV() : nullptr;
                ID3D11SamplerState*       tonySmp = isKnownOvTonemap ? g_stage3GI.GetLinearClampSampler() : nullptr;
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
    } else if (!g_inInternalCall && ctx == g_context && g_currentPSRole == PSRole::MainTonemap && g_config.enabled) {
        // Also bind Tony McMapface 3D LUT when Stage-2 is enabled while Stage-3 is toggled off!
        ID3D11ShaderResourceView* tonySRV = g_stage3GI.GetTonyLUTSRV();
        ID3D11SamplerState*       tonySmp = g_stage3GI.GetLinearClampSampler();
        if (tonySRV && tonySmp) {
            ID3D11ShaderResourceView* origT15 = nullptr;
            ID3D11SamplerState*       origS15 = nullptr;
            ctx->PSGetShaderResources(15, 1, &origT15);
            ctx->PSGetSamplers(15, 1, &origS15);
            ctx->PSSetShaderResources(15, 1, &tonySRV);
            ctx->PSSetSamplers(15, 1, &tonySmp);
            TrackDrawCall(ctx, IndexCount);
            oDrawIndexed(ctx, IndexCount, StartIndexLocation, BaseVertexLocation);
            ctx->PSSetShaderResources(15, 1, &origT15);
            ctx->PSSetSamplers(15, 1, &origS15);
            if (origT15) origT15->Release();
            if (origS15) origS15->Release();
            return;
        }
    }
    if (!g_inInternalCall && ctx == g_context) {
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
    if (!g_inInternalCall && ctx == g_context && g_config.enabled && g_config.enableStage3GI) {
        const bool isFallbackTonemap = !g_stage3GI.RanThisFrame() &&
                                       ((g_currentPSRole == PSRole::AutoTonemap) ||
                                        (g_currentPSRole != PSRole::MainTonemap && g_isTonemapTargetBound &&
                                         (VertexCount == 3 || VertexCount == 4 || VertexCount == 6) &&
                                         g_stage3GI.HasCapturedGBuffer()));
        if (g_currentPSRole == PSRole::MainComposeRainy || g_currentPSRole == PSRole::MainComposeSunny) {
            g_inInternalCall = true;
            g_stage3GI.CaptureGBufferAtMainCompose(ctx, g_currentPSRole == PSRole::MainComposeSunny);
            g_inInternalCall = false;
        } else if (g_currentPSRole == PSRole::FoliageWorld && !g_stage3GI.HasCapturedCamPosThisFrame()) {
            g_inInternalCall = true;
            g_stage3GI.CaptureWorldCameraAtFoliage(ctx);
            g_inInternalCall = false;
        } else if (g_currentPSRole == PSRole::P2GbufferMaterial && g_config.enableP2GbufferMaterials && g_stage2CB) {
            ctx->PSSetConstantBuffers(13, 1, &g_stage2CB);
            if (g_stage3GI.GetLiveRainLevel() > 0.005f) {
                g_stage3GI.BindComposeCBToSlot(ctx, 11);
                g_stage3GI.BindWorldCamCBToSlot(ctx, 12);
            }
        } else if (g_currentPSRole == PSRole::MainFog) {
            g_inInternalCall = true;
            g_stage3GI.CaptureFrustumAtMainFog(ctx);
            g_inInternalCall = false;
        } else if (g_currentPSRole == PSRole::PreAAPrepare && g_stage3GI.HasCapturedGBuffer() && !g_stage3GI.RanThisFrame()) {
            // V20.1 PRE-AA STAGE-3 INJECTION (BEFORE ETS2 SMAA + NATIVE TAA!):
            // Guarantees 100% sub-pixel jitter alignment with G-Buffer AND lets ETS2 SMAA + 3D Motion-Vector TAA
            // temporally anti-alias ALL foliage, streetlamps, wire fences, GI, shadows & reflections!
            ID3D11ShaderResourceView* origHdr = nullptr;
            ctx->PSGetShaderResources(0, 1, &origHdr);
            if (origHdr) {
                g_inInternalCall = true;
                ID3D11ShaderResourceView* enhanced = g_stage3GI.ExecuteBeforeTonemap(ctx, origHdr, g_config, g_frameNumber, &g_dxrEngine);
                g_inInternalCall = false;
                if (enhanced) {
                    g_stage3GI.MarkRanPreAAThisFrame();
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
                g_inInternalCall = true;
                ID3D11ShaderResourceView* enhanced = g_stage3GI.ExecuteBeforeTonemap(ctx, origHdr, g_config, g_frameNumber, &g_dxrEngine);
                g_inInternalCall = false;

                ID3D11ShaderResourceView* origT15 = nullptr;
                ID3D11SamplerState*       origS15 = nullptr;
                ID3D11ShaderResourceView* tonySRV = isKnownOvTonemap ? g_stage3GI.GetTonyLUTSRV() : nullptr;
                ID3D11SamplerState*       tonySmp = isKnownOvTonemap ? g_stage3GI.GetLinearClampSampler() : nullptr;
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
    } else if (!g_inInternalCall && ctx == g_context && g_currentPSRole == PSRole::MainTonemap && g_config.enabled) {
        ID3D11ShaderResourceView* tonySRV = g_stage3GI.GetTonyLUTSRV();
        ID3D11SamplerState*       tonySmp = g_stage3GI.GetLinearClampSampler();
        if (tonySRV && tonySmp) {
            ID3D11ShaderResourceView* origT15 = nullptr;
            ID3D11SamplerState*       origS15 = nullptr;
            ctx->PSGetShaderResources(15, 1, &origT15);
            ctx->PSGetSamplers(15, 1, &origS15);
            ctx->PSSetShaderResources(15, 1, &tonySRV);
            ctx->PSSetSamplers(15, 1, &tonySmp);
            TrackDrawCall(ctx, VertexCount);
            oDraw(ctx, VertexCount, StartVertexLocation);
            ctx->PSSetShaderResources(15, 1, &origT15);
            ctx->PSSetSamplers(15, 1, &origS15);
            if (origT15) origT15->Release();
            if (origS15) origS15->Release();
            return;
        }
    }
    TrackDrawCall(ctx, VertexCount);
    oDraw(ctx, VertexCount, StartVertexLocation);
}

void STDMETHODCALLTYPE hkDrawIndexedInstanced(ID3D11DeviceContext* ctx, UINT IndexCountPerInstance, UINT InstanceCount,
                                              UINT StartIndexLocation, INT BaseVertexLocation, UINT StartInstanceLocation) {
    if (!g_inInternalCall && ctx == g_context && g_config.enabled) {
        if (g_config.enableStage3GI && g_currentPSRole == PSRole::FoliageWorld && !g_stage3GI.HasCapturedCamPosThisFrame()) {
            g_inInternalCall = true;
            g_stage3GI.CaptureWorldCameraAtFoliage(ctx);
            g_inInternalCall = false;
        } else if (g_currentPSRole == PSRole::P2GbufferMaterial && g_config.enableP2GbufferMaterials && g_stage2CB) {
            ctx->PSSetConstantBuffers(13, 1, &g_stage2CB);
            if (g_stage3GI.GetLiveRainLevel() > 0.005f) {
                g_stage3GI.BindComposeCBToSlot(ctx, 11);
                g_stage3GI.BindWorldCamCBToSlot(ctx, 12);
            }
        }
    }
    if (!g_inInternalCall && ctx == g_context && g_dxrEngine.IsDumpingThisFrame()) {
        g_inInternalCall = true;
        g_dxrEngine.InspectDrawForDump(ctx, g_tracker, IndexCountPerInstance, InstanceCount, StartIndexLocation, BaseVertexLocation);
        g_inInternalCall = false;
    }
    TrackDrawCall(ctx, IndexCountPerInstance * InstanceCount);
    oDrawIndexedInstanced(ctx, IndexCountPerInstance, InstanceCount, StartIndexLocation, BaseVertexLocation, StartInstanceLocation);
}

void STDMETHODCALLTYPE hkClearDepthStencilView(ID3D11DeviceContext* ctx, ID3D11DepthStencilView* pDSV,
                                               UINT ClearFlags, FLOAT Depth, UINT8 Stencil) {
    if (!g_inInternalCall && ctx == g_context && pDSV && NeedsStage1DepthCapture()) {
        g_inInternalCall = true;
        g_depthCap.OnBeforeClearDSV(ctx, pDSV, ClearFlags);
        g_inInternalCall = false;
    }
    oClearDepthStencilView(ctx, pDSV, ClearFlags, Depth, Stencil);
}

// -----------------------------------------------------------------------------
// Hooked SwapChain Present & ResizeBuffers
// -----------------------------------------------------------------------------
void InitGraphicsForSwapChain(IDXGISwapChain* sc) {
    if (g_pipelineReady || !sc) return;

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

    DXGI_SWAP_CHAIN_DESC desc{};
    sc->GetDesc(&desc);
    g_hwnd = desc.OutputWindow;

    g_inInternalCall = true;
    g_depthCap.Init(g_device);
    g_depthCap.OnResize(desc.BufferDesc.Width, desc.BufferDesc.Height);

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
    if (g_config.enableHardwareDXR) {
        g_dxrEngine.Init(g_device, g_context, g_dllDir);
    } else {
        Logger::Info("V14 Pure DX11 Temporal Path Tracing (ReSTIR SSPT + SVGF) mode active — D3D12 interop skipped for maximum stability & FPS.");
    }
    if (g_hwnd) {
        g_overlay.Init(g_hwnd, g_device, g_context, g_dllDir);
    }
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
        void* pDrawIdx = GetVTableEntry(g_context, 12);
        void* pDraw = GetVTableEntry(g_context, 13);
        void* pDrawIdxInst = GetVTableEntry(g_context, 20);
        void* pOMSetRT = GetVTableEntry(g_context, 33);
        void* pClearDSV = GetVTableEntry(g_context, 53);
        if (pPSSet && MH_CreateHook(pPSSet, (void*)&hkPSSetShader, (void**)&oPSSetShader) == MH_OK) MH_EnableHook(pPSSet);
        if (pDrawIdx && MH_CreateHook(pDrawIdx, (void*)&hkDrawIndexed, (void**)&oDrawIndexed) == MH_OK) MH_EnableHook(pDrawIdx);
        if (pDraw && MH_CreateHook(pDraw, (void*)&hkDraw, (void**)&oDraw) == MH_OK) MH_EnableHook(pDraw);
        if (pOMSetRT && MH_CreateHook(pOMSetRT, (void*)&hkOMSetRenderTargets, (void**)&oOMSetRenderTargets) == MH_OK) MH_EnableHook(pOMSetRT);
        if (pClearDSV && MH_CreateHook(pClearDSV, (void*)&hkClearDepthStencilView, (void**)&oClearDepthStencilView) == MH_OK) MH_EnableHook(pClearDSV);

        // Only hook Map/UpdateSubresource/UpdateSubresource1/Discard/DrawIndexedInstanced if legacy Hardware DXR is explicitly enabled!
        if (g_config.enableHardwareDXR) {
            void* pMap = GetVTableEntry(g_context, 14);
            void* pUpdateSub = GetVTableEntry(g_context, 48);
            if (pMap && MH_CreateHook(pMap, (void*)&hkMap, (void**)&oMap) == MH_OK) MH_EnableHook(pMap);
            if (pDrawIdxInst && MH_CreateHook(pDrawIdxInst, (void*)&hkDrawIndexedInstanced, (void**)&oDrawIndexedInstanced) == MH_OK) MH_EnableHook(pDrawIdxInst);
            if (pUpdateSub && MH_CreateHook(pUpdateSub, (void*)&hkUpdateSubresource, (void**)&oUpdateSubresource) == MH_OK) MH_EnableHook(pUpdateSub);

            ID3D11DeviceContext1* ctx1 = nullptr;
            if (SUCCEEDED(g_context->QueryInterface(__uuidof(ID3D11DeviceContext1), (void**)&ctx1)) && ctx1) {
                void* pUpdateSub1 = GetVTableEntry(ctx1, 116);
                void* pDiscardRes = GetVTableEntry(ctx1, 117);
                if (pUpdateSub1 && MH_CreateHook(pUpdateSub1, (void*)&hkUpdateSubresource1, (void**)&oUpdateSubresource1) == MH_OK) MH_EnableHook(pUpdateSub1);
                if (pDiscardRes && MH_CreateHook(pDiscardRes, (void*)&hkDiscardResource, (void**)&oDiscardResource) == MH_OK) MH_EnableHook(pDiscardRes);
                ctx1->Release();
            }
            Logger::Info("Hooked ID3D11DeviceContext1 with legacy Hardware DXR hooks.");
        } else {
            Logger::Info("Hooked ID3D11DeviceContext minimal Pure-DX11 path (PSSetShader/Draw/OMSetRT/ClearDSV only — ZERO CB hook overhead!).");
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
            g_smoothedFps = g_smoothedFps * 0.9f + (1.0f / dt) * 0.1f;
        }

        // Hotkey F8: Phase-1 DXR 1-frame 3D G-Buffer geometry + Vertex Shader + Matrix dumper!
        static bool f8DownPrev = false;
        bool f8Down = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
        if (f8Down && !f8DownPrev) {
            g_dxrEngine.RequestGeometryDump();
        }
        f8DownPrev = f8Down;

        // Hotkey F9: live reload BOTH post-pipeline shaders AND native ETS2 overrides/*.hlsl!
        static bool f9DownPrev = false;
        bool f9Down = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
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
        bool f10Down = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
        if (f10Down && !f10DownPrev) {
            g_config.enabled = !g_config.enabled;
        }
        f10DownPrev = f10Down;

        // Run main lighting pipeline if not already injected mid-frame
        if (!g_injectedThisFrame) {
            RunLightingPipelineOnSwapChain(sc, dt);
        }

        // Render ImGui overlay on top of final backbuffer
        if (g_overlay.IsVisible() && EnsureBackbufferRTV(sc, nullptr)) {
            g_inInternalCall = true;
            g_overlay.Render(g_device, g_context, g_bbRTV, g_config, g_tracker, g_depthCap, g_stage3GI, g_dxrEngine, g_pipeline, g_smoothedFps);
            g_inInternalCall = false;
        }

        // Advance frame trackers & push latest Home menu sliders to Stage-2/3 native shaders (b13) for next frame!
        g_inInternalCall = true;
        if (g_config.enableHardwareDXR) {
            g_dxrEngine.EndFrame();
        }
        UpdateStage2ConstantBuffer(g_context);
        g_stage3GI.EndFrameReleaseRefs();
        g_isTonemapTargetBound = false;
        g_frameNumber++;
        if (g_config.enableHardwareDXR) {
            g_dxrEngine.BeginFrame(g_frameNumber);
        }
        g_inInternalCall = false;

        g_injectedThisFrame = false;
        g_depthCap.BeginFrame(g_config.depthPassOverride);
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
        ReleaseBackbufferRTV();
        g_inInternalCall = false;
    }

    HRESULT hr = oResizeBuffers(sc, BufferCount, Width, Height, NewFormat, SwapChainFlags);

    if (SUCCEEDED(hr) && sc == g_mainSwapChain && g_pipelineReady) {
        DXGI_SWAP_CHAIN_DESC desc{};
        sc->GetDesc(&desc);
        g_inInternalCall = true;
        g_depthCap.OnResize(desc.BufferDesc.Width, desc.BufferDesc.Height);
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
    if (g_mhInitialized) {
        MH_DisableHook(MH_ALL_HOOKS);
        MH_Uninitialize();
        g_mhInitialized = false;
    }
    g_overlay.Shutdown();
    ReleaseBackbufferRTV();
    if (g_stage2CB) { g_stage2CB->Release(); g_stage2CB = nullptr; }
    g_dxrEngine.Shutdown();
    g_stage3GI.Shutdown();
    g_pipeline.Shutdown();
    g_depthCap.Shutdown();
    g_tracker.Shutdown();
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
