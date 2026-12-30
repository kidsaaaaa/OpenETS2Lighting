#include "dlss_engine.h"
#include "stage3_gi.h"
#include "logger.h"
#include "dxbc_cache.h"
#include "embedded_shaders.h"
#include "../third_party/jrdevo_dlaa/dlaa.h"
#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdio>

namespace ol {

namespace {

struct alignas(16) SolveCBData {
    uint32_t pairs[48][4];    // [0..31] = world pairs (<=32), [32..47] = cabin pairs (<=16)
    uint32_t counts[4];       // x=worldPairs, y=cabinPairs, z=allWorldPairs, w=holdFlags (bit0=holdWorld, bit1=holdCabin)
    float    params[4];       // x=nearRejectM, y=egoOriginM, z=0, w=0
    uint32_t allWorld[96][4]; // all matched world pairs for R_ego
};

struct alignas(16) DlssCBData {
    float renderSize[4]; // xy=renderW,H zw=1/W,1/H
    float outSize[4];    // xy=outW,H zw=1/W,1/H
    float params[4];     // x=hasValidSolve, y=biasStrength, z=rcasSharpness, w=outIsSRGB
    float jitter[4];     // xy=curJitPx, z=srcIsSRGB, w=egoPixelM
    float taaParams[4];  // x=taaStability, y=hasTaaHist, z=isUpscaling, w=0
};

float HaltonSeq(uint32_t index, uint32_t base) {
    float f = 1.0f, r = 0.0f;
    while (index > 0u) {
        f /= (float)base;
        r += f * (float)(index % base);
        index /= base;
    }
    return r;
}

bool IsSRGBFormat(DXGI_FORMAT fmt) {
    return fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
           fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
           fmt == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB;
}

bool MapDepthCopyFormats(DXGI_FORMAT srcFmt, DXGI_FORMAT& outTypeless, DXGI_FORMAT& outSrvFmt) {
    switch (srcFmt) {
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
        outTypeless = DXGI_FORMAT_R32G8X24_TYPELESS;
        outSrvFmt   = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
        return true;
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
        outTypeless = DXGI_FORMAT_R24G8_TYPELESS;
        outSrvFmt   = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        return true;
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_R32_FLOAT:
        outTypeless = DXGI_FORMAT_R32_TYPELESS;
        outSrvFmt   = DXGI_FORMAT_R32_FLOAT;
        return true;
    default:
        return false;
    }
}

struct DlssStateGuard {
    ID3D11DeviceContext*  ctx  = nullptr;
    ID3D11DeviceContext1* ctx1 = nullptr;
    ID3D11RenderTargetView* rtvs[2] = {};
    ID3D11DepthStencilView* dsv = nullptr;
    D3D11_VIEWPORT vps[4] = {};
    UINT numVP = 4;
    D3D11_RECT scs[4] = {};
    UINT numSc = 4;
    ID3D11RasterizerState* rs = nullptr;
    ID3D11BlendState* bs = nullptr;
    float bf[4] = {};
    UINT sm = 0;
    ID3D11DepthStencilState* dss = nullptr;
    UINT sref = 0;
    ID3D11InputLayout* il = nullptr;
    D3D11_PRIMITIVE_TOPOLOGY topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    ID3D11ComputeShader* cs = nullptr;
    ID3D11GeometryShader* gs = nullptr;
    ID3D11HullShader* hs = nullptr;
    ID3D11DomainShader* ds = nullptr;
    ID3D11ShaderResourceView* psSRVs[4] = {};
    ID3D11SamplerState* psSamps[2] = {};
    ID3D11Buffer* psCB0 = nullptr;
    UINT psCB0First = 0, psCB0Num = 0;
    ID3D11Buffer* csCBs[5] = {};
    ID3D11SamplerState* csSamps[3] = {};

    DlssStateGuard(ID3D11DeviceContext* c, ID3D11DeviceContext1* c1) : ctx(c), ctx1(c1) {
        if (!ctx) return;
        ctx->OMGetRenderTargets(2, rtvs, &dsv);
        ctx->RSGetViewports(&numVP, vps);
        ctx->RSGetScissorRects(&numSc, scs);
        ctx->RSGetState(&rs);
        ctx->OMGetBlendState(&bs, bf, &sm);
        ctx->OMGetDepthStencilState(&dss, &sref);
        ctx->IAGetInputLayout(&il);
        ctx->IAGetPrimitiveTopology(&topo);
        ctx->VSGetShader(&vs, nullptr, nullptr);
        ctx->PSGetShader(&ps, nullptr, nullptr);
        ctx->CSGetShader(&cs, nullptr, nullptr);
        ctx->GSGetShader(&gs, nullptr, nullptr);
        ctx->HSGetShader(&hs, nullptr, nullptr);
        ctx->DSGetShader(&ds, nullptr, nullptr);
        ctx->PSGetShaderResources(0, 4, psSRVs);
        ctx->PSGetSamplers(0, 2, psSamps);
        if (ctx1) ctx1->PSGetConstantBuffers1(0, 1, &psCB0, &psCB0First, &psCB0Num);
        else ctx->PSGetConstantBuffers(0, 1, &psCB0);
        ctx->CSGetConstantBuffers(0, 5, csCBs);
        ctx->CSGetSamplers(0, 3, csSamps);
    }

    ~DlssStateGuard() {
        if (!ctx) return;
        ID3D11ShaderResourceView* nullSRVs[16] = {};
        ID3D11UnorderedAccessView* nullUAVs[8] = {};
        ctx->CSSetUnorderedAccessViews(0, 8, nullUAVs, nullptr);
        ctx->CSSetShaderResources(0, 16, nullSRVs);
        ctx->PSSetShaderResources(0, 4, nullSRVs);
        ctx->OMSetRenderTargets(2, rtvs, dsv);
        ctx->RSSetViewports(numVP, vps);
        ctx->RSSetScissorRects(numSc, scs);
        ctx->RSSetState(rs);
        ctx->OMSetBlendState(bs, bf, sm);
        ctx->OMSetDepthStencilState(dss, sref);
        ctx->IASetInputLayout(il);
        ctx->IASetPrimitiveTopology(topo);
        ctx->VSSetShader(vs, nullptr, 0);
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->CSSetShader(cs, nullptr, 0);
        ctx->GSSetShader(gs, nullptr, 0);
        ctx->HSSetShader(hs, nullptr, 0);
        ctx->DSSetShader(ds, nullptr, 0);
        ctx->PSSetShaderResources(0, 4, psSRVs);
        ctx->PSSetSamplers(0, 2, psSamps);
        if (ctx1) {
            UINT n = psCB0 ? ((psCB0Num >= 16) ? psCB0Num : 4096) : 0;
            UINT f = psCB0 ? psCB0First : 0;
            ctx1->PSSetConstantBuffers1(0, 1, &psCB0, &f, &n);
        } else {
            ctx->PSSetConstantBuffers(0, 1, &psCB0);
        }
        ctx->CSSetConstantBuffers(0, 5, csCBs);
        ctx->CSSetSamplers(0, 3, csSamps);
        auto rel = [](auto* p) { if (p) p->Release(); };
        for (auto* r : rtvs) rel(r);
        rel(dsv); rel(rs); rel(bs); rel(dss); rel(il); rel(vs); rel(ps); rel(cs);
        rel(gs); rel(hs); rel(ds);
        for (auto* s : psSRVs) rel(s);
        for (auto* s : psSamps) rel(s);
        rel(psCB0);
        for (auto* b : csCBs) rel(b);
        for (auto* s : csSamps) rel(s);
    }
};

} // namespace

bool DlssEngine::UAVTex::Create(ID3D11Device* dev, uint32_t width, uint32_t height, DXGI_FORMAT fmt) {
    Release();
    if (!dev || width == 0 || height == 0) return false;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = width; td.Height = height; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = fmt; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &tex))) return false;
    if (FAILED(dev->CreateShaderResourceView(tex, nullptr, &srv))) { Release(); return false; }
    if (FAILED(dev->CreateUnorderedAccessView(tex, nullptr, &uav))) { Release(); return false; }
    w = width; h = height;
    return true;
}

