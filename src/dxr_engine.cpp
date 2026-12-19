#include "dxr_engine.h"
#include "shader_tracker.h"
#include "logger.h"
#include "embedded_dxr_dxil.h"
#include "embedded_dxr_inst_dxil.h"
#include <dxgi1_6.h>
#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace ol {

namespace {

using PFN_D3D12CreateDevice           = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
using PFN_D3D12SerializeRootSignature = HRESULT(WINAPI*)(const D3D12_ROOT_SIGNATURE_DESC*, D3D_ROOT_SIGNATURE_VERSION, ID3DBlob**, ID3DBlob**);

struct alignas(16) DxrFrameCBData {
    uint32_t rtDims[2];
    uint32_t frameIndex;
    uint32_t flags;
    float    fullSize[4];
    float    rtParams[4];
    float    pad[13][4]; // Pad to 256 bytes (D3D12 CBV alignment)
};

struct alignas(16) DrawMetaGPU {
    uint32_t cbSlot;
    uint32_t cbFirstConst;
    uint32_t cbMaxConsts;
    uint32_t instanceID;
    uint32_t blasLo;
    uint32_t blasHi;
    uint32_t pad[2];
};

static const char* kCBBlitHLSL = R"(
cbuffer SrcCB    : register(b0) { float4 g_src[4096]; };
cbuffer BlitInfo : register(b1) { uint g_rowBase; uint3 g_pad; };
struct VSOut { float4 pos : SV_Position; };
VSOut VS_CBBlit(uint id : SV_VertexID) {
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}
float4 PS_CBBlit(VSOut i) : SV_Target {
    uint x = (uint)i.pos.x & 1023u;
    uint y = ((uint)i.pos.y - g_rowBase) & 3u;
    return g_src[y * 1024u + x];
}
)";

std::string WideToUtf8(const wchar_t* w) {
    if (!w || !w[0]) return {};
    int sz = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (sz <= 1) return {};
    std::string out(sz - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), sz - 1, nullptr, nullptr);
    return out;
}

inline uint64_t AlignUp(uint64_t v, uint64_t a) {
    return (v + a - 1) & ~(a - 1);
}

struct CBBlitStateGuard {
    ID3D11DeviceContext*  ctx = nullptr;
    ID3D11DeviceContext1* ctx1 = nullptr;
    ID3D11RenderTargetView* rtvs[8] = {};
    ID3D11DepthStencilView* dsv = nullptr;
    D3D11_VIEWPORT vps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
    UINT numVPs = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    ID3D11VertexShader*   vs = nullptr;
    ID3D11PixelShader*    ps = nullptr;
    ID3D11GeometryShader* gs = nullptr;
    ID3D11HullShader*     hs = nullptr;
    ID3D11DomainShader*   ds = nullptr;
    ID3D11InputLayout*    il = nullptr;
    D3D11_PRIMITIVE_TOPOLOGY topo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    ID3D11RasterizerState*   rs = nullptr;
    ID3D11DepthStencilState* dss = nullptr;
    UINT stencilRef = 0;
    ID3D11BlendState* bs = nullptr;
    FLOAT blendFactor[4] = {};
    UINT sampleMask = 0xFFFFFFFF;
    ID3D11Buffer* psCBs[2] = {};
    UINT psCBFirst[2] = {};
    UINT psCBNum[2] = {};

    explicit CBBlitStateGuard(ID3D11DeviceContext* c, ID3D11DeviceContext4* c4) : ctx(c), ctx1(c4) {
        ctx->OMGetRenderTargets(8, rtvs, &dsv);
        ctx->RSGetViewports(&numVPs, vps);
        ctx->VSGetShader(&vs, nullptr, nullptr);
        ctx->PSGetShader(&ps, nullptr, nullptr);
        ctx->GSGetShader(&gs, nullptr, nullptr);
        ctx->HSGetShader(&hs, nullptr, nullptr);
        ctx->DSGetShader(&ds, nullptr, nullptr);
        ctx->IAGetInputLayout(&il);
        ctx->IAGetPrimitiveTopology(&topo);
        ctx->RSGetState(&rs);
        ctx->OMGetDepthStencilState(&dss, &stencilRef);
        ctx->OMGetBlendState(&bs, blendFactor, &sampleMask);
        if (ctx1) ctx1->PSGetConstantBuffers1(0, 2, psCBs, psCBFirst, psCBNum);
        else      ctx->PSGetConstantBuffers(0, 2, psCBs);
    }

    ~CBBlitStateGuard() {
        ctx->OMSetRenderTargets(8, rtvs, dsv);
        ctx->RSSetViewports(numVPs, vps);
        ctx->VSSetShader(vs, nullptr, 0);
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->GSSetShader(gs, nullptr, 0);
        ctx->HSSetShader(hs, nullptr, 0);
        ctx->DSSetShader(ds, nullptr, 0);
        ctx->IASetInputLayout(il);
        ctx->IASetPrimitiveTopology(topo);
        ctx->RSSetState(rs);
        ctx->OMSetDepthStencilState(dss, stencilRef);
        ctx->OMSetBlendState(bs, blendFactor, sampleMask);
        if (ctx1) ctx1->PSSetConstantBuffers1(0, 2, psCBs, psCBFirst, psCBNum);
        else      ctx->PSSetConstantBuffers(0, 2, psCBs);

        for (auto* r : rtvs) if (r) r->Release();
        if (dsv) dsv->Release();
        if (vs) vs->Release();
        if (ps) ps->Release();
        if (gs) gs->Release();
        if (hs) hs->Release();
        if (ds) ds->Release();
        if (il) il->Release();
        if (rs) rs->Release();
        if (dss) dss->Release();
        if (bs) bs->Release();
        for (auto* b : psCBs) if (b) b->Release();
    }
};

} // namespace

bool DxrEngine::SharedTex::Create(ID3D11Device* d11, ID3D12Device* d12, uint32_t w, uint32_t h, DXGI_FORMAT fmt, bool wantRTV) {
    Release();
    if (!d11 || !d12 || w == 0 || h == 0) return false;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = fmt;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_RENDER_TARGET;
    td.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
    if (FAILED(d11->CreateTexture2D(&td, nullptr, &tex11)) || !tex11) {
        Release();
        return false;
    }
    if (FAILED(d11->CreateShaderResourceView(tex11, nullptr, &srv11)) || !srv11) {
        Release();
        return false;
    }
    if (wantRTV) {
        if (FAILED(d11->CreateRenderTargetView(tex11, nullptr, &rtv11)) || !rtv11) {
            Release();
            return false;
        }
    }

    IDXGIResource1* dxgiRes = nullptr;
    if (FAILED(tex11->QueryInterface(__uuidof(IDXGIResource1), (void**)&dxgiRes)) || !dxgiRes) {
        Release();
        return false;
    }
    HANDLE hShared = nullptr;
    HRESULT hr = dxgiRes->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &hShared);
    dxgiRes->Release();
    if (FAILED(hr) || !hShared) {
        Release();
        return false;
    }

    hr = d12->OpenSharedHandle(hShared, __uuidof(ID3D12Resource), (void**)&tex12);
    CloseHandle(hShared);
    if (FAILED(hr) || !tex12) {
        Release();
        return false;
    }
    return true;
}

void DxrEngine::SharedTex::Release() {
    if (tex12) { tex12->Release(); tex12 = nullptr; }
    if (rtv11) { rtv11->Release(); rtv11 = nullptr; }
    if (srv11) { srv11->Release(); srv11 = nullptr; }
    if (tex11) { tex11->Release(); tex11 = nullptr; }
}

ID3D12Resource* DxrEngine::CreateD12Buffer(uint64_t size, D3D12_HEAP_TYPE heapType,
                                           D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES initState) {
    if (!m_d12 || size == 0) return nullptr;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = heapType;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = size;
    rd.Height = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_UNKNOWN;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rd.Flags = flags;
    ID3D12Resource* res = nullptr;
    if (FAILED(m_d12->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, initState, nullptr,
                                              __uuidof(ID3D12Resource), (void**)&res))) {
        return nullptr;
    }
    return res;
}

