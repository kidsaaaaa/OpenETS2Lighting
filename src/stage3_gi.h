#pragma once
#include "config.h"
#include <d3d11.h>
#include <d3d11_1.h>
#include <string>
#include <cstdint>

namespace ol {

class DxrEngine;

// V14 Pure DX11 Temporal Path Tracing Engine (Hi-Z + Multi-Bounce ReSTIR SSPT + SVGF Spatiotemporal Denoising)
// Hooks directly inside ETS2 1.62's deferred Linear HDR pipeline (100% native DX11, zero D3D12 interop!):
//   1. CaptureGBufferAtMainCompose() / CaptureFrustumAtMainFog() record live G-Buffer SRVs + cb0
//   2. ExecuteBeforeTonemap() runs:
//      Pass 0: Exterior-only camera-invariant 8x1 luminance & sun/camera metadata (double-buffered for reprojection)
//      Pass 1: HDR radiance pyramid + Half-Res Depth/Norm + Albedo/Spec + 3-Level Conservative Hi-Z Depth Pyramid
//      Pass 2: 16-Step Multi-Scale Soft-Penumbra Sun Shadows
//      Pass 3: Hi-Z Multi-Bounce ReSTIR SSPT Path Tracer (feeds prev converged SVGF GI back into ray hits!)
//      Pass 4: ReSTIR 4-Neighbor Spatial Reuse + SVGF Rotation-Reprojected Temporal Accumulation & AABB Anti-Ghosting
//      Pass 5: 3-Level SVGF Variance-Guided Edge-Stopping A-Trous Wavelet Filter (step = 1, 2, 4)
//      Pass 6: Hi-Z 2-Ray GGX Stochastic Reflections + SVGF Temporal Accumulation + Bilateral Polish
//      Pass 7: 1/4-Res Real-Time Volumetric Crepuscular God-Rays
//      Pass 8: Full-Res Exposure-Invariant Linear HDR Composite -> ETS2 def.tonemap!
class Stage3GI {
public:
    enum class ComposeMode : int {
        PlanarRain    = 0, // 24f840f1: cb0[10].z=rain, cb0[4..6]=ViewToWorld, t1=envCube
        Sunny         = 1, // 6c5eb047: dry/sunny or 1st-person dry cabin; frustum comes from 99d7c8e7 (cbLayout=1)
        NonPlanarRain = 2  // 747b5579: cb0[8].z=rain, cb0[4..6]=ViewToWorld, t1=envCube (low reflection setting!)
    };

    bool Init(ID3D11Device* device, const std::wstring& dllDir);
    void Shutdown();
    bool ReloadShaders();
    void ResetHistory();

    // Called during 24f840f1 (planar rain), 747b5579 (non-planar rain), OR 6c5eb047 (sunny/cabin) deferred compose draw
    void CaptureGBufferAtMainCompose(ID3D11DeviceContext* ctx, ComposeMode mode);
    void CaptureGBufferAtMainCompose(ID3D11DeviceContext* ctx, bool isSunnyDryVariant) {
        CaptureGBufferAtMainCompose(ctx, isSunnyDryVariant ? ComposeMode::Sunny : ComposeMode::PlanarRain);
    }

    // Called during 99d7c8e7 (fullscreen distance fog) draw: captures t12 normDepth + exact frustum cb0 on sunny days!
    void CaptureFrustumAtMainFog(ID3D11DeviceContext* ctx);

    // Called during 1d656a5d / a761133a (foliage/retroreflective compose): captures exact 3D camWorldPos into dedicated b3/b12 CB!
    void CaptureWorldCameraAtFoliage(ID3D11DeviceContext* ctx);
    // V21.2: Captures current-frame full-res road/terrain VS CB0 (WorldToView 3x3 R) once per frame for sunny 6-DOF SVGF!
    void CaptureRoadViewMatrixOnce(ID3D11DeviceContext* ctx, uint32_t elemCount);
    bool HasCapturedWorldCamThisFrame() const { return m_worldCapturedThisFrame; }
    bool HasCapturedCamPosCB() const { return m_hasCapturedCamPosCB && m_capturedCamPosCB != nullptr; }
    bool HasFreshCamPosCB() const { return HasCapturedCamPosCB() && m_camPosAgeFrames <= 1u; }
    bool HasCapturedCamPosThisFrame() const { return m_camPosCapturedThisFrame; }
    bool HasCapturedRoadViewThisFrame() const { return m_roadViewCapturedThisFrame; }
    bool HasCapturedRainComposeCB() const { return m_hasRainComposeCB && m_capturedComposeCB != nullptr; }
    void BindWorldCamCBToSlot(ID3D11DeviceContext* ctx, UINT slot) const;