void DlssEngine::UAVTex::Release() {
    if (uav) { uav->Release(); uav = nullptr; }
    if (srv) { srv->Release(); srv = nullptr; }
    if (tex) { tex->Release(); tex = nullptr; }
    w = h = 0;
}

bool DlssEngine::CompileShaders() {
    if (!m_device) return false;
    auto compile = [&](const char* entry, const char* target, ID3DBlob** outBlob) -> bool {
        ID3DBlob* err = nullptr;
        HRESULT hr = CompileHLSLCached(m_cacheDir, kEmbedded_dlss_mv_rcas_hlsl,
                                       std::strlen(kEmbedded_dlss_mv_rcas_hlsl),
                                       "dlss_mv_rcas.hlsl", entry, target,
                                       D3DCOMPILE_OPTIMIZATION_LEVEL3, outBlob, &err);
        if (FAILED(hr)) {
            Logger::Error("DlssEngine: Shader compile failed (%s/%s): %s",
                          entry, target, err ? (const char*)err->GetBufferPointer() : "unknown");
            if (err) err->Release();
            return false;
        }
        if (err) err->Release();
        return true;
    };

    ID3DBlob* bSolve = nullptr;
    ID3DBlob* bBuild = nullptr;
    ID3DBlob* bTaa   = nullptr;
    ID3DBlob* bVS    = nullptr;
    ID3DBlob* bPS    = nullptr;
    bool ok = compile("CS_DLSS_SolveCameraR", "cs_5_0", &bSolve) &&
              compile("CS_DLSS_BuildInputs",  "cs_5_0", &bBuild) &&
              compile("CS_TAA_Resolve",       "cs_5_0", &bTaa)   &&
              compile("VS_DLSS_Fullscreen",   "vs_5_0", &bVS)    &&
              compile("PS_DLSS_RCAS_Blit",    "ps_5_0", &bPS);
    if (ok) {
        ok &= SUCCEEDED(m_device->CreateComputeShader(bSolve->GetBufferPointer(), bSolve->GetBufferSize(), nullptr, &m_csSolveCameraR));
        ok &= SUCCEEDED(m_device->CreateComputeShader(bBuild->GetBufferPointer(), bBuild->GetBufferSize(), nullptr, &m_csBuildInputs));
        ok &= SUCCEEDED(m_device->CreateComputeShader(bTaa->GetBufferPointer(),   bTaa->GetBufferSize(),   nullptr, &m_csTaaResolve));
        ok &= SUCCEEDED(m_device->CreateVertexShader (bVS->GetBufferPointer(),    bVS->GetBufferSize(),    nullptr, &m_vsFullscreen));
        ok &= SUCCEEDED(m_device->CreatePixelShader  (bPS->GetBufferPointer(),    bPS->GetBufferSize(),    nullptr, &m_psRcasBlit));
    }
    if (bSolve) bSolve->Release();
    if (bBuild) bBuild->Release();
    if (bTaa)   bTaa->Release();
    if (bVS)    bVS->Release();
    if (bPS)    bPS->Release();
    return ok;
}

bool DlssEngine::Init(ID3D11Device* device, const std::wstring& dllDir) {
    if (!device) return false;
    m_device = device;
    m_shaderDir = dllDir + L"\\open_lighting\\shaders";
    m_cacheDir  = dllDir + L"\\open_lighting\\cache";
    CreateDirectoryW((dllDir + L"\\open_lighting").c_str(), nullptr);
    CreateDirectoryW(m_cacheDir.c_str(), nullptr);

    m_shadersOK = CompileShaders();
    if (!m_shadersOK) {
        m_statusText = "DLSS 着色器编译失败";
        return false;
    }

    // Constant buffers
    {
        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = sizeof(DlssCBData);
        cbd.Usage = D3D11_USAGE_DYNAMIC;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(m_device->CreateBuffer(&cbd, nullptr, &m_cb))) return false;

        cbd.ByteWidth = sizeof(SolveCBData);
        if (FAILED(m_device->CreateBuffer(&cbd, nullptr, &m_solveCB))) return false;
    }

    // Ping-pong raw ByteAddressBuffers for per-draw G-Buffer MVPs (8 KB each!)
    for (int i = 0; i < 2; ++i) {
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = kCandBytes;
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = DXGI_FORMAT_R32_TYPELESS;
        sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
        sd.BufferEx.FirstElement = 0;
        sd.BufferEx.NumElements = kCandBytes / 4u;
        sd.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
        if (FAILED(m_device->CreateBuffer(&bd, nullptr, &m_candBuf[i])) ||
            FAILED(m_device->CreateShaderResourceView(m_candBuf[i], &sd, &m_candSRV[i]))) {
            return false;
        }
    }

    // StructuredBuffer<float4> (18 float4s) for solved R_world / R_cabin / R_ego / InvRow3
    {
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = 18u * 16u;
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        bd.StructureByteStride = 16u;
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = DXGI_FORMAT_UNKNOWN;
        sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        sd.Buffer.FirstElement = 0;
        sd.Buffer.NumElements = 18u;
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = DXGI_FORMAT_UNKNOWN;
        ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        ud.Buffer.FirstElement = 0;
        ud.Buffer.NumElements = 18u;
        if (FAILED(m_device->CreateBuffer(&bd, nullptr, &m_solveBuf)) ||
            FAILED(m_device->CreateShaderResourceView(m_solveBuf, &sd, &m_solveSRV)) ||
            FAILED(m_device->CreateUnorderedAccessView(m_solveBuf, &ud, &m_solveUAV))) {
            return false;
        }
    }

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(m_device->CreateSamplerState(&sd, &m_linClamp))) return false;

    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    if (FAILED(m_device->CreateSamplerState(&sd, &m_ptClamp))) return false;

    D3D11_RASTERIZER_DESC rsd{};
    rsd.FillMode = D3D11_FILL_SOLID; rsd.CullMode = D3D11_CULL_NONE; rsd.DepthClipEnable = FALSE;
    if (FAILED(m_device->CreateRasterizerState(&rsd, &m_rsNoCull))) return false;

    D3D11_DEPTH_STENCIL_DESC dsd{};
    dsd.DepthEnable = FALSE; dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    if (FAILED(m_device->CreateDepthStencilState(&dsd, &m_dsDisable))) return false;

    D3D11_BLEND_DESC bsd{};
    bsd.RenderTarget[0].BlendEnable = FALSE;
    bsd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(m_device->CreateBlendState(&bsd, &m_bsOpaque))) return false;

    {
        float farD = 60000.0f;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = 1; td.Height = 1; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R32_FLOAT; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA initF{ &farD, 4, 0 };
        if (SUCCEEDED(m_device->CreateTexture2D(&td, &initF, &m_dummyFloatTex))) {
            m_device->CreateShaderResourceView(m_dummyFloatTex, nullptr, &m_dummyFloatSRV);
        }
    }

    m_dlaa = new DlaaProcessor();
    m_dlaa->SetEye(0);
    if (!dllDir.empty()) {
        DlaaProcessor::SetExtraSearchDir(dllDir.c_str());
    }
    DlaaProcessor::SetMvDilate(true);
    m_initialized = true;
    m_ngxFeatureFailed = false;
    m_statusText = "就绪 (等待首次 3D 场景)";
    Logger::Info("DlssEngine V22.4: DXBC-Cached 32-Pair Consensus 6-DOF MV + Pre-Discard Depth + Neg Mip Bias + Half-BW R10G10B10A2/R16F initialized!");
    return true;
}

