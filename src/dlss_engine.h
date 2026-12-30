#pragma once
// OpenETS2Lighting V22.4 — Integrated NVIDIA DLAA / DLSS 4 + Self-Developed 6-DOF TAA/TAAU Engine
// Built on JRDevo's DlaaProcessor & Clip-Space MVP Medoid architecture (PolyForm Noncommercial License 1.0.0 — Copyright (c) 2026 JRDevo)
// + Un-Hijackable 32-Pair Per-VB Consensus MV + Pre-Discard Depth Snapshot + Negative Mip LOD Bias + Half-Bandwidth R10G10B10A2/R16F!

#include "config.h"
#include <d3d11.h>
#include <d3d11_1.h>
#include <string>
#include <cstdint>

class DlaaProcessor;

namespace ol {

class Stage3GI;

struct MvpDrawKey {
    const void* ib = nullptr;
    const void* vb = nullptr;
    UINT ibOffset   = 0;
    UINT vbOffset   = 0;
    UINT indexCount = 0;
    UINT startIndex = 0;
    INT  baseVertex = 0;

    bool operator==(const MvpDrawKey& o) const {
        return ib == o.ib && vb == o.vb && ibOffset == o.ibOffset && vbOffset == o.vbOffset &&
               indexCount == o.indexCount && startIndex == o.startIndex && baseVertex == o.baseVertex;
    }
};

class DlssEngine {
public:
    static constexpr int  kLayers     = 2;   // 0 = world, 1 = cabin
    static constexpr int  kMaxSlots   = 128; // per layer in GPU buffer
    static constexpr int  kWorldCap   = 96;  // recorded world candidates per frame (covers static roads/buildings beyond early AI traffic!)
    static constexpr int  kCabinCap   = 32;  // recorded cabin candidates per frame
    static constexpr UINT kSlotBytes  = 64;  // 4x4 float4x4 MVP
    static constexpr UINT kCandBytes  = kLayers * kMaxSlots * kSlotBytes; // 16384 bytes

    bool Init(ID3D11Device* device, const std::wstring& dllDir);
    void Shutdown();
    void ResetHistory();

    // Called once per Present to advance Halton(2,3) phase & clear current frame's scratch state
    void BeginFrame(const LightingConfig& cfg, ID3D11DeviceContext* ctx = nullptr, ID3D11DeviceContext1* ctx1 = nullptr);

    // G-Buffer MVP candidate recording (called only during main 4-RTV G-Buffer DrawIndexed, max 48 world + 24 cabin!)
    bool CanRecordMvp(int layer) const {
        if (!m_initialized || !m_shadersOK || layer < 0 || layer >= kLayers) return false;
        const int cap = (layer == 0) ? kWorldCap : kCabinCap;
        return m_candCount[m_curCandIdx][layer] < cap;
    }
    void RecordMvpCandidate(ID3D11DeviceContext* ctx, int layer, ID3D11Buffer* vsCB0, UINT mvpByteOffset, const MvpDrawKey& key);

    // Track & snapshot ETS2's hardware depth buffer (D32_FLOAT_S8X24_UINT / R32G8X24_TYPELESS) BEFORE DiscardView!
    void NotifySceneDepth(ID3D11Texture2D* hwDepthTex);
    bool SnapshotHwDepth(ID3D11DeviceContext* ctx, const char* sourceTag = nullptr);
    bool HasHwDepthThisFrame() const { return m_hwDepthSnapOK || (m_frameHwDepthTex != nullptr); }
    bool HasHwDepthSnapThisFrame() const { return m_hwDepthSnapOK; }
    bool HasRecordedAnyMvpThisFrame() const {
        return (m_candCount[m_curCandIdx][0] > 0) || (m_candCount[m_curCandIdx][1] > 0);
    }
    bool IsSceneDepthResource(const void* res) const {
        return res != nullptr && res == (const void*)m_frameHwDepthTex;
    }
    uint32_t GetSceneDepthW() const { return m_frameHwDepthW; }
    uint32_t GetSceneDepthH() const { return m_frameHwDepthH; }