    // Called right before 79a2a2f2 (def.tonemap) draw: returns enhanced HDR SRV to bind to t0 (or nullptr on skip)
    // V22.5: Optional displayW/displayH normalize >100% supersampling (e.g. 3840x2880 -> 2560x1440) to exact square-pixel Stage-3 targets!
    ID3D11ShaderResourceView* ExecuteBeforeTonemap(ID3D11DeviceContext* ctx,
                                                   ID3D11ShaderResourceView* origHdrSRV,
                                                   const LightingConfig& cfg,
                                                   uint32_t frameIndex,
                                                   DxrEngine* dxr = nullptr,
                                                   uint32_t displayW = 0,
                                                   uint32_t displayH = 0);

    // Releases frame-held G-Buffer SRV references safely at Present
    void EndFrameReleaseRefs();

    bool IsReady() const { return m_initialized && m_shadersOK; }
    bool RanThisFrame() const { return m_ranThisFrame; }
    bool RanPreAAThisFrame() const { return m_ranPreAAThisFrame; }
    bool RanPreAAPrevFrame() const { return m_ranPreAAPrevFrame; }
    void MarkRanPreAAThisFrame() { m_ranPreAAThisFrame = true; }
    void SetExternalJitterActive(bool active) { m_externalJitterActive = active; }
    bool IsExternalJitterActive() const { return m_externalJitterActive; }
    void SetSubpixelJitter(float curX, float curY, float prevX, float prevY) {
        m_curJitX = curX; m_curJitY = curY; m_prevJitX = prevX; m_prevJitY = prevY;
    }
    bool HasCapturedGBuffer() const { return m_hasCapturedGBuffer; }
    ID3D11ShaderResourceView* GetCapturedNormDepthSRV() const { return m_capNormDepth; }
    ID3D11ShaderResourceView* GetCapturedPackedMetaSRV() const { return m_capPackedMeta; }
    ID3D11ShaderResourceView* GetCurrentMetaSRV() const {
        if (!m_hasHistory) return nullptr;
        return m_histMeta[m_histIndex ^ 1u].srv;
    }
    ID3D11ShaderResourceView* GetPrevMetaSRV() const {
        if (!m_hasHistory || !m_hasPrevMetaFrame) return nullptr;
        return m_histMeta[m_histIndex].srv;
    }
    bool HasValidPrevMeta() const {
        return m_hasHistory && m_hasPrevMetaFrame && m_ranThisFrame;
    }
    uint32_t GetCapturedWidth() const { return m_capW; }
    uint32_t GetCapturedHeight() const { return m_capH; }
    uint32_t GetFullWidth() const { return m_fullW; }
    uint32_t GetFullHeight() const { return m_fullH; }
    uint32_t GetHalfWidth() const { return m_halfW; }
    uint32_t GetHalfHeight() const { return m_halfH; }
    bool  HasLiveSun() const { return m_liveHasSun; }
    bool  IsFrustumValid() const { return m_liveFrustumOK; }
    float GetLiveAvgLum() const { return m_liveAvgLum; }
    float GetLiveSunElevDeg() const { return m_liveSunElevDeg; }
    float GetLiveSunForward() const { return m_liveSunForward; }
    float GetLiveRainLevel() const { return m_liveRainLevel; }
    float GetLiveWetDeposit() const { return m_liveWetDeposit; }
    float GetLiveDaylight() const { return m_liveDaylight; }
    float GetLiveCabinRatio() const { return m_liveCabinRatio; }
    float GetLiveSunFraction() const { return m_liveSunFraction; }
    // V24.2: Instant weather/moisture/IBL convergence helper for automated all-weather benchmark capture
    void SnapLiveStateForCapture() {
        m_liveWetDeposit = m_liveRainLevel;
        auto smooth01 = [](float e0, float e1, float x) {
            float t = (x - e0) / (e1 - e0);
            if (t < 0.0f) t = 0.0f;
            if (t > 1.0f) t = 1.0f;
            return t * t * (3.0f - 2.0f * t);
        };
        float lumDay = smooth01(0.025f, 0.24f, m_liveAvgLum);
        float sunDay = m_liveHasSun ? smooth01(-4.0f, 8.0f, m_liveSunElevDeg) : 0.0f;
        m_liveDaylight = (lumDay > sunDay * 0.90f * smooth01(0.003f, 0.015f, m_liveAvgLum))
                       ? lumDay : (sunDay * 0.90f * smooth01(0.003f, 0.015f, m_liveAvgLum));
        m_pbrIblValid  = false; // Force immediate Split-Sum PBR IBL refresh on new skybox!
        m_ue5LiveValid = false; // Force immediate UE5 SkyView + 3D AerialVolume refresh!
    }
    bool  HasCapturedLightDiffThisFrame() const { return m_hasCapLightDiffThisFrame; }
    ID3D11ShaderResourceView* GetTonyLUTSRV() const { return m_tonyLUTSRV; }
    ID3D11SamplerState*       GetLinearClampSampler() const { return m_linClamp; }
    bool IsV19UE5Ready() const { return m_ue5ShadersOK && m_ue5AerialVolume.srv != nullptr; }
    bool IsV19VBGIReady() const { return m_vbgiShadersOK && m_bentNormal.srv != nullptr; }
    bool IsV19TonyReady() const { return m_tonyLUTSRV != nullptr; }
    bool IsV24PbrIblReady() const { return m_pbrShadersOK && m_pbrIblValid && m_pbrPrefilterCube.srv != nullptr && m_pbrBrdfLUT.srv != nullptr; }

