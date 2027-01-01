#include "render_pipeline.h"
#include "dxbc_cache.h"
#include "logger.h"
#include "embedded_shaders.h"
#include <d3dcompiler.h>
#include <cmath>
#include <cstring>
#include <algorithm>
#include <windows.h>

namespace ol {

namespace {

bool IsDiskShaderNewerThanBuild(const std::wstring& diskPath) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(diskPath.c_str(), GetFileExInfoStandard, &fad)) return false;
    ULARGE_INTEGER u{};
    u.LowPart  = fad.ftLastWriteTime.dwLowDateTime;
    u.HighPart = fad.ftLastWriteTime.dwHighDateTime;
    return u.QuadPart > (kEmbeddedBuildFileTime + 20000000ULL);
}

// Complete D3D11.1-aware RAII state guard (preserves FirstConstant / NumConstants ring offsets!)
struct D3D11StateGuard {
    ID3D11DeviceContext*  ctx  = nullptr;
    ID3D11DeviceContext1* ctx1 = nullptr;

    ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
    ID3D11DepthStencilView* dsv = nullptr;
    UINT numViewports = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
    UINT numScissors = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    D3D11_RECT scissors[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};

    ID3D11RasterizerState* rs = nullptr;
    ID3D11BlendState* bs = nullptr;
    FLOAT blendFactor[4] = {};
    UINT sampleMask = 0xFFFFFFFF;
    ID3D11DepthStencilState* dss = nullptr;
    UINT stencilRef = 0;

    ID3D11InputLayout* inputLayout = nullptr;
    D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    ID3D11GeometryShader* gs = nullptr;
    ID3D11HullShader* hs = nullptr;
    ID3D11DomainShader* ds = nullptr;
    ID3D11ComputeShader* cs = nullptr;

    ID3D11ShaderResourceView* psSRVs[8] = {};
    ID3D11SamplerState* psSamplers[2] = {};
    ID3D11Buffer* psCB0 = nullptr;
    UINT psCB0First = 0, psCB0Num = 0;

    explicit D3D11StateGuard(ID3D11DeviceContext* c) : ctx(c) {
        if (!ctx) return;
        ctx->QueryInterface(__uuidof(ID3D11DeviceContext1), (void**)&ctx1);
        ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);
        ctx->RSGetViewports(&numViewports, viewports);
        ctx->RSGetScissorRects(&numScissors, scissors);
        ctx->RSGetState(&rs);
        ctx->OMGetBlendState(&bs, blendFactor, &sampleMask);
        ctx->OMGetDepthStencilState(&dss, &stencilRef);
        ctx->IAGetInputLayout(&inputLayout);
        ctx->IAGetPrimitiveTopology(&topology);
        ctx->VSGetShader(&vs, nullptr, nullptr);
        ctx->PSGetShader(&ps, nullptr, nullptr);
        ctx->GSGetShader(&gs, nullptr, nullptr);
        ctx->HSGetShader(&hs, nullptr, nullptr);
        ctx->DSGetShader(&ds, nullptr, nullptr);
        ctx->CSGetShader(&cs, nullptr, nullptr);
        ctx->PSGetShaderResources(0, 8, psSRVs);
        ctx->PSGetSamplers(0, 2, psSamplers);
        if (ctx1) ctx1->PSGetConstantBuffers1(0, 1, &psCB0, &psCB0First, &psCB0Num);
        else ctx->PSGetConstantBuffers(0, 1, &psCB0);
    }

    ~D3D11StateGuard() {
        if (!ctx) return;
        ID3D11ShaderResourceView* nulls[8] = {};
        ctx->PSSetShaderResources(0, 8, nulls);
        ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, dsv);
        ctx->RSSetViewports(numViewports, viewports);
        ctx->RSSetScissorRects(numScissors, scissors);
        ctx->RSSetState(rs);
        ctx->OMSetBlendState(bs, blendFactor, sampleMask);
        ctx->OMSetDepthStencilState(dss, stencilRef);
        ctx->IASetInputLayout(inputLayout);
        ctx->IASetPrimitiveTopology(topology);
        ctx->VSSetShader(vs, nullptr, 0);
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->GSSetShader(gs, nullptr, 0);
        ctx->HSSetShader(hs, nullptr, 0);
        ctx->DSSetShader(ds, nullptr, 0);
        ctx->CSSetShader(cs, nullptr, 0);
        ctx->PSSetShaderResources(0, 8, psSRVs);
        ctx->PSSetSamplers(0, 2, psSamplers);
        if (ctx1) {
            UINT n = psCB0 ? ((psCB0Num >= 16) ? psCB0Num : 4096) : 0;
            UINT f = psCB0 ? psCB0First : 0;
            ctx1->PSSetConstantBuffers1(0, 1, &psCB0, &f, &n);
            ctx1->Release();
        } else {
            ctx->PSSetConstantBuffers(0, 1, &psCB0);
        }

        auto rel = [](auto* p) { if (p) p->Release(); };
        for (auto* r : rtvs) rel(r);
        rel(dsv); rel(rs); rel(bs); rel(dss); rel(inputLayout);
        rel(vs); rel(ps); rel(gs); rel(hs); rel(ds); rel(cs);
        for (auto* s : psSRVs) rel(s);
        for (auto* s : psSamplers) rel(s);
        rel(psCB0);
    }
};