    // Current frame sub-pixel viewport shift in render pixels [-0.5, +0.5)
    bool  IsJitterActive(const LightingConfig& cfg) const;
    float GetJitterX() const { return m_jitterX; }
    float GetJitterY() const { return m_jitterY; }
    float GetPrevJitterX() const { return m_prevJitX; }
    float GetPrevJitterY() const { return m_prevJitY; }
    int   GetEffectivePhases() const { return m_effPhases; }
    float GetDesiredMipLodBias(const LightingConfig& cfg) const;

    // Apply live DLSS preset selection (0=Default, 1='K', 2='J', 3='E', 4='M')
    void SyncPreset(int presetIdx);

    // Intercepts ETS2's final Scale Blit (ef1e816c -> SwapChain Backbuffer):
    bool ExecuteAtFinalBlit(ID3D11DeviceContext* ctx,
                            ID3D11DeviceContext1* ctx1,
                            ID3D11ShaderResourceView* srcColorSRV,
                            ID3D11RenderTargetView* outBackbufferRTV,
                            uint32_t outW, uint32_t outH,
                            DXGI_FORMAT outRtvFmt,
                            Stage3GI& stage3,
                            const LightingConfig& cfg,
                            uint32_t frameIndex,
                            float deltaTimeSec = 0.0f,
                            bool jitterApplied = true);

    // Telemetry getters for ImGui F11/Home/Insert menu
    bool        IsReady() const { return m_initialized && m_shadersOK; }
    bool        IsNgxAvailable() const;
    bool        RanThisFrame() const { return m_ranThisFrame; }
    bool        RanTaaThisFrame() const { return m_ranTaaThisFrame; }
    bool        HasEverExecuted() const { return m_dlssFeatureBuilt || m_taaTargetsReady; }
    bool        IsUpscaling() const { return m_renderW > 0 && m_outW > 0 && (m_renderW < m_outW || m_renderH < m_outH); }
    bool        IsAnisotropic1DScale() const { return m_renderW > 0 && m_outW > 0 && m_renderW < m_outW && m_renderH == m_outH; }
    uint32_t    GetRenderW() const { return m_renderW; }
    uint32_t    GetRenderH() const { return m_renderH; }
    uint32_t    GetOutW() const { return m_outW; }
    uint32_t    GetOutH() const { return m_outH; }
    int         GetLastWorldMatches() const { return m_lastWorldMatches; }
    int         GetLastCabinMatches() const { return m_lastCabinMatches; }
    const char* GetQualityName() const;
    const char* GetPresetName() const;
    const char* GetStatusText() const { return m_statusText.c_str(); }

private:
    struct UAVTex {
        ID3D11Texture2D*           tex = nullptr;
        ID3D11ShaderResourceView*  srv = nullptr;
        ID3D11UnorderedAccessView* uav = nullptr;
        uint32_t w = 0, h = 0;
        bool Create(ID3D11Device* dev, uint32_t width, uint32_t height, DXGI_FORMAT fmt);
        void Release();
    };

    bool CompileShaders();
    bool EnsureCommonTargets(uint32_t renderW, uint32_t renderH, uint32_t outW, uint32_t outH, bool needNgx);
    bool EnsureHwDepthCopy(uint32_t width, uint32_t height, DXGI_FORMAT srcFmt);
    void ReleaseTargets();

    ID3D11Device*        m_device      = nullptr;
    std::wstring         m_shaderDir;
    std::wstring         m_cacheDir;
    DlaaProcessor*       m_dlaa        = nullptr;
    bool                 m_initialized = false;
    bool                 m_shadersOK   = false;
    bool                 m_prewarmed   = false;
    bool                 m_ngxFeatureFailed = false;
    bool                 m_ranThisFrame = false;
    bool                 m_ranTaaThisFrame = false;
    bool                 m_needReset   = true;
    int                  m_lastPresetIdx = -1;
    int                  m_lastActiveMode = -1;

    // Halton(2,3) jitter state
    uint32_t m_phaseIdx  = 0;
    int      m_effPhases = 8;
    float    m_jitterX   = 0.0f;
    float    m_jitterY   = 0.0f;
    float    m_prevJitX  = 0.0f;
    float    m_prevJitY  = 0.0f;