    // Diagnostic SRV accessors for automated GPU verification harness
    ID3D11Texture2D* GetEnhancedHDRTex() const { return m_hdrEnhanced.tex; }
    ID3D11Texture2D* GetDenoisedGITex()  const { return m_ssgiDenoised.tex; }
    ID3D11Texture2D* GetSSRReflTex()     const { return m_ssrDenoised.tex; }
    ID3D11Texture2D* GetContactShadowTex() const { return m_contactShadow.tex; }
    ID3D11Texture2D* GetBentNormalTex()  const { return m_bentNormal.tex; }
    ID3D11Texture2D* GetUE5SkyViewTex()  const { return m_ue5SkyView.tex; }
    ID3D11Texture3D* GetUE5AerialTex()   const { return m_ue5AerialVolume.tex; }
    ID3D11Texture2D* GetPbrPrefilterCubeTex() const { return m_pbrPrefilterCube.tex; }
    ID3D11Texture2D* GetPbrBrdfLutTex() const { return m_pbrBrdfLUT.tex; }
    ID3D11Texture2D* GetCurrentMomentsTex() const {
        uint32_t lastWritten = m_hasHistory ? (m_histIndex ^ 1u) : 0u;
        return m_histMoments[lastWritten].tex;
    }
    ID3D11Texture2D* GetCurrentMetaTex() const {
        uint32_t lastWritten = m_hasHistory ? (m_histIndex ^ 1u) : 0u;
        return m_histMeta[lastWritten].tex;
    }

private:
    struct RT {
        ID3D11Texture2D* tex = nullptr;
        ID3D11RenderTargetView* rtv = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
        ID3D11UnorderedAccessView* uav = nullptr;
        uint32_t w = 0, h = 0;
        bool Create(ID3D11Device* dev, uint32_t width, uint32_t height, DXGI_FORMAT fmt, bool withUAV = false);
        void Release();
    };
    struct Vol3D {
        ID3D11Texture3D* tex = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
        ID3D11UnorderedAccessView* uav = nullptr;
        uint32_t w = 0, h = 0, d = 0;
        bool Create(ID3D11Device* dev, uint32_t width, uint32_t height, uint32_t depth, DXGI_FORMAT fmt);
        void Release();
    };
    struct CubeRT {
        static constexpr uint32_t kMaxMips = 5;
        ID3D11Texture2D* tex = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
        ID3D11UnorderedAccessView* mipUAV[kMaxMips] = {};
        uint32_t dim = 0;
        uint32_t mips = 0;
        bool Create(ID3D11Device* dev, uint32_t faceDim, uint32_t mipLevels, DXGI_FORMAT fmt);
        void Release();
    };