struct alignas(16) FrameConstants {
    float resolution[4];
    float cameraParams[4];
    float flags0[4];
    float flags1[4];
    float sunDir[4];
    float iblParams[4];
    float fogWetParams[4];
    float aoParams0[4];
    float aoParams1[4];
    float hdrParams0[4];
    float hdrParams1[4];
    float bloomParams[4];
    float gradeParams[4];
    float aaParams[4];
    float sharpenParams[4];
    float passParams[4];
};

} // namespace

bool RenderPipeline::RenderTarget::Create(ID3D11Device* dev, uint32_t width, uint32_t height, DXGI_FORMAT format) {
    Release();
    if (!dev || width == 0 || height == 0) return false;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = width; td.Height = height; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = format; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &tex))) return false;
    if (FAILED(dev->CreateRenderTargetView(tex, nullptr, &rtv))) { Release(); return false; }
    if (FAILED(dev->CreateShaderResourceView(tex, nullptr, &srv))) { Release(); return false; }
    w = width; h = height; fmt = format;
    return true;
}

void RenderPipeline::RenderTarget::Release() {
    if (srv) { srv->Release(); srv = nullptr; }
    if (rtv) { rtv->Release(); rtv = nullptr; }
    if (tex) { tex->Release(); tex = nullptr; }
    w = h = 0; fmt = DXGI_FORMAT_UNKNOWN;
}

bool RenderPipeline::Init(ID3D11Device* device, ID3D11DeviceContext* /*ctx*/, const std::wstring& dllDir) {
    m_device    = device;
    m_dllDir    = dllDir;
    m_shaderDir = dllDir + L"\\open_lighting\\shaders";
    m_cacheDir  = dllDir + L"\\open_lighting\\cache";
    m_initialized = (m_device != nullptr);
    m_lastCompileStatus = "Lazy HDR ready (0 MB idle)";
    Logger::Info("RenderPipeline V22.4: Lazy Stage-1 HDR-only pipeline ready (0 shaders / 0 MB VRAM until enabled!).");
    return m_initialized;
}

void RenderPipeline::Shutdown() {
    ReleaseSizeDependentResources();
    auto rel = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
    rel(m_fullscreenVS);
    rel(m_psLumInit); rel(m_psLumAdapt);
    rel(m_psBloomBright); rel(m_psBloomDown); rel(m_psBloomUp);
    rel(m_psTonemap); rel(m_psFXAACas);
    rel(m_linearClamp); rel(m_pointClamp); rel(m_rsNoCull); rel(m_dsDisable); rel(m_bsOpaque);
    rel(m_frameCB); rel(m_dummyBlackSRV); rel(m_dummyBlackTex);
    m_gpuStatesReady = false;
    m_shadersCompiled = false;
    m_device = nullptr;
    m_initialized = false;
}

