#pragma once
#include "config.h"
#include <d3d11_4.h>
#include <d3d12.h>
#include <string>
#include <vector>
#include <unordered_map>
#include <mutex>
#include <cstdint>

namespace ol {

class ShaderTracker;

struct TrackedInputLayout {
    int posSlot = -1;
    UINT posOffset = 0;
    DXGI_FORMAT posFormat = DXGI_FORMAT_UNKNOWN;
    bool isRigidOpaqueCandidate = false; // True only for pure R32G32B32_FLOAT non-instanced non-skinned geometry!
    std::string summary;
};

struct CapturedGeometryVS {
    std::string vsHash;
    std::string psHash;
    uint32_t drawCount = 0;
    uint64_t totalTris = 0;
    uint32_t sampleElemCount = 0;
    uint32_t sampleInstCount = 1;
    uint32_t vbStride = 0;
    uint32_t vbOffset = 0;
    DXGI_FORMAT ibFormat = DXGI_FORMAT_UNKNOWN;
    TrackedInputLayout layout;

    struct CBSample {
        uint32_t slot = 0;
        uint32_t byteWidth = 0;
        uint32_t firstConst = 0;
        uint32_t numConsts = 0;
        std::vector<float> floats;
    };
    std::vector<CBSample> cbSamples;
    std::vector<uint8_t> vbSampleBytes;
    std::vector<uint8_t> vsBytecode;
};

struct DxrExecuteInput {
    ID3D11Texture2D* halfDepthNormTex = nullptr; // R32G32B32A32_FLOAT (halfW x halfH)
    ID3D11Texture2D* halfHDRTex       = nullptr; // R16G16B16A16_FLOAT (halfW x halfH)
    ID3D11Texture2D* halfAlbedoTex    = nullptr; // R16G16B16A16_FLOAT (halfW x halfH)
    ID3D11Texture2D* halfSpecTex      = nullptr; // R16G16B16A16_FLOAT (halfW x halfH)
    ID3D11Texture2D* sceneMeta8x1Tex  = nullptr; // 8x1 R32G32B32A32_FLOAT current-frame GPU frustum/SunDir/WorldUp!
    uint32_t fullW = 0, fullH = 0;
    uint32_t halfW = 0, halfH = 0;
    uint32_t frameIndex = 0;
};

struct DxrExecuteOutput {
    ID3D11ShaderResourceView* rtgiSRV     = nullptr; // Half-res Hardware RTGI + RTAO/SkyVis
    ID3D11ShaderResourceView* rtrSRV      = nullptr; // Half-res Hardware 3D Reflections (incl. off-screen!)
    ID3D11ShaderResourceView* rtShadowSRV = nullptr; // Half-res Hardware RT Soft Shadows (.r) + RT 3D World Debug (.gba)
    bool valid = false;
};

// Stage-4 V12 ZERO-STALL HARDWARE DXR 1.1/1.2 RAY TRACING ENGINE (D3D11 <-> D3D12 Zero-Copy Interop)
//   - ZERO synchronous CPU Map(D3D11_MAP_READ) stalls anywhere on the render hot path!
//   - Pure GPU-side CB0 ring mirror + SM 6.5 Compute Shader CS_BuildInstanceDescs (~0.04ms total!)
//   - 12-slot non-blocking Async D3D11_MAP_FLAG_DO_NOT_WAIT VB/IB streaming ring (0 FPS drop on city teleport!)
//   - Strict opaque rigid non-instanced non-skinned geometry filter (eliminates decal self-shadowing & sky shells!)
class DxrEngine {
public:
    bool Init(ID3D11Device* d3d11Dev, ID3D11DeviceContext* d3d11Ctx, const std::wstring& dllDir);
    void Shutdown();

    bool IsHardwareDXRReady() const { return m_dxrReady; }
    bool RanThisFrame() const { return m_ranThisFrame; }
    int  GetRaytracingTier() const { return m_rtTier; }
    const std::string& GetAdapterNameUtf8() const { return m_adapterName; }

    // Live RT Telemetry for Home Menu
    uint32_t GetActiveInstanceCount() const { return m_lastInstanceCount; }
    uint32_t GetCachedBLASCount() const { return (uint32_t)m_blasCache.size(); }
    uint32_t GetCachedBufCount() const { return (uint32_t)m_bufCache.size(); }
    uint64_t GetActiveTriangleCount() const { return m_lastActiveTris; }

