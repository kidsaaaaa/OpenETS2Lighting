#pragma once
// OpenETS2Lighting V22.5 — Integrated NVIDIA DLAA / DLSS 4 + Self-Developed 6-DOF TAA / TAAU / >100% Karis SSAA Engine
// Built on JRDevo's DlaaProcessor & Clip-Space MVP Medoid architecture (PolyForm Noncommercial License 1.0.0 — Copyright (c) 2026 JRDevo)
// + V22.5 3-Tier Shader-Isolated MVP Consensus (StaticWorld / Generic Reservoir / Vehicle->Ego) + Anti-Car-Shadow Color-Delta Bias
// + Automatic 200%/300%/400% Multi-Tap Karis SSAA + 6-DOF TAA + Real AMD FidelityFX RCAS!

#include "config.h"
#include <d3d11.h>
#include <d3d11_1.h>
#include <string>
#include <cstdint>

class DlaaProcessor;

namespace ol {

class Stage3GI;

enum class MvpClass : int {
    Generic     = 0,
    StaticWorld = 1,
    Vehicle     = 2
};

struct MvpDrawKey {
    const void* ib = nullptr;
    const void* vb = nullptr;
    UINT ibOffset   = 0;
    UINT vbOffset   = 0;
    UINT indexCount = 0;
    UINT startIndex = 0;
    INT  baseVertex = 0;
    uint64_t hash   = 0;

    void ComputeHash() {
        uint64_t h = 14695981039346656037ull;
        auto mix = [&](uint64_t v) {
            h ^= v;
            h *= 1099511628211ull;
        };
        mix(reinterpret_cast<uintptr_t>(ib));
        mix(reinterpret_cast<uintptr_t>(vb));
        mix(((uint64_t)ibOffset << 32) | (uint64_t)vbOffset);
        mix(((uint64_t)indexCount << 32) | (uint64_t)startIndex);
        mix((uint64_t)(uint32_t)baseVertex);
        // Final avalanche so low bits (bucket) & high bits (score) are uniformly distributed
        h ^= h >> 33;
        h *= 0xff51afd7ed558ccdull;
        h ^= h >> 33;
        h *= 0xc4ceb9fe1a85ec53ull;
        h ^= h >> 33;
        hash = (h == 0) ? 1ull : h;
    }

    bool operator==(const MvpDrawKey& o) const {
        return hash == o.hash &&
               ib == o.ib && vb == o.vb && ibOffset == o.ibOffset && vbOffset == o.vbOffset &&
               indexCount == o.indexCount && startIndex == o.startIndex && baseVertex == o.baseVertex;
    }
};

class DlssEngine {
public:
    static constexpr int  kLayers          = 2;   // 0 = world, 1 = cabin
    static constexpr int  kPoolCount       = 4;   // 0 = StaticWorld, 1 = Generic, 2 = Vehicle, 3 = Cabin
    static constexpr int  kPoolMaxCap      = 64;
    static constexpr int  kStaticWorldBase = 0;
    static constexpr int  kStaticWorldCap  = 64;  // dedicated Earth-static pool (roads/terrain/decals/buildings/leaves)
    static constexpr int  kGenericBase     = 64;
    static constexpr int  kGenericCap      = 64;  // [0..31] early VB<=2 + [32..63] order-invariant max-hash reservoir!
    static constexpr int  kVehicleBase     = 128;
    static constexpr int  kVehicleCap      = 32;  // vehicle draws banned from R_world, routed exclusively to R_ego!
    static constexpr int  kCabinBase       = 160;
    static constexpr int  kCabinCap        = 32;  // interior cabin draws
    static constexpr int  kTotalSlots      = 192; // 192 * 64B = 12288 bytes per ping-pong buffer!
    static constexpr UINT kSlotBytes       = 64;  // 4x4 float4x4 MVP
    static constexpr UINT kCandBytes       = kTotalSlots * kSlotBytes;
    // V23.0 Per-Object 3D Motion Vector Dynamic Table (1..127 priority vehicles, 128..255 chassis/tires/props!)
    static constexpr int  kDynSlots        = 256; // slot 0 = static/untracked, 1..255 = live dynamic objects
    static constexpr int  kDynVehEnd       = 128; // [1..127] guaranteed vehicle priority slots
    static constexpr UINT kDynBytes        = kDynSlots * kSlotBytes;

    bool Init(ID3D11Device* device, const std::wstring& dllDir);
    void Shutdown();
    void ResetHistory();
    void ReleaseTargetsIfIdle();

    // Called once per Present to advance Halton(2,3) phase & clear current frame's scratch state
    void BeginFrame(const LightingConfig& cfg, ID3D11DeviceContext* ctx = nullptr, ID3D11DeviceContext1* ctx1 = nullptr);

    // Returns true iff DLSS, Built-in TAA/TAAU, or >100% SSAA+TAA can actually execute this frame
    bool CanRun(const LightingConfig& cfg, uint32_t renderW = 0, uint32_t renderH = 0,
                uint32_t outW = 0, uint32_t outH = 0) const;