bool RenderPipeline::CompileShaderPair(const std::wstring& diskName, const char* fallbackSrc,
                                       const char* psEntry, ID3D11PixelShader** outPS) {
    std::wstring diskPath = m_shaderDir + L"\\" + diskName;
    ID3DBlob* blob = nullptr;
    ID3DBlob* err  = nullptr;
    HRESULT hr = E_FAIL;

    if (IsDiskShaderNewerThanBuild(diskPath)) {
        hr = D3DCompileFromFile(diskPath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
                                psEntry, "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &err);
        if (FAILED(hr)) {
            Logger::Error("RenderPipeline disk compile error (%s): %s", psEntry,
                          err ? (const char*)err->GetBufferPointer() : "unknown");
            if (err) { err->Release(); err = nullptr; }
        }
    }
    if (FAILED(hr) && fallbackSrc) {
        std::string combined = std::string(kEmbedded_common_hlsl) + "\n" + fallbackSrc;
        size_t pos = combined.find("#include \"common.hlsl\"");
        if (pos != std::string::npos) {
            combined.replace(pos, std::strlen("#include \"common.hlsl\""), "// embedded common.hlsl");
        }
        hr = CompileHLSLCached(m_cacheDir, combined.c_str(), combined.size(), psEntry,
                               psEntry, "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, &blob, &err);
        if (FAILED(hr)) {
            Logger::Error("RenderPipeline embedded compile error (%s): %s", psEntry,
                          err ? (const char*)err->GetBufferPointer() : "unknown");
            if (err) { err->Release(); err = nullptr; }
            return false;
        }
    }
    if (err) err->Release();
    if (!blob) return false;

    ID3D11PixelShader* ps = nullptr;
    hr = m_device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &ps);
    blob->Release();
    if (FAILED(hr) || !ps) return false;
    if (*outPS) (*outPS)->Release();
    *outPS = ps;
    return true;
}

bool RenderPipeline::EnsureSharedStatesAndShaders() {
    if (!m_device) return false;
    if (!m_gpuStatesReady) {
        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = sizeof(FrameConstants);
        cbd.Usage = D3D11_USAGE_DYNAMIC;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(m_device->CreateBuffer(&cbd, nullptr, &m_frameCB))) return false;

        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(m_device->CreateSamplerState(&sd, &m_linearClamp))) return false;
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        if (FAILED(m_device->CreateSamplerState(&sd, &m_pointClamp))) return false;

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

        uint32_t zero = 0;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = 1; td.Height = 1; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{ &zero, 4, 0 };
        if (SUCCEEDED(m_device->CreateTexture2D(&td, &init, &m_dummyBlackTex))) {
            m_device->CreateShaderResourceView(m_dummyBlackTex, nullptr, &m_dummyBlackSRV);
        }
        m_gpuStatesReady = true;
    }
    if (!m_shadersCompiled) {
        return ReloadAllShaders();
    }
    return true;
}

