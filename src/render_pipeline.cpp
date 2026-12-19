#include "render_pipeline.h"
#include "logger.h"
#include "embedded_shaders.h"
#include <d3dcompiler.h>
#include <cmath>
#include <cstring>
#include <algorithm>
#include <windows.h>

namespace ol {

namespace {

// Complete RAII D3D11 DeviceContext state saver/restorer so we NEVER break ETS2/ATS rendering state
struct D3D11StateGuard {
    ID3D11DeviceContext* ctx = nullptr;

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

    ID3D11ShaderResourceView* psSRVs[16] = {};
    ID3D11SamplerState* psSamplers[8] = {};
    ID3D11Buffer* psCBs[4] = {};
    ID3D11Buffer* vsCBs[2] = {};

    explicit D3D11StateGuard(ID3D11DeviceContext* c) : ctx(c) {
        if (!ctx) return;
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
        ctx->PSGetShaderResources(0, 16, psSRVs);
        ctx->PSGetSamplers(0, 8, psSamplers);
        ctx->PSGetConstantBuffers(0, 4, psCBs);
        ctx->VSGetConstantBuffers(0, 2, vsCBs);
    }

    ~D3D11StateGuard() {
        if (!ctx) return;
        // Unbind SRVs first to prevent RTV/SRV hazard warnings
        ID3D11ShaderResourceView* nulls[16] = {};
        ctx->PSSetShaderResources(0, 16, nulls);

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
        ctx->PSSetShaderResources(0, 16, psSRVs);
        ctx->PSSetSamplers(0, 8, psSamplers);
        ctx->PSSetConstantBuffers(0, 4, psCBs);
        ctx->VSSetConstantBuffers(0, 2, vsCBs);

        auto rel = [](auto* p) { if (p) p->Release(); };
        for (auto* r : rtvs) rel(r);
        rel(dsv); rel(rs); rel(bs); rel(dss); rel(inputLayout);
        rel(vs); rel(ps); rel(gs); rel(hs); rel(ds); rel(cs);
        for (auto* s : psSRVs) rel(s);
        for (auto* s : psSamplers) rel(s);
        for (auto* b : psCBs) rel(b);
        for (auto* b : vsCBs) rel(b);
    }
};

// Shared Constant Buffer matching shaders/common.hlsl (256 bytes, 16-byte aligned)
struct alignas(16) FrameConstants {
    float resolution[4];      // xy = width, height; zw = 1/w, 1/h
    float cameraParams[4];    // x = near, y = far, z = tanHalfFovY, w = aspect
    float flags0[4];          // x = reversedZ, y = hasDepth, z = inputIsSRGB, w = frameIndex
    float flags1[4];          // x = deltaTime, y = splitCompare, z = splitPos, w = debugView
    float sunDir[4];          // xyz = normalized sun direction, w = sunLightBoost
    float iblParams[4];       // x = enableIBL, y = diffuseStr, z = specStr, w = shadowLift
    float fogWetParams[4];    // x = wetnessBoost, y = aerialFogStr, z = fogStart, w = fogDensity
    float aoParams0[4];       // x = enableGTAO, y = extRadius, z = extIntensity, w = cabinDist
    float aoParams1[4];       // x = cabinRadius, y = cabinIntensity, z = temporalBlend, w = samples
    float hdrParams0[4];      // x = enableHDR, y = enableAutoExp, z = expBias, w = adaptSpeed
    float hdrParams1[4];      // x = autoExpMin, y = autoExpMax, z = enableBloom, w = bloomIntensity
    float bloomParams[4];     // x = threshold, y = knee, z = radius, w = mipTexelScale
    float gradeParams[4];     // x = tonemapMode, y = contrast, z = saturation, w = temperature
    float aaParams[4];        // x = tint, y = enableTAA, z = taaFeedback, w = taaVarClamp
    float sharpenParams[4];   // x = enableFXAA, y = fxaaQuality, z = enableCAS, w = casSharpness
    float passParams[4];      // x = curMipW, y = curMipH, z = 1/curMipW, w = 1/curMipH
};

} // namespace

bool RenderPipeline::RenderTarget::Create(ID3D11Device* dev, uint32_t width, uint32_t height, DXGI_FORMAT format) {
    Release();
    if (!dev || width == 0 || height == 0) return false;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = width;
    td.Height = height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = format;
    td.SampleDesc.Count = 1;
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

bool RenderPipeline::Init(ID3D11Device* device, ID3D11DeviceContext* ctx, const std::wstring& dllDir) {
    (void)ctx;
    m_device = device;
    m_dllDir = dllDir;
    m_shaderDir = dllDir + L"\\open_lighting\\shaders";

    // Constant buffer
    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(FrameConstants);
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(m_device->CreateBuffer(&cbd, nullptr, &m_frameCB))) return false;

    // Samplers
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(m_device->CreateSamplerState(&sd, &m_linearClamp))) return false;

    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    if (FAILED(m_device->CreateSamplerState(&sd, &m_pointClamp))) return false;