    // Resolution tracking
    uint32_t m_renderW   = 0;
    uint32_t m_renderH   = 0;
    uint32_t m_outW      = 0;
    uint32_t m_outH      = 0;
    uint32_t m_lastExecFrame = 0;
    uint32_t m_linZIdx   = 0;
    uint32_t m_taaHistIdx = 0;
    bool     m_hasPrevLinZ = false;
    bool     m_hasTaaHist  = false;
    bool     m_dlssFeatureBuilt = false;
    bool     m_taaTargetsReady  = false;

    // Ping-pong G-Buffer MVP candidate buffers (for bit-exact clip-space R = MVP_prev * inv(MVP_cur)!)
    ID3D11Buffer*             m_candBuf[2] = {};
    ID3D11ShaderResourceView* m_candSRV[2] = {};
    MvpDrawKey                m_candKeys[2][kLayers][kMaxSlots] = {};
    int                       m_candCount[2][kLayers] = {};
    uint32_t                  m_curCandIdx = 0;
    bool                      m_hasPrevCand = false;
    bool                      m_hasGoodSolve = false;
    int                       m_worldMissHoldRun = 0;
    int                       m_lastWorldMatches = 0;
    int                       m_lastCabinMatches = 0;
    bool                      m_loggedPreDiscardSnap = false;

    // Solve GPU structured buffer (18 float4s) + SolveCB
    ID3D11Buffer*              m_solveBuf = nullptr;
    ID3D11ShaderResourceView*  m_solveSRV = nullptr;
    ID3D11UnorderedAccessView* m_solveUAV = nullptr;
    ID3D11Buffer*              m_solveCB  = nullptr;

    // Hardware Depth Snapshot
    ID3D11Texture2D*          m_frameHwDepthTex = nullptr;
    uint32_t                  m_frameHwDepthW   = 0;
    uint32_t                  m_frameHwDepthH   = 0;
    DXGI_FORMAT               m_frameHwDepthFmt = DXGI_FORMAT_UNKNOWN;
    bool                      m_hwDepthSnapOK   = false;
    ID3D11Texture2D*          m_hwDepthCopyTex  = nullptr;
    ID3D11ShaderResourceView* m_hwDepthCopySRV  = nullptr;
    uint32_t                  m_hwDepthCopyW    = 0;
    uint32_t                  m_hwDepthCopyH    = 0;
    DXGI_FORMAT               m_hwDepthCopyFmt  = DXGI_FORMAT_UNKNOWN;

    // Shaders & States
    ID3D11ComputeShader*     m_csSolveCameraR = nullptr;
    ID3D11ComputeShader*     m_csBuildInputs  = nullptr;
    ID3D11ComputeShader*     m_csTaaResolve   = nullptr;
    ID3D11VertexShader*      m_vsFullscreen   = nullptr;
    ID3D11PixelShader*       m_psRcasBlit     = nullptr;
    ID3D11Buffer*            m_cb             = nullptr;
    ID3D11SamplerState*      m_linClamp       = nullptr;
    ID3D11SamplerState*      m_ptClamp        = nullptr;
    ID3D11RasterizerState*   m_rsNoCull       = nullptr;
    ID3D11DepthStencilState* m_dsDisable      = nullptr;
    ID3D11BlendState*        m_bsOpaque       = nullptr;
    ID3D11Texture2D*         m_dummyFloatTex  = nullptr;
    ID3D11ShaderResourceView* m_dummyFloatSRV = nullptr;

    // Render-resolution & Output-resolution GPU textures (V22.4 Half-Bandwidth Formats!)
    UAVTex m_colorIn;    // renderW x renderH R8G8B8A8_UNORM typed color
    UAVTex m_depthR32;   // renderW x renderH R32_FLOAT hardware reversed-Z
    UAVTex m_mvRG16F;    // renderW x renderH R16G16_FLOAT clip-space 6-DOF motion vectors
    UAVTex m_biasR8;     // renderW x renderH R8_UNORM reactive bias mask
    UAVTex m_linearZ[2]; // renderW x renderH R16_FLOAT ping-pong metric distance (50% bandwidth!)
    UAVTex m_dlssOut;    // outW x outH R8G8B8A8_UNORM DLAA/DLSS UAV output
    UAVTex m_taaHist[2]; // outW x outH R10G10B10A2_UNORM ping-pong 6-DOF TAA/TAAU history (50% bandwidth + 10-bit sRGB!)

    std::string m_statusText = "等待初始化";
};

} // namespace ol