bool RenderPipeline::ReloadAllShaders() {
    if (!m_device) return false;
    // Skip work on F9 if lazy HDR was never activated!
    if (!m_gpuStatesReady) return true;

    {
        std::wstring commonPath = m_shaderDir + L"\\common.hlsl";
        ID3DBlob* blob = nullptr;
        ID3DBlob* err  = nullptr;
        HRESULT hr = E_FAIL;
        if (IsDiskShaderNewerThanBuild(commonPath)) {
            hr = D3DCompileFromFile(commonPath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
                                    "VS_Fullscreen", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &err);
        }
        if (FAILED(hr)) {
            if (err) { err->Release(); err = nullptr; }
            hr = CompileHLSLCached(m_cacheDir, kEmbedded_common_hlsl, std::strlen(kEmbedded_common_hlsl),
                                   "common.hlsl", "VS_Fullscreen", "vs_5_0",
                                   D3DCOMPILE_OPTIMIZATION_LEVEL3, &blob, &err);
        }
        if (err) err->Release();
        if (FAILED(hr) || !blob) return false;
        ID3D11VertexShader* vs = nullptr;
        hr = m_device->CreateVertexShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &vs);
        blob->Release();
        if (FAILED(hr)) return false;
        if (m_fullscreenVS) m_fullscreenVS->Release();
        m_fullscreenVS = vs;
    }

    bool ok = true;
    ok &= CompileShaderPair(L"hdr_bloom_tonemap.hlsl", kEmbedded_hdr_bloom_tonemap_hlsl, "PS_LumInit",         &m_psLumInit);
    ok &= CompileShaderPair(L"hdr_bloom_tonemap.hlsl", kEmbedded_hdr_bloom_tonemap_hlsl, "PS_LumAdapt",        &m_psLumAdapt);
    ok &= CompileShaderPair(L"hdr_bloom_tonemap.hlsl", kEmbedded_hdr_bloom_tonemap_hlsl, "PS_BloomBright",     &m_psBloomBright);
    ok &= CompileShaderPair(L"hdr_bloom_tonemap.hlsl", kEmbedded_hdr_bloom_tonemap_hlsl, "PS_BloomDownsample", &m_psBloomDown);
    ok &= CompileShaderPair(L"hdr_bloom_tonemap.hlsl", kEmbedded_hdr_bloom_tonemap_hlsl, "PS_BloomUpsample",   &m_psBloomUp);
    ok &= CompileShaderPair(L"hdr_bloom_tonemap.hlsl", kEmbedded_hdr_bloom_tonemap_hlsl, "PS_TonemapCombine",  &m_psTonemap);
    ok &= CompileShaderPair(L"aa_cas.hlsl",            kEmbedded_aa_cas_hlsl,            "PS_FXAA_CAS_Final",  &m_psFXAACas);
    m_shadersCompiled = ok;
    if (ok) {
        m_lastCompileStatus = "Stage-1 HDR shaders OK";
        Logger::Info("RenderPipeline V22.4: Stage-1 HDR/Bloom/CAS shaders compiled OK (lazy).");
    }
    return ok;
}

void RenderPipeline::ReleaseHdrAuxTargets() {
    for (int i = 0; i < kBloomMips; ++i) {
        m_bloomMips[i].Release();
        m_bloomUpMips[i].Release();
    }
    m_lumDown64.Release();
    m_lumAdapt[0].Release();
    m_lumAdapt[1].Release();
    m_hdrAuxReady = false;
    m_lumAdaptValid = false;
    m_hdrAuxW = m_hdrAuxH = 0;
}

void RenderPipeline::ReleaseSizeDependentResources() {
    m_sceneCopy.Release();
    m_sceneCopySrvFmt = DXGI_FORMAT_UNKNOWN;
    ReleaseHdrAuxTargets();
}