    bool CompilePS(const std::wstring& diskPath, const char* entry, ID3D11PixelShader** outPS);
    bool CompileCS(const std::wstring& diskPath, const char* embeddedSrc, const char* dbgName,
                   const char* entry, ID3D11ComputeShader** outCS);
    bool InitTonyMcMapfaceLUT();
    bool EnsureUE5StaticLUTs(ID3D11DeviceContext* ctx);
    bool EnsurePbrIblResources(ID3D11DeviceContext* ctx);
    bool EnsureCapturedCB(UINT byteWidth);
    bool EnsureCachedFogCB(UINT byteWidth);
    bool EnsureCapturedWorldCB(UINT byteWidth);
    bool EnsureCapturedCamPosCB(UINT byteWidth);
    bool EnsureCapturedRoadViewCB(UINT byteWidth);
    bool EnsureLightDiffCopy(uint32_t width, uint32_t height, DXGI_FORMAT srcFmt);
    bool EnsureMetaTargets();
    bool EnsureTargets(uint32_t fullW, uint32_t fullH, int perfTier, uint32_t displayW = 0, uint32_t displayH = 0);
    void ReleaseTargets();

    ID3D11Device* m_device = nullptr;
    mutable ID3D11DeviceContext1* m_cachedCtx1 = nullptr;
    mutable ID3D11DeviceContext*  m_cachedCtxOwner = nullptr;
    ID3D11DeviceContext1* GetCachedContext1(ID3D11DeviceContext* ctx) const;
    std::wstring m_shaderDir;
    std::wstring m_cacheDir;
    bool m_initialized = false;
    bool m_shadersOK = false;

    // Shaders
    ID3D11VertexShader* m_vsFullscreen = nullptr;
    ID3D11PixelShader*  m_psComputeAvgLum = nullptr;
    ID3D11PixelShader*  m_psDownsampleHDR = nullptr;
    ID3D11PixelShader*  m_psDownsampleDepthNorm = nullptr;
    ID3D11PixelShader*  m_psDownsampleAlbSpec = nullptr;
    ID3D11PixelShader*  m_psBuildHiZ = nullptr;
    ID3D11PixelShader*  m_psSoftShadows = nullptr;
    ID3D11PixelShader*  m_psReSTIRTrace = nullptr;
    ID3D11PixelShader*  m_psReSTIRTemporal = nullptr;
    ID3D11PixelShader*  m_psSVGFATrous = nullptr;
    ID3D11PixelShader*  m_psSSPTRefl = nullptr;
    ID3D11PixelShader*  m_psSVGFReflTemporal = nullptr;
    ID3D11PixelShader*  m_psDenoiseH = nullptr;
    ID3D11PixelShader*  m_psDenoiseV = nullptr;
    ID3D11PixelShader*  m_psSunShafts = nullptr;
    ID3D11PixelShader*  m_psBlurShaftsH = nullptr;
    ID3D11PixelShader*  m_psBlurShaftsV = nullptr;
    ID3D11PixelShader*  m_psCompositeHDR = nullptr;

    // V19/V24 Pure DX11 Compute Shaders (UE5 Hillaire 4-LUT + Intel XeGTAO/VBGI + Split-Sum PBR IBL)
    ID3D11ComputeShader* m_csUE5Transmittance = nullptr;
    ID3D11ComputeShader* m_csUE5MultiScatter  = nullptr;
    ID3D11ComputeShader* m_csUE5SkyView       = nullptr;
    ID3D11ComputeShader* m_csUE5AerialVolume  = nullptr;
    ID3D11ComputeShader* m_csVBGIMain         = nullptr;
    ID3D11ComputeShader* m_csVBGIBentDenoise  = nullptr;
    ID3D11ComputeShader* m_csPbrBrdfLUT       = nullptr;
    ID3D11ComputeShader* m_csPbrPrefilter     = nullptr;
    ID3D11ComputeShader* m_csPbrIrradiance    = nullptr;
    bool                 m_ue5ShadersOK       = false;
    bool                 m_vbgiShadersOK      = false;
    bool                 m_pbrShadersOK       = false;
    bool                 m_ue5StaticReady     = false;
    bool                 m_pbrBrdfReady       = false;
    bool                 m_pbrIblValid        = false;
    void*                m_lastIblCubePtr     = nullptr;
    uint32_t             m_lastIblUpdateFrame = 0;