bool DxrEngine::Init(ID3D11Device* d3d11Dev, ID3D11DeviceContext* d3d11Ctx, const std::wstring& dllDir) {
    m_d11 = d3d11Dev;
    m_ctx11 = d3d11Ctx;
    m_dllDir = dllDir;
    m_dumpDir = dllDir + L"\\open_lighting\\dump_dxr";
    CreateDirectoryW((dllDir + L"\\open_lighting").c_str(), nullptr);
    CreateDirectoryW(m_dumpDir.c_str(), nullptr);

    if (!m_d11 || !m_ctx11) return false;

    m_d11->QueryInterface(__uuidof(ID3D11Device5), (void**)&m_d11_5);
    m_ctx11->QueryInterface(__uuidof(ID3D11DeviceContext4), (void**)&m_ctx11_4);

    IDXGIDevice* dxgiDev = nullptr;
    IDXGIAdapter* adapter = nullptr;
    if (SUCCEEDED(m_d11->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgiDev)) && dxgiDev) {
        if (SUCCEEDED(dxgiDev->GetAdapter(&adapter)) && adapter) {
            DXGI_ADAPTER_DESC ad{};
            if (SUCCEEDED(adapter->GetDesc(&ad))) {
                m_adapterName = WideToUtf8(ad.Description);
            }
        }
        dxgiDev->Release();
    }

    if (!adapter || !m_d11_5 || !m_ctx11_4) {
        if (adapter) adapter->Release();
        Logger::Warn("DxrEngine: D3D11.4 Fence interop or DXGI adapter unavailable; staying on Stage-3 SSGI/SSR.");
        return false;
    }

    m_d3d12Module = LoadLibraryW(L"d3d12.dll");
    if (!m_d3d12Module) {
        adapter->Release();
        Logger::Warn("DxrEngine: d3d12.dll not available on this OS.");
        return false;
    }

    auto fnCreate12 = (PFN_D3D12CreateDevice)GetProcAddress(m_d3d12Module, "D3D12CreateDevice");
    if (!fnCreate12) {
        adapter->Release();
        return false;
    }

    HRESULT hr = fnCreate12(adapter, D3D_FEATURE_LEVEL_12_1, __uuidof(ID3D12Device5), (void**)&m_d12);
    adapter->Release();
    if (FAILED(hr) || !m_d12) {
        Logger::Warn("DxrEngine: D3D12CreateDevice(ID3D12Device5) failed (hr=0x%08X).", (unsigned)hr);
        return false;
    }

    D3D12_FEATURE_DATA_D3D12_OPTIONS5 opts5{};
    if (SUCCEEDED(m_d12->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &opts5, sizeof(opts5)))) {
        m_rtTier = (int)opts5.RaytracingTier;
    }
    if (m_rtTier < (int)D3D12_RAYTRACING_TIER_1_1) {
        Logger::Info("DxrEngine: GPU '%s' RaytracingTier=%d (< 1.1); Hardware DXR disabled.", m_adapterName.c_str(), m_rtTier);
        Shutdown();
        return false;
    }

    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (FAILED(m_d12->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue), (void**)&m_queue12)) ||
        FAILED(m_d12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), (void**)&m_alloc12)) ||
        FAILED(m_d12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_alloc12, nullptr, __uuidof(ID3D12GraphicsCommandList4), (void**)&m_cmd12))) {
        Logger::Error("DxrEngine: Failed to create D3D12 command objects.");
        Shutdown();
        return false;
    }
    m_cmd12->Close();

    if (FAILED(m_d12->CreateFence(0, D3D12_FENCE_FLAG_SHARED, __uuidof(ID3D12Fence), (void**)&m_fence12))) {
        Shutdown();
        return false;
    }
    HANDLE hFence = nullptr;
    if (FAILED(m_d12->CreateSharedHandle(m_fence12, nullptr, GENERIC_ALL, nullptr, &hFence)) || !hFence) {
        Shutdown();
        return false;
    }
    hr = m_d11_5->OpenSharedFence(hFence, __uuidof(ID3D11Fence), (void**)&m_fence11);
    CloseHandle(hFence);
    if (FAILED(hr) || !m_fence11) {
        Shutdown();
        return false;
    }
    m_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    if (!CreatePipelineObjects() || !CreateCBBlitResources()) {
        Logger::Error("DxrEngine: Failed to create V12 Zero-Stall DXR 1.1 Pipeline!");
        Shutdown();
        return false;
    }

    m_pendingDraws.reserve(kMaxInstances);
    m_dxrReady = true;
    Logger::Info("DxrEngine: V12 ZERO-STALL Hardware DXR Tier %d ENGINE READY on '%s'! GPU Instance Builder + Async Streaming Active!",
                 m_rtTier, m_adapterName.c_str());
    return true;
}

bool DxrEngine::CreateCBBlitResources() {
    ID3DBlob* vsBlob = nullptr;
    ID3DBlob* psBlob = nullptr;
    ID3DBlob* errBlob = nullptr;
    HRESULT hr = D3DCompile(kCBBlitHLSL, std::strlen(kCBBlitHLSL), "cb_blit", nullptr, nullptr,
                            "VS_CBBlit", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vsBlob, &errBlob);
    if (errBlob) { if (FAILED(hr)) Logger::Error("CBBlit VS err: %s", (const char*)errBlob->GetBufferPointer()); errBlob->Release(); errBlob = nullptr; }
    if (FAILED(hr) || !vsBlob) return false;

    hr = D3DCompile(kCBBlitHLSL, std::strlen(kCBBlitHLSL), "cb_blit", nullptr, nullptr,
                    "PS_CBBlit", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &psBlob, &errBlob);
    if (errBlob) { if (FAILED(hr)) Logger::Error("CBBlit PS err: %s", (const char*)errBlob->GetBufferPointer()); errBlob->Release(); errBlob = nullptr; }
    if (FAILED(hr) || !psBlob) { vsBlob->Release(); return false; }

    bool ok = SUCCEEDED(m_d11->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_cbBlitVS)) &&
              SUCCEEDED(m_d11->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &m_cbBlitPS));
    vsBlob->Release();
    psBlob->Release();
    if (!ok) return false;

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = 256;
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(m_d11->CreateBuffer(&cbd, nullptr, &m_cbBlitCB))) return false;

    D3D11_RASTERIZER_DESC rsd{};
    rsd.FillMode = D3D11_FILL_SOLID;
    rsd.CullMode = D3D11_CULL_NONE;
    rsd.DepthClipEnable = FALSE;
    if (FAILED(m_d11->CreateRasterizerState(&rsd, &m_cbBlitRS))) return false;

    D3D11_DEPTH_STENCIL_DESC dsd{};
    dsd.DepthEnable = FALSE;
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    if (FAILED(m_d11->CreateDepthStencilState(&dsd, &m_cbBlitDS))) return false;

    D3D11_BLEND_DESC bsd{};
    bsd.RenderTarget[0].BlendEnable = FALSE;
    bsd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(m_d11->CreateBlendState(&bsd, &m_cbBlitBS))) return false;

    return true;
}