    // Called from hkCreateInputLayout
    void RegisterInputLayout(ID3D11InputLayout* layout,
                             const D3D11_INPUT_ELEMENT_DESC* descs,
                             UINT numElements);

    // Live per-frame 3D G-Buffer draw collector (called from hkDrawIndexed when main G-Buffer RTVs are bound!)
    void BeginFrame(uint32_t frameNumber);
    void EndFrame();
    void OnGBufferDrawIndexed(ID3D11DeviceContext* ctx,
                              uint32_t indexCount,
                              uint32_t startIndex,
                              int32_t  baseVertex);
    // Called from hkMap / hkUpdateSubresource / hkDiscardResource BEFORE ETS2 overwrites its 2MB VS CB0 ring!
    void OnBeforeMapDiscard(ID3D11DeviceContext* ctx, ID3D11Resource* res);

    // Execute REAL Hardware DXR 1.1 Ray Tracing on RTX RT Cores right before def.tonemap!
    DxrExecuteOutput ExecuteHardwareRayTrace(ID3D11DeviceContext* ctx,
                                             const DxrExecuteInput& in,
                                             const LightingConfig& cfg);

    // Phase-1 F8 Diagnostic 3D Geometry + Vertex Shader Dumper
    void RequestGeometryDump() { m_dumpRequested = true; }
    bool IsDumpingThisFrame() const { return m_dumpingFrame; }
    void InspectDrawForDump(ID3D11DeviceContext* ctx,
                            const ShaderTracker& tracker,
                            uint32_t indexCount,
                            uint32_t instanceCount,
                            uint32_t startIndex,
                            int32_t  baseVertex);
    uint32_t GetLastDumpVSCount() const { return m_lastDumpVSCount; }
    uint32_t GetLastDumpDrawCount() const { return m_lastDumpDrawCount; }
    uint64_t GetLastDumpTriCount() const { return m_lastDumpTriCount; }
    bool     HasCompletedDump() const { return m_lastDumpCompleted; }

private:
    struct SharedTex {
        ID3D11Texture2D*          tex11 = nullptr;
        ID3D11ShaderResourceView* srv11 = nullptr;
        ID3D11RenderTargetView*   rtv11 = nullptr;
        ID3D12Resource*           tex12 = nullptr;
        bool Create(ID3D11Device* d11, ID3D12Device* d12, uint32_t w, uint32_t h, DXGI_FORMAT fmt, bool wantRTV = false);
        void Release();
    };

    struct CachedBuf {
        ID3D11Buffer*   d11Ref = nullptr;
        ID3D12Resource* d12Res = nullptr;
        uint32_t        byteWidth = 0;
        uint32_t        lastUsedFrame = 0;
    };

    struct AsyncBufSlot {
        ID3D11Buffer* staging = nullptr;
        UINT          stagingCap = 0;
        ID3D11Buffer* srcD11 = nullptr;
        UINT          byteWidth = 0;
        uint32_t      queuedFrame = 0;
        bool          inFlight = false;
    };

    struct MeshKey {
        ID3D11Buffer* vb = nullptr;
        ID3D11Buffer* ib = nullptr;
        uint32_t startIndex = 0;
        uint32_t indexCount = 0;
        int32_t  baseVertex = 0;
        uint32_t vbStride = 0;
        uint32_t vbOffset = 0;
        uint32_t ibOffset = 0;
        uint16_t posOffset = 0;
        uint8_t  posFmt = 0;
        uint8_t  ibFmt = 0;

        bool operator==(const MeshKey& o) const {
            return vb == o.vb && ib == o.ib && startIndex == o.startIndex && indexCount == o.indexCount &&
                   baseVertex == o.baseVertex && vbStride == o.vbStride && vbOffset == o.vbOffset &&
                   ibOffset == o.ibOffset && posOffset == o.posOffset && posFmt == o.posFmt && ibFmt == o.ibFmt;
        }
    };