    // V19/V24 Constant Buffers & 3D Textures
    ID3D11Buffer*             m_ue5AtmoCB   = nullptr;
    ID3D11Buffer*             m_vbgiCB      = nullptr;
    ID3D11Buffer*             m_pbrIblCB    = nullptr;
    ID3D11Texture3D*          m_tonyLUTTex  = nullptr;
    ID3D11ShaderResourceView* m_tonyLUTSRV  = nullptr;
    ID3D11Texture3D*          m_dummy3DTex  = nullptr;
    ID3D11ShaderResourceView* m_dummy3DSRV  = nullptr;

    // States & Buffers
    ID3D11SamplerState*      m_linClamp = nullptr;
    ID3D11SamplerState*      m_ptClamp = nullptr;
    ID3D11RasterizerState*   m_rsNoCull = nullptr;
    ID3D11DepthStencilState* m_dsDisable = nullptr;
    ID3D11BlendState*        m_bsOpaque = nullptr;
    ID3D11Buffer*            m_stage3CB = nullptr;
    ID3D11Buffer*            m_capturedComposeCB = nullptr;
    UINT                     m_capturedCBSize = 0;
    UINT                     m_capturedCBFirstConst = 0;
    UINT                     m_capturedCBNumConsts = 4096;
    bool                     m_supportsPartialCBCopy = false;
    bool                     m_loggedCBInfo = false;
    ID3D11Buffer*            m_capturedWorldCB = nullptr;
    ID3D11Buffer*            m_dummyWorldCB = nullptr;
    UINT                     m_worldCBSize = 0;
    UINT                     m_worldCBFirstConst = 0;
    UINT                     m_worldCBNumConsts = 4096;
    bool                     m_hasCapturedWorldCB = false;
    bool                     m_worldCapturedThisFrame = false;
    bool                     m_loggedWorldCBInfo = false;
    // V20.0 Dedicated Earth-Locked World Camera CB0 (from 1d656a5d / a761133a: cb0[0]=camWorldPos, cb0[1]=worldSunDir)
    ID3D11Buffer*            m_capturedCamPosCB = nullptr;
    ID3D11Buffer*            m_dummyCamPosCB = nullptr;
    UINT                     m_camPosCBSize = 0;
    UINT                     m_camPosCBFirstConst = 0;
    UINT                     m_camPosCBNumConsts = 4096;
    bool                     m_hasCapturedCamPosCB = false;
    bool                     m_camPosCapturedThisFrame = false;
    uint32_t                 m_camPosAgeFrames = 999u;
    uint64_t                 m_camPosCapArea = 0;
    bool                     m_loggedCamPosCBInfo = false;
    // V21.2 Sunny-Day Full-Res Road VS CB0 Capture (exact current-frame WorldToView 3x3 for 6-DOF SVGF!)
    ID3D11Buffer*            m_capturedRoadViewCB = nullptr;
    UINT                     m_roadViewCBSize = 0;
    UINT                     m_roadViewCBFirstConst = 0;
    UINT                     m_roadViewCBNumConsts = 4096;
    bool                     m_hasCapturedRoadViewCB = false;
    bool                     m_roadViewCapturedThisFrame = false;
    uint64_t                 m_roadViewCapArea = 0;
    bool                     m_loggedRoadViewCBInfo = false;
    uint64_t                 m_initTickMs = 0;
    ID3D11Texture2D*         m_dummyTex = nullptr;
    ID3D11ShaderResourceView* m_dummySRV = nullptr;
    ID3D11Texture2D*         m_dummyAlphaOneTex = nullptr;
    ID3D11ShaderResourceView* m_dummyAlphaOneSRV = nullptr;
    ID3D11Texture2D*         m_dummyCubeTex = nullptr;
    ID3D11ShaderResourceView* m_dummyCubeSRV = nullptr;
    ID3D11Texture2D*         m_dummyUintTex = nullptr;
    ID3D11ShaderResourceView* m_dummyUintSRV = nullptr;