bool RenderPipeline::EnsureSceneCopy(uint32_t width, uint32_t height, DXGI_FORMAT bbFmt, DXGI_FORMAT rtvFmt) {
    DXGI_FORMAT copyFmt = (bbFmt == DXGI_FORMAT_UNKNOWN) ? DXGI_FORMAT_R8G8B8A8_UNORM : bbFmt;
    const bool rtvIsSRGB = (rtvFmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || rtvFmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);

    // V22.5 Fix: Map _TYPELESS backbuffers using the RTV's concrete sRGB/UNORM view format so hardware sRGB decode
    // matches bbIsHW_SRGB (eliminates double-gamma washout on _TYPELESS + _SRGB swapchains!).
    DXGI_FORMAT srvFmt = copyFmt;
    if (copyFmt == DXGI_FORMAT_R8G8B8A8_TYPELESS)          srvFmt = rtvIsSRGB ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
    else if (copyFmt == DXGI_FORMAT_B8G8R8A8_TYPELESS)     srvFmt = rtvIsSRGB ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_B8G8R8A8_UNORM;
    else if (copyFmt == DXGI_FORMAT_R10G10B10A2_TYPELESS)  srvFmt = DXGI_FORMAT_R10G10B10A2_UNORM;
    else if (copyFmt == DXGI_FORMAT_R16G16B16A16_TYPELESS) srvFmt = DXGI_FORMAT_R16G16B16A16_FLOAT;

    if (m_sceneCopy.tex && m_sceneCopy.srv &&
        m_sceneCopy.w == width && m_sceneCopy.h == height &&
        m_sceneCopy.fmt == copyFmt && m_sceneCopySrvFmt == srvFmt) {
        return true;
    }
    m_sceneCopy.Release();
    m_sceneCopySrvFmt = DXGI_FORMAT_UNKNOWN;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = width; td.Height = height; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = copyFmt; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_sceneCopy.tex))) return false;

    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = srvFmt;
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MipLevels = 1;
    if (FAILED(m_device->CreateShaderResourceView(m_sceneCopy.tex, &sd, &m_sceneCopy.srv))) {
        m_sceneCopy.Release();
        return false;
    }
    m_sceneCopy.w = width; m_sceneCopy.h = height; m_sceneCopy.fmt = copyFmt;
    m_sceneCopySrvFmt = srvFmt;
    return true;
}

bool RenderPipeline::EnsureHdrAuxTargets(uint32_t width, uint32_t height) {
    if (m_hdrAuxReady && m_hdrAuxW == width && m_hdrAuxH == height) return true;
    ReleaseHdrAuxTargets();
    bool ok = true;
    uint32_t bw = std::max(1u, width / 2u);
    uint32_t bh = std::max(1u, height / 2u);
    for (int i = 0; i < kBloomMips; ++i) {
        ok &= m_bloomMips[i].Create(m_device, bw, bh, DXGI_FORMAT_R16G16B16A16_FLOAT);
        ok &= m_bloomUpMips[i].Create(m_device, bw, bh, DXGI_FORMAT_R16G16B16A16_FLOAT);
        bw = std::max(1u, bw / 2u);
        bh = std::max(1u, bh / 2u);
    }
    ok &= m_lumDown64.Create(m_device, 64, 64, DXGI_FORMAT_R16G16_FLOAT);
    ok &= m_lumAdapt[0].Create(m_device, 1, 1, DXGI_FORMAT_R16_FLOAT);
    ok &= m_lumAdapt[1].Create(m_device, 1, 1, DXGI_FORMAT_R16_FLOAT);
    if (ok) {
        m_hdrAuxReady = true;
        m_hdrAuxW = width;
        m_hdrAuxH = height;
        Logger::Info("RenderPipeline V22.4: Lazy-allocated Stage-1 HDR/Bloom targets (%ux%u).", width, height);
    } else {
        ReleaseHdrAuxTargets();
    }
    return ok;
}

bool RenderPipeline::OnResize(uint32_t width, uint32_t height, DXGI_FORMAT backbufferFmt) {
    if (!m_initialized) return false;
    m_width    = width;
    m_height   = height;
    m_bbFormat = backbufferFmt;
    m_frameIndex = 0;
    // Free any previously allocated Stage-1 HDR targets; they re-allocate lazily only if enabled!
    ReleaseSizeDependentResources();
    return true;
}