void DlssEngine::ReleaseTargets() {
    if (m_dlaa && m_dlssFeatureBuilt) {
        m_dlaa->Shutdown();
        m_dlssFeatureBuilt = false;
    }
    m_colorIn.Release();
    m_depthR32.Release();
    m_mvRG16F.Release();
    m_biasR8.Release();
    m_linearZ[0].Release();
    m_linearZ[1].Release();
    m_dlssOut.Release();
    m_taaHist[0].Release();
    m_taaHist[1].Release();
    if (m_hwDepthCopySRV) { m_hwDepthCopySRV->Release(); m_hwDepthCopySRV = nullptr; }
    if (m_hwDepthCopyTex) { m_hwDepthCopyTex->Release(); m_hwDepthCopyTex = nullptr; }
    m_hwDepthCopyW = m_hwDepthCopyH = 0;
    m_hwDepthCopyFmt = DXGI_FORMAT_UNKNOWN;
    m_renderW = m_renderH = m_outW = m_outH = 0;
    m_hasPrevLinZ = false;
    m_hasTaaHist  = false;
    m_taaTargetsReady = false;
    m_hasPrevCand = false;
    m_hasGoodSolve = false;
    m_worldMissHoldRun = 0;
    m_needReset = true;
}

void DlssEngine::Shutdown() {
    ReleaseTargets();
    if (m_frameHwDepthTex) { m_frameHwDepthTex->Release(); m_frameHwDepthTex = nullptr; }
    if (m_dlaa) {
        m_dlaa->Shutdown();
        delete m_dlaa;
        m_dlaa = nullptr;
    }
    DlaaProcessor::ReleasePrewarmPin();
    auto rel = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
    for (int i = 0; i < 2; ++i) {
        rel(m_candSRV[i]);
        rel(m_candBuf[i]);
    }
    rel(m_solveUAV);
    rel(m_solveSRV);
    rel(m_solveBuf);
    rel(m_solveCB);
    rel(m_csSolveCameraR);
    rel(m_csBuildInputs);
    rel(m_csTaaResolve);
    rel(m_vsFullscreen);
    rel(m_psRcasBlit);
    rel(m_cb);
    rel(m_linClamp);
    rel(m_ptClamp);
    rel(m_rsNoCull);
    rel(m_dsDisable);
    rel(m_bsOpaque);
    rel(m_dummyFloatSRV);
    rel(m_dummyFloatTex);
    m_initialized = false;
    m_shadersOK = false;
    m_device = nullptr;
}

void DlssEngine::ResetHistory() {
    m_needReset   = true;
    m_hasPrevLinZ = false;
    m_hasTaaHist  = false;
    m_hasPrevCand = false;
    m_hasGoodSolve = false;
    m_worldMissHoldRun = 0;
    m_lastWorldMatches = 0;
    m_lastCabinMatches = 0;
}

void DlssEngine::SyncPreset(int presetIdx) {
    if (presetIdx == m_lastPresetIdx) return;
    m_lastPresetIdx = presetIdx;
    m_ngxFeatureFailed = false;
    char letter = 0;
    switch (presetIdx) {
    case 1: letter = 'K'; break; // DLSS 4 Transformer Best Quality
    case 2: letter = 'J'; break; // DLSS 4 Transformer Low Ghosting
    case 3: letter = 'E'; break; // Classic CNN Fast (2x faster on RTX 4070!)
    case 4: letter = 'M'; break; // Performance Preset
    default: letter = 0;  break; // Driver Default
    }
    DlaaProcessor::SetRenderPreset(letter);
    Logger::Info("DlssEngine V22.4: Render preset set to '%s'", DlaaProcessor::RenderPresetName());
}

void DlssEngine::BeginFrame(const LightingConfig& cfg, ID3D11DeviceContext* ctx, ID3D11DeviceContext1* ctx1) {
    m_ranThisFrame = false;
    m_ranTaaThisFrame = false;
    m_hwDepthSnapOK = false;
    if (m_frameHwDepthTex) {
        m_frameHwDepthTex->Release();
        m_frameHwDepthTex = nullptr;
    }
    m_frameHwDepthW = m_frameHwDepthH = 0;
    m_frameHwDepthFmt = DXGI_FORMAT_UNKNOWN;
    m_candCount[m_curCandIdx][0] = 0;
    m_candCount[m_curCandIdx][1] = 0;
    if (!m_initialized) return;

    if (m_lastActiveMode != cfg.dlssMode) {
        m_ngxFeatureFailed = false;
    }

    DlaaProcessor::BeginFrame();
    SyncPreset(cfg.dlssPreset);

    // Only prewarm NVIDIA NGX when DLAA/DLSS (mode 1 or 2) is selected (Mode 3 Built-in TAA needs ZERO NGX!)
    if ((cfg.dlssMode == 1 || cfg.dlssMode == 2) && !m_prewarmed && m_device && !DlaaProcessor::NgxInitFailed()) {
        m_prewarmed = true;
        DlssStateGuard prewarmGuard(ctx, ctx1);
        if (DlaaProcessor::Prewarm(m_device)) {
            m_statusText = "NGX DLSS 4 预热完成";
        } else {
            m_ngxFeatureFailed = true;
            m_statusText = "未检测到 RTX/nvngx_dlss.dll (可切至模式3 自研TAA!)";
        }
    }

    // Advance Halton(2,3) sub-pixel jitter sequence (DLSS Programming Guide phase count: 8 * areaRatio)
    m_prevJitX = m_jitterX;
    m_prevJitY = m_jitterY;
    if (IsJitterActive(cfg)) {
        double ratio = 1.0;
        if (m_renderW > 0 && m_renderH > 0 && m_outW > 0 && m_outH > 0 &&
            (m_outW > m_renderW || m_outH > m_renderH)) {
            ratio = ((double)m_outW * (double)m_outH) / ((double)m_renderW * (double)m_renderH);
        }
        int phases = (int)std::lround(8.0 * ratio);
        m_effPhases = std::max(8, std::min(128, phases));
        m_phaseIdx = (m_phaseIdx + 1u) % (uint32_t)m_effPhases;
        m_jitterX = HaltonSeq(m_phaseIdx + 1u, 2u) - 0.5f;
        m_jitterY = HaltonSeq(m_phaseIdx + 1u, 3u) - 0.5f;
    } else {
        m_jitterX = 0.0f;
        m_jitterY = 0.0f;
    }
}