    // Pipeline states
    D3D11_RASTERIZER_DESC rsd{};
    rsd.FillMode = D3D11_FILL_SOLID;
    rsd.CullMode = D3D11_CULL_NONE;
    rsd.DepthClipEnable = FALSE;
    if (FAILED(m_device->CreateRasterizerState(&rsd, &m_rsNoCull))) return false;

    D3D11_DEPTH_STENCIL_DESC dsd{};
    dsd.DepthEnable = FALSE;
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    if (FAILED(m_device->CreateDepthStencilState(&dsd, &m_dsDisable))) return false;

    D3D11_BLEND_DESC bsd{};
    bsd.RenderTarget[0].BlendEnable = FALSE;
    bsd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(m_device->CreateBlendState(&bsd, &m_bsOpaque))) return false;

    // 1x1 dummy black texture for unbound optional SRVs
    {
        uint32_t zero = 0;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = 1; td.Height = 1; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{ &zero, 4, 0 };
        if (SUCCEEDED(m_device->CreateTexture2D(&td, &init, &m_dummyBlackTex))) {
            m_device->CreateShaderResourceView(m_dummyBlackTex, nullptr, &m_dummyBlackSRV);
        }
    }

    // Initialize PBR IBL generator (shaders will be loaded below in ReloadAllShaders)
    if (!m_ibl.Init(m_device, dllDir)) {
        Logger::Warn("RenderPipeline: IBLGenerator init failed (will still run without IBL).");
    }

    if (!ReloadAllShaders()) {
        Logger::Error("RenderPipeline: Initial shader compilation failed.");
        return false;
    }

    m_initialized = true;
    Logger::Info("RenderPipeline initialized successfully.");
    return true;
}

void RenderPipeline::Shutdown() {
    ReleaseSizeDependentResources();
    m_ibl.Shutdown();

    auto rel = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
    rel(m_fullscreenVS);
    rel(m_psDepthNorm); rel(m_psGTAO); rel(m_psGTAOBlurH); rel(m_psGTAOBlurV);
    rel(m_psLightingIBL); rel(m_psLumInit); rel(m_psLumAdapt);
    rel(m_psBloomBright); rel(m_psBloomDown); rel(m_psBloomUp);
    rel(m_psTonemap); rel(m_psTemporalAA); rel(m_psFXAACas);
    rel(m_linearClamp); rel(m_pointClamp); rel(m_rsNoCull); rel(m_dsDisable); rel(m_bsOpaque);
    rel(m_frameCB); rel(m_dummyBlackSRV); rel(m_dummyBlackTex);
    m_device = nullptr;
    m_initialized = false;
}