void RenderPipeline::Execute(ID3D11DeviceContext* ctx,
                             ID3D11Texture2D* backbufferTex,
                             ID3D11RenderTargetView* backbufferRTV,
                             ID3D11ShaderResourceView* /*depthSRV*/,
                             const LightingConfig& cfg,
                             float deltaTimeSec) {
    if (!m_initialized || !ctx) return;

    const bool wantBloomDbg = (cfg.debugView == 5);
    const bool wantHDR      = cfg.enableHDRTonemap || wantBloomDbg;
    const bool wantCAS      = cfg.enableCAS;
    if (!cfg.enabled || (!wantHDR && !wantCAS)) {
        // Release lazy targets immediately when user turns Stage-1 HDR & CAS off -> 0 MB VRAM!
        if (m_sceneCopy.tex || m_hdrAuxReady) {
            ReleaseSizeDependentResources();
        }
        m_lastCompileStatus = "Lazy HDR idle (0 MB VRAM)";
        return;
    }
    if (!backbufferTex || !backbufferRTV) return;

    D3D11_TEXTURE2D_DESC bbDesc{};
    backbufferTex->GetDesc(&bbDesc);
    if (bbDesc.SampleDesc.Count > 1 || bbDesc.Width < 64 || bbDesc.Height < 64) return;
    m_width    = bbDesc.Width;
    m_height   = bbDesc.Height;
    m_bbFormat = bbDesc.Format;

    D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
    backbufferRTV->GetDesc(&rtvDesc);
    const DXGI_FORMAT effRtvFmt = (rtvDesc.Format != DXGI_FORMAT_UNKNOWN) ? rtvDesc.Format : bbDesc.Format;
    const bool bbIsHW_SRGB = (effRtvFmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
                              effRtvFmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);

    if (!EnsureSharedStatesAndShaders()) return;
    if (!EnsureSceneCopy(m_width, m_height, m_bbFormat, effRtvFmt)) return;
    if (!wantHDR && m_hdrAuxReady) {
        ReleaseHdrAuxTargets();
    }
    if (wantHDR && !EnsureHdrAuxTargets(m_width, m_height)) return;
    m_lastCompileStatus = wantHDR ? "Stage-1 HDR shaders OK (active)" : "Stage-1 CAS OK (active)";

    D3D11StateGuard stateGuard(ctx);

    ctx->CopyResource(m_sceneCopy.tex, backbufferTex);

    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(m_fullscreenVS, nullptr, 0);
    ctx->GSSetShader(nullptr, nullptr, 0);
    ctx->HSSetShader(nullptr, nullptr, 0);
    ctx->DSSetShader(nullptr, nullptr, 0);
    ctx->CSSetShader(nullptr, nullptr, 0);
    ctx->RSSetState(m_rsNoCull);
    ctx->RSSetScissorRects(0, nullptr);
    ctx->OMSetDepthStencilState(m_dsDisable, 0);
    ctx->OMSetBlendState(m_bsOpaque, nullptr, 0xFFFFFFFF);
    ID3D11SamplerState* samps[2] = { m_linearClamp, m_pointClamp };
    ctx->PSSetSamplers(0, 2, samps);
    ctx->PSSetConstantBuffers(0, 1, &m_frameCB);

    const float aeMin = std::max(0.05f, cfg.autoExposureMin);
    const float aeMax = std::max(aeMin, cfg.autoExposureMax);

    FrameConstants fc{};
    fc.resolution[0]    = (float)m_width;
    fc.resolution[1]    = (float)m_height;
    fc.resolution[2]    = 1.0f / (float)m_width;
    fc.resolution[3]    = 1.0f / (float)m_height;
    fc.flags0[2]        = (!bbIsHW_SRGB && cfg.inputIsSRGB) ? 1.0f : 0.0f;
    fc.flags0[3]        = (float)m_frameIndex;
    fc.flags1[0]        = std::clamp(deltaTimeSec, 0.001f, 0.25f);
    fc.flags1[1]        = (cfg.splitScreenCompare && !cfg.enableStage3GI) ? 1.0f : 0.0f;
    fc.flags1[2]        = cfg.splitPosition;
    fc.flags1[3]        = (float)cfg.debugView;
    fc.hdrParams0[0]    = cfg.enableHDRTonemap ? 1.0f : 0.0f;
    fc.hdrParams0[1]    = cfg.enableAutoExposure ? 1.0f : 0.0f;
    fc.hdrParams0[2]    = cfg.exposureBias;
    fc.hdrParams0[3]    = cfg.autoExposureSpeed;
    fc.hdrParams1[0]    = aeMin;
    fc.hdrParams1[1]    = aeMax;
    fc.hdrParams1[2]    = cfg.enableBloom ? 1.0f : 0.0f;
    fc.hdrParams1[3]    = cfg.bloomIntensity;
    fc.bloomParams[0]   = cfg.bloomThreshold;
    fc.bloomParams[1]   = cfg.bloomKnee;
    fc.bloomParams[2]   = cfg.bloomRadius;
    fc.bloomParams[3]   = m_lumAdaptValid ? 1.0f : 0.0f;
    fc.gradeParams[0]   = (float)(int)cfg.tonemapMode;
    fc.gradeParams[1]   = cfg.contrast;
    fc.gradeParams[2]   = cfg.saturation;
    fc.gradeParams[3]   = cfg.temperature;
    fc.aaParams[0]      = cfg.tint;
    fc.sharpenParams[2] = wantCAS ? 1.0f : 0.0f;
    fc.sharpenParams[3] = cfg.casSharpness;

    auto uploadCB = [&](uint32_t passW, uint32_t passH) {
        fc.passParams[0] = (float)passW;
        fc.passParams[1] = (float)passH;
        fc.passParams[2] = 1.0f / (float)std::max(1u, passW);
        fc.passParams[3] = 1.0f / (float)std::max(1u, passH);
        D3D11_MAPPED_SUBRESOURCE ms{};
        if (SUCCEEDED(ctx->Map(m_frameCB, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            std::memcpy(ms.pData, &fc, sizeof(fc));
            ctx->Unmap(m_frameCB, 0);
        }
    };
    auto setVP = [&](uint32_t w, uint32_t h) {
        D3D11_VIEWPORT vp{ 0.0f, 0.0f, (float)w, (float)h, 0.0f, 1.0f };
        ctx->RSSetViewports(1, &vp);
    };
    ID3D11ShaderResourceView* nullSRVs[8] = {};
    auto unbind = [&]() {
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        ctx->PSSetShaderResources(0, 8, nullSRVs);
    };

    // Optional Stage-1 HDR (Auto-Exposure + Karis Multi-Mip Bloom + Filmic ACES/AgX/Neutral Grading)
    if (wantHDR) {
        const int curIdx  = m_frameIndex & 1;
        const int prevIdx = curIdx ^ 1;

        if (cfg.enableAutoExposure) {
            setVP(64, 64);
            uploadCB(64, 64);
            ctx->OMSetRenderTargets(1, &m_lumDown64.rtv, nullptr);
            ctx->PSSetShader(m_psLumInit, nullptr, 0);
            ctx->PSSetShaderResources(0, 1, &m_sceneCopy.srv);
            ctx->Draw(3, 0);
            unbind();

            setVP(1, 1);
            uploadCB(1, 1);
            ctx->OMSetRenderTargets(1, &m_lumAdapt[curIdx].rtv, nullptr);
            ctx->PSSetShader(m_psLumAdapt, nullptr, 0);
            ID3D11ShaderResourceView* lumSRVs[2] = { m_lumDown64.srv, m_lumAdapt[prevIdx].srv };
            ctx->PSSetShaderResources(0, 2, lumSRVs);
            ctx->Draw(3, 0);
            unbind();
            m_lumAdaptValid = true;
        } else {
            m_lumAdaptValid = false;
        }

        ID3D11ShaderResourceView* adaptSRV = cfg.enableAutoExposure ? m_lumAdapt[curIdx].srv : m_dummyBlackSRV;
        ID3D11ShaderResourceView* bloomFinalSRV = m_dummyBlackSRV;
        if (wantBloomDbg || (cfg.enableBloom && cfg.bloomIntensity > 0.001f)) {
            setVP(m_bloomMips[0].w, m_bloomMips[0].h);
            uploadCB(m_bloomMips[0].w, m_bloomMips[0].h);
            ctx->OMSetRenderTargets(1, &m_bloomMips[0].rtv, nullptr);
            ctx->PSSetShader(m_psBloomBright, nullptr, 0);
            ID3D11ShaderResourceView* bSRVs[2] = { m_sceneCopy.srv, adaptSRV };
            ctx->PSSetShaderResources(0, 2, bSRVs);
            ctx->Draw(3, 0);
            unbind();

            ctx->PSSetShader(m_psBloomDown, nullptr, 0);
            for (int i = 1; i < kBloomMips; ++i) {
                setVP(m_bloomMips[i].w, m_bloomMips[i].h);
                uploadCB(m_bloomMips[i - 1].w, m_bloomMips[i - 1].h);
                ctx->OMSetRenderTargets(1, &m_bloomMips[i].rtv, nullptr);
                ctx->PSSetShaderResources(0, 1, &m_bloomMips[i - 1].srv);
                ctx->Draw(3, 0);
                unbind();
            }

            ctx->PSSetShader(m_psBloomUp, nullptr, 0);
            ID3D11ShaderResourceView* lowerSRV = m_bloomMips[kBloomMips - 1].srv;
            for (int i = kBloomMips - 2; i >= 0; --i) {
                setVP(m_bloomUpMips[i].w, m_bloomUpMips[i].h);
                uploadCB(m_bloomMips[i + 1].w, m_bloomMips[i + 1].h);
                ctx->OMSetRenderTargets(1, &m_bloomUpMips[i].rtv, nullptr);
                ID3D11ShaderResourceView* upSRVs[2] = { m_bloomMips[i].srv, lowerSRV };
                ctx->PSSetShaderResources(0, 2, upSRVs);
                ctx->Draw(3, 0);
                unbind();
                lowerSRV = m_bloomUpMips[i].srv;
            }
            bloomFinalSRV = m_bloomUpMips[0].srv;
        }

        // Write tonemapped HDR directly to backbuffer!
        setVP(m_width, m_height);
        uploadCB(m_width, m_height);
        ctx->OMSetRenderTargets(1, &backbufferRTV, nullptr);
        ctx->PSSetShader(m_psTonemap, nullptr, 0);
        ID3D11ShaderResourceView* tmSRVs[3] = { m_sceneCopy.srv, bloomFinalSRV, adaptSRV };
        ctx->PSSetShaderResources(0, 3, tmSRVs);
        ctx->Draw(3, 0);
        unbind();

        if (wantCAS && !wantBloomDbg) {
            ctx->CopyResource(m_sceneCopy.tex, backbufferTex);
        }
    }

    // Optional lightweight CAS sharpening pass when DLSS/TAA RCAS did not run
    if (wantCAS && !wantBloomDbg) {
        fc.flags0[2] = 0.0f;
        if (wantHDR) fc.flags1[1] = 0.0f; // Split already applied in PS_TonemapCombine
        fc.flags1[3] = 0.0f;              // Never trigger legacy debug views in CAS pass
        setVP(m_width, m_height);
        uploadCB(m_width, m_height);
        ctx->OMSetRenderTargets(1, &backbufferRTV, nullptr);
        ctx->PSSetShader(m_psFXAACas, nullptr, 0);
        ID3D11ShaderResourceView* srvs[6] = {
            m_sceneCopy.srv, m_sceneCopy.srv,
            m_dummyBlackSRV, m_dummyBlackSRV, m_dummyBlackSRV, m_dummyBlackSRV
        };
        ctx->PSSetShaderResources(0, 6, srvs);
        ctx->Draw(3, 0);
        unbind();
    }

    m_frameIndex++;
}

} // namespace ol