void DlssEngine::RecordMvpCandidate(ID3D11DeviceContext* ctx, int layer, ID3D11Buffer* vsCB0, UINT mvpByteOffset, const MvpDrawKey& key) {
    if (!ctx || !vsCB0 || !CanRecordMvp(layer)) return;
    ID3D11Buffer* dst = m_candBuf[m_curCandIdx];
    if (!dst) return;
    const int n = m_candCount[m_curCandIdx][layer]++;
    D3D11_BOX box{ mvpByteOffset, 0, 0, mvpByteOffset + kSlotBytes, 1, 1 };
    ctx->CopySubresourceRegion(dst, 0, (UINT)(layer * kMaxSlots + n) * kSlotBytes, 0, 0, vsCB0, 0, &box);
    m_candKeys[m_curCandIdx][layer][n] = key;
}

void DlssEngine::NotifySceneDepth(ID3D11Texture2D* hwDepthTex) {
    if (!hwDepthTex) return;
    D3D11_TEXTURE2D_DESC td{};
    hwDepthTex->GetDesc(&td);
    if (td.SampleDesc.Count != 1 || td.Width < 640 || td.Height < 360) return;
    DXGI_FORMAT tFmt, sFmt;
    if (!MapDepthCopyFormats(td.Format, tFmt, sFmt)) return;

    // Prefer largest G-Buffer depth texture of this frame (never allow a mirror/rain reflection to clobber main scene!)
    const uint64_t area = (uint64_t)td.Width * (uint64_t)td.Height;
    const uint64_t prevArea = (uint64_t)m_frameHwDepthW * (uint64_t)m_frameHwDepthH;
    if (prevArea > 0 && area < prevArea) return;
    if (prevArea > 0 && area > prevArea) {
        // A smaller mirror / rainy planar reflection ran earlier this frame — discard its snapshot & MVPs!
        m_hwDepthSnapOK = false;
        m_candCount[m_curCandIdx][0] = 0;
        m_candCount[m_curCandIdx][1] = 0;
    }

    if (m_frameHwDepthTex != hwDepthTex) {
        hwDepthTex->AddRef();
        if (m_frameHwDepthTex) m_frameHwDepthTex->Release();
        m_frameHwDepthTex = hwDepthTex;
    }
    m_frameHwDepthW   = td.Width;
    m_frameHwDepthH   = td.Height;
    m_frameHwDepthFmt = td.Format;
}

bool DlssEngine::EnsureHwDepthCopy(uint32_t width, uint32_t height, DXGI_FORMAT srcFmt) {
    DXGI_FORMAT tFmt = DXGI_FORMAT_UNKNOWN, sFmt = DXGI_FORMAT_UNKNOWN;
    if (!MapDepthCopyFormats(srcFmt, tFmt, sFmt)) return false;
    if (m_hwDepthCopyTex && m_hwDepthCopySRV &&
        m_hwDepthCopyW == width && m_hwDepthCopyH == height && m_hwDepthCopyFmt == tFmt) {
        return true;
    }
    if (m_hwDepthCopySRV) { m_hwDepthCopySRV->Release(); m_hwDepthCopySRV = nullptr; }
    if (m_hwDepthCopyTex) { m_hwDepthCopyTex->Release(); m_hwDepthCopyTex = nullptr; }
    m_hwDepthCopyW = m_hwDepthCopyH = 0;
    m_hwDepthCopyFmt = DXGI_FORMAT_UNKNOWN;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = width; td.Height = height; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = tFmt; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = sFmt;
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MipLevels = 1;
    if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_hwDepthCopyTex)) ||
        FAILED(m_device->CreateShaderResourceView(m_hwDepthCopyTex, &sd, &m_hwDepthCopySRV))) {
        if (m_hwDepthCopySRV) { m_hwDepthCopySRV->Release(); m_hwDepthCopySRV = nullptr; }
        if (m_hwDepthCopyTex) { m_hwDepthCopyTex->Release(); m_hwDepthCopyTex = nullptr; }
        return false;
    }
    m_hwDepthCopyW   = width;
    m_hwDepthCopyH   = height;
    m_hwDepthCopyFmt = tFmt;
    return true;
}

bool DlssEngine::SnapshotHwDepth(ID3D11DeviceContext* ctx, const char* sourceTag) {
    if (!ctx || !m_frameHwDepthTex || m_frameHwDepthW < 640 || m_frameHwDepthH < 360) return false;
    if (m_hwDepthSnapOK) return true;
    if (!EnsureHwDepthCopy(m_frameHwDepthW, m_frameHwDepthH, m_frameHwDepthFmt)) return false;
    ctx->CopyResource(m_hwDepthCopyTex, m_frameHwDepthTex);
    m_hwDepthSnapOK = true;
    if (sourceTag && !m_loggedPreDiscardSnap) {
        m_loggedPreDiscardSnap = true;
        Logger::Info("DlssEngine V22.3: Pre-Discard hardware depth snapshot ACTIVE (%s, %ux%u, fmt=%d) — ZERO 8x8 tile white speckles!",
                     sourceTag, m_frameHwDepthW, m_frameHwDepthH, (int)m_frameHwDepthFmt);
    }
    return true;
}

bool DlssEngine::IsJitterActive(const LightingConfig& cfg) const {
    if (!m_initialized || !m_shadersOK || cfg.dlssMode <= 0) return false;
    if (cfg.dlssMode == 3) return true; // Self-developed 6-DOF TAA/TAAU works on ALL GPUs without NGX!
    return !DlaaProcessor::NgxInitFailed() && !m_ngxFeatureFailed;
}