    // Frame-captured live ETS2 G-Buffer SRVs
    ID3D11ShaderResourceView* m_capEnvCube    = nullptr; // t1
    ID3D11ShaderResourceView* m_capNormDepth  = nullptr; // t12
    ID3D11ShaderResourceView* m_capSpecGloss  = nullptr; // t13
    ID3D11ShaderResourceView* m_capAlbedoAO   = nullptr; // t14
    ID3D11ShaderResourceView* m_capPackedMeta = nullptr; // t15
    // V23.0 Safe GPU-to-GPU snapshot of ETS2 real CSM g_lightDiff (t10 at compose -> t15 in Stage-3 composite!)
    ID3D11Texture2D*          m_capLightDiffTex  = nullptr;
    ID3D11ShaderResourceView* m_capLightDiffSRV  = nullptr;
    uint32_t                  m_capLightDiffW    = 0;
    uint32_t                  m_capLightDiffH    = 0;
    DXGI_FORMAT               m_capLightDiffFmt  = DXGI_FORMAT_UNKNOWN;
    bool                      m_hasCapLightDiffThisFrame = false;
    bool                      m_loggedLightDiffCap       = false;
    uint32_t m_capW = 0, m_capH = 0;
    bool m_hasCapturedGBuffer = false;
    bool m_hasCapturedCB = false;
    bool m_hasRainComposeCB = false;
    int  m_cbLayout = 0; // 0=24f840f1 planar rain, 1=99d7c8e7 fog/sunny, 2=747b5579 non-planar rain
    // V25.4/V25.5 Seamless Tunnel Continuity: persistent cached 99d7c8e7 frustum/sun CB0 + normDepth SRV
    // reused when Prism3D skips MainFog inside tunnels (6c5eb047 binds t13..t15 but NOT t12 normDepth!)
    ID3D11Buffer* m_cachedFogCB = nullptr;
    UINT     m_cachedFogSize = 0;
    UINT     m_cachedFogFirstConst = 0;
    UINT     m_cachedFogNumConsts = 4096;
    uint32_t m_cachedFogW = 0, m_cachedFogH = 0;
    bool     m_hasCachedFogCB = false;
    ID3D11ShaderResourceView* m_cachedNormDepthSRV = nullptr;
    uint32_t m_cachedNormDepthW = 0, m_cachedNormDepthH = 0;
    bool     m_loggedTunnelFallback = false;
    bool m_ranThisFrame = false;
    bool m_ranPreAAThisFrame = false;
    bool m_ranPreAAPrevFrame = false;
    bool m_externalJitterActive = false;
    float m_curJitX = 0.0f, m_curJitY = 0.0f;
    float m_prevJitX = 0.0f, m_prevJitY = 0.0f;

    // Double-buffered SVGF temporal history state (V22.5: independent GI/Refl history flags!)
    uint32_t m_histIndex = 0;
    bool     m_hasHistory = false;
    bool     m_hasGIHistory = false;
    bool     m_hasReflHistory = false;
    bool     m_hasPrevMetaFrame = false;
    bool     m_ue5LiveValid = false;
    uint32_t m_lastExecFrame = 0;
    int      m_activePerfTier = -1;
    uint32_t m_targetDisplayW = 0;
    uint32_t m_targetDisplayH = 0;