bool DxrEngine::CreatePipelineObjects() {
    auto fnSerRoot = (PFN_D3D12SerializeRootSignature)GetProcAddress(m_d3d12Module, "D3D12SerializeRootSignature");
    if (!fnSerRoot) return false;

    // 1. Main Hardware DXR 1.1 RayQuery Compute Root Signature & PSO
    {
        D3D12_DESCRIPTOR_RANGE ranges[2] = {};
        ranges[0].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        ranges[0].NumDescriptors     = 5; // t1..t5
        ranges[0].BaseShaderRegister = 1;
        ranges[0].OffsetInDescriptorsFromTableStart = 0;

        ranges[1].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        ranges[1].NumDescriptors     = 3; // u0..u2
        ranges[1].BaseShaderRegister = 0;
        ranges[1].OffsetInDescriptorsFromTableStart = 5;

        D3D12_ROOT_PARAMETER params[3] = {};
        params[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[0].Descriptor.ShaderRegister = 0; // b0
        params[1].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[1].Descriptor.ShaderRegister = 0; // t0 (TLAS)
        params[2].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[2].DescriptorTable.NumDescriptorRanges = 2;
        params[2].DescriptorTable.pDescriptorRanges   = ranges;

        D3D12_STATIC_SAMPLER_DESC samp{};
        samp.Filter           = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        samp.AddressU         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.AddressV         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.AddressW         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.ComparisonFunc   = D3D12_COMPARISON_FUNC_NEVER;
        samp.MaxLOD           = D3D12_FLOAT32_MAX;
        samp.ShaderRegister   = 0;
        samp.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_ROOT_SIGNATURE_DESC rsd{};
        rsd.NumParameters     = 3;
        rsd.pParameters       = params;
        rsd.NumStaticSamplers = 1;
        rsd.pStaticSamplers   = &samp;

        ID3DBlob* sigBlob = nullptr;
        ID3DBlob* errBlob = nullptr;
        HRESULT hr = fnSerRoot(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sigBlob, &errBlob);
        if (errBlob) { if (FAILED(hr)) Logger::Error("DxrEngine RootSig err: %s", (const char*)errBlob->GetBufferPointer()); errBlob->Release(); }
        if (FAILED(hr) || !sigBlob) return false;

        hr = m_d12->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(),
                                        __uuidof(ID3D12RootSignature), (void**)&m_rootSig);
        sigBlob->Release();
        if (FAILED(hr) || !m_rootSig) return false;

        D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc{};
        psoDesc.pRootSignature     = m_rootSig;
        psoDesc.CS.pShaderBytecode = kEmbedded_dxr_raytrace_dxil;
        psoDesc.CS.BytecodeLength  = sizeof(kEmbedded_dxr_raytrace_dxil);
        if (FAILED(m_d12->CreateComputePipelineState(&psoDesc, __uuidof(ID3D12PipelineState), (void**)&m_pso)) || !m_pso) return false;
    }

    // 2. V12 Zero-Stall GPU Instance Builder Root Signature & PSO (CS_BuildInstanceDescs)
    {
        D3D12_DESCRIPTOR_RANGE cbTexRange{};
        cbTexRange.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        cbTexRange.NumDescriptors     = 1; // t1 (g_cbRingTex)
        cbTexRange.BaseShaderRegister = 1;
        cbTexRange.OffsetInDescriptorsFromTableStart = 0;

        D3D12_ROOT_PARAMETER params[4] = {};
        params[0].ParameterType            = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants.ShaderRegister = 0; // b0 (g_drawCount)
        params[0].Constants.Num32BitValues = 4;

        params[1].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[1].Descriptor.ShaderRegister = 0; // t0 (g_drawMeta StructuredBuffer)

        params[2].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[2].DescriptorTable.NumDescriptorRanges = 1;
        params[2].DescriptorTable.pDescriptorRanges   = &cbTexRange;

        params[3].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_UAV;
        params[3].Descriptor.ShaderRegister = 0; // u0 (g_outInstances RWByteAddressBuffer)

        D3D12_ROOT_SIGNATURE_DESC rsd{};
        rsd.NumParameters = 4;
        rsd.pParameters   = params;

        ID3DBlob* sigBlob = nullptr;
        ID3DBlob* errBlob = nullptr;
        HRESULT hr = fnSerRoot(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sigBlob, &errBlob);
        if (errBlob) { if (FAILED(hr)) Logger::Error("DxrEngine InstRootSig err: %s", (const char*)errBlob->GetBufferPointer()); errBlob->Release(); }
        if (FAILED(hr) || !sigBlob) return false;

        hr = m_d12->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(),
                                        __uuidof(ID3D12RootSignature), (void**)&m_instRootSig);
        sigBlob->Release();
        if (FAILED(hr) || !m_instRootSig) return false;

        D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc{};
        psoDesc.pRootSignature     = m_instRootSig;
        psoDesc.CS.pShaderBytecode = kEmbedded_dxr_instbuild_dxil;
        psoDesc.CS.BytecodeLength  = sizeof(kEmbedded_dxr_instbuild_dxil);
        if (FAILED(m_d12->CreateComputePipelineState(&psoDesc, __uuidof(ID3D12PipelineState), (void**)&m_instPso)) || !m_instPso) return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = 8; // 5 SRVs + 3 UAVs
    hd.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(m_d12->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), (void**)&m_srvUavHeap))) return false;
    m_descInc = m_d12->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    // 1-SRV Descriptor Heap for m_shCBRing (1024x256 RGBA32F zero-copy 2x2MB VS CB0 mirror!)
    D3D12_DESCRIPTOR_HEAP_DESC ihd{};
    ihd.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    ihd.NumDescriptors = 1;
    ihd.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(m_d12->CreateDescriptorHeap(&ihd, __uuidof(ID3D12DescriptorHeap), (void**)&m_instHeap))) return false;

    if (!m_shCBRing.Create(m_d11, m_d12, 1024, 256, DXGI_FORMAT_R32G32B32A32_FLOAT, true)) return false;
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format                  = DXGI_FORMAT_R32G32B32A32_FLOAT;
        sd.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
        sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sd.Texture2D.MipLevels     = 1;
        m_d12->CreateShaderResourceView(m_shCBRing.tex12, &sd, m_instHeap->GetCPUDescriptorHandleForHeapStart());
    }

    // Allocate persistent GPU work buffers
    m_frameCB        = CreateD12Buffer(sizeof(DxrFrameCBData), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
    m_drawMetaBuf    = CreateD12Buffer(kMaxInstances * sizeof(DrawMetaGPU), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
    m_tlasInstBuf    = CreateD12Buffer(kMaxInstances * sizeof(D3D12_RAYTRACING_INSTANCE_DESC), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    m_uploadRingSize = 24ULL * 1024ULL * 1024ULL;
    m_uploadRing     = CreateD12Buffer(m_uploadRingSize, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
    m_scratchBufSize = 24ULL * 1024ULL * 1024ULL;
    m_scratchBuf     = CreateD12Buffer(m_scratchBufSize, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);

    return (m_frameCB && m_drawMetaBuf && m_tlasInstBuf && m_uploadRing && m_scratchBuf);
}

bool DxrEngine::EnsureSharedTargets(uint32_t w, uint32_t h) {
    if (w == 0 || h == 0) return false;
    if (m_rtW == w && m_rtH == h && m_shOutRTGI.srv11) return true;

    if (!WaitForD3D12Idle()) return false;
    ReleaseSharedTargets();

    bool ok = true;
    ok &= m_shDepthNorm.Create(m_d11, m_d12, w, h, DXGI_FORMAT_R32G32B32A32_FLOAT);
    ok &= m_shHDR.Create(m_d11, m_d12, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT);
    ok &= m_shAlbedoAO.Create(m_d11, m_d12, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT);
    ok &= m_shSpecGloss.Create(m_d11, m_d12, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT);
    ok &= m_shSceneMeta.Create(m_d11, m_d12, 8, 1, DXGI_FORMAT_R32G32B32A32_FLOAT);
    ok &= m_shOutRTGI.Create(m_d11, m_d12, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT);
    ok &= m_shOutRTR.Create(m_d11, m_d12, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT);
    ok &= m_shOutRTShadow.Create(m_d11, m_d12, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT);

    if (!ok) {
        ReleaseSharedTargets();
        return false;
    }

    D3D12_CPU_DESCRIPTOR_HANDLE hCpu = m_srvUavHeap->GetCPUDescriptorHandleForHeapStart();
    auto writeSRV = [&](UINT idx, ID3D12Resource* res, DXGI_FORMAT fmt) {
        D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format                  = fmt;
        sd.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
        sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sd.Texture2D.MipLevels     = 1;
        D3D12_CPU_DESCRIPTOR_HANDLE dst{ hCpu.ptr + (SIZE_T)idx * m_descInc };
        m_d12->CreateShaderResourceView(res, &sd, dst);
    };
    auto writeUAV = [&](UINT idx, ID3D12Resource* res, DXGI_FORMAT fmt) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format        = fmt;
        ud.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        D3D12_CPU_DESCRIPTOR_HANDLE dst{ hCpu.ptr + (SIZE_T)idx * m_descInc };
        m_d12->CreateUnorderedAccessView(res, nullptr, &ud, dst);
    };

    writeSRV(0, m_shDepthNorm.tex12, DXGI_FORMAT_R32G32B32A32_FLOAT);
    writeSRV(1, m_shHDR.tex12,       DXGI_FORMAT_R16G16B16A16_FLOAT);
    writeSRV(2, m_shAlbedoAO.tex12,  DXGI_FORMAT_R16G16B16A16_FLOAT);
    writeSRV(3, m_shSpecGloss.tex12, DXGI_FORMAT_R16G16B16A16_FLOAT);
    writeSRV(4, m_shSceneMeta.tex12, DXGI_FORMAT_R32G32B32A32_FLOAT);
    writeUAV(5, m_shOutRTGI.tex12,     DXGI_FORMAT_R16G16B16A16_FLOAT);
    writeUAV(6, m_shOutRTR.tex12,      DXGI_FORMAT_R16G16B16A16_FLOAT);
    writeUAV(7, m_shOutRTShadow.tex12, DXGI_FORMAT_R16G16B16A16_FLOAT);

    m_rtW = w;
    m_rtH = h;
    Logger::Info("DxrEngine: Allocated Zero-Copy Shared DXR Targets (%ux%u, 8 textures D3D11<->D3D12).", w, h);
    return true;
}

void DxrEngine::ReleaseSharedTargets() {
    m_shDepthNorm.Release();
    m_shHDR.Release();
    m_shAlbedoAO.Release();
    m_shSpecGloss.Release();
    m_shSceneMeta.Release();
    m_shOutRTGI.Release();
    m_shOutRTR.Release();
    m_shOutRTShadow.Release();
    m_rtW = m_rtH = 0;
}

bool DxrEngine::WaitForD3D12Idle() {
    if (!m_d12 || !m_fence12) return false;
    HRESULT rem = m_d12->GetDeviceRemovedReason();
    if (FAILED(rem)) {
        Logger::Error("DxrEngine: D3D12 device removed (hr=0x%08X)! Disabling DXR safely.", (unsigned)rem);
        m_dxrReady = false;
        return false;
    }
    if (m_lastSubmittedFence == 0) return true;
    if (m_fence12->GetCompletedValue() < m_lastSubmittedFence) {
        if (m_fenceEvent) {
            if (FAILED(m_fence12->SetEventOnCompletion(m_lastSubmittedFence, m_fenceEvent))) {
                m_dxrReady = false;
                return false;
            }
            DWORD wr = WaitForSingleObject(m_fenceEvent, 1500);
            if (wr != WAIT_OBJECT_0) {
                Logger::Error("DxrEngine: D3D12 fence timeout (wr=%lu, cur=%llu, target=%llu, removed=0x%08X)! Disabling DXR safely.",
                              (unsigned long)wr, (unsigned long long)m_fence12->GetCompletedValue(),
                              (unsigned long long)m_lastSubmittedFence, (unsigned)m_d12->GetDeviceRemovedReason());
                m_dxrReady = false;
                return false;
            }
        }
    }
    return true;
}

void DxrEngine::ReleasePendingDrawRefs() {
    for (auto& d : m_pendingDraws) {
        if (d.key.vb) d.key.vb->Release();
        if (d.key.ib) d.key.ib->Release();
    }
    m_pendingDraws.clear();
    for (auto* cb : m_activeCBs) {
        if (cb) cb->Release();
    }
    m_activeCBs.clear();
}

void DxrEngine::ReleaseAsyncSlots() {
    for (size_t i = 0; i < kAsyncUploadSlots; ++i) {
        if (m_asyncSlots[i].srcD11) { m_asyncSlots[i].srcD11->Release(); m_asyncSlots[i].srcD11 = nullptr; }
        if (m_asyncSlots[i].staging) { m_asyncSlots[i].staging->Release(); m_asyncSlots[i].staging = nullptr; }
        m_asyncSlots[i].stagingCap = 0;
        m_asyncSlots[i].byteWidth = 0;
        m_asyncSlots[i].inFlight = false;
    }
}

void DxrEngine::EvictStaleCaches() {
    // Generous RTX 4070 VRAM budget (256MB static VB/IB + 160MB BLAS) — zero cache thrashing in dense cities like Florence!
    constexpr uint32_t kMaxIdleFrames = 300;
    constexpr uint64_t kMaxBufVRAM    = 256ULL * 1024ULL * 1024ULL;
    constexpr uint64_t kMaxBLASVRAM   = 160ULL * 1024ULL * 1024ULL;

    for (auto it = m_blasCache.begin(); it != m_blasCache.end(); ) {
        bool stale = (m_frameNumber > it->second.lastUsedFrame + kMaxIdleFrames) ||
                     (m_totalCachedBLASBytes > kMaxBLASVRAM && m_frameNumber > it->second.lastUsedFrame + 90);
        if (stale) {
            if (it->second.blas) it->second.blas->Release();
            m_totalCachedBLASBytes = (m_totalCachedBLASBytes >= it->second.blasBytes) ? (m_totalCachedBLASBytes - it->second.blasBytes) : 0;
            it = m_blasCache.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = m_bufCache.begin(); it != m_bufCache.end(); ) {
        bool stale = (m_frameNumber > it->second.lastUsedFrame + kMaxIdleFrames) ||
                     (m_totalCachedBufBytes > kMaxBufVRAM && m_frameNumber > it->second.lastUsedFrame + 90);
        if (stale) {
            ID3D11Buffer* deadPtr = it->first;
            for (auto bit = m_blasCache.begin(); bit != m_blasCache.end(); ) {
                if (bit->first.vb == deadPtr || bit->first.ib == deadPtr) {
                    if (bit->second.blas) bit->second.blas->Release();
                    m_totalCachedBLASBytes = (m_totalCachedBLASBytes >= bit->second.blasBytes) ? (m_totalCachedBLASBytes - bit->second.blasBytes) : 0;
                    bit = m_blasCache.erase(bit);
                } else {
                    ++bit;
                }
            }
            if (it->second.d12Res) it->second.d12Res->Release();
            if (it->second.d11Ref) it->second.d11Ref->Release();
            m_totalCachedBufBytes = (m_totalCachedBufBytes >= it->second.byteWidth) ? (m_totalCachedBufBytes - it->second.byteWidth) : 0;
            it = m_bufCache.erase(it);
        } else {
            ++it;
        }
    }
}

void DxrEngine::ReleaseTempStaging() {
    if (m_tmpCBStaging) { m_tmpCBStaging->Release(); m_tmpCBStaging = nullptr; m_tmpCBStagingSize = 0; }
    if (m_tmpVBStaging) { m_tmpVBStaging->Release(); m_tmpVBStaging = nullptr; }
}

void DxrEngine::Shutdown() {
    (void)WaitForD3D12Idle();
    ReleasePendingDrawRefs();
    ReleaseAsyncSlots();
    ReleaseTempStaging();
    ReleaseSharedTargets();
    m_shCBRing.Release();

    for (auto& kv : m_blasCache) {
        if (kv.second.blas) kv.second.blas->Release();
    }
    m_blasCache.clear();
    m_totalCachedBLASBytes = 0;

    for (auto& kv : m_bufCache) {
        if (kv.second.d12Res) kv.second.d12Res->Release();
        if (kv.second.d11Ref) kv.second.d11Ref->Release();
    }
    m_bufCache.clear();
    m_totalCachedBufBytes = 0;

    auto rel = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
    rel(m_cbBlitBS);
    rel(m_cbBlitDS);
    rel(m_cbBlitRS);
    rel(m_cbBlitCB);
    rel(m_cbBlitPS);
    rel(m_cbBlitVS);
    rel(m_tlasBuf); m_tlasBufSize = 0;
    rel(m_tlasInstBuf);
    rel(m_drawMetaBuf);
    rel(m_instHeap);
    rel(m_instPso);
    rel(m_instRootSig);
    rel(m_scratchBuf); m_scratchBufSize = 0;
    rel(m_uploadRing); m_uploadRingSize = 0;
    rel(m_frameCB);
    rel(m_srvUavHeap);
    rel(m_pso);
    rel(m_rootSig);
    rel(m_fence11);
    rel(m_fence12);
    if (m_fenceEvent) { CloseHandle(m_fenceEvent); m_fenceEvent = nullptr; }
    rel(m_cmd12);
    rel(m_alloc12);
    rel(m_queue12);
    rel(m_d12);
    rel(m_ctx11_4);
    rel(m_d11_5);
    if (m_d3d12Module) { FreeLibrary(m_d3d12Module); m_d3d12Module = nullptr; }
    m_d11 = nullptr;
    m_ctx11 = nullptr;
    m_dxrReady = false;
    m_ranThisFrame = false;
    m_rtTier = 0;
    {
        std::lock_guard<std::mutex> lk(m_layoutMutex);
        m_layouts.clear();
    }
}

void DxrEngine::RegisterInputLayout(ID3D11InputLayout* layout,
                                    const D3D11_INPUT_ELEMENT_DESC* descs,
                                    UINT numElements) {
    if (!layout || !descs || numElements == 0) return;
    TrackedInputLayout info;
    UINT runningOffsets[16] = {};
    bool hasPerInstance = false;
    bool hasSkinning    = false;

    for (UINT i = 0; i < numElements; ++i) {
        const auto& e = descs[i];
        UINT slot = (e.InputSlot < 16) ? e.InputSlot : 0;
        UINT off  = (e.AlignedByteOffset == D3D11_APPEND_ALIGNED_ELEMENT) ? runningOffsets[slot] : e.AlignedByteOffset;
        UINT elemBytes = 12;
        switch (e.Format) {
        case DXGI_FORMAT_R32G32B32A32_FLOAT: case DXGI_FORMAT_R32G32B32A32_UINT: case DXGI_FORMAT_R32G32B32A32_SINT: elemBytes = 16; break;
        case DXGI_FORMAT_R32G32B32_FLOAT:    case DXGI_FORMAT_R32G32B32_UINT:    elemBytes = 12; break;
        case DXGI_FORMAT_R32G32_FLOAT:       case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_SNORM: case DXGI_FORMAT_R16G16B16A16_UNORM:
        case DXGI_FORMAT_R16G16B16A16_SINT:  case DXGI_FORMAT_R16G16B16A16_UINT: elemBytes = 8; break;
        default: elemBytes = 4; break;
        }
        runningOffsets[slot] = off + elemBytes;

        if (e.InputSlotClass == D3D11_INPUT_PER_INSTANCE_DATA) hasPerInstance = true;
        if (e.SemanticName && (_stricmp(e.SemanticName, "BLENDINDICES") == 0 || _stricmp(e.SemanticName, "BLENDWEIGHT") == 0)) {
            hasSkinning = true;
        }

        char piece[96];
        snprintf(piece, sizeof(piece), "%s%u:s%u@%u(fmt=%u,cls=%u)",
                 e.SemanticName ? e.SemanticName : "?", e.SemanticIndex,
                 e.InputSlot, off, (unsigned)e.Format, (unsigned)e.InputSlotClass);
        if (!info.summary.empty()) info.summary += ", ";
        info.summary += piece;

        if (info.posSlot < 0 && e.SemanticName && _stricmp(e.SemanticName, "POSITION") == 0 && e.SemanticIndex == 0) {
            info.posSlot   = (int)e.InputSlot;
            info.posOffset = off;
            info.posFormat = e.Format;
        }
    }

    // Strict rigid opaque 3D geometry only: pure R32G32B32_FLOAT in slot 0, NO instanced stream-1 billboards, NO bone-skinned bind-pose meshes!
    info.isRigidOpaqueCandidate = (!hasPerInstance && !hasSkinning && info.posSlot == 0 && info.posFormat == DXGI_FORMAT_R32G32B32_FLOAT);

    std::lock_guard<std::mutex> lk(m_layoutMutex);
    m_layouts[layout] = std::move(info);
}

void DxrEngine::BeginFrame(uint32_t frameNumber) {
    m_frameNumber = frameNumber;
    m_ranThisFrame = false;
    m_nextCBSlot = 0;
    m_discardHitsThisFrame = 0;
    ReleasePendingDrawRefs();

    if (m_dumpRequested) {
        m_dumpRequested = false;
        m_dumpingFrame = true;
        m_dumpRows.clear();
        m_dumpRows.reserve(2048);
        m_dumpByVS.clear();
        Logger::Info("DxrEngine: Starting 1-frame ETS2 3D G-Buffer geometry & vertex shader capture...");
    }
}

void DxrEngine::EndFrame() {
    ReleasePendingDrawRefs();
    if (m_dumpingFrame) {
        m_dumpingFrame = false;
        DumpReportToDisk();
        ReleaseTempStaging();
        m_dumpRows.clear();
        m_dumpByVS.clear();
    }
}

void DxrEngine::OnGBufferDrawIndexed(ID3D11DeviceContext* ctx,
                                     uint32_t indexCount,
                                     uint32_t startIndex,
                                     int32_t  baseVertex) {
    if (!m_dxrReady || m_ranThisFrame || !ctx || indexCount < 3 || (indexCount % 3) != 0 || m_pendingDraws.size() >= kMaxInstances) return;

    // 1. Strictly accept TRIANGLELIST only (skip lines/strips/wires)
    D3D11_PRIMITIVE_TOPOLOGY topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    ctx->IAGetPrimitiveTopology(&topo);
    if (topo != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST) return;

    // 2. Strictly reject transparent/decal/overlay draws (DepthWrite==0 or BlendEnable==TRUE)!
    //    Eliminates road decals, skidmarks, shadow-receiver overlays & sky shells that self-shadow open asphalt!
    {
        ID3D11DepthStencilState* dss = nullptr;
        UINT sref = 0;
        ctx->OMGetDepthStencilState(&dss, &sref);
        if (dss) {
            D3D11_DEPTH_STENCIL_DESC dsd{};
            dss->GetDesc(&dsd);
            dss->Release();
            if (!dsd.DepthEnable || dsd.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ZERO) return;
        }
        ID3D11BlendState* bs = nullptr;
        FLOAT bf[4] = {};
        UINT sm = 0;
        ctx->OMGetBlendState(&bs, bf, &sm);
        if (bs) {
            D3D11_BLEND_DESC bsd{};
            bs->GetDesc(&bsd);
            bs->Release();
            if (bsd.RenderTarget[0].BlendEnable) return;
        }
    }

    // 3. Strictly accept rigid non-instanced non-skinned R32G32B32_FLOAT layouts
    ID3D11InputLayout* il = nullptr;
    ctx->IAGetInputLayout(&il);
    if (!il) return;

    TrackedInputLayout layoutInfo;
    {
        std::lock_guard<std::mutex> lk(m_layoutMutex);
        auto it = m_layouts.find(il);
        if (it == m_layouts.end()) { il->Release(); return; }
        layoutInfo = it->second;
    }
    il->Release();
    if (!layoutInfo.isRigidOpaqueCandidate) return;

    ID3D11Buffer* vb = nullptr;
    UINT vbStride = 0, vbOffset = 0;
    ctx->IAGetVertexBuffers(0, 1, &vb, &vbStride, &vbOffset);
    if (!vb || vbStride < 12) { if (vb) vb->Release(); return; }

    ID3D11Buffer* ib = nullptr;
    DXGI_FORMAT ibFmt = DXGI_FORMAT_UNKNOWN;
    UINT ibOffset = 0;
    ctx->IAGetIndexBuffer(&ib, &ibFmt, &ibOffset);
    if (!ib || (ibFmt != DXGI_FORMAT_R16_UINT && ibFmt != DXGI_FORMAT_R32_UINT)) {
        vb->Release();
        if (ib) ib->Release();
        return;
    }

    ID3D11Buffer* cb0 = nullptr;
    UINT firstC = 0, numC = 16;
    if (m_ctx11_4) {
        m_ctx11_4->VSGetConstantBuffers1(0, 1, &cb0, &firstC, &numC);
    } else {
        ctx->VSGetConstantBuffers(0, 1, &cb0);
    }
    if (!cb0) {
        vb->Release();
        ib->Release();
        return;
    }

    PendingDraw pd;
    pd.key.vb         = vb; // transfers AddRef
    pd.key.ib         = ib; // transfers AddRef
    pd.key.startIndex = startIndex;
    pd.key.indexCount = indexCount;
    pd.key.baseVertex = baseVertex;
    pd.key.vbStride   = vbStride;
    pd.key.vbOffset   = vbOffset;
    pd.key.ibOffset   = ibOffset;
    pd.key.posOffset  = (uint16_t)layoutInfo.posOffset;
    pd.key.posFmt     = (uint8_t)layoutInfo.posFormat;
    pd.key.ibFmt      = (uint8_t)ibFmt;
    pd.cb0            = cb0;
    pd.cb0FirstConst  = firstC;

    bool knownCB = false;
    for (auto* existing : m_activeCBs) {
        if (existing == cb0) { knownCB = true; break; }
    }
    if (!knownCB) {
        m_activeCBs.push_back(cb0); // transfers AddRef
    } else {
        cb0->Release();
    }

    m_pendingDraws.push_back(pd);
}

void DxrEngine::OnBeforeMapDiscard(ID3D11DeviceContext* ctx, ID3D11Resource* res) {
    if (!m_dxrReady || !ctx || !res || m_pendingDraws.empty()) return;
    for (auto* cb : m_activeCBs) {
        if (res == (ID3D11Resource*)cb) {
            m_discardHitsThisFrame++;
            BlitPendingCBToGPU(ctx, cb, true);
            break;
        }
    }
}

void DxrEngine::BlitPendingCBToGPU(ID3D11DeviceContext* ctx, ID3D11Buffer* targetCB, bool advanceSlotAfter) {
    if (!ctx || !targetCB || !m_shCBRing.rtv11 || !m_cbBlitPS || m_pendingDraws.empty()) return;

    D3D11_BUFFER_DESC bd{};
    targetCB->GetDesc(&bd);
    if (bd.ByteWidth < 64 || bd.ByteWidth > 2 * 1024 * 1024) return;
    const uint32_t totalConsts = bd.ByteWidth / 16u;

    // Identify ONLY the 64KB chunks (4096 float4s each) actually referenced by unresolved draws (~8..11 chunks/frame!)
    uint32_t chunkMask = 0;
    const uint8_t slot = (uint8_t)std::min<uint32_t>(m_nextCBSlot, 1u);
    for (auto& d : m_pendingDraws) {
        if (d.cbCaptured || d.cb0 != targetCB) continue;
        d.cbCaptured  = true;
        d.cbSlot      = slot;
        d.cbMaxConsts = totalConsts;
        if (d.cb0FirstConst < totalConsts) {
            uint32_t c0 = d.cb0FirstConst >> 12; // / 4096
            uint32_t c1 = std::min<uint32_t>(d.cb0FirstConst + 7u, totalConsts - 1u) >> 12;
            if (c0 < 32u) chunkMask |= (1u << c0);
            if (c1 < 32u) chunkMask |= (1u << c1);
        }
    }
    if (chunkMask == 0) return;

    // Pure GPU-to-GPU blit into shared 1024x256 RGBA32F texture (~0.03ms total, ZERO CPU Map(READ) stall!)
    CBBlitStateGuard guard(ctx, m_ctx11_4);

    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(m_cbBlitVS, nullptr, 0);
    ctx->PSSetShader(m_cbBlitPS, nullptr, 0);
    ctx->GSSetShader(nullptr, nullptr, 0);
    ctx->HSSetShader(nullptr, nullptr, 0);
    ctx->DSSetShader(nullptr, nullptr, 0);
    ctx->RSSetState(m_cbBlitRS);
    ctx->OMSetDepthStencilState(m_cbBlitDS, 0);
    ctx->OMSetBlendState(m_cbBlitBS, nullptr, 0xFFFFFFFF);
    ctx->OMSetRenderTargets(1, &m_shCBRing.rtv11, nullptr);

    for (uint32_t c = 0; c < 32u; ++c) {
        if ((chunkMask & (1u << c)) == 0) continue;
        UINT firstC = c * 4096u;
        if (firstC >= totalConsts) break;
        UINT remC = totalConsts - firstC;
        UINT numC = std::min<UINT>(4096u, ((remC + 15u) & ~15u));
        if (numC == 0) numC = 16u;

        uint32_t rowBase = (uint32_t)slot * 128u + c * 4u;
        D3D11_MAPPED_SUBRESOURCE ms{};
        if (SUCCEEDED(ctx->Map(m_cbBlitCB, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            uint32_t vals[4] = { rowBase, 0, 0, 0 };
            std::memcpy(ms.pData, vals, sizeof(vals));
            ctx->Unmap(m_cbBlitCB, 0);
        }

        if (firstC == 0 && totalConsts <= 4096u) {
            ID3D11Buffer* cbs[2] = { targetCB, m_cbBlitCB };
            ctx->PSSetConstantBuffers(0, 2, cbs);
        } else if (m_ctx11_4) {
            ID3D11Buffer* cbs[2] = { targetCB, m_cbBlitCB };
            UINT fArr[2] = { firstC, 0u };
            UINT nArr[2] = { numC, 16u };
            m_ctx11_4->PSSetConstantBuffers1(0, 2, cbs, fArr, nArr);
        } else {
            break;
        }

        D3D11_VIEWPORT vp{ 0.0f, (float)rowBase, 1024.0f, 4.0f, 0.0f, 1.0f };
        ctx->RSSetViewports(1, &vp);
        ctx->Draw(3, 0);
    }

    if (advanceSlotAfter && m_nextCBSlot < 1u) {
        m_nextCBSlot++;
    }
}

DxrExecuteOutput DxrEngine::ExecuteHardwareRayTrace(ID3D11DeviceContext* ctx,
                                                    const DxrExecuteInput& in,
                                                    const LightingConfig& cfg) {
    DxrExecuteOutput out{};
    if (!m_dxrReady || !ctx || !cfg.enabled || !cfg.enableHardwareDXR) return out;
    if (!in.halfDepthNormTex || !in.halfHDRTex || !in.halfAlbedoTex || !in.halfSpecTex || !in.sceneMeta8x1Tex) return out;
    if (m_pendingDraws.empty()) return out;

    // Step 0: Blit ALL remaining active VS cb0 chunks GPU-to-GPU into shared m_shCBRing (0.03ms, ZERO CPU stall!)
    for (size_t i = 0; i < m_activeCBs.size(); ++i) {
        if (m_activeCBs[i]) {
            BlitPendingCBToGPU(ctx, m_activeCBs[i], (i + 1 < m_activeCBs.size()));
        }
    }

    if (!EnsureSharedTargets(in.halfW, in.halfH)) return out;
    if (!WaitForD3D12Idle()) return out;

    if ((m_frameNumber % 120) == 0) {
        EvictStaleCaches();
    }

    // Step 1: Copy D3D11 half-res G-Buffer, HDR & 8x1 SceneMeta into zero-copy shared textures (~0.08ms GPU-to-GPU!)
    ctx->CopyResource(m_shDepthNorm.tex11, in.halfDepthNormTex);
    ctx->CopyResource(m_shHDR.tex11,       in.halfHDRTex);
    ctx->CopyResource(m_shAlbedoAO.tex11,  in.halfAlbedoTex);
    ctx->CopyResource(m_shSpecGloss.tex11, in.halfSpecTex);
    ctx->CopyResource(m_shSceneMeta.tex11, in.sceneMeta8x1Tex);

    // Step 2: Reset D3D12 command allocator & list
    if (FAILED(m_alloc12->Reset()) || FAILED(m_cmd12->Reset(m_alloc12, nullptr))) {
        return out;
    }

    // Step 3A: HARVEST completed non-blocking Async VB/IB transfers (D3D11_MAP_FLAG_DO_NOT_WAIT -> 0.00ms CPU stall!)
    uint8_t* uploadBase = nullptr;
    uint64_t uploadCursor = 0;
    std::vector<ID3D12Resource*> newlyUploadedBufs;

    for (size_t s = 0; s < kAsyncUploadSlots; ++s) {
        auto& slot = m_asyncSlots[s];
        if (!slot.inFlight) continue;

        // Already cached by another path? Clean up!
        if (m_bufCache.find(slot.srcD11) != m_bufCache.end()) {
            slot.srcD11->Release();
            slot.srcD11 = nullptr;
            slot.inFlight = false;
            continue;
        }

        D3D11_MAPPED_SUBRESOURCE ms{};
        if (FAILED(ctx->Map(slot.staging, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &ms))) {
            continue; // Still copying on GPU -> check next frame without stalling CPU for even 1 microsecond!
        }

        uint64_t alignedOff = AlignUp(uploadCursor, 256);
        if (alignedOff + slot.byteWidth <= m_uploadRingSize) {
            ID3D12Resource* d12Res = CreateD12Buffer(slot.byteWidth, D3D12_HEAP_TYPE_DEFAULT,
                                                     D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
            if (d12Res) {
                if (!uploadBase) {
                    if (FAILED(m_uploadRing->Map(0, nullptr, (void**)&uploadBase))) {
                        d12Res->Release();
                        ctx->Unmap(slot.staging, 0);
                        continue;
                    }
                }
                std::memcpy(uploadBase + alignedOff, ms.pData, slot.byteWidth);
                m_cmd12->CopyBufferRegion(d12Res, 0, m_uploadRing, alignedOff, slot.byteWidth);
                uploadCursor = alignedOff + slot.byteWidth;
                newlyUploadedBufs.push_back(d12Res);

                CachedBuf cb{ slot.srcD11, d12Res, slot.byteWidth, m_frameNumber }; // transfers AddRef from slot!
                m_totalCachedBufBytes += slot.byteWidth;
                m_bufCache.emplace(slot.srcD11, cb);

                slot.srcD11 = nullptr;
                slot.inFlight = false;
            }
        }
        ctx->Unmap(slot.staging, 0);
    }
    if (uploadBase) {
        m_uploadRing->Unmap(0, nullptr);
        uploadBase = nullptr;
    }

    // Step 3B: Enqueue any missing static VBs/IBs into free async staging slots (pure GPU CopySubresourceRegion, ZERO wait!)
    auto isAlreadyInFlight = [&](ID3D11Buffer* b) -> bool {
        for (size_t s = 0; s < kAsyncUploadSlots; ++s) {
            if (m_asyncSlots[s].inFlight && m_asyncSlots[s].srcD11 == b) return true;
        }
        return false;
    };
    auto queueAsyncMirror = [&](ID3D11Buffer* d11Buf) {
        if (!d11Buf || m_bufCache.find(d11Buf) != m_bufCache.end() || isAlreadyInFlight(d11Buf)) return;
        size_t freeIdx = kAsyncUploadSlots;
        for (size_t s = 0; s < kAsyncUploadSlots; ++s) {
            if (!m_asyncSlots[s].inFlight) { freeIdx = s; break; }
        }
        if (freeIdx >= kAsyncUploadSlots) return;

        D3D11_BUFFER_DESC bd{};
        d11Buf->GetDesc(&bd);
        if (bd.Usage == D3D11_USAGE_DYNAMIC || bd.ByteWidth == 0 || bd.ByteWidth > 12 * 1024 * 1024) return;

        auto& slot = m_asyncSlots[freeIdx];
        if (!slot.staging || slot.stagingCap < bd.ByteWidth) {
            if (slot.staging) { slot.staging->Release(); slot.staging = nullptr; slot.stagingCap = 0; }
            UINT allocSz = std::max<UINT>(bd.ByteWidth, 256u * 1024u);
            D3D11_BUFFER_DESC sd{};
            sd.ByteWidth      = allocSz;
            sd.Usage          = D3D11_USAGE_STAGING;
            sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (SUCCEEDED(m_d11->CreateBuffer(&sd, nullptr, &slot.staging))) {
                slot.stagingCap = allocSz;
            }
        }
        if (!slot.staging) return;

        D3D11_BOX box{ 0, 0, 0, bd.ByteWidth, 1, 1 };
        ctx->CopySubresourceRegion(slot.staging, 0, 0, 0, 0, d11Buf, 0, &box);
        d11Buf->AddRef();
        slot.srcD11      = d11Buf;
        slot.byteWidth   = bd.ByteWidth;
        slot.queuedFrame = m_frameNumber;
        slot.inFlight    = true;
    };

    struct ReadyDraw {
        const PendingDraw* pd;
        CachedBuf* vbMirror;
        CachedBuf* ibMirror;
    };
    std::vector<ReadyDraw> readyDraws;
    readyDraws.reserve(m_pendingDraws.size());

    for (const auto& d : m_pendingDraws) {
        if (!d.cbCaptured) continue;
        auto vit = m_bufCache.find(d.key.vb);
        auto iit = m_bufCache.find(d.key.ib);
        if (vit != m_bufCache.end() && iit != m_bufCache.end()) {
            vit->second.lastUsedFrame = m_frameNumber;
            iit->second.lastUsedFrame = m_frameNumber;
            readyDraws.push_back({ &d, &vit->second, &iit->second });
        } else {
            if (vit == m_bufCache.end()) queueAsyncMirror(d.key.vb);
            if (iit == m_bufCache.end()) queueAsyncMirror(d.key.ib);
        }
    }

    // Transition newly harvested D3D12 VB/IB mirrors COPY_DEST -> NON_PIXEL_SHADER_RESOURCE before BLAS builds!
    if (!newlyUploadedBufs.empty()) {
        std::vector<D3D12_RESOURCE_BARRIER> bars(newlyUploadedBufs.size());
        for (size_t k = 0; k < newlyUploadedBufs.size(); ++k) {
            bars[k].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            bars[k].Transition.pResource   = newlyUploadedBufs[k];
            bars[k].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
            bars[k].Transition.StateAfter  = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            bars[k].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        }
        m_cmd12->ResourceBarrier((UINT)bars.size(), bars.data());
    }

    // Step 4: Budgeted persistent BLAS builds (up to 32 new sub-meshes/frame -> 0 builds/frame once cached!)
    uint64_t scratchCursor = 0;
    uint32_t newBLASThisFrame = 0;
    constexpr uint32_t kMaxNewBLASPerFrame = 32;
    bool builtAnyBLAS = false;
    std::vector<DrawMetaGPU> drawMetas;
    drawMetas.reserve(readyDraws.size());
    uint64_t activeTris = 0;

    for (const auto& rd : readyDraws) {
        const auto& k = rd.pd->key;
        auto bit = m_blasCache.find(k);
        CachedBLAS* blasEntry = nullptr;

        if (bit != m_blasCache.end()) {
            bit->second.lastUsedFrame = m_frameNumber;
            blasEntry = &bit->second;
        } else if (newBLASThisFrame < kMaxNewBLASPerFrame) {
            uint32_t idxBytes    = (k.ibFmt == (uint8_t)DXGI_FORMAT_R32_UINT) ? 4u : 2u;
            uint32_t triIdxCount = (k.indexCount / 3u) * 3u;
            uint64_t ibStart     = (uint64_t)k.ibOffset + (uint64_t)k.startIndex * idxBytes;
            uint64_t ibNeeded    = ibStart + (uint64_t)triIdxCount * idxBytes;
            int64_t  vbStart     = (int64_t)k.vbOffset + (int64_t)k.baseVertex * (int64_t)k.vbStride + (int64_t)k.posOffset;
            bool     alignOk     = (triIdxCount >= 3) && (k.vbStride >= 12u) &&
                                   ((ibStart % idxBytes) == 0) && (vbStart >= 0) &&
                                   (((uint64_t)vbStart % 4u) == 0) && ((k.vbStride % 4u) == 0);
            if (alignOk && ibNeeded <= rd.ibMirror->byteWidth && (uint64_t)vbStart + k.vbStride <= rd.vbMirror->byteWidth) {
                uint32_t vCount = (uint32_t)((rd.vbMirror->byteWidth - (uint64_t)vbStart) / k.vbStride);
                if (vCount >= 3) {
                    D3D12_RAYTRACING_GEOMETRY_DESC gd{};
                    gd.Type  = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
                    gd.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
                    gd.Triangles.IndexBuffer               = rd.ibMirror->d12Res->GetGPUVirtualAddress() + ibStart;
                    gd.Triangles.IndexCount                = triIdxCount;
                    gd.Triangles.IndexFormat               = (DXGI_FORMAT)k.ibFmt;
                    gd.Triangles.VertexBuffer.StartAddress = rd.vbMirror->d12Res->GetGPUVirtualAddress() + (uint64_t)vbStart;
                    gd.Triangles.VertexBuffer.StrideInBytes = k.vbStride;
                    gd.Triangles.VertexFormat              = DXGI_FORMAT_R32G32B32_FLOAT;
                    gd.Triangles.VertexCount               = vCount;

                    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS bi{};
                    bi.Type           = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
                    bi.Flags          = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
                    bi.NumDescs       = 1;
                    bi.DescsLayout    = D3D12_ELEMENTS_LAYOUT_ARRAY;
                    bi.pGeometryDescs = &gd;

                    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO pinfo{};
                    m_d12->GetRaytracingAccelerationStructurePrebuildInfo(&bi, &pinfo);

                    uint64_t scOff = AlignUp(scratchCursor, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT);
                    if (pinfo.ResultDataMaxSizeInBytes > 0 && pinfo.ScratchDataSizeInBytes > 0 &&
                        scOff + pinfo.ScratchDataSizeInBytes <= m_scratchBufSize - (4ULL * 1024ULL * 1024ULL)) {
                        ID3D12Resource* blasRes = CreateD12Buffer(
                            pinfo.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT,
                            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                            D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
                        if (blasRes) {
                            D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC bd{};
                            bd.DestAccelerationStructureData    = blasRes->GetGPUVirtualAddress();
                            bd.ScratchAccelerationStructureData = m_scratchBuf->GetGPUVirtualAddress() + scOff;
                            bd.Inputs = bi;
                            m_cmd12->BuildRaytracingAccelerationStructure(&bd, 0, nullptr);

                            builtAnyBLAS = true;
                            scratchCursor = scOff + pinfo.ScratchDataSizeInBytes;
                            newBLASThisFrame++;

                            CachedBLAS cb{ blasRes, pinfo.ResultDataMaxSizeInBytes, triIdxCount / 3, m_frameNumber };
                            m_totalCachedBLASBytes += pinfo.ResultDataMaxSizeInBytes;
                            auto ins = m_blasCache.emplace(k, cb);
                            blasEntry = &ins.first->second;
                        }
                    }
                }
            }
        }

        if (blasEntry && blasEntry->blas && drawMetas.size() < kMaxInstances) {
            uint64_t va = blasEntry->blas->GetGPUVirtualAddress();
            DrawMetaGPU dm{};
            dm.cbSlot       = rd.pd->cbSlot;
            dm.cbFirstConst = rd.pd->cb0FirstConst;
            dm.cbMaxConsts  = rd.pd->cbMaxConsts;
            dm.instanceID   = (uint32_t)(MeshKeyHash()(k) & 0x00FFFFFFu);
            dm.blasLo       = (uint32_t)(va & 0xFFFFFFFFULL);
            dm.blasHi       = (uint32_t)(va >> 32);
            drawMetas.push_back(dm);
            activeTris += blasEntry->triCount;
        }
    }

    if (drawMetas.empty()) {
        if (!newlyUploadedBufs.empty()) {
            m_cmd12->Close();
            ID3D12CommandList* lists[] = { m_cmd12 };
            m_queue12->ExecuteCommandLists(1, lists);
            uint64_t fDone = ++m_fenceValue;
            m_queue12->Signal(m_fence12, fDone);
            m_lastSubmittedFence = fDone;
        } else {
            m_cmd12->Close();
        }
        return out;
    }

    // Step 5A: Upload DrawMetaGPU[N] (pure CPU write to Upload heap, ~0.01ms) & dispatch CS_BuildInstanceDescs on GPU!
    {
        void* pMeta = nullptr;
        if (FAILED(m_drawMetaBuf->Map(0, nullptr, &pMeta))) { m_cmd12->Close(); return out; }
        std::memcpy(pMeta, drawMetas.data(), drawMetas.size() * sizeof(DrawMetaGPU));
        m_drawMetaBuf->Unmap(0, nullptr);
    }

    {
        D3D12_RESOURCE_BARRIER preInst[2] = {};
        preInst[0].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        preInst[0].Transition.pResource   = m_shCBRing.tex12;
        preInst[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
        preInst[0].Transition.StateAfter  = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        preInst[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;

        preInst[1].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        preInst[1].Transition.pResource   = m_tlasInstBuf;
        preInst[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
        preInst[1].Transition.StateAfter  = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        preInst[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        m_cmd12->ResourceBarrier(2, preInst);
    }

    m_cmd12->SetPipelineState(m_instPso);
    m_cmd12->SetComputeRootSignature(m_instRootSig);
    m_cmd12->SetDescriptorHeaps(1, &m_instHeap);
    uint32_t rootConsts[4] = { (uint32_t)drawMetas.size(), 0, 0, 0 };
    m_cmd12->SetComputeRoot32BitConstants(0, 4, rootConsts, 0);
    m_cmd12->SetComputeRootShaderResourceView(1, m_drawMetaBuf->GetGPUVirtualAddress());
    m_cmd12->SetComputeRootDescriptorTable(2, m_instHeap->GetGPUDescriptorHandleForHeapStart());
    m_cmd12->SetComputeRootUnorderedAccessView(3, m_tlasInstBuf->GetGPUVirtualAddress());
    m_cmd12->Dispatch(((UINT)drawMetas.size() + 63u) / 64u, 1, 1);

    // Barrier: m_tlasInstBuf UAV -> NON_PIXEL_SHADER_RESOURCE + m_shCBRing back to COMMON + global UAV barrier for BLAS/scratch!
    {
        D3D12_RESOURCE_BARRIER postInst[3] = {};
        postInst[0].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        postInst[0].Transition.pResource   = m_tlasInstBuf;
        postInst[0].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        postInst[0].Transition.StateAfter  = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        postInst[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;

        postInst[1].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        postInst[1].Transition.pResource   = m_shCBRing.tex12;
        postInst[1].Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        postInst[1].Transition.StateAfter  = D3D12_RESOURCE_STATE_COMMON;
        postInst[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;

        postInst[2].Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        postInst[2].UAV.pResource = nullptr; // Covers ALL newly built BLASes AND m_scratchBuf!
        m_cmd12->ResourceBarrier(builtAnyBLAS ? 3u : 2u, postInst);
    }

    // Step 5B: Build GPU TLAS directly from GPU-built m_tlasInstBuf!
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS tlasIn{};
    tlasIn.Type          = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    tlasIn.Flags         = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
    tlasIn.NumDescs      = (UINT)drawMetas.size();
    tlasIn.DescsLayout   = D3D12_ELEMENTS_LAYOUT_ARRAY;
    tlasIn.InstanceDescs = m_tlasInstBuf->GetGPUVirtualAddress();

    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO tlasInfo{};
    m_d12->GetRaytracingAccelerationStructurePrebuildInfo(&tlasIn, &tlasInfo);

    if (!m_tlasBuf || m_tlasBufSize < tlasInfo.ResultDataMaxSizeInBytes) {
        if (m_tlasBuf) { m_tlasBuf->Release(); m_tlasBuf = nullptr; m_tlasBufSize = 0; }
        uint64_t allocSz = std::max<uint64_t>(tlasInfo.ResultDataMaxSizeInBytes, 2ULL * 1024ULL * 1024ULL);
        m_tlasBuf = CreateD12Buffer(allocSz, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                                    D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
        if (!m_tlasBuf) { m_cmd12->Close(); return out; }
        m_tlasBufSize = allocSz;
    }

    uint64_t tlasScratchOff = AlignUp(scratchCursor, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT);
    if (tlasScratchOff + tlasInfo.ScratchDataSizeInBytes > m_scratchBufSize) {
        tlasScratchOff = 0;
    }
    if (tlasInfo.ScratchDataSizeInBytes > m_scratchBufSize) {
        m_cmd12->Close();
        return out;
    }

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC tlasDesc{};
    tlasDesc.DestAccelerationStructureData    = m_tlasBuf->GetGPUVirtualAddress();
    tlasDesc.ScratchAccelerationStructureData = m_scratchBuf->GetGPUVirtualAddress() + tlasScratchOff;
    tlasDesc.Inputs = tlasIn;
    m_cmd12->BuildRaytracingAccelerationStructure(&tlasDesc, 0, nullptr);

    // Barrier: TLAS UAV complete + m_tlasInstBuf -> COMMON + Shared inputs/outputs transitions!
    D3D12_RESOURCE_BARRIER preDisp[10] = {};
    preDisp[0].Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    preDisp[0].UAV.pResource = m_tlasBuf;

    auto setTrans = [&](int idx, ID3D12Resource* r, D3D12_RESOURCE_STATES s0, D3D12_RESOURCE_STATES s1) {
        preDisp[idx].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        preDisp[idx].Transition.pResource   = r;
        preDisp[idx].Transition.StateBefore = s0;
        preDisp[idx].Transition.StateAfter  = s1;
        preDisp[idx].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    };
    setTrans(1, m_tlasInstBuf,       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
    setTrans(2, m_shDepthNorm.tex12, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    setTrans(3, m_shHDR.tex12,       D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    setTrans(4, m_shAlbedoAO.tex12,  D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    setTrans(5, m_shSpecGloss.tex12, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    setTrans(6, m_shSceneMeta.tex12, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    setTrans(7, m_shOutRTGI.tex12,     D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    setTrans(8, m_shOutRTR.tex12,      D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    setTrans(9, m_shOutRTShadow.tex12, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    m_cmd12->ResourceBarrier(10, preDisp);

    // Step 6: Upload DxrFrameCB & Dispatch SM 6.5 DXR 1.1 Hardware RayQuery Compute Shader on RTX RT Cores!
    {
        DxrFrameCBData cb{};
        cb.rtDims[0]   = m_rtW;
        cb.rtDims[1]   = m_rtH;
        cb.frameIndex  = in.frameIndex;
        cb.flags       = (((uint32_t)cfg.s3DebugView & 0xFFu) << 8);
        cb.fullSize[0] = (float)in.fullW;
        cb.fullSize[1] = (float)in.fullH;
        cb.fullSize[2] = 1.0f / (float)std::max(1u, in.fullW);
        cb.fullSize[3] = 1.0f / (float)std::max(1u, in.fullH);
        cb.rtParams[0] = cfg.dxrShadowSoftness;
        cb.rtParams[1] = cfg.s3SSGIRadius;
        cb.rtParams[2] = cfg.dxrReflMaxDist;
        cb.rtParams[3] = 0.0f;

        void* pCB = nullptr;
        if (SUCCEEDED(m_frameCB->Map(0, nullptr, &pCB))) {
            std::memcpy(pCB, &cb, sizeof(cb));
            m_frameCB->Unmap(0, nullptr);
        }
    }

    m_cmd12->SetPipelineState(m_pso);
    m_cmd12->SetComputeRootSignature(m_rootSig);
    m_cmd12->SetDescriptorHeaps(1, &m_srvUavHeap);
    m_cmd12->SetComputeRootConstantBufferView(0, m_frameCB->GetGPUVirtualAddress());
    m_cmd12->SetComputeRootShaderResourceView(1, m_tlasBuf->GetGPUVirtualAddress());
    m_cmd12->SetComputeRootDescriptorTable(2, m_srvUavHeap->GetGPUDescriptorHandleForHeapStart());
    m_cmd12->Dispatch((m_rtW + 7) / 8, (m_rtH + 7) / 8, 1);

    // Transition all 8 shared textures back to COMMON for clean D3D11 consumption!
    D3D12_RESOURCE_BARRIER postDisp[8] = {};
    auto setPost = [&](int idx, ID3D12Resource* r, D3D12_RESOURCE_STATES s0) {
        postDisp[idx].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        postDisp[idx].Transition.pResource   = r;
        postDisp[idx].Transition.StateBefore = s0;
        postDisp[idx].Transition.StateAfter  = D3D12_RESOURCE_STATE_COMMON;
        postDisp[idx].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    };
    setPost(0, m_shDepthNorm.tex12, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    setPost(1, m_shHDR.tex12,       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    setPost(2, m_shAlbedoAO.tex12,  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    setPost(3, m_shSpecGloss.tex12, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    setPost(4, m_shSceneMeta.tex12, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    setPost(5, m_shOutRTGI.tex12,     D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    setPost(6, m_shOutRTR.tex12,      D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    setPost(7, m_shOutRTShadow.tex12, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    m_cmd12->ResourceBarrier(8, postDisp);
    m_cmd12->Close();

    // Step 7: ZERO-DEADLOCK PURE GPU SYNCHRONIZATION (mandatory ctx->Flush() right after D3D11 Signal!)
    uint64_t fStart = ++m_fenceValue;
    uint64_t fDone  = ++m_fenceValue;
    m_ctx11_4->Signal(m_fence11, fStart);
    ctx->Flush();
    m_queue12->Wait(m_fence12, fStart);
    ID3D12CommandList* lists[] = { m_cmd12 };
    m_queue12->ExecuteCommandLists(1, lists);
    m_queue12->Signal(m_fence12, fDone);
    m_ctx11_4->Wait(m_fence11, fDone);
    m_lastSubmittedFence = fDone;

    m_lastInstanceCount = (uint32_t)drawMetas.size();
    m_lastActiveTris    = activeTris;
    m_ranThisFrame      = true;
    if (m_lastInstanceCount > m_peakInstanceCount) {
        m_peakInstanceCount = m_lastInstanceCount;
    }

    if (!m_loggedFirstRun && m_lastInstanceCount > 0) {
        m_loggedFirstRun = true;
        Logger::Info("DxrEngine: V12 ZERO-STALL DXR active! PendingDraws=%zu, ActiveCBs=%zu, Instances=%u, CachedBLAS=%zu, ActiveTris=%llu, Discards=%u",
                     m_pendingDraws.size(), m_activeCBs.size(), m_lastInstanceCount, m_blasCache.size(), (unsigned long long)activeTris, m_discardHitsThisFrame);
    }

    out.rtgiSRV     = m_shOutRTGI.srv11;
    out.rtrSRV      = m_shOutRTR.srv11;
    out.rtShadowSRV = m_shOutRTShadow.srv11;
    out.valid       = true;
    return out;
}

// =============================================================================
// Phase-1 F8 Diagnostic 3D Geometry + Vertex Shader Dumper
// =============================================================================
void DxrEngine::InspectDrawForDump(ID3D11DeviceContext* ctx,
                                   const ShaderTracker& tracker,
                                   uint32_t indexCount,
                                   uint32_t instanceCount,
                                   uint32_t startIndex,
                                   int32_t  baseVertex) {
    (void)startIndex;
    (void)baseVertex;
    if (!m_dumpingFrame || !ctx || indexCount < 3 || instanceCount == 0) return;

    ID3D11RenderTargetView* rtvs[8] = {};
    ID3D11DepthStencilView* dsv = nullptr;
    ctx->OMGetRenderTargets(8, rtvs, &dsv);

    uint32_t numRTVs = 0, rtW = 0, rtH = 0;
    for (int k = 0; k < 8; ++k) {
        if (rtvs[k]) {
            numRTVs++;
            if (rtW == 0) {
                ID3D11Resource* r = nullptr;
                rtvs[k]->GetResource(&r);
                if (r) {
                    ID3D11Texture2D* t2 = nullptr;
                    if (SUCCEEDED(r->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t2)) && t2) {
                        D3D11_TEXTURE2D_DESC td{};
                        t2->GetDesc(&td);
                        rtW = td.Width; rtH = td.Height;
                        t2->Release();
                    }
                    r->Release();
                }
            }
        }
    }
    bool hasDSV = (dsv != nullptr);
    for (auto* r : rtvs) if (r) r->Release();
    if (dsv) dsv->Release();

    if (!hasDSV || numRTVs < 3 || rtW < 1024 || rtH < 576) return;

    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader*  ps = nullptr;
    ID3D11InputLayout*  il = nullptr;
    ctx->VSGetShader(&vs, nullptr, nullptr);
    ctx->PSGetShader(&ps, nullptr, nullptr);
    ctx->IAGetInputLayout(&il);

    std::string vsHash = tracker.GetShaderHash(vs);
    std::string psHash = tracker.GetShaderHash(ps);
    if (vsHash.empty()) vsHash = "unknown";
    if (psHash.empty()) psHash = "unknown";

    TrackedInputLayout layoutInfo;
    if (il) {
        std::lock_guard<std::mutex> lk(m_layoutMutex);
        auto it = m_layouts.find(il);
        if (it != m_layouts.end()) layoutInfo = it->second;
    }

    UINT posSlot = (layoutInfo.posSlot >= 0) ? (UINT)layoutInfo.posSlot : 0u;
    ID3D11Buffer* vb = nullptr;
    UINT vbStride = 0, vbOffset = 0;
    ctx->IAGetVertexBuffers(posSlot, 1, &vb, &vbStride, &vbOffset);

    ID3D11Buffer* ib = nullptr;
    DXGI_FORMAT ibFmt = DXGI_FORMAT_UNKNOWN;
    UINT ibOff = 0;
    ctx->IAGetIndexBuffer(&ib, &ibFmt, &ibOff);

    DrawCsvRow row;
    row.drawIdx       = (uint32_t)m_dumpRows.size();
    row.vsHash        = vsHash;
    row.psHash        = psHash;
    row.indexCount    = indexCount;
    row.instanceCount = instanceCount;
    row.numRTVs       = numRTVs;
    row.rtW           = rtW;
    row.rtH           = rtH;
    row.vbStride      = vbStride;
    row.posSlot       = layoutInfo.posSlot;
    row.posOffset     = layoutInfo.posOffset;
    row.posFormat     = (uint32_t)layoutInfo.posFormat;
    if (m_dumpRows.size() < 8192) m_dumpRows.push_back(row);

    auto& entry = m_dumpByVS[vsHash];
    bool isFirstSample = (entry.drawCount == 0);
    entry.drawCount++;
    entry.totalTris += ((uint64_t)(indexCount / 3) * (uint64_t)instanceCount);

    if (isFirstSample) {
        entry.vsHash          = vsHash;
        entry.psHash          = psHash;
        entry.sampleElemCount = indexCount;
        entry.sampleInstCount = instanceCount;
        entry.vbStride        = vbStride;
        entry.vbOffset        = vbOffset;
        entry.ibFormat        = ibFmt;
        entry.layout          = layoutInfo;
        tracker.GetShaderBytecode(vs, entry.vsBytecode);
    }

    if (ib) ib->Release();
    if (vb) vb->Release();
    if (il) il->Release();
    if (ps) ps->Release();
    if (vs) vs->Release();
}

bool DxrEngine::DumpReportToDisk() {
    std::vector<const CapturedGeometryVS*> sorted;
    sorted.reserve(m_dumpByVS.size());
    uint64_t totalTris = 0;
    for (const auto& kv : m_dumpByVS) {
        sorted.push_back(&kv.second);
        totalTris += kv.second.totalTris;
    }
    std::sort(sorted.begin(), sorted.end(), [](const CapturedGeometryVS* a, const CapturedGeometryVS* b) {
        return a->totalTris > b->totalTris;
    });

    std::wstring path = m_dumpDir + L"\\dxr_geometry_report.txt";
    FILE* fp = _wfopen(path.c_str(), L"w");
    if (!fp) return false;
    fprintf(fp, "# OpenETS2Lighting DXR 3D Geometry Report\n");
    fprintf(fp, "GPU=%s | DXR_Ready=%d | RaytracingTier=%d\n", m_adapterName.c_str(), (int)m_dxrReady, m_rtTier);
    fprintf(fp, "Total_GBuffer_3D_Draws=%zu | Unique_VS=%zu | Total_Triangles=%llu\n\n",
            m_dumpRows.size(), sorted.size(), (unsigned long long)totalTris);
    for (size_t idx = 0; idx < sorted.size(); ++idx) {
        const auto& e = *sorted[idx];
        fprintf(fp, "[#%02zu] VS=%s Draws=%u TotalTris=%llu Stride=%u POS=s%d@%u(fmt=%u,rigid=%d)\n",
                idx, e.vsHash.c_str(), e.drawCount, (unsigned long long)e.totalTris,
                e.vbStride, e.layout.posSlot, e.layout.posOffset, (unsigned)e.layout.posFormat, (int)e.layout.isRigidOpaqueCandidate);
    }
    fclose(fp);

    m_lastDumpVSCount   = (uint32_t)sorted.size();
    m_lastDumpDrawCount = (uint32_t)m_dumpRows.size();
    m_lastDumpTriCount  = totalTris;
    m_lastDumpCompleted = true;
    Logger::Info("DxrEngine: 3D Geometry Dump Complete! Draws=%u, UniqueVS=%u, Triangles=%llu",
                 m_lastDumpDrawCount, m_lastDumpVSCount, (unsigned long long)m_lastDumpTriCount);
    return true;
}

} // namespace ol