float DlssEngine::GetDesiredMipLodBias(const LightingConfig& cfg) const {
    if (!IsJitterActive(cfg) || !IsUpscaling()) return 0.0f;
    // NVIDIA DLSS Programming Guide Section 3.5: lodBias = log2(renderRes / targetRes)
    const double areaScale = std::sqrt(((double)m_renderW * (double)m_renderH) /
                                       ((double)m_outW * (double)m_outH));
    if (areaScale >= 0.99) return 0.0f;
    float bias = (float)std::log2(areaScale);
    bias = std::max(-2.0f, std::min(0.0f, bias));
    // Quantize to 0.125 steps so sampler cache stays tiny & stable
    return std::floor(bias * 8.0f + 0.5f) * 0.125f;
}

bool DlssEngine::IsNgxAvailable() const {
    return m_initialized && !DlaaProcessor::NgxInitFailed();
}

const char* DlssEngine::GetQualityName() const {
    if (m_ranTaaThisFrame) {
        return IsUpscaling() ? "自研TAAU超分" : "自研TAA抗锯齿";
    }
    return (m_dlaa && m_dlssFeatureBuilt) ? m_dlaa->QualityName() : "N/A";
}

const char* DlssEngine::GetPresetName() const {
    if (m_ranTaaThisFrame) return "6-DOF YCoCg";
    return DlaaProcessor::RenderPresetName();
}

bool DlssEngine::EnsureCommonTargets(uint32_t renderW, uint32_t renderH, uint32_t outW, uint32_t outH, bool needNgx) {
    if (renderW < 640 || renderH < 360 || outW < 640 || outH < 360) return false;
    if (renderW > outW || renderH > outH) {
        m_statusText = "缩放超过 100%，请将游戏内缩放调至 <=100% (或用真67% 2D缩放)";
        return false;
    }

    const bool resChanged = (m_renderW != renderW || m_renderH != renderH || m_outW != outW || m_outH != outH);
    if (resChanged) {
        ReleaseTargets();
        m_ngxFeatureFailed = false;
        bool ok = true;
        ok &= m_colorIn.Create(m_device, renderW, renderH, DXGI_FORMAT_R8G8B8A8_UNORM);
        ok &= m_depthR32.Create(m_device, renderW, renderH, DXGI_FORMAT_R32_FLOAT);
        ok &= m_mvRG16F.Create(m_device, renderW, renderH, DXGI_FORMAT_R16G16_FLOAT);
        ok &= m_biasR8.Create(m_device, renderW, renderH, DXGI_FORMAT_R8_UNORM);
        ok &= m_linearZ[0].Create(m_device, renderW, renderH, DXGI_FORMAT_R16_FLOAT);
        ok &= m_linearZ[1].Create(m_device, renderW, renderH, DXGI_FORMAT_R16_FLOAT);
        if (!ok) {
            ReleaseTargets();
            m_statusText = "GPU 缓冲分配失败";
            return false;
        }
        m_renderW = renderW;
        m_renderH = renderH;
        m_outW    = outW;
        m_outH    = outH;
        m_needReset = true;
        m_hasPrevLinZ = false;
        m_hasTaaHist  = false;
        m_hasPrevCand = false;
    }

    if (needNgx) {
        if (m_ngxFeatureFailed) {
            return false;
        }
        if (!m_dlssOut.uav && !m_dlssOut.Create(m_device, outW, outH, DXGI_FORMAT_R8G8B8A8_UNORM)) {
            m_statusText = "DLSS 输出缓冲分配失败";
            return false;
        }
        if (!m_dlssFeatureBuilt) {
            if (!m_dlaa->Init(m_device, renderW, renderH, outW, outH, /*depthInverted=*/true, /*hdr=*/false)) {
                m_ngxFeatureFailed = true;
                m_statusText = "NGX 初始化失败 (可切换为 模式3: 自研 6-DOF TAA/TAAU!)";
                return false;
            }
            m_dlssFeatureBuilt = true;
            m_needReset = true;
            char buf[128];
            snprintf(buf, sizeof(buf), "%s 运行中 (%ux%u -> %ux%u)",
                     m_dlaa->QualityName(), renderW, renderH, outW, outH);
            m_statusText = buf;
            Logger::Info("DlssEngine V22.4: Active %s (%ux%u -> %ux%u, R8G8B8A8_UNORM, preset=%s)",
                         m_dlaa->QualityName(), renderW, renderH, outW, outH, DlaaProcessor::RenderPresetName());
        }
    } else {
        if (!m_taaTargetsReady) {
            if (!m_taaHist[0].Create(m_device, outW, outH, DXGI_FORMAT_R10G10B10A2_UNORM) ||
                !m_taaHist[1].Create(m_device, outW, outH, DXGI_FORMAT_R10G10B10A2_UNORM)) {
                m_taaHist[0].Release();
                m_taaHist[1].Release();
                m_statusText = "TAA 历史缓冲分配失败";
                return false;
            }
            m_taaTargetsReady = true;
            m_hasTaaHist = false;
            char buf[128];
            snprintf(buf, sizeof(buf), "%s 运行中 (%ux%u -> %ux%u)",
                     (renderW < outW || renderH < outH) ? "自研 6-DOF TAAU" : "自研 6-DOF TAA",
                     renderW, renderH, outW, outH);
            m_statusText = buf;
            Logger::Info("DlssEngine V22.4: Active Self-Developed 6-DOF %s (%ux%u -> %ux%u, R10G10B10A2_UNORM + Catmull-Rom + YCoCg + RCAS)",
                         (renderW < outW || renderH < outH) ? "TAAU" : "TAA", renderW, renderH, outW, outH);
        }
    }
    return true;
}