    // 3-Tier G-Buffer MVP candidate recording (StaticWorld / Generic reservoir / Vehicle / Cabin)
    bool CanRecordMvp(int layer, MvpClass cls = MvpClass::Generic) const;
    void RecordMvpCandidate(ID3D11DeviceContext* ctx, int layer, MvpClass cls,
                            ID3D11Buffer* vsCB0, UINT mvpByteOffset, const MvpDrawKey& key);
    void RecordMvpCandidate(ID3D11DeviceContext* ctx, int layer,
                            ID3D11Buffer* vsCB0, UINT mvpByteOffset, const MvpDrawKey& key) {
        RecordMvpCandidate(ctx, layer, MvpClass::Generic, vsCB0, mvpByteOffset, key);
    }

    // V23.0 Zero-VS-Override Per-Object 3D Motion Vector API (5th G-Buffer RTV o4 + Immutable b11 Table!)
    bool IsObjMvReady() const {
        return m_initialized && m_shadersOK && (m_csSolveDynR != nullptr) && (m_objIdTableCB != nullptr);
    }
    ID3D11RenderTargetView* BeginGBufferObjIdPass(ID3D11DeviceContext* ctx, uint32_t width, uint32_t height);
    uint32_t RecordDynamicObjectMvp(ID3D11DeviceContext* ctx, bool isVehicle,
                                    ID3D11Buffer* vsCB0, UINT mvpByteOffset, const MvpDrawKey& key);
    void BindObjIdCB(ID3D11DeviceContext* ctx, ID3D11DeviceContext1* ctx1, uint32_t objId);
    int  GetLastDynCount() const { return m_lastDynCount; }
    int  GetLastDynMatches() const { return m_lastDynMatches; }
    ID3D11Texture2D* GetMvTex() const { return m_mvRG16F.tex; }
    ID3D11Texture2D* GetBiasTex() const { return m_biasR8.tex; }
    ID3D11Texture2D* GetObjIdTex() const { return m_objIdTex; }

    // Track & snapshot ETS2's hardware depth buffer (D32_FLOAT_S8X24_UINT / R32G8X24_TYPELESS) BEFORE DiscardView!
    void NotifySceneDepth(ID3D11Texture2D* hwDepthTex);
    bool SnapshotHwDepth(ID3D11DeviceContext* ctx, const char* sourceTag = nullptr);
    bool HasHwDepthThisFrame() const { return m_hwDepthSnapOK || (m_frameHwDepthTex != nullptr); }
    bool HasHwDepthSnapThisFrame() const { return m_hwDepthSnapOK; }
    bool HasRecordedAnyMvpThisFrame() const {
        return (m_candCount[m_curCandIdx][0] > 0) || (m_candCount[m_curCandIdx][1] > 0) ||
               (m_candCount[m_curCandIdx][2] > 0) || (m_candCount[m_curCandIdx][3] > 0);
    }
    bool IsSceneDepthResource(const void* res) const {
        return res != nullptr && res == (const void*)m_frameHwDepthTex;
    }
    uint32_t GetSceneDepthW() const { return m_frameHwDepthW; }
    uint32_t GetSceneDepthH() const { return m_frameHwDepthH; }

    // Current frame sub-pixel viewport shift in render pixels [-0.5, +0.5)
    bool  IsJitterActive(const LightingConfig& cfg, uint32_t renderW = 0, uint32_t renderH = 0,
                         uint32_t outW = 0, uint32_t outH = 0) const;
    float GetJitterX() const { return m_jitterX; }
    float GetJitterY() const { return m_jitterY; }
    float GetPrevJitterX() const { return m_prevJitX; }
    float GetPrevJitterY() const { return m_prevJitY; }
    int   GetEffectivePhases() const { return m_effPhases; }
    float GetDesiredMipLodBias(const LightingConfig& cfg, uint32_t renderW = 0, uint32_t renderH = 0,
                               uint32_t outW = 0, uint32_t outH = 0) const;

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
    bool        RanSsaaThisFrame() const { return m_ranSsaaThisFrame; }
    bool        HasEverExecuted() const { return m_dlssFeatureBuilt || m_taaTargetsReady; }
    bool        IsUpscaling() const { return m_renderW > 0 && m_outW > 0 && (m_renderW < m_outW || m_renderH < m_outH); }
    bool        IsSupersampling() const { return m_renderW > 0 && m_outW > 0 && (m_renderW > m_outW || m_renderH > m_outH); }
    bool        IsAnisotropic1DScale() const { return m_renderW > 0 && m_outW > 0 && m_renderW < m_outW && m_renderH == m_outH; }
    uint32_t    GetRenderW() const { return m_renderW; }
    uint32_t    GetRenderH() const { return m_renderH; }
    uint32_t    GetOutW() const { return m_outW; }
    uint32_t    GetOutH() const { return m_outH; }
    int         GetLastWorldMatches() const { return m_lastWorldMatches; }
    int         GetLastStaticMatches() const { return m_lastStaticMatches; }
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
    bool EnsureObjIdTarget(uint32_t width, uint32_t height);
    void ClearFrameCandState();
    void ReleaseTargets();