bool RenderPipeline::CompileShaderPair(const std::wstring& diskName, const char* fallbackSrc,
                                       const char* psEntry, ID3D11PixelShader** outPS) {
    std::wstring diskPath = m_shaderDir + L"\\" + diskName;
    ID3DBlob* blob = nullptr;
    ID3DBlob* err = nullptr;
    HRESULT hr = E_FAIL;

    if (GetFileAttributesW(diskPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
        hr = D3DCompileFromFile(diskPath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
                                psEntry, "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &err);
        if (FAILED(hr)) {
            std::string msg = err ? (const char*)err->GetBufferPointer() : "compile error";
            Logger::Error("Disk shader compile error (%s): %s", psEntry, msg.c_str());
            m_lastCompileStatus = std::string("Disk error in ") + psEntry + ": " + msg;
            if (err) { err->Release(); err = nullptr; }
        }
    }

    if (FAILED(hr) && fallbackSrc) {
        // Combine common.hlsl + target shader for standalone embedded compile
        std::string combined = std::string(kEmbedded_common_hlsl) + "\n" + fallbackSrc;
        // Strip `#include "common.hlsl"` in embedded source since it's prepended
        size_t pos = combined.find("#include \"common.hlsl\"");
        if (pos != std::string::npos) {
            combined.replace(pos, std::strlen("#include \"common.hlsl\""), "// embedded common.hlsl");
        }
        hr = D3DCompile(combined.c_str(), combined.size(), psEntry, nullptr, nullptr,
                        psEntry, "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &err);
        if (FAILED(hr)) {
            std::string msg = err ? (const char*)err->GetBufferPointer() : "compile error";
            Logger::Error("Embedded shader compile error (%s): %s", psEntry, msg.c_str());
            m_lastCompileStatus = std::string("Embedded error in ") + psEntry + ": " + msg;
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

bool RenderPipeline::ReloadAllShaders() {
    if (!m_device) return false;

    // Fullscreen triangle VS
    {
        std::wstring commonPath = m_shaderDir + L"\\common.hlsl";
        ID3DBlob* blob = nullptr;
        ID3DBlob* err = nullptr;
        HRESULT hr = E_FAIL;
        if (GetFileAttributesW(commonPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
            hr = D3DCompileFromFile(commonPath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
                                    "VS_Fullscreen", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &err);
        }
        if (FAILED(hr)) {
            if (err) { err->Release(); err = nullptr; }
            hr = D3DCompile(kEmbedded_common_hlsl, std::strlen(kEmbedded_common_hlsl), "common.hlsl",
                            nullptr, nullptr, "VS_Fullscreen", "vs_5_0",
                            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &err);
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
    ok &= CompileShaderPair(L"gtao.hlsl", kEmbedded_gtao_hlsl, "PS_DepthNormals", &m_psDepthNorm);
    ok &= CompileShaderPair(L"gtao.hlsl", kEmbedded_gtao_hlsl, "PS_GTAO", &m_psGTAO);
    ok &= CompileShaderPair(L"gtao.hlsl", kEmbedded_gtao_hlsl, "PS_GTAOBlurH", &m_psGTAOBlurH);
    ok &= CompileShaderPair(L"gtao.hlsl", kEmbedded_gtao_hlsl, "PS_GTAOBlurVTemporal", &m_psGTAOBlurV);
    ok &= CompileShaderPair(L"lighting_ibl.hlsl", kEmbedded_lighting_ibl_hlsl, "PS_LightingIBL", &m_psLightingIBL);
    ok &= CompileShaderPair(L"hdr_bloom_tonemap.hlsl", kEmbedded_hdr_bloom_tonemap_hlsl, "PS_LumInit", &m_psLumInit);
    ok &= CompileShaderPair(L"hdr_bloom_tonemap.hlsl", kEmbedded_hdr_bloom_tonemap_hlsl, "PS_LumAdapt", &m_psLumAdapt);
    ok &= CompileShaderPair(L"hdr_bloom_tonemap.hlsl", kEmbedded_hdr_bloom_tonemap_hlsl, "PS_BloomBright", &m_psBloomBright);
    ok &= CompileShaderPair(L"hdr_bloom_tonemap.hlsl", kEmbedded_hdr_bloom_tonemap_hlsl, "PS_BloomDownsample", &m_psBloomDown);
    ok &= CompileShaderPair(L"hdr_bloom_tonemap.hlsl", kEmbedded_hdr_bloom_tonemap_hlsl, "PS_BloomUpsample", &m_psBloomUp);
    ok &= CompileShaderPair(L"hdr_bloom_tonemap.hlsl", kEmbedded_hdr_bloom_tonemap_hlsl, "PS_TonemapCombine", &m_psTonemap);
    ok &= CompileShaderPair(L"aa_cas.hlsl", kEmbedded_aa_cas_hlsl, "PS_TemporalAA", &m_psTemporalAA);
    ok &= CompileShaderPair(L"aa_cas.hlsl", kEmbedded_aa_cas_hlsl, "PS_FXAA_CAS_Final", &m_psFXAACas);

    m_ibl.ReloadShaders(m_shaderDir);

    if (ok) {
        m_lastCompileStatus = "All shaders compiled OK";
        Logger::Info("RenderPipeline: All HLSL shaders compiled OK.");
    }
    return ok;
}

void RenderPipeline::ReleaseSizeDependentResources() {
    m_sceneCopy.Release();
    m_linearDepthNorm.Release();
    m_aoRaw.Release();
    m_aoBlurTemp.Release();
    m_aoHistory[0].Release();
    m_aoHistory[1].Release();
    m_hdrLit.Release();
    for (int i = 0; i < kBloomMips; ++i) {
        m_bloomMips[i].Release();
        m_bloomUpMips[i].Release();
    }
    m_lumDown64.Release();
    m_lumAdapt[0].Release();
    m_lumAdapt[1].Release();
    m_tonemapped.Release();
    m_taaHistory[0].Release();
    m_taaHistory[1].Release();
}

bool RenderPipeline::CreateSizeDependentResources(uint32_t width, uint32_t height, DXGI_FORMAT bbFmt) {
    ReleaseSizeDependentResources();
    if (!m_device || width == 0 || height == 0) return false;

    // Scene copy texture matching backbuffer format (use non-sRGB readable view if possible)
    DXGI_FORMAT copyFmt = bbFmt;
    if (copyFmt == DXGI_FORMAT_UNKNOWN) copyFmt = DXGI_FORMAT_R8G8B8A8_UNORM;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = width; td.Height = height; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = copyFmt; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_sceneCopy.tex))) return false;
    if (FAILED(m_device->CreateShaderResourceView(m_sceneCopy.tex, nullptr, &m_sceneCopy.srv))) return false;
    m_sceneCopy.w = width; m_sceneCopy.h = height; m_sceneCopy.fmt = copyFmt;

    bool ok = true;
    // Full 32-bit float for ViewNormals + LinearDepth to eliminate grazing-angle road depth banding
    ok &= m_linearDepthNorm.Create(m_device, width, height, DXGI_FORMAT_R32G32B32A32_FLOAT);
    ok &= m_aoRaw.Create(m_device, width, height, DXGI_FORMAT_R16_FLOAT);
    ok &= m_aoBlurTemp.Create(m_device, width, height, DXGI_FORMAT_R16_FLOAT);
    ok &= m_aoHistory[0].Create(m_device, width, height, DXGI_FORMAT_R16_FLOAT);
    ok &= m_aoHistory[1].Create(m_device, width, height, DXGI_FORMAT_R16_FLOAT);
    ok &= m_hdrLit.Create(m_device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT);

    uint32_t bw = std::max(1u, width / 2);
    uint32_t bh = std::max(1u, height / 2);
    for (int i = 0; i < kBloomMips; ++i) {
        ok &= m_bloomMips[i].Create(m_device, bw, bh, DXGI_FORMAT_R16G16B16A16_FLOAT);
        ok &= m_bloomUpMips[i].Create(m_device, bw, bh, DXGI_FORMAT_R16G16B16A16_FLOAT);
        bw = std::max(1u, bw / 2);
        bh = std::max(1u, bh / 2);
    }

    ok &= m_lumDown64.Create(m_device, 64, 64, DXGI_FORMAT_R16_FLOAT);
    ok &= m_lumAdapt[0].Create(m_device, 1, 1, DXGI_FORMAT_R16_FLOAT);
    ok &= m_lumAdapt[1].Create(m_device, 1, 1, DXGI_FORMAT_R16_FLOAT);
    ok &= m_tonemapped.Create(m_device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT);
    ok &= m_taaHistory[0].Create(m_device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT);
    ok &= m_taaHistory[1].Create(m_device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT);

    m_width = width;
    m_height = height;
    m_bbFormat = bbFmt;
    m_frameIndex = 0;
    Logger::Info("RenderPipeline: Allocated targets for %ux%u (bbFmt=%d, ok=%d)", width, height, (int)bbFmt, ok ? 1 : 0);
    return ok;
}

bool RenderPipeline::OnResize(uint32_t width, uint32_t height, DXGI_FORMAT backbufferFmt) {
    if (!m_initialized) return false;
    return CreateSizeDependentResources(width, height, backbufferFmt);
}

void RenderPipeline::Execute(ID3D11DeviceContext* ctx,
                             ID3D11Texture2D* backbufferTex,
                             ID3D11RenderTargetView* backbufferRTV,
                             ID3D11ShaderResourceView* depthSRV,
                             const LightingConfig& cfg,
                             float deltaTimeSec) {
    if (!m_initialized || !ctx || !backbufferTex || !backbufferRTV || !cfg.enabled) return;

    // Fast-path: if all Stage-1 Present effects are off, skip zero-work copy!
    // (When Stage-2/3 native shaders are active, splitScreenCompare runs natively inside HDR with zero extra passes!)
    bool stage1Split = cfg.splitScreenCompare && !cfg.enableShaderOverrides;
    bool anyPostEffect = cfg.enableIBL || cfg.enableGTAO || cfg.enableHDRTonemap ||
                         cfg.enableTAA || cfg.enableFXAA || cfg.enableCAS ||
                         stage1Split || (cfg.debugView != 0);
    if (!anyPostEffect) return;

    D3D11_TEXTURE2D_DESC bbDesc{};
    backbufferTex->GetDesc(&bbDesc);
    if (bbDesc.SampleDesc.Count > 1) return; // MSAA backbuffer not supported directly
    if (bbDesc.Width != m_width || bbDesc.Height != m_height || bbDesc.Format != m_bbFormat) {
        if (!CreateSizeDependentResources(bbDesc.Width, bbDesc.Height, bbDesc.Format)) return;
    }

    D3D11StateGuard stateGuard(ctx);

    // Copy swapchain backbuffer to our SRV-readable copy
    ctx->CopyResource(m_sceneCopy.tex, backbufferTex);

    // Update PBR IBL cubemaps when sun/sky parameters change (runs very fast on GPU)
    if (cfg.enableIBL && m_ibl.IsReady()) {
        m_ibl.UpdateIBL(ctx, cfg.skySunElevation, cfg.skySunAzimuth, cfg.skyTurbidity, cfg.customSkyHdrPath);
    }

    // Prepare common pipeline state
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(m_fullscreenVS, nullptr, 0);
    ctx->GSSetShader(nullptr, nullptr, 0);
    ctx->HSSetShader(nullptr, nullptr, 0);
    ctx->DSSetShader(nullptr, nullptr, 0);
    ctx->CSSetShader(nullptr, nullptr, 0);
    ctx->RSSetState(m_rsNoCull);
    ctx->OMSetDepthStencilState(m_dsDisable, 0);
    ctx->OMSetBlendState(m_bsOpaque, nullptr, 0xFFFFFFFF);
    ID3D11SamplerState* samps[2] = { m_linearClamp, m_pointClamp };
    ctx->PSSetSamplers(0, 2, samps);
    ctx->PSSetConstantBuffers(0, 1, &m_frameCB);

    const float elevRad = cfg.skySunElevation * 3.14159265f / 180.0f;
    const float azimRad = cfg.skySunAzimuth * 3.14159265f / 180.0f;
    const float fovRad = std::clamp(cfg.cameraFovY, 30.0f, 120.0f) * 3.14159265f / 180.0f;
    const bool hasDepth = (depthSRV != nullptr);
    const bool backbufferIsHardwareSRGB = (bbDesc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
                                           bbDesc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);

    FrameConstants fc{};
    fc.resolution[0] = (float)m_width;
    fc.resolution[1] = (float)m_height;
    fc.resolution[2] = 1.0f / (float)m_width;
    fc.resolution[3] = 1.0f / (float)m_height;
    fc.cameraParams[0] = std::max(0.01f, cfg.cameraNear);
    fc.cameraParams[1] = std::max(fc.cameraParams[0] + 1.0f, cfg.cameraFar);
    fc.cameraParams[2] = std::tan(fovRad * 0.5f);
    fc.cameraParams[3] = (float)m_width / (float)m_height;
    fc.flags0[0] = cfg.reversedZ ? 1.0f : 0.0f;
    fc.flags0[1] = hasDepth ? 1.0f : 0.0f;
    // If backbuffer format is already _SRGB, D3D11 hardware auto-linearizes on sample and re-encodes on RTV write!
    fc.flags0[2] = (!backbufferIsHardwareSRGB && cfg.inputIsSRGB) ? 1.0f : 0.0f;
    fc.flags0[3] = (float)m_frameIndex;
    fc.flags1[0] = std::clamp(deltaTimeSec, 0.001f, 0.25f);
    fc.flags1[1] = cfg.splitScreenCompare ? 1.0f : 0.0f;
    fc.flags1[2] = cfg.splitPosition;
    fc.flags1[3] = (float)cfg.debugView;
    fc.sunDir[0] = std::cos(elevRad) * std::sin(azimRad);
    fc.sunDir[1] = std::sin(elevRad);
    fc.sunDir[2] = std::cos(elevRad) * std::cos(azimRad);
    fc.sunDir[3] = cfg.sunLightBoost;
    fc.iblParams[0] = (cfg.enableIBL && m_ibl.IsReady()) ? 1.0f : 0.0f;
    fc.iblParams[1] = cfg.iblDiffuseStrength;
    fc.iblParams[2] = cfg.iblSpecularStrength;
    fc.iblParams[3] = cfg.shadowLift;
    fc.fogWetParams[0] = cfg.wetnessBoost;
    fc.fogWetParams[1] = cfg.aerialFogStrength;
    fc.fogWetParams[2] = cfg.aerialFogStart;
    fc.fogWetParams[3] = cfg.aerialFogDensity;
    fc.aoParams0[0] = (cfg.enableGTAO && hasDepth) ? 1.0f : 0.0f;
    fc.aoParams0[1] = cfg.aoExteriorRadius;
    fc.aoParams0[2] = cfg.aoExteriorIntensity;
    fc.aoParams0[3] = cfg.aoCabinDistance;
    fc.aoParams1[0] = cfg.aoCabinRadius;
    fc.aoParams1[1] = cfg.aoCabinIntensity;
    fc.aoParams1[2] = (m_frameIndex == 0) ? 0.0f : cfg.aoTemporalBlend;
    fc.aoParams1[3] = (float)std::clamp(cfg.aoSamples, 2, 12);
    fc.hdrParams0[0] = cfg.enableHDRTonemap ? 1.0f : 0.0f;
    fc.hdrParams0[1] = cfg.enableAutoExposure ? 1.0f : 0.0f;
    fc.hdrParams0[2] = cfg.exposureBias;
    fc.hdrParams0[3] = cfg.autoExposureSpeed;
    fc.hdrParams1[0] = cfg.autoExposureMin;
    fc.hdrParams1[1] = cfg.autoExposureMax;
    fc.hdrParams1[2] = cfg.enableBloom ? 1.0f : 0.0f;
    fc.hdrParams1[3] = cfg.bloomIntensity;
    fc.bloomParams[0] = cfg.bloomThreshold;
    fc.bloomParams[1] = cfg.bloomKnee;
    fc.bloomParams[2] = cfg.bloomRadius;
    fc.bloomParams[3] = 1.0f;
    fc.gradeParams[0] = (float)(int)cfg.tonemapMode;
    fc.gradeParams[1] = cfg.contrast;
    fc.gradeParams[2] = cfg.saturation;
    fc.gradeParams[3] = cfg.temperature;
    fc.aaParams[0] = cfg.tint;
    fc.aaParams[1] = (cfg.enableTAA && m_frameIndex > 0) ? 1.0f : 0.0f;
    fc.aaParams[2] = cfg.taaFeedback;
    fc.aaParams[3] = cfg.taaVarianceClamp;
    fc.sharpenParams[0] = cfg.enableFXAA ? 1.0f : 0.0f;
    fc.sharpenParams[1] = cfg.fxaaQuality;
    fc.sharpenParams[2] = cfg.enableCAS ? 1.0f : 0.0f;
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

    auto setViewport = [&](uint32_t w, uint32_t h) {
        D3D11_VIEWPORT vp{ 0.0f, 0.0f, (float)w, (float)h, 0.0f, 1.0f };
        ctx->RSSetViewports(1, &vp);
    };

    ID3D11ShaderResourceView* nullSRVs[8] = {};
    auto unbind = [&]() {
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        ctx->PSSetShaderResources(0, 8, nullSRVs);
    };

    const int curIdx = m_frameIndex & 1;
    const int prevIdx = curIdx ^ 1;
    ID3D11ShaderResourceView* safeDepth = depthSRV ? depthSRV : m_dummyBlackSRV;

    // ULTRA-FAST 1-PASS PATH for Stage-2 mode when only CAS / FXAA is enabled (no Stage-1 IBL/GTAO/HDR/TAA/Debug):
    // Runs a single lightweight fullscreen pass directly on the sRGB backbuffer copy (<0.15ms on RTX 4070),
    // skipping ALL 7 intermediate float32/float16 render targets AND avoiding any color-space conversion!
    bool needFullStage1Pipeline = cfg.enableIBL || cfg.enableGTAO || cfg.enableHDRTonemap ||
                                  cfg.enableTAA || stage1Split || (cfg.debugView != 0);
    if (!needFullStage1Pipeline) {
        fc.flags0[2] = 0.0f; // m_sceneCopy is already in backbuffer encoding; write back directly without double sRGB!
        fc.flags1[1] = 0.0f; // Split-screen already rendered cleanly in Stage-2/3 HDR!
        setViewport(m_width, m_height);
        uploadCB(m_width, m_height);
        ctx->OMSetRenderTargets(1, &backbufferRTV, nullptr);
        ctx->PSSetShader(m_psFXAACas, nullptr, 0);
        ID3D11ShaderResourceView* srvs[6] = {
            m_sceneCopy.srv,
            m_sceneCopy.srv,
            m_dummyBlackSRV,
            m_dummyBlackSRV,
            m_dummyBlackSRV,
            m_dummyBlackSRV
        };
        ctx->PSSetShaderResources(0, 6, srvs);
        ctx->Draw(3, 0);
        unbind();
        m_frameIndex++;
        return;
    }

    // -------------------------------------------------------------------------
    // PASS 1: Depth Linearization + View-Space Normal Reconstruction
    // -------------------------------------------------------------------------
    setViewport(m_width, m_height);
    uploadCB(m_width, m_height);
    {
        ctx->OMSetRenderTargets(1, &m_linearDepthNorm.rtv, nullptr);
        ctx->PSSetShader(m_psDepthNorm, nullptr, 0);
        ID3D11ShaderResourceView* srvs[2] = { m_sceneCopy.srv, safeDepth };
        ctx->PSSetShaderResources(0, 2, srvs);
        ctx->Draw(3, 0);
        unbind();
    }

    // -------------------------------------------------------------------------
    // PASS 2: Dual-Zone GTAO (Cabin Near + Exterior Far) + Bilateral + Temporal
    // -------------------------------------------------------------------------
    ID3D11ShaderResourceView* aoFinalSRV = m_dummyBlackSRV;
    if (cfg.enableGTAO && hasDepth) {
        // 2a: Raw Horizon-Based GTAO
        ctx->OMSetRenderTargets(1, &m_aoRaw.rtv, nullptr);
        ctx->PSSetShader(m_psGTAO, nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &m_linearDepthNorm.srv);
        ctx->Draw(3, 0);
        unbind();

        // 2b: Depth-aware bilateral blur Horizontal
        ctx->OMSetRenderTargets(1, &m_aoBlurTemp.rtv, nullptr);
        ctx->PSSetShader(m_psGTAOBlurH, nullptr, 0);
        ID3D11ShaderResourceView* srvsH[2] = { m_aoRaw.srv, m_linearDepthNorm.srv };
        ctx->PSSetShaderResources(0, 2, srvsH);
        ctx->Draw(3, 0);
        unbind();

        // 2c: Depth-aware bilateral blur Vertical + Temporal Accumulation
        ctx->OMSetRenderTargets(1, &m_aoHistory[curIdx].rtv, nullptr);
        ctx->PSSetShader(m_psGTAOBlurV, nullptr, 0);
        ID3D11ShaderResourceView* srvsV[3] = { m_aoBlurTemp.srv, m_linearDepthNorm.srv, m_aoHistory[prevIdx].srv };
        ctx->PSSetShaderResources(0, 3, srvsV);
        ctx->Draw(3, 0);
        unbind();

        aoFinalSRV = m_aoHistory[curIdx].srv;
    }

    // -------------------------------------------------------------------------
    // PASS 3: PBR + HDR Sky IBL Relighting + AO Application + Aerial Fog
    // -------------------------------------------------------------------------
    {
        ctx->OMSetRenderTargets(1, &m_hdrLit.rtv, nullptr);
        ctx->PSSetShader(m_psLightingIBL, nullptr, 0);
        ID3D11ShaderResourceView* srvs[6] = {
            m_sceneCopy.srv,
            m_linearDepthNorm.srv,
            aoFinalSRV,
            m_ibl.IsReady() ? m_ibl.GetIrradianceSRV() : m_dummyBlackSRV,
            m_ibl.IsReady() ? m_ibl.GetPrefilterSRV()  : m_dummyBlackSRV,
            m_ibl.IsReady() ? m_ibl.GetBrdfLutSRV()    : m_dummyBlackSRV
        };
        ctx->PSSetShaderResources(0, 6, srvs);
        ctx->Draw(3, 0);
        unbind();
    }

    // -------------------------------------------------------------------------
    // PASS 4: Auto-Exposure Luminance & Adaptation (64x64 -> 1x1 ping-pong)
    // -------------------------------------------------------------------------
    if (cfg.enableHDRTonemap && cfg.enableAutoExposure) {
        setViewport(64, 64);
        uploadCB(64, 64);
        ctx->OMSetRenderTargets(1, &m_lumDown64.rtv, nullptr);
        ctx->PSSetShader(m_psLumInit, nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &m_hdrLit.srv);
        ctx->Draw(3, 0);
        unbind();

        setViewport(1, 1);
        uploadCB(1, 1);
        ctx->OMSetRenderTargets(1, &m_lumAdapt[curIdx].rtv, nullptr);
        ctx->PSSetShader(m_psLumAdapt, nullptr, 0);
        ID3D11ShaderResourceView* lumSRVs[2] = { m_lumDown64.srv, m_lumAdapt[prevIdx].srv };
        ctx->PSSetShaderResources(0, 2, lumSRVs);
        ctx->Draw(3, 0);
        unbind();
    }

    // -------------------------------------------------------------------------
    // PASS 5: Multi-Mip HDR Bloom (Karis Brightpass + Downsample + Tent Upsample)
    // -------------------------------------------------------------------------
    ID3D11ShaderResourceView* bloomFinalSRV = m_dummyBlackSRV;
    if (cfg.enableHDRTonemap && cfg.enableBloom && cfg.bloomIntensity > 0.001f) {
        // Mip 0: Anti-firefly brightpass
        setViewport(m_bloomMips[0].w, m_bloomMips[0].h);
        uploadCB(m_bloomMips[0].w, m_bloomMips[0].h);
        ctx->OMSetRenderTargets(1, &m_bloomMips[0].rtv, nullptr);
        ctx->PSSetShader(m_psBloomBright, nullptr, 0);
        ID3D11ShaderResourceView* bSRVs[2] = { m_hdrLit.srv, m_lumAdapt[curIdx].srv };
        ctx->PSSetShaderResources(0, 2, bSRVs);
        ctx->Draw(3, 0);
        unbind();

        // Downsample chain 1..kBloomMips-1
        ctx->PSSetShader(m_psBloomDown, nullptr, 0);
        for (int i = 1; i < kBloomMips; ++i) {
            setViewport(m_bloomMips[i].w, m_bloomMips[i].h);
            uploadCB(m_bloomMips[i - 1].w, m_bloomMips[i - 1].h);
            ctx->OMSetRenderTargets(1, &m_bloomMips[i].rtv, nullptr);
            ctx->PSSetShaderResources(0, 1, &m_bloomMips[i - 1].srv);
            ctx->Draw(3, 0);
            unbind();
        }

        // Upsample chain kBloomMips-2 .. 0
        ctx->PSSetShader(m_psBloomUp, nullptr, 0);
        ID3D11ShaderResourceView* lowerSRV = m_bloomMips[kBloomMips - 1].srv;
        for (int i = kBloomMips - 2; i >= 0; --i) {
            setViewport(m_bloomUpMips[i].w, m_bloomUpMips[i].h);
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

    // -------------------------------------------------------------------------
    // PASS 6: HDR Exposure + Bloom Combine + Filmic ACES/AgX Tonemap + Grade
    // -------------------------------------------------------------------------
    setViewport(m_width, m_height);
    uploadCB(m_width, m_height);
    {
        ctx->OMSetRenderTargets(1, &m_tonemapped.rtv, nullptr);
        ctx->PSSetShader(m_psTonemap, nullptr, 0);
        ID3D11ShaderResourceView* srvs[3] = { m_hdrLit.srv, bloomFinalSRV, m_lumAdapt[curIdx].srv };
        ctx->PSSetShaderResources(0, 3, srvs);
        ctx->Draw(3, 0);
        unbind();
    }

    // -------------------------------------------------------------------------
    // PASS 7: Temporal Stability Blend (YCoCg 3x3 Variance Clipping)
    // -------------------------------------------------------------------------
    {
        ctx->OMSetRenderTargets(1, &m_taaHistory[curIdx].rtv, nullptr);
        ctx->PSSetShader(m_psTemporalAA, nullptr, 0);
        ID3D11ShaderResourceView* srvs[3] = { m_tonemapped.srv, m_taaHistory[prevIdx].srv, m_linearDepthNorm.srv };
        ctx->PSSetShaderResources(0, 3, srvs);
        ctx->Draw(3, 0);
        unbind();
    }

    // -------------------------------------------------------------------------
    // PASS 8: FXAA 3.11 + AMD FidelityFX CAS + Split-Screen / Debug -> Backbuffer
    // -------------------------------------------------------------------------
    {
        ctx->OMSetRenderTargets(1, &backbufferRTV, nullptr);
        ctx->PSSetShader(m_psFXAACas, nullptr, 0);
        ID3D11ShaderResourceView* srvs[6] = {
            m_taaHistory[curIdx].srv,
            m_sceneCopy.srv,
            m_linearDepthNorm.srv,
            aoFinalSRV,
            m_hdrLit.srv,
            bloomFinalSRV
        };
        ctx->PSSetShaderResources(0, 6, srvs);
        ctx->Draw(3, 0);
        unbind();
    }

    m_frameIndex++;
}

} // namespace ol