    // Render targets
    uint32_t m_fullW = 0, m_fullH = 0;
    uint32_t m_halfW = 0, m_halfH = 0;
    RT m_histMeta[2];      // Ping-pong 8x1 R32G32B32A32_FLOAT scene metadata (avgLum, sunDir, worldUp, frustum!)
    ID3D11Texture2D* m_diagStaging = nullptr;
    uint32_t m_diagFrameCounter = 0;
    uint32_t m_diagLogCount = 0;
    uint32_t m_missFrames = 0;
    uint32_t m_skipLogCount = 0;
    bool     m_loggedMirrorSkip = false;
    bool     m_loggedCabinDualPass = false;
    bool     m_diagCopyPending = false;
    bool     m_loggedSunDiag = false;
    bool     m_loggedRainDiag = false;
    bool     m_liveHasSun = false;
    bool     m_liveFrustumOK = false;
    float    m_liveAvgLum = 0.28f;
    float    m_liveSunElevDeg = 0.0f;
    float    m_liveSunForward = 0.0f;
    float    m_liveRainLevel = 0.0f;
    float    m_liveWetDeposit = 0.0f; // V24.0 Dual-state accumulated road wetness (slow drying curve ~45s after rain!)
    float    m_liveDaylight = 1.0f;   // V24.0 Smooth 0=night .. 1=day factor for independent NightExp!
    uint64_t m_lastWetTickMs = 0;
    float    m_liveCabinRatio = 0.0f;
    float    m_liveSunFraction = 1.0f;
    int      m_lastLoggedMode = -1;

    RT m_halfHDR[3];       // [0]=1/2, [1]=1/4, [2]=1/8 prefiltered normalized Linear HDR radiance pyramid
    RT m_histDepthNorm[2]; // Ping-pong 1/2 R32G32B32A32_FLOAT exact linear depth & view normals
    RT m_halfAlbedoAO;     // 1/2 R8G8B8A8_UNORM albedo + bakedAO (half bandwidth!)
    RT m_hiZDepth[2];      // 2-level R32_FLOAT conservative min-distance Hi-Z depth pyramid (1/4, 1/8)

    RT m_contactShadow;    // 1/2 R16_FLOAT raw dual-scale soft-penumbra sun shadow
    RT m_ssgiRaw;          // 1/2 raw VBGI / ReSTIR SSPT GI + skyVis
    RT m_histGI[2];        // Ping-pong 1/2 SVGF temporally accumulated GI + skyVis
    RT m_histMoments[2];   // Ping-pong 1/2 SVGF moments (m1, m2, histLen/32, softShadow)
    RT m_ssgiTemp;         // 1/2 A-Trous level-1 ping (Tier 0 only!)
    RT m_ssgiDenoised;     // 1/2 final converged GI (also feeds next frame multi-bounce!)

    RT m_ssrRaw;           // 1/2 raw 2-ray GGX stochastic path-traced reflection
    RT m_histRefl[2];      // Ping-pong 1/2 SVGF temporally accumulated reflections
    RT m_ssrTemp;          // 1/2 H-polished SSR
    RT m_ssrDenoised;      // 1/2 final denoised SSR

    RT m_godRaysRaw;       // 1/4 volumetric crepuscular sun shafts
    RT m_godRaysTemp;      // 1/4 H-blurred sun shafts
    RT m_godRays;          // 1/4 final silky volumetric sun shafts
    RT m_hdrEnhanced;      // Full-res R16G16B16A16_FLOAT enhanced Linear HDR output for ETS2 def.tonemap!

    // V19 UE5 Hillaire 4-LUT Physical Atmosphere + Intel XeGTAO Directional Bent Normals
    RT    m_ue5Transmittance; // 256x64 precomputed curved-Earth transmittance LUT
    RT    m_ue5MultiScatter;  // 32x32  precomputed 64-dir Fibonacci infinite-order multi-scattering LUT
    RT    m_ue5SkyView;       // 192x108 live physical sky-view LUT
    Vol3D m_ue5AerialVolume;  // 32x32x32 3D frustum-aligned aerial perspective volume LUT
    RT    m_bentNormalRaw;    // 1/2 raw XeGTAO 3D bent normal + finite-thickness AO
    RT    m_bentNormal;       // 1/2 edge-stopping bilateral denoised bent normal + AO

    // V24.0 Real-Time Split-Sum PBR IBL (128x128 GGX BRDF LUT + 64x64x6 5-mip Specular + 16x16x6 Irradiance)
    RT     m_pbrBrdfLUT;
    CubeRT m_pbrPrefilterCube;
    CubeRT m_pbrIrradianceCube;
};

} // namespace ol