    struct MeshKeyHash {
        size_t operator()(const MeshKey& k) const {
            size_t h = (size_t)k.vb ^ ((size_t)k.ib * 1315423911u);
            h ^= (size_t)k.startIndex * 2654435761u;
            h ^= (size_t)k.indexCount * 2246822519u;
            h ^= (size_t)k.baseVertex * 3266489917u;
            h ^= ((size_t)k.vbOffset << 16) ^ (size_t)k.ibOffset;
            return h;
        }
    };

    struct CachedBLAS {
        ID3D12Resource* blas = nullptr;
        uint64_t        blasBytes = 0;
        uint32_t        triCount = 0;
        uint32_t        lastUsedFrame = 0;
    };

    struct PendingDraw {
        MeshKey       key;
        ID3D11Buffer* cb0 = nullptr; // non-owning; GPU-blitted into m_shCBRing before discard or at execute!
        uint32_t      cb0FirstConst = 0;
        uint32_t      cbMaxConsts = 0;
        uint8_t       cbSlot = 0;
        bool          cbCaptured = false;
    };

    bool CreatePipelineObjects();
    bool CreateCBBlitResources();
    bool EnsureSharedTargets(uint32_t w, uint32_t h);
    void ReleaseSharedTargets();
    bool WaitForD3D12Idle();
    void BlitPendingCBToGPU(ID3D11DeviceContext* ctx, ID3D11Buffer* targetCB, bool advanceSlotAfter);
    void ReleasePendingDrawRefs();
    void ReleaseAsyncSlots();
    void EvictStaleCaches();
    ID3D12Resource* CreateD12Buffer(uint64_t size, D3D12_HEAP_TYPE heapType,
                                    D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES initState);
    bool DumpReportToDisk();
    void ReleaseTempStaging();

    ID3D11Device*         m_d11 = nullptr;
    ID3D11Device5*        m_d11_5 = nullptr;
    ID3D11DeviceContext*  m_ctx11 = nullptr;
    ID3D11DeviceContext4* m_ctx11_4 = nullptr;

    // Companion D3D12 DXR 1.1/1.2 Hardware Ray-Tracing Device
    HMODULE                     m_d3d12Module = nullptr;
    ID3D12Device5*              m_d12 = nullptr;
    ID3D12CommandQueue*         m_queue12 = nullptr;
    ID3D12CommandAllocator*     m_alloc12 = nullptr;
    ID3D12GraphicsCommandList4* m_cmd12 = nullptr;
    ID3D12Fence*                m_fence12 = nullptr;
    ID3D11Fence*                m_fence11 = nullptr;
    HANDLE                      m_fenceEvent = nullptr;
    uint64_t                    m_fenceValue = 0;
    uint64_t                    m_lastSubmittedFence = 0;

    // DXR RayQuery Compute Pipeline & Descriptor Heap
    ID3D12RootSignature*  m_rootSig = nullptr;
    ID3D12PipelineState*  m_pso = nullptr;
    ID3D12DescriptorHeap* m_srvUavHeap = nullptr;
    UINT                  m_descInc = 0;
    ID3D12Resource*       m_frameCB = nullptr;       // 256-byte Upload CB

    // V12 Zero-Stall GPU Instance Builder Pipeline (CS_BuildInstanceDescs)
    ID3D12RootSignature*  m_instRootSig = nullptr;
    ID3D12PipelineState*  m_instPso = nullptr;
    ID3D12DescriptorHeap* m_instHeap = nullptr;      // 1-SRV heap for m_shCBRing.tex12
    ID3D12Resource*       m_drawMetaBuf = nullptr;   // Upload buffer for DrawMetaGPU[kMaxInstances]
    ID3D12Resource*       m_tlasInstBuf = nullptr;   // DEFAULT UAV buffer for D3D12_RAYTRACING_INSTANCE_DESC[kMaxInstances]
    SharedTex             m_shCBRing;                // 1024x256 RGBA32F zero-copy shared 2x2MB VS CB0 mirror!

    // D3D11 GPU CB0 Blit Pipeline (0.03ms GPU blit -> ZERO CPU Map(READ)!)
    ID3D11VertexShader*      m_cbBlitVS = nullptr;
    ID3D11PixelShader*       m_cbBlitPS = nullptr;
    ID3D11Buffer*            m_cbBlitCB = nullptr;
    ID3D11RasterizerState*   m_cbBlitRS = nullptr;
    ID3D11DepthStencilState* m_cbBlitDS = nullptr;
    ID3D11BlendState*        m_cbBlitBS = nullptr;