bool DlssEngine::ExecuteAtFinalBlit(ID3D11DeviceContext* ctx,
                                    ID3D11DeviceContext1* ctx1,
                                    ID3D11ShaderResourceView* srcColorSRV,
                                    ID3D11RenderTargetView* outBackbufferRTV,
                                    uint32_t outW, uint32_t outH,
                                    DXGI_FORMAT outRtvFmt,
                                    Stage3GI& /*stage3*/,
                                    const LightingConfig& cfg,
                                    uint32_t frameIndex,
                                    float deltaTimeSec,
                                    bool jitterApplied) {
    if (!m_initialized || !m_shadersOK || cfg.dlssMode <= 0 || !ctx || !srcColorSRV || !outBackbufferRTV) {
        return false;
    }
    const bool useBuiltinTAA = (cfg.dlssMode == 3);
    if (!useBuiltinTAA && (DlaaProcessor::NgxInitFailed() || m_ngxFeatureFailed)) {
        m_statusText = "NGX 不可用 (请切到 模式3: 自研 6-DOF TAA/TAAU!)";
        return false;
    }
    if (m_lastActiveMode != cfg.dlssMode) {
        m_lastActiveMode = cfg.dlssMode;
        m_ngxFeatureFailed = false;
        m_needReset  = true;
        m_hasTaaHist = false;
    }

    // Inspect source color dimensions & SRV format
    uint32_t srcW = 0, srcH = 0;
    bool srcIsSRGB = false;
    {
        D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
        srcColorSRV->GetDesc(&srvd);
        srcIsSRGB = IsSRGBFormat(srvd.Format);
        ID3D11Resource* r = nullptr;
        srcColorSRV->GetResource(&r);
        if (!r) return false;
        ID3D11Texture2D* t2 = nullptr;
        if (SUCCEEDED(r->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t2)) && t2) {
            D3D11_TEXTURE2D_DESC td{};
            t2->GetDesc(&td);
            if (td.SampleDesc.Count == 1) {
                srcW = td.Width;
                srcH = td.Height;
            }
            t2->Release();
        }
        r->Release();
    }
    if (srcW < 640 || srcH < 360) return false;

    // Ensure hardware scene depth was snapshotted at matching render dimensions!
    if (!m_hwDepthSnapOK && !SnapshotHwDepth(ctx)) {
        return false;
    }
    if (!m_hwDepthCopySRV || m_hwDepthCopyW != srcW || m_hwDepthCopyH != srcH) {
        return false;
    }

    if (cfg.dlssMode == 1 && (srcW > outW || srcH > outH)) {
        m_statusText = "缩放超过 100%，请降至 100%(DLAA) 或真67%(DLSS)";
        return false;
    }

    // V22.4: Guard D3D11 context state BEFORE EnsureCommonTargets() (NGX CreateFeature mutates CS/RTV/SRV/UAV state!)
    DlssStateGuard guard(ctx, ctx1);

    if (!EnsureCommonTargets(srcW, srcH, outW, outH, !useBuiltinTAA)) {
        return false;
    }

    // Reset temporal history if paused / menu / frame gap > 4
    if (m_lastExecFrame > 0 && (frameIndex <= m_lastExecFrame || (frameIndex - m_lastExecFrame) > 4u)) {
        m_needReset   = true;
        m_hasPrevLinZ = false;
        m_hasTaaHist  = false;
        m_hasPrevCand = false;
        m_hasGoodSolve = false;
        m_worldMissHoldRun = 0;
    }

    const uint32_t curC  = m_curCandIdx;
    const uint32_t prevC = m_curCandIdx ^ 1u;

    // V22.4 Zero-Allocation Stack-Array Pair Matching (ZERO heap allocs per frame!)
    struct MatchPair { uint32_t prevAddr; uint32_t curAddr; uint32_t ic; const void* vb; bool unique; };
    auto sameLoose = [](const MvpDrawKey& a, const MvpDrawKey& b) {
        return a.indexCount == b.indexCount && a.startIndex == b.startIndex && a.baseVertex == b.baseVertex;
    };
    MatchPair matches[kLayers][kMaxSlots];
    int matchCnt[kLayers] = { 0, 0 };
    if (m_hasPrevCand && !m_needReset) {
        for (int l = 0; l < kLayers; ++l) {
            const int nc = m_candCount[curC][l];
            const int np = m_candCount[prevC][l];
            if (nc <= 0 || np <= 0) continue;
            for (int ci = 0; ci < nc && matchCnt[l] < kMaxSlots; ++ci) {
                const MvpDrawKey& ck = m_candKeys[curC][l][ci];
                int occ = 0, totC = 0, totP = 0;
                for (int c2 = 0; c2 < nc; ++c2) {
                    if (m_candKeys[curC][l][c2] == ck) {
                        if (c2 < ci) ++occ;
                        ++totC;
                    }
                }
                int hitP = -1, seen = 0;
                for (int pi = 0; pi < np; ++pi) {
                    if (!(m_candKeys[prevC][l][pi] == ck)) continue;
                    ++totP;
                    if (hitP < 0 && seen++ == occ) hitP = pi;
                }
                if (hitP >= 0) {
                    uint32_t pAddr = (uint32_t)(l * kMaxSlots + hitP) * kSlotBytes;
                    uint32_t cAddr = (uint32_t)(l * kMaxSlots + ci)   * kSlotBytes;
                    matches[l][matchCnt[l]++] = { pAddr, cAddr, ck.indexCount, ck.vb, (totC == 1 && totP == 1) };
                    continue;
                }
                if (totP == 0) {
                    int lc = 0, lp = 0, pj = -1;
                    for (int c2 = 0; c2 < nc && lc < 2; ++c2) if (sameLoose(m_candKeys[curC][l][c2], ck)) ++lc;
                    if (lc == 1) {
                        for (int pi = 0; pi < np && lp < 2; ++pi) if (sameLoose(m_candKeys[prevC][l][pi], ck)) { ++lp; pj = pi; }
                        if (lp == 1) {
                            uint32_t pAddr = (uint32_t)(l * kMaxSlots + pj) * kSlotBytes;
                            uint32_t cAddr = (uint32_t)(l * kMaxSlots + ci) * kSlotBytes;
                            matches[l][matchCnt[l]++] = { pAddr, cAddr, ck.indexCount, ck.vb, false };
                        }
                    }
                }
            }
        }
    }

    // Select up to 32 world pairs (per-VB deduped + evenly spaced in record order — NEVER sorted by indexCount!)
    MatchPair chosenWorld[32];
    uint32_t chosenWorldCnt = 0;
    {
        MatchPair vbPrim[kMaxSlots], vbSec[kMaxSlots];
        int vbPrimCnt = 0, vbSecCnt = 0;
        const void* vbPtrs[kMaxSlots];
        int vbCnts[kMaxSlots];
        int vbUnique = 0;
        auto countVB = [&](const void* vb) -> int& {
            for (int i = 0; i < vbUnique; ++i) if (vbPtrs[i] == vb) return vbCnts[i];
            int idx = vbUnique++;
            vbPtrs[idx] = vb;
            vbCnts[idx] = 0;
            return vbCnts[idx];
        };
        for (int pass = 0; pass < 2; ++pass) {
            const bool wantUniq = (pass == 0);
            for (int i = 0; i < matchCnt[0]; ++i) {
                const auto& m = matches[0][i];
                if (m.unique != wantUniq) continue;
                int& c = countVB(m.vb);
                if (c == 0) { vbPrim[vbPrimCnt++] = m; ++c; }
                else if (c < 2) { vbSec[vbSecCnt++] = m; ++c; }
            }
        }
        constexpr uint32_t kWorldBudget = 32u;
        if ((uint32_t)vbPrimCnt >= kWorldBudget) {
            for (uint32_t j = 0; j < kWorldBudget; ++j) {
                chosenWorld[chosenWorldCnt++] = vbPrim[(size_t)(((uint64_t)j * (uint64_t)vbPrimCnt) / kWorldBudget)];
            }
        } else {
            for (int i = 0; i < vbPrimCnt; ++i) chosenWorld[chosenWorldCnt++] = vbPrim[i];
            const uint32_t need = kWorldBudget - chosenWorldCnt;
            if ((uint32_t)vbSecCnt <= need) {
                for (int i = 0; i < vbSecCnt; ++i) chosenWorld[chosenWorldCnt++] = vbSec[i];
            } else {
                for (uint32_t j = 0; j < need; ++j) {
                    chosenWorld[chosenWorldCnt++] = vbSec[(size_t)(((uint64_t)j * (uint64_t)vbSecCnt) / need)];
                }
            }
        }
    }

    // Select up to 16 cabin pairs (per-VB capped <=2 so a rotating steering wheel cannot dominate R_cabin!)
    MatchPair chosenCabin[16];
    uint32_t chosenCabinCnt = 0;
    {
        MatchPair cabSorted[kMaxSlots];
        const int cabN = matchCnt[1];
        for (int i = 0; i < cabN; ++i) cabSorted[i] = matches[1][i];
        std::sort(cabSorted, cabSorted + cabN, [](const MatchPair& a, const MatchPair& b) {
            if (a.unique != b.unique) return a.unique;
            return a.ic > b.ic;
        });
        const void* vbPtrs[kMaxSlots];
        int vbCnts[kMaxSlots];
        int vbUnique = 0;
        auto countVB = [&](const void* vb) -> int& {
            for (int i = 0; i < vbUnique; ++i) if (vbPtrs[i] == vb) return vbCnts[i];
            int idx = vbUnique++;
            vbPtrs[idx] = vb;
            vbCnts[idx] = 0;
            return vbCnts[idx];
        };
        MatchPair overflow[kMaxSlots];
        int overflowCnt = 0;
        for (int i = 0; i < cabN && chosenCabinCnt < 16u; ++i) {
            const auto& m = cabSorted[i];
            int& c = countVB(m.vb);
            if (c < 2) { chosenCabin[chosenCabinCnt++] = m; ++c; }
            else overflow[overflowCnt++] = m;
        }
        for (int i = 0; i < overflowCnt && chosenCabinCnt < 16u; ++i) {
            chosenCabin[chosenCabinCnt++] = overflow[i];
        }
    }

    m_lastWorldMatches = matchCnt[0];
    m_lastCabinMatches = matchCnt[1];

    // Transient world-miss hold (up to 2 frames): prevents 1-frame shimmer flashes if scene draws temporarily miss
    uint32_t holdFlags = 0u;
    const bool worldMiss = (chosenWorldCnt == 0u);
    if (worldMiss && m_hasGoodSolve && !m_needReset && m_worldMissHoldRun < 2) {
        holdFlags |= 1u;
        m_worldMissHoldRun++;
    } else if (!worldMiss) {
        m_worldMissHoldRun = 0;
        m_hasGoodSolve = true;
    }

    const bool hasAnyMatch = (chosenWorldCnt > 0u || chosenCabinCnt > 0u || (holdFlags != 0u));
    const bool doReset = m_needReset || !hasAnyMatch;

    const uint32_t curLinIdx  = m_linZIdx;
    const uint32_t prevLinIdx = m_linZIdx ^ 1u;

    ID3D11RenderTargetView* nullRTV = nullptr;
    ctx->OMSetRenderTargets(1, &nullRTV, nullptr);
    ID3D11ShaderResourceView*  nullSRVs[16] = {};
    ID3D11UnorderedAccessView* nullUAVs[8] = {};

    // PASS A: Solve R_world / R_cabin / R_ego / InvRow3 via 64-thread Consensus + Medoid Compute Shader (~0.025 ms!)
    {
        SolveCBData scb{};
        const uint32_t nw = std::min(chosenWorldCnt, 32u);
        const uint32_t nc = std::min(chosenCabinCnt, 16u);
        const uint32_t nAllW = std::min((uint32_t)matchCnt[0], 96u);
        for (uint32_t k = 0; k < nw; ++k) {
            scb.pairs[k][0] = chosenWorld[k].prevAddr;
            scb.pairs[k][1] = chosenWorld[k].curAddr;
            scb.pairs[k][2] = chosenWorld[k].ic;
        }
        for (uint32_t k = 0; k < nc; ++k) {
            scb.pairs[32u + k][0] = chosenCabin[k].prevAddr;
            scb.pairs[32u + k][1] = chosenCabin[k].curAddr;
            scb.pairs[32u + k][2] = chosenCabin[k].ic;
        }
        for (uint32_t k = 0; k < nAllW; ++k) {
            scb.allWorld[k][0] = matches[0][k].prevAddr;
            scb.allWorld[k][1] = matches[0][k].curAddr;
            scb.allWorld[k][2] = matches[0][k].ic;
        }
        scb.counts[0] = nw;
        scb.counts[1] = nc;
        scb.counts[2] = nAllW;
        scb.counts[3] = holdFlags;
        scb.params[0] = 30.0f; // nearRejectM: exclude own truck & full trailer from static world consensus!
        scb.params[1] = 8.0f;  // egoOriginM: scan near <8m exterior objects for own truck R_ego!

        D3D11_MAPPED_SUBRESOURCE ms{};
        if (SUCCEEDED(ctx->Map(m_solveCB, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            std::memcpy(ms.pData, &scb, sizeof(scb));
            ctx->Unmap(m_solveCB, 0);
        }

        ID3D11ShaderResourceView* solveSRVs[2] = { m_candSRV[prevC], m_candSRV[curC] };
        ctx->CSSetShader(m_csSolveCameraR, nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, &m_solveCB);
        ctx->CSSetShaderResources(0, 2, solveSRVs);
        ctx->CSSetUnorderedAccessViews(0, 1, &m_solveUAV, nullptr);
        ctx->Dispatch(1u, 1u, 1u);
        ctx->CSSetUnorderedAccessViews(0, 1, nullUAVs, nullptr);
        ctx->CSSetShaderResources(0, 2, nullSRVs);
    }

    // PASS B: Single-Dispatch Half-Bandwidth NGX Input Builder (~0.10 ms!)
    const float effJitX = jitterApplied ? m_jitterX : 0.0f;
    const float effJitY = jitterApplied ? m_jitterY : 0.0f;
    DlssCBData cb{};
    cb.renderSize[0] = (float)srcW;
    cb.renderSize[1] = (float)srcH;
    cb.renderSize[2] = 1.0f / (float)srcW;
    cb.renderSize[3] = 1.0f / (float)srcH;
    cb.outSize[0]    = (float)outW;
    cb.outSize[1]    = (float)outH;
    cb.outSize[2]    = 1.0f / (float)outW;
    cb.outSize[3]    = 1.0f / (float)outH;
    cb.params[0]     = hasAnyMatch ? 1.0f : 0.0f;
    cb.params[1]     = std::max(0.0f, std::min(1.0f, cfg.dlssReactiveBias));
    cb.params[2]     = std::max(0.0f, std::min(1.0f, cfg.dlssSharpness));
    cb.params[3]     = IsSRGBFormat(outRtvFmt) ? 1.0f : 0.0f;
    cb.jitter[0]     = effJitX;
    cb.jitter[1]     = effJitY;
    cb.jitter[2]     = srcIsSRGB ? 1.0f : 0.0f;
    cb.jitter[3]     = 3.0f; // egoPixelM = 3.0m (JRDevo battle-tested own-mirror/hood cutoff)
    cb.taaParams[0]  = std::max(0.50f, std::min(0.95f, cfg.taaStability));
    cb.taaParams[1]  = (m_hasTaaHist && !doReset) ? 1.0f : 0.0f;
    cb.taaParams[2]  = (srcW < outW || srcH < outH) ? 1.0f : 0.0f;
    cb.taaParams[3]  = 0.0f;
    {
        D3D11_MAPPED_SUBRESOURCE ms{};
        if (SUCCEEDED(ctx->Map(m_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            std::memcpy(ms.pData, &cb, sizeof(cb));
            ctx->Unmap(m_cb, 0);
        }
    }

    ID3D11ShaderResourceView* csSRVs[4] = {
        m_hwDepthCopySRV,
        m_solveSRV,
        srcColorSRV,
        m_hasPrevLinZ ? m_linearZ[prevLinIdx].srv : m_dummyFloatSRV
    };
    ID3D11UnorderedAccessView* csUAVs[5] = {
        m_depthR32.uav,
        m_mvRG16F.uav,
        m_biasR8.uav,
        m_linearZ[curLinIdx].uav,
        m_colorIn.uav
    };
    ID3D11SamplerState* samps[2] = { m_linClamp, m_ptClamp };
    ctx->CSSetShader(m_csBuildInputs, nullptr, 0);
    ctx->CSSetConstantBuffers(0, 1, &m_cb);
    ctx->CSSetSamplers(0, 2, samps);
    ctx->CSSetShaderResources(0, 4, csSRVs);
    ctx->CSSetUnorderedAccessViews(0, 5, csUAVs, nullptr);
    ctx->Dispatch((srcW + 7u) / 8u, (srcH + 7u) / 8u, 1u);

    ctx->CSSetUnorderedAccessViews(0, 5, nullUAVs, nullptr);
    ctx->CSSetShaderResources(0, 4, nullSRVs);
    ctx->CSSetShader(nullptr, nullptr, 0);

    // PASS C: Either Self-Developed 6-DOF TAA/TAAU (Mode 3, ~0.35ms, ALL GPUs!) OR NVIDIA NGX DLAA/DLSS 4 (Modes 1/2)!
    ID3D11ShaderResourceView* resolvedOutputSRV = nullptr;
    if (useBuiltinTAA) {
        const uint32_t curTaaIdx  = m_taaHistIdx;
        const uint32_t prevTaaIdx = m_taaHistIdx ^ 1u;

        ID3D11ShaderResourceView* taaSRVs[5] = {
            m_colorIn.srv,                                      // t4
            m_depthR32.srv,                                     // t5
            m_mvRG16F.srv,                                      // t6
            m_biasR8.srv,                                       // t7
            m_hasTaaHist ? m_taaHist[prevTaaIdx].srv : m_colorIn.srv // t8
        };
        ctx->CSSetShader(m_csTaaResolve, nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, &m_cb);
        ctx->CSSetSamplers(0, 2, samps);
        ctx->CSSetShaderResources(4, 5, taaSRVs);
        ctx->CSSetUnorderedAccessViews(5, 1, &m_taaHist[curTaaIdx].uav, nullptr);
        ctx->Dispatch((outW + 7u) / 8u, (outH + 7u) / 8u, 1u);

        ID3D11UnorderedAccessView* nullU1 = nullptr;
        ID3D11ShaderResourceView*  nullS5[5] = {};
        ctx->CSSetUnorderedAccessViews(5, 1, &nullU1, nullptr);
        ctx->CSSetShaderResources(4, 5, nullS5);
        ctx->CSSetShader(nullptr, nullptr, 0);

        resolvedOutputSRV = m_taaHist[curTaaIdx].srv;
        m_taaHistIdx      = prevTaaIdx;
        m_hasTaaHist      = true;
        m_ranTaaThisFrame = true;
    } else {
        DlaaFrameParams fp{};
        fp.jitterX       = effJitX;
        fp.jitterY       = effJitY;
        fp.mvScaleX      = 1.0f;
        fp.mvScaleY      = 1.0f;
        fp.reset         = doReset;
        fp.depthInverted = true;
        fp.mvJittered    = false;
        fp.frameTimeMs   = (deltaTimeSec > 0.0005f && deltaTimeSec < 0.5f) ? (deltaTimeSec * 1000.0f) : 0.0f;

        ID3D11ShaderResourceView* biasArg = (cfg.dlssReactiveBias > 0.005f) ? m_biasR8.srv : nullptr;
        bool evalOK = m_dlaa->Evaluate(ctx, m_colorIn.srv, m_depthR32.srv, m_mvRG16F.srv, m_dlssOut.uav, fp, biasArg);
        // Immediately unbind NGX CS UAVs/SRVs before Pass D binds m_dlssOut.srv to PS!
        ctx->CSSetUnorderedAccessViews(0, 8, nullUAVs, nullptr);
        ctx->CSSetShaderResources(0, 16, nullSRVs);
        ctx->CSSetShader(nullptr, nullptr, 0);
        if (!evalOK) {
            m_statusText = "DLSS Evaluate 失败 (回退原版输出)";
            return false;
        }
        resolvedOutputSRV = m_dlssOut.srv;
        m_ranTaaThisFrame = false;
    }

    // PASS D: Single-Pass AMD FidelityFX RCAS Anti-Ringing Sharpen Blit -> SwapChain Backbuffer!
    D3D11_VIEWPORT vp{ 0.0f, 0.0f, (float)outW, (float)outH, 0.0f, 1.0f };
    ctx->OMSetRenderTargets(1, &outBackbufferRTV, nullptr);
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetScissorRects(0, nullptr);
    ctx->RSSetState(m_rsNoCull);
    ctx->OMSetDepthStencilState(m_dsDisable, 0);
    ctx->OMSetBlendState(m_bsOpaque, nullptr, 0xFFFFFFFF);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->GSSetShader(nullptr, nullptr, 0);
    ctx->HSSetShader(nullptr, nullptr, 0);
    ctx->DSSetShader(nullptr, nullptr, 0);
    ctx->VSSetShader(m_vsFullscreen, nullptr, 0);
    ctx->PSSetShader(m_psRcasBlit, nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, &m_cb);
    ctx->PSSetSamplers(0, 2, samps);
    ctx->PSSetShaderResources(0, 1, &resolvedOutputSRV);
    ctx->Draw(3, 0);

    // Flip candidate & linearZ ping-pong buffers for next frame!
    m_curCandIdx    = prevC;
    m_hasPrevCand   = (m_candCount[curC][0] > 0 || m_candCount[curC][1] > 0);
    m_linZIdx       = prevLinIdx;
    m_hasPrevLinZ   = true;
    m_needReset     = false;
    m_lastExecFrame = frameIndex;
    m_ranThisFrame  = true;
    return true;
}

} // namespace ol