    ID3D11Device*        m_device      = nullptr;
    std::wstring         m_shaderDir;
    std::wstring         m_cacheDir;
    DlaaProcessor*       m_dlaa        = nullptr;
    bool                 m_initialized = false;
    bool                 m_shadersOK   = false;
    bool                 m_prewarmed   = false;
    bool                 m_ngxFeatureFailed = false;
    int                  m_evalFailStreak = 0;
    bool                 m_ranThisFrame = false;
    bool                 m_ranTaaThisFrame = false;
    bool                 m_ranSsaaThisFrame = false;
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
    uint32_t m_colorInIdx = 0;
    uint32_t m_taaHistIdx = 0;
    bool     m_hasPrevLinZ = false;
    bool     m_hasPrevColorIn = false;
    bool     m_hasTaaHist  = false;
    bool     m_dlssFeatureBuilt = false;
    bool     m_taaTargetsReady  = false;

    // Ping-pong 3-tier G-Buffer MVP candidate buffers
    ID3D11Buffer*             m_candBuf[2] = {};
    ID3D11ShaderResourceView* m_candSRV[2] = {};
    MvpDrawKey                m_candKeys[2][kPoolCount][kPoolMaxCap] = {};
    int                       m_candCount[2][kPoolCount] = {};
    uint64_t                  m_resBucketScore[2][32] = {}; // [0]=StaticWorld [32..63], [1]=Generic [32..63]
    const void*               m_genVbPtrs[64] = {};
    int                       m_genVbCnts[64] = {};
    int                       m_genVbUnique   = 0;
    uint32_t                  m_curCandIdx = 0;
    bool                      m_hasPrevCand = false;
    bool                      m_hasGoodSolve = false;
    int                       m_worldMissHoldRun = 0;
    int                       m_lastWorldMatches = 0;
    int                       m_lastStaticMatches = 0;
    int                       m_lastCabinMatches = 0;
    bool                      m_loggedPreDiscardSnap = false;

    // Solve GPU structured buffer (18 float4s) + SolveCB
    ID3D11Buffer*              m_solveBuf = nullptr;
    ID3D11ShaderResourceView*  m_solveSRV = nullptr;
    ID3D11UnorderedAccessView* m_solveUAV = nullptr;
    ID3D11Buffer*              m_solveCB  = nullptr;

    // V23.0 Per-Object 3D Motion Vector GPU Buffers + 5th G-Buffer RTV o4 + Immutable b11 Table
    ID3D11Buffer*              m_dynMvpBuf[2]  = {};
    ID3D11ShaderResourceView*  m_dynMvpSRV[2]  = {};
    MvpDrawKey                 m_dynKeys[2][kDynSlots] = {};
    int                        m_dynVehNext    = 1;
    int                        m_dynPropNext   = kDynVehEnd;
    bool                       m_hasPrevDyn    = false;
    bool                       m_objIdActiveThisFrame  = false;
    bool                       m_objIdClearedThisFrame = false;
    int                        m_lastDynCount   = 0;
    int                        m_lastDynMatches = 0;
    ID3D11Buffer*              m_dynMatchBuf   = nullptr;
    ID3D11ShaderResourceView*  m_dynMatchSRV   = nullptr;
    ID3D11Buffer*              m_dynSolveBuf   = nullptr;
    ID3D11ShaderResourceView*  m_dynSolveSRV   = nullptr;
    ID3D11UnorderedAccessView* m_dynSolveUAV   = nullptr;
    ID3D11Buffer*              m_objIdTableCB  = nullptr; // Single 64 KB immutable CB (256 x 256B slices for b11!)
    ID3D11Texture2D*           m_objIdTex      = nullptr; // renderW x renderH R32G32_FLOAT (objId, svPos.z)
    ID3D11RenderTargetView*    m_objIdRTV      = nullptr;
    ID3D11ShaderResourceView*  m_objIdSRV      = nullptr;
    uint32_t                   m_objIdW        = 0;
    uint32_t                   m_objIdH        = 0;
    ID3D11Texture2D*           m_dummyFloat2Tex = nullptr;
    ID3D11ShaderResourceView*  m_dummyFloat2SRV = nullptr;
    ID3D11ComputeShader*       m_csSolveDynR   = nullptr;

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

    // Render-resolution & Output-resolution GPU textures
    UAVTex m_colorIn[2]; // renderW x renderH R8G8B8A8_UNORM ping-pong color (enables anti-car-shadow color-delta bias!)
    UAVTex m_depthR32;   // renderW x renderH R32_FLOAT hardware reversed-Z
    UAVTex m_mvRG16F;    // renderW x renderH R16G16_FLOAT clip-space 6-DOF motion vectors
    UAVTex m_biasR8;     // renderW x renderH R8_UNORM reactive bias mask
    UAVTex m_linearZ[2]; // renderW x renderH R16_FLOAT ping-pong metric distance
    UAVTex m_dlssOut;    // outW x outH R8G8B8A8_UNORM DLAA/DLSS UAV output
    UAVTex m_taaHist[2]; // outW x outH R10G10B10A2_UNORM ping-pong 6-DOF TAA/TAAU/SSAA history

    std::string m_statusText = "等待初始化";
};

} // namespace ol