    ID3D12Resource*       m_uploadRing = nullptr;    // 24 MB Upload buffer for new static VB/IB transfers
    uint64_t              m_uploadRingSize = 0;
    ID3D12Resource*       m_scratchBuf = nullptr;    // 24 MB Scratch UAV buffer for BLAS + TLAS builds
    uint64_t              m_scratchBufSize = 0;
    ID3D12Resource*       m_tlasBuf = nullptr;       // Dynamic per-frame TLAS buffer
    uint64_t              m_tlasBufSize = 0;

    // 12-Slot Non-Blocking Async Staging Pool (D3D11_MAP_FLAG_DO_NOT_WAIT -> ZERO stalls when teleporting cities!)
    static constexpr size_t kAsyncUploadSlots = 12;
    AsyncBufSlot m_asyncSlots[kAsyncUploadSlots] = {};

    // Zero-Copy Shared Half-Res Targets (D3D11 <-> D3D12)
    uint32_t  m_rtW = 0, m_rtH = 0;
    SharedTex m_shDepthNorm;
    SharedTex m_shHDR;
    SharedTex m_shAlbedoAO;
    SharedTex m_shSpecGloss;
    SharedTex m_shSceneMeta; // 8x1 R32G32B32A32_FLOAT exact current-frame GPU frustum + SunDir + WorldUp!
    SharedTex m_shOutRTGI;
    SharedTex m_shOutRTR;
    SharedTex m_shOutRTShadow;

    // Persistent GPU Geometry & BLAS Caches
    std::unordered_map<ID3D11Buffer*, CachedBuf>         m_bufCache;
    std::unordered_map<MeshKey, CachedBLAS, MeshKeyHash> m_blasCache;
    uint64_t m_totalCachedBufBytes = 0;
    uint64_t m_totalCachedBLASBytes = 0;

    // Per-frame collected 3D draws
    static constexpr size_t kMaxInstances = 3072;
    std::vector<PendingDraw>   m_pendingDraws;
    std::vector<ID3D11Buffer*> m_activeCBs;
    uint32_t                   m_nextCBSlot = 0;
    uint32_t                   m_frameNumber = 0;
    bool                       m_ranThisFrame = false;
    bool                       m_loggedFirstRun = false;
    uint32_t                   m_discardHitsThisFrame = 0;
    uint32_t                   m_peakInstanceCount = 0;
    uint32_t                   m_dropLogCount = 0;
    uint32_t                   m_lastInstanceCount = 0;
    uint64_t                   m_lastActiveTris = 0;

    bool        m_dxrReady = false;
    int         m_rtTier = 0;
    std::string m_adapterName;
    std::wstring m_dllDir;
    std::wstring m_dumpDir;

    // Input layout registry
    mutable std::mutex m_layoutMutex;
    std::unordered_map<ID3D11InputLayout*, TrackedInputLayout> m_layouts;

    // Phase-1 1-frame F8 diagnostic dumper state
    bool m_dumpRequested = false;
    bool m_dumpingFrame = false;
    bool m_lastDumpCompleted = false;
    uint32_t m_lastDumpVSCount = 0;
    uint32_t m_lastDumpDrawCount = 0;
    uint64_t m_lastDumpTriCount = 0;

    struct DrawCsvRow {
        uint32_t drawIdx = 0;
        std::string vsHash;
        std::string psHash;
        uint32_t indexCount = 0;
        uint32_t instanceCount = 1;
        uint32_t numRTVs = 0;
        uint32_t rtW = 0, rtH = 0;
        uint32_t vbStride = 0;
        int      posSlot = -1;
        uint32_t posOffset = 0;
        uint32_t posFormat = 0;
    };
    std::vector<DrawCsvRow> m_dumpRows;
    std::unordered_map<std::string, CapturedGeometryVS> m_dumpByVS;
    ID3D11Buffer* m_tmpCBStaging = nullptr;
    UINT          m_tmpCBStagingSize = 0;
    ID3D11Buffer* m_tmpVBStaging = nullptr;
};

} // namespace ol
