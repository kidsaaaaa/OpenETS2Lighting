#include "stage3_gi.h"
#include "dxr_engine.h"
#include "logger.h"
#include "dxbc_cache.h"
#include "embedded_shaders.h"
#include "embedded_tony_lut.h"
#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <windows.h>

namespace ol {

namespace {

struct alignas(16) Stage3CBData {
    float fullSize[4];
    float halfSize[4];
    float passSize[4];
    float giParams[4];
    float atmoParams[4];   // x=ssrRoadGloss, y=skyVividness, z=debugView, w=cbLayout (0=24f840f1, 1=99d7c8e7, 2=747b5579)
    float splitParams[4];  // x=splitPos (0=off), y=frameIndex, z=s2Clearcoat, w=s2SkyIBLStrength
    float cabinParams[4];  // x=s3CabinLight, y=s3GodRays, z=s3Auto24h (0/1), w=s3NightBounce
    float v8Params[4];     // x=s3ContactShadows, y=s3OpticalGlare, z=s3AtmoMood (0..4), w=pipelineMode (2.0=V14/V15 SVGF)
    float svgfParams[4];   // x=temporalAlpha (0..0.94), y=multiBounce (0..1.35), z=atrousStep/hiZMode, w=hasValidHistory (0/1)
    float cloudParams[4];  // x=s3VolumetricClouds, y=s3CloudShadows, z=s3CloudCoverage, w=cloudTimeSec
    float worldFlags[4];   // x=hasCapturedFogCB (0/1), y=useUE5Atmo (0/1), z=useVBGI (0/1), w=hasCapturedCamPos (0/1)
    float v20Params[4];    // x=s3DistanceShadows (0..1.5), y=hasRoadViewInB2 (0/1), z=subpixelJitterActive, w=camPosFreshThisFrame
    float jitterParams[4]; // xy=curJitterPx, zw=prevJitterPx (for jitter-compensated SVGF reprojection!)
    float v23Params[4];    // x=hasRealLightDiff (0/1), y=unifiedWetRoad (1.0), z=reserved, w=s3WetPuddleSSR (0..1.5)
    float v24Params[4];    // x=usePbrIBL (0/1), y=s3CabinExposure, z=liveWetDeposit, w=liveSunFraction
    float v26Params[4];    // x=s2ColorProfile (0..4), y=s2WetRoadDarken (0..1.6), z=s2Clarity (0..1), w=s3FogClear (0.2..1.2)
};

struct alignas(16) PbrIblCBData {
    float params[4];       // x=roughness, y=outDim, z=hasLiveCube (0/1), w=hasUE5Sky (0/1)
    float sunDir[4];       // xyz=worldSunDir, w=sunElev (-1..1)
    float skyInfo[4];      // x=daylightMask, y=rainLevel, z=invNormScale, w=hasSun
    float pad[13][4];      // Exact 256 bytes
};

struct alignas(16) UE5AtmoCBData {
    float sunDirElev[4];
    float worldUpRain[4];
    float camParams[4];   // x=fullW, y=fullH, z=fogClear, w=sunScatter
    float flags[4];       // x=hasSun, y=daylight, z=golden, w=camAltKm
    float pad[12][4];     // Exact 256 bytes (16 float4 constants) required by D3D11.1 CSSetConstantBuffers1!
};

struct alignas(16) VBGICBData {
    float fullSize[4];
    float halfSize[4];
    float params[4];      // x=radiusM, y=multiBounceGain, z=frameIdx, w=hasHistory
    float flags[4];       // x=cabinThicknessM, y=extThicknessM, z=cbIsFogLayout, w=reserved
    float pad[12][4];     // Exact 256 bytes (16 float4 constants) required by D3D11.1 CSSetConstantBuffers1!
};

inline UINT AlignCBConsts16(UINT n) {
    return (n >= 16u && (n & 15u) == 0u) ? n : 4096u;
}
inline UINT AlignCBFirst16(UINT f) {
    return f & ~15u;
}

// Complete RAII state guard so mid-frame Stage-3 execution leaves ETS2's D3D11.1 pipeline state 100% intact,
// INCLUDING D3D11.1 PSSetConstantBuffers1 FirstConstant/NumConstants ring-buffer offsets!
struct MidFrameStateGuard {
    ID3D11DeviceContext* ctx = nullptr;
    ID3D11DeviceContext1* ctx1 = nullptr;
    ID3D11RenderTargetView* rtvs[8] = {};
    ID3D11DepthStencilView* dsv = nullptr;
    UINT numVP = 16;
    D3D11_VIEWPORT vps[16] = {};
    UINT numSc = 16;
    D3D11_RECT scs[16] = {};
    ID3D11RasterizerState* rs = nullptr;
    ID3D11BlendState* bs = nullptr;
    FLOAT bf[4] = {};
    UINT sm = 0xFFFFFFFF;
    ID3D11DepthStencilState* dss = nullptr;
    UINT sref = 0;
    ID3D11InputLayout* il = nullptr;
    D3D11_PRIMITIVE_TOPOLOGY topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    ID3D11GeometryShader* gs = nullptr;
    ID3D11HullShader* hs = nullptr;
    ID3D11DomainShader* ds = nullptr;
    ID3D11ComputeShader* cs = nullptr;
    ID3D11ShaderResourceView* srvs[20] = {};
    ID3D11SamplerState* samps[4] = {};
    ID3D11Buffer* cbs[4] = {};
    UINT cbFirst[4] = {};
    UINT cbNum[4] = {};
    ID3D11ShaderResourceView* csSRVs[8] = {};
    ID3D11SamplerState* csSamps[2] = {};
    ID3D11Buffer* csCBs[3] = {};
    UINT csCBFirst[3] = {};
    UINT csCBNum[3] = {};

    explicit MidFrameStateGuard(ID3D11DeviceContext* c, ID3D11DeviceContext1* c1 = nullptr) : ctx(c), ctx1(c1) {
        if (!ctx) return;
        ctx->OMGetRenderTargets(8, rtvs, &dsv);
        ctx->RSGetViewports(&numVP, vps);
        ctx->RSGetScissorRects(&numSc, scs);
        ctx->RSGetState(&rs);
        ctx->OMGetBlendState(&bs, bf, &sm);
        ctx->OMGetDepthStencilState(&dss, &sref);
        ctx->IAGetInputLayout(&il);
        ctx->IAGetPrimitiveTopology(&topo);
        ctx->VSGetShader(&vs, nullptr, nullptr);
        ctx->PSGetShader(&ps, nullptr, nullptr);
        ctx->GSGetShader(&gs, nullptr, nullptr);
        ctx->HSGetShader(&hs, nullptr, nullptr);
        ctx->DSGetShader(&ds, nullptr, nullptr);
        ctx->CSGetShader(&cs, nullptr, nullptr);
        ctx->PSGetShaderResources(0, 20, srvs);
        ctx->PSGetSamplers(0, 4, samps);
        ctx->CSGetShaderResources(0, 8, csSRVs);
        ctx->CSGetSamplers(0, 2, csSamps);
        if (ctx1) {
            ctx1->PSGetConstantBuffers1(0, 4, cbs, cbFirst, cbNum);
            ctx1->CSGetConstantBuffers1(0, 3, csCBs, csCBFirst, csCBNum);
        } else {
            ctx->PSGetConstantBuffers(0, 4, cbs);
            ctx->CSGetConstantBuffers(0, 3, csCBs);
        }
    }

    ~MidFrameStateGuard() {
        if (!ctx) return;
        ID3D11ShaderResourceView* nulls[20] = {};
        ID3D11UnorderedAccessView* nullUAVs[2] = {};
        ctx->PSSetShaderResources(0, 20, nulls);
        ctx->CSSetUnorderedAccessViews(0, 2, nullUAVs, nullptr);
        ctx->CSSetShaderResources(0, 8, nulls);
        ctx->OMSetRenderTargets(8, rtvs, dsv);
        ctx->RSSetViewports(numVP, vps);
        ctx->RSSetScissorRects(numSc, scs);
        ctx->RSSetState(rs);
        ctx->OMSetBlendState(bs, bf, sm);
        ctx->OMSetDepthStencilState(dss, sref);
        ctx->IASetInputLayout(il);
        ctx->IASetPrimitiveTopology(topo);
        ctx->VSSetShader(vs, nullptr, 0);
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->GSSetShader(gs, nullptr, 0);
        ctx->HSSetShader(hs, nullptr, 0);
        ctx->DSSetShader(ds, nullptr, 0);
        ctx->CSSetShader(cs, nullptr, 0);
        ctx->PSSetShaderResources(0, 20, srvs);
        ctx->PSSetSamplers(0, 4, samps);
        ctx->CSSetShaderResources(0, 8, csSRVs);
        ctx->CSSetSamplers(0, 2, csSamps);
        if (ctx1) {
            for (int i = 0; i < 4; ++i) {
                if (!cbs[i]) { cbFirst[i] = 0; cbNum[i] = 0; }
                else { cbFirst[i] = AlignCBFirst16(cbFirst[i]); cbNum[i] = AlignCBConsts16(cbNum[i]); }
            }
            ctx1->PSSetConstantBuffers1(0, 4, cbs, cbFirst, cbNum);
            for (int i = 0; i < 3; ++i) {
                if (!csCBs[i]) { csCBFirst[i] = 0; csCBNum[i] = 0; }
                else { csCBFirst[i] = AlignCBFirst16(csCBFirst[i]); csCBNum[i] = AlignCBConsts16(csCBNum[i]); }
            }
            ctx1->CSSetConstantBuffers1(0, 3, csCBs, csCBFirst, csCBNum);
        } else {
            ctx->PSSetConstantBuffers(0, 4, cbs);
            ctx->CSSetConstantBuffers(0, 3, csCBs);
        }

        auto rel = [](auto* p) { if (p) p->Release(); };
        for (auto* r : rtvs) rel(r);
        rel(dsv); rel(rs); rel(bs); rel(dss); rel(il); rel(vs); rel(ps);
        rel(gs); rel(hs); rel(ds); rel(cs);
        for (auto* s : srvs) rel(s);
        for (auto* s : samps) rel(s);
        for (auto* b : cbs) rel(b);
        for (auto* s : csSRVs) rel(s);
        for (auto* s : csSamps) rel(s);
        for (auto* b : csCBs) rel(b);
    }
};

} // namespace

bool Stage3GI::RT::Create(ID3D11Device* dev, uint32_t width, uint32_t height, DXGI_FORMAT fmt, bool withUAV) {
    Release();
    if (!dev || width == 0 || height == 0) return false;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = width;
    td.Height = height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = fmt;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE | (withUAV ? D3D11_BIND_UNORDERED_ACCESS : 0u);
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &tex))) return false;
    if (FAILED(dev->CreateRenderTargetView(tex, nullptr, &rtv))) { Release(); return false; }
    if (FAILED(dev->CreateShaderResourceView(tex, nullptr, &srv))) { Release(); return false; }
    if (withUAV && FAILED(dev->CreateUnorderedAccessView(tex, nullptr, &uav))) { Release(); return false; }
    w = width; h = height;
    return true;
}

void Stage3GI::RT::Release() {
    if (uav) { uav->Release(); uav = nullptr; }
    if (srv) { srv->Release(); srv = nullptr; }
    if (rtv) { rtv->Release(); rtv = nullptr; }
    if (tex) { tex->Release(); tex = nullptr; }
    w = h = 0;
}

bool Stage3GI::Vol3D::Create(ID3D11Device* dev, uint32_t width, uint32_t height, uint32_t depth, DXGI_FORMAT fmt) {
    Release();
    if (!dev || width == 0 || height == 0 || depth == 0) return false;
    D3D11_TEXTURE3D_DESC td{};
    td.Width = width;
    td.Height = height;
    td.Depth = depth;
    td.MipLevels = 1;
    td.Format = fmt;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    if (FAILED(dev->CreateTexture3D(&td, nullptr, &tex))) return false;
    if (FAILED(dev->CreateShaderResourceView(tex, nullptr, &srv))) { Release(); return false; }
    if (FAILED(dev->CreateUnorderedAccessView(tex, nullptr, &uav))) { Release(); return false; }
    w = width; h = height; d = depth;
    return true;
}

void Stage3GI::Vol3D::Release() {
    if (uav) { uav->Release(); uav = nullptr; }
    if (srv) { srv->Release(); srv = nullptr; }
    if (tex) { tex->Release(); tex = nullptr; }
    w = h = d = 0;
}

bool Stage3GI::CubeRT::Create(ID3D11Device* dev, uint32_t faceDim, uint32_t mipLevels, DXGI_FORMAT fmt) {
    Release();
    if (!dev || faceDim == 0 || mipLevels == 0 || mipLevels > kMaxMips) return false;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = faceDim;
    td.Height = faceDim;
    td.MipLevels = mipLevels;
    td.ArraySize = 6;
    td.Format = fmt;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    td.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &tex)) || !tex) return false;

    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = fmt;
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
    sd.TextureCube.MostDetailedMip = 0;
    sd.TextureCube.MipLevels = mipLevels;
    if (FAILED(dev->CreateShaderResourceView(tex, &sd, &srv)) || !srv) { Release(); return false; }

    for (uint32_t m = 0; m < mipLevels; ++m) {
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = fmt;
        ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY;
        ud.Texture2DArray.MipSlice = m;
        ud.Texture2DArray.FirstArraySlice = 0;
        ud.Texture2DArray.ArraySize = 6;
        if (FAILED(dev->CreateUnorderedAccessView(tex, &ud, &mipUAV[m])) || !mipUAV[m]) {
            Release();
            return false;
        }
    }
    dim = faceDim;
    mips = mipLevels;
    return true;
}

void Stage3GI::CubeRT::Release() {
    for (uint32_t m = 0; m < kMaxMips; ++m) {
        if (mipUAV[m]) { mipUAV[m]->Release(); mipUAV[m] = nullptr; }
    }
    if (srv) { srv->Release(); srv = nullptr; }
    if (tex) { tex->Release(); tex = nullptr; }
    dim = mips = 0;
}

bool Stage3GI::InitTonyMcMapfaceLUT() {
    if (!m_device) return false;
    D3D11_TEXTURE3D_DESC td{};
    td.Width = kTonyMcMapfaceDim;
    td.Height = kTonyMcMapfaceDim;
    td.Depth = kTonyMcMapfaceDim;
    td.MipLevels = 1;
    td.Format = DXGI_FORMAT_R9G9B9E5_SHAREDEXP;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = kTonyMcMapfaceLUT;
    init.SysMemPitch = kTonyMcMapfaceDim * 4u;
    init.SysMemSlicePitch = kTonyMcMapfaceDim * kTonyMcMapfaceDim * 4u;
    if (FAILED(m_device->CreateTexture3D(&td, &init, &m_tonyLUTTex)) || !m_tonyLUTTex) {
        Logger::Error("Stage3GI V19: Failed to create Tony McMapface 48^3 3D LUT texture.");
        return false;
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = td.Format;
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D;
    sd.Texture3D.MipLevels = 1;
    if (FAILED(m_device->CreateShaderResourceView(m_tonyLUTTex, &sd, &m_tonyLUTSRV))) {
        m_tonyLUTTex->Release(); m_tonyLUTTex = nullptr;
        return false;
    }
    Logger::Info("Stage3GI V19: Official MIT Tony McMapface 48x48x48 R9G9B9E5 3D LUT created on GPU!");
    return true;
}

bool Stage3GI::Init(ID3D11Device* device, const std::wstring& dllDir) {
    if (!device) return false;
    m_device = device;
    m_shaderDir = dllDir + L"\\open_lighting\\shaders";
    m_cacheDir  = dllDir + L"\\open_lighting\\cache";
    CreateDirectoryW((dllDir + L"\\open_lighting").c_str(), nullptr);
    CreateDirectoryW(m_cacheDir.c_str(), nullptr);

    {
        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = sizeof(Stage3CBData);
        cbd.Usage = D3D11_USAGE_DYNAMIC;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(m_device->CreateBuffer(&cbd, nullptr, &m_stage3CB))) return false;

        cbd.ByteWidth = sizeof(UE5AtmoCBData);
        m_device->CreateBuffer(&cbd, nullptr, &m_ue5AtmoCB);
        cbd.ByteWidth = sizeof(VBGICBData);
        m_device->CreateBuffer(&cbd, nullptr, &m_vbgiCB);
        cbd.ByteWidth = sizeof(PbrIblCBData);
        m_device->CreateBuffer(&cbd, nullptr, &m_pbrIblCB);
    }

    m_capturedCBSize = 0;
    m_worldCBSize = 0;
    m_camPosCBSize = 0;
    m_roadViewCBSize = 0;
    m_initTickMs = GetTickCount64();

    // V22.4: Query hardware D3D11.1 ConstantBufferPartialUpdate + ConstantBufferOffsetting support:
    // Enables 256-byte CopySubresourceRegion slices from ETS2's 2MB CB0 ring (8,192x less DMA & 8 MB VRAM saved!)
    // with automatic exact-size CopyResource fallback on legacy drivers!
    D3D11_FEATURE_DATA_D3D11_OPTIONS d11Opts{};
    if (SUCCEEDED(m_device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &d11Opts, sizeof(d11Opts)))) {
        m_supportsPartialCBCopy = (d11Opts.ConstantBufferPartialUpdate != FALSE) && (d11Opts.ConstantBufferOffsetting != FALSE);
    } else {
        m_supportsPartialCBCopy = false;
    }

    // Dummy 256-byte CBs for b2 (ETS2FogCB) & b3/b12 (ETS2WorldCamCB) fallbacks
    {
        float zeros[64] = {};
        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = sizeof(zeros);
        cbd.Usage = D3D11_USAGE_IMMUTABLE;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        D3D11_SUBRESOURCE_DATA init{ zeros, sizeof(zeros), 0 };
        m_device->CreateBuffer(&cbd, &init, &m_dummyWorldCB);
        m_device->CreateBuffer(&cbd, &init, &m_dummyCamPosCB);
    }

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(m_device->CreateSamplerState(&sd, &m_linClamp))) return false;

    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    if (FAILED(m_device->CreateSamplerState(&sd, &m_ptClamp))) return false;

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
    bsd.RenderTarget[1].BlendEnable = FALSE;
    bsd.RenderTarget[1].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(m_device->CreateBlendState(&bsd, &m_bsOpaque))) return false;

    {
        uint32_t zero = 0;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = 1; td.Height = 1; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{ &zero, 4, 0 };
        if (SUCCEEDED(m_device->CreateTexture2D(&td, &init, &m_dummyTex))) {
            m_device->CreateShaderResourceView(m_dummyTex, nullptr, &m_dummySRV);
        }
        // V22.5: Alpha-1.0 safe dummy (0,0,0,1) for runGI==false (prevents skyVis/bentAO/shadow == 0 crushing roads & triggering false tunnelMask!)
        uint32_t alphaOne = 0xFF000000u;
        D3D11_SUBRESOURCE_DATA initA1{ &alphaOne, 4, 0 };
        if (SUCCEEDED(m_device->CreateTexture2D(&td, &initA1, &m_dummyAlphaOneTex))) {
            m_device->CreateShaderResourceView(m_dummyAlphaOneTex, nullptr, &m_dummyAlphaOneSRV);
        }
    }
    {
        uint32_t zeros[6] = {};
        D3D11_SUBRESOURCE_DATA init[6] = {};
        for (int f = 0; f < 6; ++f) { init[f].pSysMem = &zeros[f]; init[f].SysMemPitch = 4; }
        D3D11_TEXTURE2D_DESC td{};
        td.Width = 1; td.Height = 1; td.MipLevels = 1; td.ArraySize = 6;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
        if (SUCCEEDED(m_device->CreateTexture2D(&td, init, &m_dummyCubeTex))) {
            D3D11_SHADER_RESOURCE_VIEW_DESC sd2{};
            sd2.Format = td.Format;
            sd2.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
            sd2.TextureCube.MipLevels = 1;
            m_device->CreateShaderResourceView(m_dummyCubeTex, &sd2, &m_dummyCubeSRV);
        }
    }
    {
        uint32_t z4[4] = {};
        D3D11_SUBRESOURCE_DATA init{ z4, 16, 0 };
        D3D11_TEXTURE2D_DESC td{};
        td.Width = 1; td.Height = 1; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R32G32B32A32_UINT;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (SUCCEEDED(m_device->CreateTexture2D(&td, &init, &m_dummyUintTex))) {
            m_device->CreateShaderResourceView(m_dummyUintTex, nullptr, &m_dummyUintSRV);
        }
    }
    {
        uint16_t z4h[4] = { 0, 0, 0, 0x3C00 }; // (0,0,0,1.0) in float16
        D3D11_SUBRESOURCE_DATA init{ z4h, 8, 8 };
        D3D11_TEXTURE3D_DESC td{};
        td.Width = 1; td.Height = 1; td.Depth = 1; td.MipLevels = 1;
        td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (SUCCEEDED(m_device->CreateTexture3D(&td, &init, &m_dummy3DTex))) {
            m_device->CreateShaderResourceView(m_dummy3DTex, nullptr, &m_dummy3DSRV);
        }
    }
    InitTonyMcMapfaceLUT();

    m_initialized = true;
    ReloadShaders();
    return true;
}

void Stage3GI::Shutdown() {
    EndFrameReleaseRefs();
    if (m_capLightDiffSRV) { m_capLightDiffSRV->Release(); m_capLightDiffSRV = nullptr; }
    if (m_capLightDiffTex) { m_capLightDiffTex->Release(); m_capLightDiffTex = nullptr; }
    m_capLightDiffW = m_capLightDiffH = 0;
    m_capLightDiffFmt = DXGI_FORMAT_UNKNOWN;
    m_hasCapLightDiffThisFrame = false;
    ReleaseTargets();

    auto rel = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
    rel(m_vsFullscreen);
    rel(m_psComputeAvgLum);
    rel(m_psDownsampleHDR);
    rel(m_psDownsampleDepthNorm);
    rel(m_psDownsampleAlbSpec);
    rel(m_psBuildHiZ);
    rel(m_psSoftShadows);
    rel(m_psReSTIRTrace);
    rel(m_psReSTIRTemporal);
    rel(m_psSVGFATrous);
    rel(m_psSSPTRefl);
    rel(m_psSVGFReflTemporal);
    rel(m_psDenoiseH);
    rel(m_psDenoiseV);
    rel(m_psSunShafts);
    rel(m_psBlurShaftsH);
    rel(m_psBlurShaftsV);
    rel(m_psCompositeHDR);
    rel(m_csUE5Transmittance);
    rel(m_csUE5MultiScatter);
    rel(m_csUE5SkyView);
    rel(m_csUE5AerialVolume);
    rel(m_csVBGIMain);
    rel(m_csVBGIBentDenoise);
    rel(m_csPbrBrdfLUT);
    rel(m_csPbrPrefilter);
    rel(m_csPbrIrradiance);
    rel(m_linClamp); rel(m_ptClamp); rel(m_rsNoCull); rel(m_dsDisable); rel(m_bsOpaque);
    rel(m_stage3CB); rel(m_ue5AtmoCB); rel(m_vbgiCB); rel(m_pbrIblCB);
    rel(m_tonyLUTSRV); rel(m_tonyLUTTex);
    rel(m_dummy3DSRV); rel(m_dummy3DTex);
    m_ue5Transmittance.Release();
    m_ue5MultiScatter.Release();
    m_ue5SkyView.Release();
    m_ue5AerialVolume.Release();
    m_pbrBrdfLUT.Release();
    m_pbrPrefilterCube.Release();
    m_pbrIrradianceCube.Release();
    m_ue5StaticReady = false;
    m_pbrBrdfReady = false;
    m_pbrIblValid = false;
    m_lastIblCubePtr = nullptr;
    m_ue5ShadersOK = false;
    m_vbgiShadersOK = false;
    m_pbrShadersOK = false; rel(m_capturedComposeCB); m_capturedCBSize = 0;
    rel(m_cachedFogCB); m_cachedFogSize = 0; m_cachedFogFirstConst = 0; m_cachedFogNumConsts = 4096;
    m_cachedFogW = 0; m_cachedFogH = 0; m_hasCachedFogCB = false; m_loggedTunnelFallback = false;
    rel(m_cachedNormDepthSRV); m_cachedNormDepthW = 0; m_cachedNormDepthH = 0;
    rel(m_capturedWorldCB); rel(m_dummyWorldCB); m_worldCBSize = 0;
    rel(m_capturedCamPosCB); rel(m_dummyCamPosCB); m_camPosCBSize = 0;
    rel(m_capturedRoadViewCB); m_roadViewCBSize = 0;
    rel(m_cachedCtx1); m_cachedCtxOwner = nullptr;
    m_capturedCBFirstConst = 0; m_capturedCBNumConsts = 4096; m_loggedCBInfo = false; m_loggedRainDiag = false;
    m_worldCBFirstConst = 0; m_worldCBNumConsts = 4096; m_hasCapturedWorldCB = false;
    m_hasRainComposeCB = false;
    m_worldCapturedThisFrame = false; m_loggedWorldCBInfo = false;
    m_camPosCBFirstConst = 0; m_camPosCBNumConsts = 4096; m_hasCapturedCamPosCB = false;
    m_camPosCapturedThisFrame = false; m_camPosAgeFrames = 999u; m_loggedCamPosCBInfo = false;
    m_roadViewCBFirstConst = 0; m_roadViewCBNumConsts = 4096; m_hasCapturedRoadViewCB = false;
    m_roadViewCapturedThisFrame = false; m_loggedRoadViewCBInfo = false;
    rel(m_dummySRV); rel(m_dummyTex);
    rel(m_dummyAlphaOneSRV); rel(m_dummyAlphaOneTex);
    rel(m_dummyCubeSRV); rel(m_dummyCubeTex);
    rel(m_dummyUintSRV); rel(m_dummyUintTex);
    rel(m_diagStaging);
    m_diagCopyPending = false;
    m_device = nullptr;
    m_initialized = false;
    m_shadersOK = false;
}

void Stage3GI::ResetHistory() {
    m_hasHistory = false;
    m_hasGIHistory = false;
    m_hasReflHistory = false;
    m_hasPrevMetaFrame = false;
    m_ue5LiveValid = false;
    m_hasCachedFogCB = false;
    if (m_cachedNormDepthSRV) { m_cachedNormDepthSRV->Release(); m_cachedNormDepthSRV = nullptr; }
    m_cachedNormDepthW = 0; m_cachedNormDepthH = 0;
    m_histIndex = 0;
    m_lastExecFrame = 0;
}

static bool IsDiskShaderNewerThanBuild(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) return false;
    ULARGE_INTEGER u{};
    u.LowPart  = fad.ftLastWriteTime.dwLowDateTime;
    u.HighPart = fad.ftLastWriteTime.dwHighDateTime;
    return u.QuadPart > (kEmbeddedBuildFileTime + 20000000ULL);
}

bool Stage3GI::CompilePS(const std::wstring& diskPath, const char* entry, ID3D11PixelShader** outPS) {
    ID3DBlob* blob = nullptr;
    ID3DBlob* err = nullptr;
    HRESULT hr = E_FAIL;

    if (IsDiskShaderNewerThanBuild(diskPath)) {
        hr = D3DCompileFromFile(diskPath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
                                entry, "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &err);
        if (FAILED(hr)) {
            Logger::Error("Stage3GI disk compile error (%s): %s", entry,
                          err ? (const char*)err->GetBufferPointer() : "unknown");
            if (err) { err->Release(); err = nullptr; }
        }
    }
    if (FAILED(hr)) {
        hr = CompileHLSLCached(m_cacheDir, kEmbedded_stage3_gi_ssr_hlsl, std::strlen(kEmbedded_stage3_gi_ssr_hlsl),
                               "stage3_gi_ssr.hlsl", entry, "ps_5_0",
                               D3DCOMPILE_OPTIMIZATION_LEVEL3, &blob, &err);
        if (FAILED(hr)) {
            Logger::Error("Stage3GI embedded compile error (%s): %s", entry,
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

bool Stage3GI::CompileCS(const std::wstring& diskPath, const char* embeddedSrc, const char* dbgName,
                         const char* entry, ID3D11ComputeShader** outCS) {
    ID3DBlob* blob = nullptr;
    ID3DBlob* err  = nullptr;
    HRESULT hr = E_FAIL;

    if (IsDiskShaderNewerThanBuild(diskPath)) {
        hr = D3DCompileFromFile(diskPath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
                                entry, "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &err);
        if (FAILED(hr)) {
            Logger::Error("Stage3GI V19 CS disk compile error (%s): %s", entry,
                          err ? (const char*)err->GetBufferPointer() : "unknown");
            if (err) { err->Release(); err = nullptr; }
        }
    }
    if (FAILED(hr) && embeddedSrc) {
        hr = CompileHLSLCached(m_cacheDir, embeddedSrc, std::strlen(embeddedSrc), dbgName,
                               entry, "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, &blob, &err);
        if (FAILED(hr)) {
            Logger::Error("Stage3GI V19 CS embedded compile error (%s): %s", entry,
                          err ? (const char*)err->GetBufferPointer() : "unknown");
            if (err) { err->Release(); err = nullptr; }
            return false;
        }
    }
    if (err) err->Release();
    if (!blob) return false;

    ID3D11ComputeShader* cs = nullptr;
    hr = m_device->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &cs);
    blob->Release();
    if (FAILED(hr) || !cs) return false;
    if (*outCS) (*outCS)->Release();
    *outCS = cs;
    return true;
}

bool Stage3GI::EnsureUE5StaticLUTs(ID3D11DeviceContext* ctx) {
    if (!m_device || !ctx || !m_ue5ShadersOK) return false;
    if (!m_ue5Transmittance.uav) {
        bool ok = true;
        ok &= m_ue5Transmittance.Create(m_device, 256, 64, DXGI_FORMAT_R16G16B16A16_FLOAT, true);
        ok &= m_ue5MultiScatter.Create(m_device, 32, 32, DXGI_FORMAT_R16G16B16A16_FLOAT, true);
        ok &= m_ue5SkyView.Create(m_device, 192, 108, DXGI_FORMAT_R16G16B16A16_FLOAT, true);
        ok &= m_ue5AerialVolume.Create(m_device, 32, 32, 32, DXGI_FORMAT_R16G16B16A16_FLOAT);
        if (!ok) return false;
        m_ue5StaticReady = false;
    }
    if (!m_ue5StaticReady) {
        ID3D11ShaderResourceView* nullSRVs[4] = {};
        ID3D11UnorderedAccessView* nullUAV[1] = {};
        ctx->CSSetSamplers(0, 1, &m_linClamp);

        // Precompute 256x64 Curved-Earth Rayleigh + Mie + Ozone Transmittance LUT once!
        ctx->CSSetShader(m_csUE5Transmittance, nullptr, 0);
        ctx->CSSetUnorderedAccessViews(0, 1, &m_ue5Transmittance.uav, nullptr);
        ctx->Dispatch(256u / 8u, 64u / 8u, 1u);
        ctx->CSSetUnorderedAccessViews(0, 1, nullUAV, nullptr);

        // Precompute 32x32 64-Dir Fibonacci Infinite-Order Multi-Scattering LUT once!
        ctx->CSSetShader(m_csUE5MultiScatter, nullptr, 0);
        ctx->CSSetShaderResources(0, 1, &m_ue5Transmittance.srv);
        ctx->CSSetUnorderedAccessViews(0, 1, &m_ue5MultiScatter.uav, nullptr);
        ctx->Dispatch(32u / 8u, 32u / 8u, 1u);
        ctx->CSSetUnorderedAccessViews(0, 1, nullUAV, nullptr);
        ctx->CSSetShaderResources(0, 4, nullSRVs);

        m_ue5StaticReady = true;
        Logger::Info("Stage3GI V19: UE5 Hillaire 2020 Transmittance (256x64) + Multi-Scattering (32x32) LUTs precomputed on GPU!");
    }
    return true;
}

bool Stage3GI::EnsurePbrIblResources(ID3D11DeviceContext* ctx) {
    if (!m_device || !ctx || !m_pbrShadersOK || !m_pbrIblCB) return false;
    if (!m_pbrBrdfLUT.uav) {
        bool ok = true;
        ok &= m_pbrBrdfLUT.Create(m_device, 128, 128, DXGI_FORMAT_R16G16_FLOAT, true);
        ok &= m_pbrPrefilterCube.Create(m_device, 64, 5, DXGI_FORMAT_R16G16B16A16_FLOAT);
        ok &= m_pbrIrradianceCube.Create(m_device, 16, 1, DXGI_FORMAT_R16G16B16A16_FLOAT);
        if (!ok) {
            m_pbrBrdfLUT.Release();
            m_pbrPrefilterCube.Release();
            m_pbrIrradianceCube.Release();
            return false;
        }
        m_pbrBrdfReady = false;
        m_pbrIblValid  = false;
    }
    if (!m_pbrBrdfReady) {
        ID3D11UnorderedAccessView* nullU[2] = {};
        ctx->CSSetShader(m_csPbrBrdfLUT, nullptr, 0);
        ctx->CSSetUnorderedAccessViews(0, 1, &m_pbrBrdfLUT.uav, nullptr);
        ctx->Dispatch(128u / 8u, 128u / 8u, 1u);
        ctx->CSSetUnorderedAccessViews(0, 2, nullU, nullptr);
        m_pbrBrdfReady = true;
        Logger::Info("Stage3GI V24.0: Split-Sum PBR GGX BRDF LUT (128x128) + Prefilter (64^2x6x5m) + Irradiance (16^2x6) ready!");
    }
    return true;
}

bool Stage3GI::ReloadShaders() {
    if (!m_device) return false;
    std::wstring diskPath = m_shaderDir + L"\\stage3_gi_ssr.hlsl";

    {
        ID3DBlob* blob = nullptr;
        ID3DBlob* err = nullptr;
        HRESULT hr = E_FAIL;
        if (IsDiskShaderNewerThanBuild(diskPath)) {
            hr = D3DCompileFromFile(diskPath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
                                    "VS_Stage3Fullscreen", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &err);
        }
        if (FAILED(hr)) {
            if (err) { err->Release(); err = nullptr; }
            hr = CompileHLSLCached(m_cacheDir, kEmbedded_stage3_gi_ssr_hlsl, std::strlen(kEmbedded_stage3_gi_ssr_hlsl),
                                   "stage3_gi_ssr.hlsl", "VS_Stage3Fullscreen", "vs_5_0",
                                   D3DCOMPILE_OPTIMIZATION_LEVEL3, &blob, &err);
        }
        if (err) err->Release();
        if (FAILED(hr) || !blob) { m_shadersOK = false; return false; }
        ID3D11VertexShader* vs = nullptr;
        hr = m_device->CreateVertexShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &vs);
        blob->Release();
        if (FAILED(hr) || !vs) { m_shadersOK = false; return false; }
        if (m_vsFullscreen) m_vsFullscreen->Release();
        m_vsFullscreen = vs;
    }

    bool ok = true;
    ok &= CompilePS(diskPath, "PS_ComputeSceneAvgLum",     &m_psComputeAvgLum);
    ok &= CompilePS(diskPath, "PS_DownsampleHDR",          &m_psDownsampleHDR);
    ok &= CompilePS(diskPath, "PS_DownsampleDepthNorm",    &m_psDownsampleDepthNorm);
    ok &= CompilePS(diskPath, "PS_DownsampleAlbedoSpec",   &m_psDownsampleAlbSpec);
    ok &= CompilePS(diskPath, "PS_BuildHiZDepth",          &m_psBuildHiZ);
    ok &= CompilePS(diskPath, "PS_SoftPenumbraShadows",    &m_psSoftShadows);
    ok &= CompilePS(diskPath, "PS_ReSTIR_SSPT_Trace",      &m_psReSTIRTrace);
    ok &= CompilePS(diskPath, "PS_ReSTIR_SpatialTemporal", &m_psReSTIRTemporal);
    ok &= CompilePS(diskPath, "PS_SVGF_ATrous",            &m_psSVGFATrous);
    ok &= CompilePS(diskPath, "PS_SSPT_GlossyRefl",        &m_psSSPTRefl);
    ok &= CompilePS(diskPath, "PS_SVGF_ReflTemporal",      &m_psSVGFReflTemporal);
    ok &= CompilePS(diskPath, "PS_DenoiseBilateralH",      &m_psDenoiseH);
    ok &= CompilePS(diskPath, "PS_DenoiseBilateralV",      &m_psDenoiseV);
    ok &= CompilePS(diskPath, "PS_VolumetricSunShafts",    &m_psSunShafts);
    ok &= CompilePS(diskPath, "PS_BlurShaftsH",            &m_psBlurShaftsH);
    ok &= CompilePS(diskPath, "PS_BlurShaftsV",            &m_psBlurShaftsV);
    ok &= CompilePS(diskPath, "PS_CompositeStage3HDR",     &m_psCompositeHDR);

    std::wstring ue5Path  = m_shaderDir + L"\\ue5_atmosphere.hlsl";
    std::wstring vbgiPath = m_shaderDir + L"\\xegtao_vbgi.hlsl";
    bool ue5OK = true;
    ue5OK &= CompileCS(ue5Path, kEmbedded_ue5_atmosphere_hlsl, "ue5_atmosphere.hlsl", "CS_UE5_TransmittanceLUT", &m_csUE5Transmittance);
    ue5OK &= CompileCS(ue5Path, kEmbedded_ue5_atmosphere_hlsl, "ue5_atmosphere.hlsl", "CS_UE5_MultiScatterLUT",  &m_csUE5MultiScatter);
    ue5OK &= CompileCS(ue5Path, kEmbedded_ue5_atmosphere_hlsl, "ue5_atmosphere.hlsl", "CS_UE5_SkyViewLUT",       &m_csUE5SkyView);
    ue5OK &= CompileCS(ue5Path, kEmbedded_ue5_atmosphere_hlsl, "ue5_atmosphere.hlsl", "CS_UE5_AerialVolumeLUT",  &m_csUE5AerialVolume);
    m_ue5ShadersOK = ue5OK;
    m_ue5StaticReady = false;

    bool vbgiOK = true;
    vbgiOK &= CompileCS(vbgiPath, kEmbedded_xegtao_vbgi_hlsl, "xegtao_vbgi.hlsl", "CS_XeGTAO_VBGI_Main",     &m_csVBGIMain);
    vbgiOK &= CompileCS(vbgiPath, kEmbedded_xegtao_vbgi_hlsl, "xegtao_vbgi.hlsl", "CS_XeGTAO_BentDenoise",   &m_csVBGIBentDenoise);
    m_vbgiShadersOK = vbgiOK;

    std::wstring pbrPath = m_shaderDir + L"\\pbr_splitsum_ibl.hlsl";
    bool pbrOK = true;
    pbrOK &= CompileCS(pbrPath, kEmbedded_pbr_splitsum_ibl_hlsl, "pbr_splitsum_ibl.hlsl", "CS_PBR_BuildBrdfLUT",      &m_csPbrBrdfLUT);
    pbrOK &= CompileCS(pbrPath, kEmbedded_pbr_splitsum_ibl_hlsl, "pbr_splitsum_ibl.hlsl", "CS_PBR_PrefilterSpecular", &m_csPbrPrefilter);
    pbrOK &= CompileCS(pbrPath, kEmbedded_pbr_splitsum_ibl_hlsl, "pbr_splitsum_ibl.hlsl", "CS_PBR_ConvolveIrradiance",&m_csPbrIrradiance);
    m_pbrShadersOK = pbrOK;
    m_pbrBrdfReady = false;
    m_pbrIblValid  = false;

    ResetHistory();
    m_shadersOK = ok;
    if (ok) {
        Logger::Info("Stage3GI V24.1: Pure DX11 Engine ready via DXBC cache (17 PS + 1 VS | UE5=%d | VBGI=%d | SplitSumIBL=%d | Tony=%d | 256B-CB=%d).",
                     m_ue5ShadersOK ? 1 : 0, m_vbgiShadersOK ? 1 : 0, m_pbrShadersOK ? 1 : 0, m_tonyLUTSRV ? 1 : 0, m_supportsPartialCBCopy ? 1 : 0);
    }
    return ok;
}

void Stage3GI::ReleaseTargets() {
    for (int i = 0; i < 2; ++i) {
        m_histMeta[i].Release();
        m_histDepthNorm[i].Release();
        m_histGI[i].Release();
        m_histMoments[i].Release();
        m_histRefl[i].Release();
        m_hiZDepth[i].Release();
    }
    if (m_diagStaging) { m_diagStaging->Release(); m_diagStaging = nullptr; }
    m_diagCopyPending = false;
    m_diagFrameCounter = 0;
    for (int i = 0; i < 3; ++i) {
        m_halfHDR[i].Release();
    }
    m_halfAlbedoAO.Release();
    m_contactShadow.Release();
    m_ssgiRaw.Release();
    m_ssgiTemp.Release();
    m_ssgiDenoised.Release();
    m_ssrRaw.Release();
    m_ssrTemp.Release();
    m_ssrDenoised.Release();
    m_godRaysRaw.Release();
    m_godRaysTemp.Release();
    m_godRays.Release();
    m_hdrEnhanced.Release();
    m_bentNormalRaw.Release();
    m_bentNormal.Release();
    m_fullW = m_fullH = m_halfW = m_halfH = 0;
    m_activePerfTier = -1;
    ResetHistory();
}

bool Stage3GI::EnsureCapturedCB(UINT byteWidth) {
    if (!m_device || byteWidth < 144) return false;
    if (m_capturedComposeCB && m_capturedCBSize == byteWidth) return true;
    if (m_capturedComposeCB) { m_capturedComposeCB->Release(); m_capturedComposeCB = nullptr; }
    m_capturedCBSize = 0;

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = byteWidth;
    cbd.Usage = D3D11_USAGE_DEFAULT;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(m_device->CreateBuffer(&cbd, nullptr, &m_capturedComposeCB)) || !m_capturedComposeCB) {
        Logger::Error("Stage3GI: Failed to create captured CB0 mirror (%u bytes)", byteWidth);
        return false;
    }
    m_capturedCBSize = byteWidth;
    Logger::Info("Stage3GI V22.4: Created CB0 mirror (%u bytes, partialSlice=%d).", byteWidth, m_supportsPartialCBCopy ? 1 : 0);
    return true;
}

bool Stage3GI::EnsureCachedFogCB(UINT byteWidth) {
    if (!m_device || byteWidth < 144) return false;
    if (m_cachedFogCB && m_cachedFogSize == byteWidth) return true;
    if (m_cachedFogCB) { m_cachedFogCB->Release(); m_cachedFogCB = nullptr; }
    m_cachedFogSize = 0;

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = byteWidth;
    cbd.Usage = D3D11_USAGE_DEFAULT;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(m_device->CreateBuffer(&cbd, nullptr, &m_cachedFogCB)) || !m_cachedFogCB) {
        Logger::Error("Stage3GI: Failed to create cached tunnel fog CB0 mirror (%u bytes)", byteWidth);
        return false;
    }
    m_cachedFogSize = byteWidth;
    return true;
}

bool Stage3GI::EnsureCapturedWorldCB(UINT byteWidth) {
    if (!m_device || byteWidth < 64) return false;
    if (m_capturedWorldCB && m_worldCBSize == byteWidth) return true;
    if (m_capturedWorldCB) { m_capturedWorldCB->Release(); m_capturedWorldCB = nullptr; }
    m_worldCBSize = 0;

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = byteWidth;
    cbd.Usage = D3D11_USAGE_DEFAULT;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(m_device->CreateBuffer(&cbd, nullptr, &m_capturedWorldCB)) || !m_capturedWorldCB) {
        Logger::Error("Stage3GI V15: Failed to create World CB0 mirror (%u bytes)", byteWidth);
        return false;
    }
    m_worldCBSize = byteWidth;
    return true;
}

bool Stage3GI::EnsureCapturedCamPosCB(UINT byteWidth) {
    if (!m_device || byteWidth < 64) return false;
    if (m_capturedCamPosCB && m_camPosCBSize == byteWidth) return true;
    if (m_capturedCamPosCB) { m_capturedCamPosCB->Release(); m_capturedCamPosCB = nullptr; }
    m_camPosCBSize = 0;

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = byteWidth;
    cbd.Usage = D3D11_USAGE_DEFAULT;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(m_device->CreateBuffer(&cbd, nullptr, &m_capturedCamPosCB)) || !m_capturedCamPosCB) {
        Logger::Error("Stage3GI V20.0: Failed to create World CamPos CB0 mirror (%u bytes)", byteWidth);
        return false;
    }
    m_camPosCBSize = byteWidth;
    return true;
}

bool Stage3GI::EnsureCapturedRoadViewCB(UINT byteWidth) {
    if (!m_device || byteWidth < 96) return false;
    if (m_capturedRoadViewCB && m_roadViewCBSize == byteWidth) return true;
    if (m_capturedRoadViewCB) { m_capturedRoadViewCB->Release(); m_capturedRoadViewCB = nullptr; }
    m_roadViewCBSize = 0;

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = byteWidth;
    cbd.Usage = D3D11_USAGE_DEFAULT;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(m_device->CreateBuffer(&cbd, nullptr, &m_capturedRoadViewCB)) || !m_capturedRoadViewCB) {
        Logger::Error("Stage3GI V21.2: Failed to create Road VS CB0 mirror (%u bytes)", byteWidth);
        return false;
    }
    m_roadViewCBSize = byteWidth;
    return true;
}

bool Stage3GI::EnsureLightDiffCopy(uint32_t width, uint32_t height, DXGI_FORMAT srcFmt) {
    if (!m_device || width < 640 || height < 360 || srcFmt == DXGI_FORMAT_UNKNOWN) return false;
    if (m_capLightDiffTex && m_capLightDiffSRV &&
        m_capLightDiffW == width && m_capLightDiffH == height && m_capLightDiffFmt == srcFmt) {
        return true;
    }
    if (m_capLightDiffSRV) { m_capLightDiffSRV->Release(); m_capLightDiffSRV = nullptr; }
    if (m_capLightDiffTex) { m_capLightDiffTex->Release(); m_capLightDiffTex = nullptr; }
    m_capLightDiffW = m_capLightDiffH = 0;
    m_capLightDiffFmt = DXGI_FORMAT_UNKNOWN;

    DXGI_FORMAT srvFmt = srcFmt;
    switch (srcFmt) {
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: srvFmt = DXGI_FORMAT_R16G16B16A16_FLOAT; break;
        case DXGI_FORMAT_R32G32B32A32_TYPELESS: srvFmt = DXGI_FORMAT_R32G32B32A32_FLOAT; break;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:  srvFmt = DXGI_FORMAT_R10G10B10A2_UNORM;  break;
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:     srvFmt = DXGI_FORMAT_R8G8B8A8_UNORM;     break;
        default: break;
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = width; td.Height = height; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = srcFmt; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = srvFmt;
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MipLevels = 1;

    if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_capLightDiffTex)) ||
        FAILED(m_device->CreateShaderResourceView(m_capLightDiffTex, &sd, &m_capLightDiffSRV))) {
        if (m_capLightDiffSRV) { m_capLightDiffSRV->Release(); m_capLightDiffSRV = nullptr; }
        if (m_capLightDiffTex) { m_capLightDiffTex->Release(); m_capLightDiffTex = nullptr; }
        return false;
    }
    m_capLightDiffW = width;
    m_capLightDiffH = height;
    m_capLightDiffFmt = srcFmt;
    return true;
}

ID3D11DeviceContext1* Stage3GI::GetCachedContext1(ID3D11DeviceContext* ctx) const {
    if (!ctx) return nullptr;
    if (m_cachedCtxOwner == ctx) return m_cachedCtx1;
    if (m_cachedCtx1) { m_cachedCtx1->Release(); m_cachedCtx1 = nullptr; }
    m_cachedCtxOwner = ctx;
    ctx->QueryInterface(__uuidof(ID3D11DeviceContext1), (void**)&m_cachedCtx1);
    return m_cachedCtx1;
}

void Stage3GI::BindWorldCamCBToSlot(ID3D11DeviceContext* ctx, UINT slot) const {
    if (!ctx) return;
    ID3D11Buffer* buf = (m_hasCapturedCamPosCB && m_capturedCamPosCB) ? m_capturedCamPosCB : m_dummyCamPosCB;
    if (!buf) return;
    if (ID3D11DeviceContext1* ctx1 = GetCachedContext1(ctx)) {
        UINT first = (m_hasCapturedCamPosCB && m_capturedCamPosCB) ? AlignCBFirst16(m_camPosCBFirstConst) : 0u;
        UINT num   = (m_hasCapturedCamPosCB && m_capturedCamPosCB) ? AlignCBConsts16(m_camPosCBNumConsts) : 16u;
        ctx1->PSSetConstantBuffers1(slot, 1, &buf, &first, &num);
    } else {
        ctx->PSSetConstantBuffers(slot, 1, &buf);
    }
}

bool Stage3GI::EnsureMetaTargets() {
    if (!m_device) return false;
    if (m_histMeta[0].rtv && m_histMeta[1].rtv) return true;
    bool ok = true;
    // V22.5: 15x1 metadata RT (cols 0..11 existing + cols 12..14 frame-constant Cabin 3-Portal raw radiance!)
    for (int i = 0; i < 2; ++i) {
        ok &= m_histMeta[i].Create(m_device, 15, 1, DXGI_FORMAT_R32G32B32A32_FLOAT);
    }
    if (!m_diagStaging) {
        D3D11_TEXTURE2D_DESC sd{};
        sd.Width = 15; sd.Height = 1; sd.MipLevels = 1; sd.ArraySize = 1;
        sd.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; sd.SampleDesc.Count = 1;
        sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        m_device->CreateTexture2D(&sd, nullptr, &m_diagStaging);
    }
    return ok;
}

bool Stage3GI::EnsureTargets(uint32_t fullW, uint32_t fullH, int perfTier, uint32_t displayW, uint32_t displayH) {
    if (fullW == 0 || fullH == 0) return false;
    const int clampedTier = std::max(0, std::min(2, perfTier));
    if (m_fullW == fullW && m_fullH == fullH && m_activePerfTier == clampedTier &&
        m_targetDisplayW == displayW && m_targetDisplayH == displayH && m_hdrEnhanced.srv) {
        return true;
    }

    ReleaseTargets();
    // V22.5 Exact Display-Aspect Square-Pixel + Multiple-of-4 Scaling:
    // - At >100% supersampling (200%=2560x2880, 300%=3840x2880, 400%=5120x2880 on 2560x1440), clamp baseW/baseH
    //   to displayW/displayH so Stage-3 runs at exact square 1280x720 (Tier 0/1) or 1024x576 (Tier 2) — 3x faster at 300%!
    // - Round hw & hh to exact multiples of 4 so 2-level Hi-Z (hw/2, hw/4) is 100% conservative with zero dropped edge rows!
    uint32_t baseW = fullW;
    uint32_t baseH = fullH;
    if (displayW >= 640u && displayH >= 360u && (fullW > displayW || fullH > displayH)) {
        baseW = std::min(fullW, displayW);
        baseH = std::min(fullH, displayH);
    } else if (baseH > baseW && baseH >= 1440u) {
        baseH = std::max(360u, baseH / 2u);
    }
    uint32_t hw = (clampedTier >= 2) ? std::max(320u, (baseW * 2u) / 5u) : std::max(320u, baseW / 2u);
    uint32_t hh = (clampedTier >= 2) ? std::max(180u, (baseH * 2u) / 5u) : std::max(180u, baseH / 2u);
    // V25.0 High-DPI (2560x1600 / 4K) Performance Rescue:
    // On Tier 1 (Balanced), cap PathTrace/VBGI/SSR/SoftShadow width at 960px (e.g. 960x600 on 2560x1600 -> -44% ray threads,
    // full-res 4-tap Depth+Normal bilateral upsample keeps razor-sharp 2560x1600 edges!). Tier 0 (Ultra) keeps full half-res!
    const uint32_t maxTierW = (clampedTier == 0) ? 1920u : ((clampedTier == 1) ? 960u : 768u);
    if (hw > maxTierW && hw > 0u) {
        hh = std::max(180u, (uint32_t)((uint64_t)hh * (uint64_t)maxTierW / (uint64_t)hw));
        hw = maxTierW;
    }
    while (hw > 1920u || hh > 1440u) {
        hw = std::max(320u, hw / 2u);
        hh = std::max(180u, hh / 2u);
    }
    hw = std::max(160u, hw & ~3u);
    hh = std::max(92u,  hh & ~3u);

    bool ok = EnsureMetaTargets();
    for (int i = 0; i < 2; ++i) {
        ok &= m_histDepthNorm[i].Create(m_device, hw, hh, DXGI_FORMAT_R32G32B32A32_FLOAT);
        ok &= m_histGI[i].Create(m_device, hw, hh, DXGI_FORMAT_R16G16B16A16_FLOAT);
        ok &= m_histMoments[i].Create(m_device, hw, hh, DXGI_FORMAT_R16G16B16A16_FLOAT);
        ok &= m_histRefl[i].Create(m_device, hw, hh, DXGI_FORMAT_R16G16B16A16_FLOAT);
    }
    ok &= m_halfHDR[0].Create(m_device, hw, hh, DXGI_FORMAT_R16G16B16A16_FLOAT);
    ok &= m_halfHDR[1].Create(m_device, std::max(1u, hw / 2), std::max(1u, hh / 2), DXGI_FORMAT_R16G16B16A16_FLOAT);
    ok &= m_halfHDR[2].Create(m_device, std::max(1u, hw / 4), std::max(1u, hh / 4), DXGI_FORMAT_R16G16B16A16_FLOAT);

    ok &= m_hiZDepth[0].Create(m_device, std::max(1u, hw / 2), std::max(1u, hh / 2), DXGI_FORMAT_R32_FLOAT);
    ok &= m_hiZDepth[1].Create(m_device, std::max(1u, hw / 4), std::max(1u, hh / 4), DXGI_FORMAT_R32_FLOAT);

    // V22.4: R8G8B8A8_UNORM half-bandwidth albedo+AO & skip unused m_ssgiTemp on PerfTier 1/2!
    ok &= m_halfAlbedoAO.Create(m_device, hw, hh, DXGI_FORMAT_R8G8B8A8_UNORM);
    ok &= m_contactShadow.Create(m_device, hw, hh, DXGI_FORMAT_R16_FLOAT);

    ok &= m_ssgiRaw.Create(m_device, hw, hh, DXGI_FORMAT_R16G16B16A16_FLOAT, true); // RTV + UAV for V19 XeGTAO+VBGI CS!
    if (clampedTier <= 0) {
        ok &= m_ssgiTemp.Create(m_device, hw, hh, DXGI_FORMAT_R16G16B16A16_FLOAT);
    }
    ok &= m_ssgiDenoised.Create(m_device, hw, hh, DXGI_FORMAT_R16G16B16A16_FLOAT);
    ok &= m_bentNormalRaw.Create(m_device, hw, hh, DXGI_FORMAT_R16G16B16A16_FLOAT, true);
    ok &= m_bentNormal.Create(m_device, hw, hh, DXGI_FORMAT_R16G16B16A16_FLOAT, true);

    ok &= m_ssrRaw.Create(m_device, hw, hh, DXGI_FORMAT_R16G16B16A16_FLOAT);
    ok &= m_ssrTemp.Create(m_device, hw, hh, DXGI_FORMAT_R16G16B16A16_FLOAT);
    ok &= m_ssrDenoised.Create(m_device, hw, hh, DXGI_FORMAT_R16G16B16A16_FLOAT);

    uint32_t qw = std::max(1u, hw / 2);
    uint32_t qh = std::max(1u, hh / 2);
    ok &= m_godRaysRaw.Create(m_device, qw, qh, DXGI_FORMAT_R16G16B16A16_FLOAT);
    ok &= m_godRaysTemp.Create(m_device, qw, qh, DXGI_FORMAT_R16G16B16A16_FLOAT);
    ok &= m_godRays.Create(m_device, qw, qh, DXGI_FORMAT_R16G16B16A16_FLOAT);
    ok &= m_hdrEnhanced.Create(m_device, fullW, fullH, DXGI_FORMAT_R16G16B16A16_FLOAT);

    if (ok) {
        m_fullW = fullW; m_fullH = fullH;
        m_halfW = hw;    m_halfH = hh;
        m_activePerfTier = clampedTier;
        m_targetDisplayW = displayW;
        m_targetDisplayH = displayH;
        Logger::Info("Stage3GI V22.5: Allocated Pure DX11 ReSTIR SSPT + SVGF + Hi-Z targets (Full=%ux%u, Display=%ux%u, PathTrace=%ux%u, PerfTier=%d)",
                     fullW, fullH, displayW, displayH, hw, hh, clampedTier);
    } else {
        ReleaseTargets();
    }
    return ok;
}

void Stage3GI::EndFrameReleaseRefs() {
    if (!m_ranThisFrame) {
        if (m_missFrames < 1000u) m_missFrames++;
        // V22.4: Clear stale weather/world CB flags & telemetry after menu/loading screens or F10 toggle!
        if (m_missFrames == 16u) {
            m_hasRainComposeCB = false;
            m_hasCapturedCamPosCB = false;
            m_camPosAgeFrames = 999u;
            m_hasCapturedRoadViewCB = false;
            m_liveRainLevel = 0.0f;
            m_liveHasSun = false;
            m_liveAvgLum = 0.28f;
            m_liveSunFraction = 1.0f;
        }
    } else {
        m_missFrames = 0;
    }
    auto rel = [](ID3D11ShaderResourceView*& p) { if (p) { p->Release(); p = nullptr; } };
    rel(m_capEnvCube);
    rel(m_capNormDepth);
    rel(m_capSpecGloss);
    rel(m_capAlbedoAO);
    rel(m_capPackedMeta);
    m_capW = m_capH = 0;
    m_hasCapturedGBuffer = false;
    m_hasCapturedCB = false;
    m_cbLayout = 0;
    m_worldCapturedThisFrame = false;
    if (!m_camPosCapturedThisFrame && m_camPosAgeFrames < 999u) {
        m_camPosAgeFrames++;
    }
    m_camPosCapturedThisFrame = false;
    m_camPosCapArea = 0;
    m_roadViewCapturedThisFrame = false;
    m_roadViewCapArea = 0;
    m_hasCapLightDiffThisFrame = false;
    m_ranPreAAPrevFrame = m_ranPreAAThisFrame;
    m_ranThisFrame = false;
    m_ranPreAAThisFrame = false;
}

void Stage3GI::CaptureRoadViewMatrixOnce(ID3D11DeviceContext* ctx, uint32_t elemCount) {
    if (!IsReady() || !ctx || elemCount < 120u) return;

    // Verify we are rendering to the largest full-resolution main G-Buffer (allow larger main scene to overwrite smaller CMS mirror!)
    ID3D11RenderTargetView* rtv0 = nullptr;
    ctx->OMGetRenderTargets(1, &rtv0, nullptr);
    if (!rtv0) return;
    uint32_t rtW = 0, rtH = 0;
    ID3D11Resource* res = nullptr;
    rtv0->GetResource(&res);
    rtv0->Release();
    if (res) {
        ID3D11Texture2D* t2 = nullptr;
        if (SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t2)) && t2) {
            D3D11_TEXTURE2D_DESC td{};
            t2->GetDesc(&td);
            rtW = td.Width; rtH = td.Height;
            t2->Release();
        }
        res->Release();
    }
    if (rtW < 640 || rtH < 360) return;
    const uint64_t area = (uint64_t)rtW * (uint64_t)rtH;
    if (m_roadViewCapturedThisFrame && area <= m_roadViewCapArea) return;
    // Mirror-clobber guard (rejects square <=1024x1024 digital mirrors even on frame 1!)
    if (rtW <= 1024u && rtH <= 1024u && rtW == rtH && m_missFrames < 2u) {
        return;
    }

    ID3D11Buffer* vsCB0 = nullptr;
    UINT firstConst = 0, numConsts = 4096;
    if (ID3D11DeviceContext1* ctx1 = GetCachedContext1(ctx)) {
        ctx1->VSGetConstantBuffers1(0, 1, &vsCB0, &firstConst, &numConsts);
    } else {
        ctx->VSGetConstantBuffers(0, 1, &vsCB0);
    }
    if (vsCB0) {
        D3D11_BUFFER_DESC desc{};
        vsCB0->GetDesc(&desc);
        const bool canSlice = m_supportsPartialCBCopy && (firstConst % 16u == 0u) &&
                              ((uint64_t)firstConst * 16ULL + 256ULL <= desc.ByteWidth);
        if (canSlice && EnsureCapturedRoadViewCB(256u)) {
            D3D11_BOX box{ firstConst * 16u, 0, 0, firstConst * 16u + 256u, 1, 1 };
            ctx->CopySubresourceRegion(m_capturedRoadViewCB, 0, 0, 0, 0, vsCB0, 0, &box);
            m_roadViewCBFirstConst      = 0;
            m_roadViewCBNumConsts       = 16;
            m_hasCapturedRoadViewCB     = true;
            m_roadViewCapturedThisFrame = true;
            m_roadViewCapArea           = area;
            if (!m_loggedRoadViewCBInfo) {
                m_loggedRoadViewCBInfo = true;
                Logger::Info("Stage3GI V22.5: Captured Road VS CB0 256B slice (src=%uB, FirstConst=%u) — 6-DOF SVGF active!",
                             desc.ByteWidth, firstConst);
            }
        } else if (desc.ByteWidth >= 96 && EnsureCapturedRoadViewCB(desc.ByteWidth)) {
            ctx->CopyResource(m_capturedRoadViewCB, vsCB0);
            m_roadViewCBFirstConst      = firstConst;
            m_roadViewCBNumConsts       = AlignCBConsts16(numConsts);
            m_hasCapturedRoadViewCB     = true;
            m_roadViewCapturedThisFrame = true;
            m_roadViewCapArea           = area;
            if (!m_loggedRoadViewCBInfo) {
                m_loggedRoadViewCBInfo = true;
                Logger::Info("Stage3GI V22.5: Captured Road VS CB0 full (%u bytes, FirstConst=%u) — 6-DOF SVGF active!",
                             desc.ByteWidth, m_roadViewCBFirstConst);
            }
        }
        vsCB0->Release();
    }
}

void Stage3GI::CaptureWorldCameraAtFoliage(ID3D11DeviceContext* ctx) {
    if (!IsReady() || !ctx) return;

    // Inspect t14 (g_albedoAO) dimensions FIRST so smaller/portrait CMS mirrors NEVER permanently clobber main-scene camWorldPos!
    ID3D11ShaderResourceView* albSRV = nullptr;
    ctx->PSGetShaderResources(14, 1, &albSRV);
    if (!albSRV) return;
    uint32_t texW = 0, texH = 0;
    ID3D11Resource* res = nullptr;
    albSRV->GetResource(&res);
    albSRV->Release();
    if (res) {
        ID3D11Texture2D* t2 = nullptr;
        if (SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t2)) && t2) {
            D3D11_TEXTURE2D_DESC td{};
            t2->GetDesc(&td);
            texW = td.Width; texH = td.Height;
            t2->Release();
        }
        res->Release();
    }
    if (texW < 640 || texH < 360) return;

    // Mirror-clobber protection: ignore smaller mirror/CMS foliage draws, but allow larger main scene to supersede!
    const uint64_t area     = (uint64_t)texW    * (uint64_t)texH;
    const uint64_t capArea  = (uint64_t)m_capW  * (uint64_t)m_capH;
    if ((m_camPosCapturedThisFrame && area <= m_camPosCapArea) ||
        (capArea > 0 && area < capArea) ||
        (texW <= 1024u && texH <= 1024u && texW == texH && m_missFrames < 2u)) {
        return;
    }

    ID3D11Buffer* cb0 = nullptr;
    UINT firstConst = 0, numConsts = 4096;
    if (ID3D11DeviceContext1* ctx1 = GetCachedContext1(ctx)) {
        ctx1->PSGetConstantBuffers1(0, 1, &cb0, &firstConst, &numConsts);
    } else {
        ctx->PSGetConstantBuffers(0, 1, &cb0);
    }
    if (cb0) {
        D3D11_BUFFER_DESC desc{};
        cb0->GetDesc(&desc);
        const bool canSlice = m_supportsPartialCBCopy && (firstConst % 16u == 0u) &&
                              ((uint64_t)firstConst * 16ULL + 256ULL <= desc.ByteWidth);
        if (canSlice && EnsureCapturedCamPosCB(256u)) {
            D3D11_BOX box{ firstConst * 16u, 0, 0, firstConst * 16u + 256u, 1, 1 };
            ctx->CopySubresourceRegion(m_capturedCamPosCB, 0, 0, 0, 0, cb0, 0, &box);
            m_camPosCBFirstConst      = 0;
            m_camPosCBNumConsts       = 16;
            m_hasCapturedCamPosCB     = true;
            m_camPosCapturedThisFrame = true;
            m_camPosAgeFrames         = 0u;
            m_camPosCapArea           = area;
            if (!m_loggedCamPosCBInfo) {
                m_loggedCamPosCBInfo = true;
                Logger::Info("Stage3GI V22.5: Captured World CamPos CB0 256B slice (src=%uB, FirstConst=%u) — 100%% Earth-Locked!",
                             desc.ByteWidth, firstConst);
            }
        } else if (desc.ByteWidth >= 64 && EnsureCapturedCamPosCB(desc.ByteWidth)) {
            ctx->CopyResource(m_capturedCamPosCB, cb0);
            m_camPosCBFirstConst      = firstConst;
            m_camPosCBNumConsts       = AlignCBConsts16(numConsts);
            m_hasCapturedCamPosCB     = true;
            m_camPosCapturedThisFrame = true;
            m_camPosAgeFrames         = 0u;
            m_camPosCapArea           = area;
            if (!m_loggedCamPosCBInfo) {
                m_loggedCamPosCBInfo = true;
                Logger::Info("Stage3GI V22.5: Captured World CamPos CB0 full (%u bytes, FirstConst=%u) — 100%% Earth-Locked!",
                             desc.ByteWidth, m_camPosCBFirstConst);
            }
        }
        cb0->Release();
    }
}

void Stage3GI::CaptureGBufferAtMainCompose(ID3D11DeviceContext* ctx, ComposeMode mode) {
    if (!IsReady() || !ctx) return;

    ID3D11ShaderResourceView* gbuf[4] = {};
    ctx->PSGetShaderResources(12, 4, gbuf);
    uint32_t albedoW = 0, albedoH = 0;
    if (gbuf[2]) {
        ID3D11Resource* res = nullptr;
        gbuf[2]->GetResource(&res);
        if (res) {
            ID3D11Texture2D* t2 = nullptr;
            if (SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t2)) && t2) {
                D3D11_TEXTURE2D_DESC td{};
                t2->GetDesc(&td);
                albedoW = td.Width; albedoH = td.Height;
                t2->Release();
            }
            res->Release();
        }
    }
    if (albedoW < 640 || albedoH < 360) {
        for (auto* s : gbuf) if (s) s->Release();
        return;
    }

    // V22.4 MIRROR-CLOBBER + INSTANT LIVE SCALING SWITCH PROTECTION (rejects square <=1024 mirrors even on frame 1!):
    const uint64_t area     = (uint64_t)albedoW * (uint64_t)albedoH;
    const uint64_t capArea  = (uint64_t)m_capW  * (uint64_t)m_capH;
    if ((capArea > 0 && area < capArea) ||
        (albedoW <= 1024u && albedoH <= 1024u && albedoW == albedoH && m_missFrames < 2u)) {
        if (!m_loggedMirrorSkip) {
            m_loggedMirrorSkip = true;
            Logger::Info("Stage3GI V22.4: Ignored smaller mirror/CMS compose pass (%ux%u vs main %ux%u) to protect 1st-person cabin!",
                         albedoW, albedoH, m_fullW ? m_fullW : m_capW, m_fullH ? m_fullH : m_capH);
        }
        for (auto* s : gbuf) if (s) s->Release();
        return;
    }

    const bool isSunnyDryVariant = (mode == ComposeMode::Sunny);
    const bool preserveCBForDryCabin = isSunnyDryVariant && m_hasCapturedCB && (m_capW == albedoW && m_capH == albedoH);

    auto rel = [](ID3D11ShaderResourceView*& p) { if (p) { p->Release(); p = nullptr; } };
    if (!preserveCBForDryCabin) {
        rel(m_capEnvCube);
        m_hasCapturedCB = false;
        m_worldCapturedThisFrame = false; // V22.5: Prevent stale rainy b2 from blocking sunny RoadView 6-DOF SVGF!
        m_cbLayout = (mode == ComposeMode::NonPlanarRain) ? 2 : 0;
    } else if (!m_loggedCabinDualPass) {
        m_loggedCabinDualPass = true;
        Logger::Info("Stage3GI V19.2: Preserved rainy CB0 across dry 1st-person cabin compose pass (%ux%u) — Interior V19 LOCKED!",
                     albedoW, albedoH);
    }
    rel(m_capNormDepth);
    rel(m_capSpecGloss);
    rel(m_capAlbedoAO);
    rel(m_capPackedMeta);
    m_capW = albedoW;
    m_capH = albedoH;

    m_capNormDepth  = gbuf[0];
    m_capSpecGloss  = gbuf[1];
    m_capAlbedoAO   = gbuf[2];
    m_capPackedMeta = gbuf[3];

    // V23.0 Snapshot ETS2 real CSM g_lightDiff (t10) via fast GPU-to-GPU CopyResource (~0.04ms).
    // Preserves exterior t10 across dry 1st-person cabin secondary compose so cabin-only lights never clobber exterior shadows!
    if (!preserveCBForDryCabin || !m_hasCapLightDiffThisFrame) {
        ID3D11ShaderResourceView* lightDiffSRV = nullptr;
        ctx->PSGetShaderResources(10, 1, &lightDiffSRV);
        if (lightDiffSRV) {
            ID3D11Resource* ldRes = nullptr;
            lightDiffSRV->GetResource(&ldRes);
            if (ldRes) {
                ID3D11Texture2D* ldTex = nullptr;
                if (SUCCEEDED(ldRes->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&ldTex)) && ldTex) {
                    D3D11_TEXTURE2D_DESC ltd{};
                    ldTex->GetDesc(&ltd);
                    if (ltd.SampleDesc.Count == 1 && ltd.Width == albedoW && ltd.Height == albedoH &&
                        EnsureLightDiffCopy(ltd.Width, ltd.Height, ltd.Format)) {
                        ctx->CopyResource(m_capLightDiffTex, ldTex);
                        m_hasCapLightDiffThisFrame = true;
                        if (!m_loggedLightDiffCap) {
                            m_loggedLightDiffCap = true;
                            Logger::Info("Stage3GI V23.0: Real ETS2 CSM g_lightDiff (t10 -> t15) snapshot ACTIVE (%ux%u, fmt=%d)!",
                                         ltd.Width, ltd.Height, (int)ltd.Format);
                        }
                    }
                    ldTex->Release();
                }
                ldRes->Release();
            }
            lightDiffSRV->Release();
        }
    }

    if (!isSunnyDryVariant) {
        ctx->PSGetShaderResources(1, 1, &m_capEnvCube);
        ID3D11Buffer* cb0 = nullptr;
        UINT firstConst = 0, numConsts = 4096;
        if (ID3D11DeviceContext1* ctx1 = GetCachedContext1(ctx)) {
            ctx1->PSGetConstantBuffers1(0, 1, &cb0, &firstConst, &numConsts);
        } else {
            ctx->PSGetConstantBuffers(0, 1, &cb0);
        }
        if (cb0) {
            D3D11_BUFFER_DESC desc{};
            cb0->GetDesc(&desc);
            const UINT minReq = (mode == ComposeMode::NonPlanarRain) ? 144u : 176u;
            const bool canSlice = m_supportsPartialCBCopy && (firstConst % 16u == 0u) &&
                                  ((uint64_t)firstConst * 16ULL + 256ULL <= desc.ByteWidth);
            bool copied = false;
            if (canSlice && EnsureCapturedCB(256u)) {
                D3D11_BOX box{ firstConst * 16u, 0, 0, firstConst * 16u + 256u, 1, 1 };
                ctx->CopySubresourceRegion(m_capturedComposeCB, 0, 0, 0, 0, cb0, 0, &box);
                m_capturedCBFirstConst = 0;
                m_capturedCBNumConsts  = 16;
                copied = true;
            } else if (desc.ByteWidth >= minReq && EnsureCapturedCB(desc.ByteWidth)) {
                ctx->CopyResource(m_capturedComposeCB, cb0);
                m_capturedCBFirstConst = firstConst;
                m_capturedCBNumConsts  = (numConsts >= 16) ? numConsts : 4096;
                copied = true;
            }
            if (copied) {
                m_hasCapturedCB = true;
                m_hasRainComposeCB = true;
                m_cbLayout = (mode == ComposeMode::NonPlanarRain) ? 2 : 0;
                if (!m_loggedCBInfo) {
                    m_loggedCBInfo = true;
                    Logger::Info("Stage3GI V22.4: Captured ETS2 compose CB0 (layout=%d, src=%uB -> mirror=%uB, FirstConst=%u)",
                                 m_cbLayout, desc.ByteWidth, m_capturedCBSize, firstConst);
                }
                if (!m_loggedRainDiag) {
                    m_loggedRainDiag = true;
                    Logger::Info("Stage3GI V22.4: Rainy Compose (%s, layout=%d) active — worldCam=%d!",
                                 (m_cbLayout == 2) ? "747b5579 Non-Planar" : "24f840f1 Planar",
                                 m_cbLayout, m_hasCapturedCamPosCB ? 1 : 0);
                }
            }
            cb0->Release();
        }
    }
    const bool canReuseCachedFog = (!m_hasCapturedCB && m_hasCachedFogCB && m_cachedFogCB &&
                                    m_cachedFogW == m_capW && m_cachedFogH == m_capH);
    const bool hasDepthOrCached  = (m_capNormDepth != nullptr) ||
                                   (m_cachedNormDepthSRV != nullptr && m_cachedNormDepthW == m_capW && m_cachedNormDepthH == m_capH);
    m_hasCapturedGBuffer = (hasDepthOrCached && m_capAlbedoAO != nullptr && m_capSpecGloss != nullptr &&
                            (m_hasCapturedCB || canReuseCachedFog));
}

void Stage3GI::CaptureFrustumAtMainFog(ID3D11DeviceContext* ctx) {
    if (!IsReady() || !ctx) return;

    ID3D11ShaderResourceView* fogDepthSRV = nullptr;
    ctx->PSGetShaderResources(12, 1, &fogDepthSRV);
    if (!fogDepthSRV) return;

    uint32_t texW = 0, texH = 0;
    ID3D11Resource* res = nullptr;
    fogDepthSRV->GetResource(&res);
    if (res) {
        ID3D11Texture2D* t2 = nullptr;
        if (SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t2)) && t2) {
            D3D11_TEXTURE2D_DESC td{};
            t2->GetDesc(&td);
            texW = td.Width; texH = td.Height;
            t2->Release();
        }
        res->Release();
    }

    if (texW < 640 || texH < 360) {
        fogDepthSRV->Release();
        return;
    }

    // V22.4 MIRROR-CLOBBER PROTECTION on Fog pass (99d7c8e7) even on frame 1!
    const uint64_t area     = (uint64_t)texW    * (uint64_t)texH;
    const uint64_t capArea  = (uint64_t)m_capW  * (uint64_t)m_capH;
    if ((capArea > 0 && area < capArea) ||
        (texW <= 1024u && texH <= 1024u && texW == texH && m_missFrames < 2u)) {
        fogDepthSRV->Release();
        return;
    }

    if (m_capNormDepth) m_capNormDepth->Release();
    m_capNormDepth = fogDepthSRV;
    m_capW = texW;
    m_capH = texH;
    // V25.5 Cache main g_normDepth SRV (t12) for seamless tunnel continuity when 99d7c8e7 is skipped
    if (m_cachedNormDepthSRV != fogDepthSRV) {
        if (m_cachedNormDepthSRV) m_cachedNormDepthSRV->Release();
        m_cachedNormDepthSRV = fogDepthSRV;
        if (m_cachedNormDepthSRV) m_cachedNormDepthSRV->AddRef();
    }
    m_cachedNormDepthW = texW;
    m_cachedNormDepthH = texH;

    // V22.4 Dual-CB 256B Slice Capture:
    //  - Normal sunny frame (!m_hasCapturedCB): capture 99d7c8e7 CB0 into b1 (m_capturedComposeCB, cbLayout=1).
    //  - Rainy frame (24f840f1 layout=0 OR 747b5579 layout=2 in b1): ALSO capture 99d7c8e7 CB0 into b2 (m_capturedWorldCB)
    //    so we have BOTH live rainLevel (b1) AND live sunDir/worldUp (b2) simultaneously!
    ID3D11Buffer* cb0 = nullptr;
    UINT firstConst = 0, numConsts = 4096;
    if (ID3D11DeviceContext1* ctx1 = GetCachedContext1(ctx)) {
        ctx1->PSGetConstantBuffers1(0, 1, &cb0, &firstConst, &numConsts);
    } else {
        ctx->PSGetConstantBuffers(0, 1, &cb0);
    }
    if (cb0) {
        D3D11_BUFFER_DESC desc{};
        cb0->GetDesc(&desc);
        const bool canSlice = m_supportsPartialCBCopy && (firstConst % 16u == 0u) &&
                              ((uint64_t)firstConst * 16ULL + 256ULL <= desc.ByteWidth);
        if (!m_hasCapturedCB) {
            bool copied = false;
            if (canSlice && EnsureCapturedCB(256u)) {
                D3D11_BOX box{ firstConst * 16u, 0, 0, firstConst * 16u + 256u, 1, 1 };
                ctx->CopySubresourceRegion(m_capturedComposeCB, 0, 0, 0, 0, cb0, 0, &box);
                m_capturedCBFirstConst = 0;
                m_capturedCBNumConsts  = 16;
                copied = true;
            } else if (desc.ByteWidth >= 160 && EnsureCapturedCB(desc.ByteWidth)) {
                ctx->CopyResource(m_capturedComposeCB, cb0);
                m_capturedCBFirstConst = firstConst;
                m_capturedCBNumConsts  = (numConsts >= 16) ? numConsts : 4096;
                copied = true;
            }
            if (copied) {
                m_hasCapturedCB = true;
                m_hasRainComposeCB = false;
                m_cbLayout = 1;
                if (!m_loggedCBInfo) {
                    m_loggedCBInfo = true;
                    Logger::Info("Stage3GI V22.4: Captured ETS2 fog CB0 (src=%uB -> mirror=%uB, FirstConst=%u)",
                                 desc.ByteWidth, m_capturedCBSize, firstConst);
                }
            }
        } else if (m_cbLayout != 1) {
            bool copied = false;
            if (canSlice && EnsureCapturedWorldCB(256u)) {
                D3D11_BOX box{ firstConst * 16u, 0, 0, firstConst * 16u + 256u, 1, 1 };
                ctx->CopySubresourceRegion(m_capturedWorldCB, 0, 0, 0, 0, cb0, 0, &box);
                m_worldCBFirstConst = 0;
                m_worldCBNumConsts  = 16;
                copied = true;
            } else if (desc.ByteWidth >= 160 && EnsureCapturedWorldCB(desc.ByteWidth)) {
                ctx->CopyResource(m_capturedWorldCB, cb0);
                m_worldCBFirstConst = firstConst;
                m_worldCBNumConsts  = (numConsts >= 16) ? numConsts : 4096;
                copied = true;
            }
            if (copied) {
                m_hasCapturedWorldCB     = true;
                m_worldCapturedThisFrame = true;
                if (!m_loggedWorldCBInfo) {
                    m_loggedWorldCBInfo = true;
                    Logger::Info("Stage3GI V22.4: Dual-CB active! Captured secondary Fog/Sun CB0 (src=%uB -> mirror=%uB, FirstConst=%u)!",
                                 desc.ByteWidth, m_worldCBSize, firstConst);
                }
            }
        }
        // V25.4 Always maintain a clean persistent copy of 99d7c8e7 (MainFog) frustum/sun CB0 so Stage-3 stays
        // 100% active when ETS2's tunnel volumes skip MainFog (eliminates harsh tunnel entry/exit brightness jump!)
        if (canSlice && EnsureCachedFogCB(256u)) {
            D3D11_BOX box{ firstConst * 16u, 0, 0, firstConst * 16u + 256u, 1, 1 };
            ctx->CopySubresourceRegion(m_cachedFogCB, 0, 0, 0, 0, cb0, 0, &box);
            m_cachedFogFirstConst = 0;
            m_cachedFogNumConsts  = 16;
            m_cachedFogW          = texW;
            m_cachedFogH          = texH;
            m_hasCachedFogCB      = true;
        } else if (desc.ByteWidth >= 160 && EnsureCachedFogCB(desc.ByteWidth)) {
            ctx->CopyResource(m_cachedFogCB, cb0);
            m_cachedFogFirstConst = firstConst;
            m_cachedFogNumConsts  = (numConsts >= 16) ? numConsts : 4096;
            m_cachedFogW          = texW;
            m_cachedFogH          = texH;
            m_hasCachedFogCB      = true;
        }
        cb0->Release();
    }

    const bool canReuseCachedFog = (!m_hasCapturedCB && m_hasCachedFogCB && m_cachedFogCB &&
                                    m_cachedFogW == m_capW && m_cachedFogH == m_capH);
    const bool hasDepthOrCached  = (m_capNormDepth != nullptr) ||
                                   (m_cachedNormDepthSRV != nullptr && m_cachedNormDepthW == m_capW && m_cachedNormDepthH == m_capH);
    m_hasCapturedGBuffer = (hasDepthOrCached && m_capAlbedoAO != nullptr && m_capSpecGloss != nullptr &&
                            (m_hasCapturedCB || canReuseCachedFog));
}

ID3D11ShaderResourceView* Stage3GI::ExecuteBeforeTonemap(ID3D11DeviceContext* ctx,
                                                         ID3D11ShaderResourceView* origHdrSRV,
                                                         const LightingConfig& cfg,
                                                         uint32_t frameIndex,
                                                         DxrEngine* /*dxr*/,
                                                         uint32_t displayW,
                                                         uint32_t displayH) {
    if (!IsReady() || !ctx || !origHdrSRV || !cfg.enabled || !cfg.enableStage3GI) {
        if (!cfg.enabled || !cfg.enableStage3GI) {
            m_liveRainLevel = 0.0f;
            m_liveHasSun = false;
        }
        return nullptr;
    }
    // V25.5 Tunnel Continuity Fix: 6c5eb047 (Dry Compose) binds t13..t15 (spec/albedo/meta) & t10 (lightDiff),
    // but NOT t12 (normDepth), which normally comes from 99d7c8e7 (MainFog). Inside tunnel volumes ETS2 skips
    // 99d7c8e7 -> m_capNormDepth was nullptr AND m_hasCapturedCB was false! Recover live t12 directly from
    // def.tonemap (which ALWAYS binds g_normDepth at t12!) or our resolution-matched cached SRV, and reuse m_cachedFogCB!
    if (!m_ranThisFrame && !m_capNormDepth && m_capAlbedoAO && m_capSpecGloss && m_capW >= 640 && m_capH >= 360) {
        ID3D11ShaderResourceView* liveT12 = nullptr;
        ctx->PSGetShaderResources(12, 1, &liveT12);
        if (liveT12) {
            ID3D11Resource* r12 = nullptr;
            liveT12->GetResource(&r12);
            bool sizeMatch = false;
            if (r12) {
                ID3D11Texture2D* t12 = nullptr;
                if (SUCCEEDED(r12->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t12)) && t12) {
                    D3D11_TEXTURE2D_DESC d12{};
                    t12->GetDesc(&d12);
                    sizeMatch = (d12.Width == m_capW && d12.Height == m_capH && d12.SampleDesc.Count <= 1);
                    t12->Release();
                }
                r12->Release();
            }
            if (sizeMatch) {
                m_capNormDepth = liveT12; // takes ownership of PSGetShaderResources AddRef
            } else {
                liveT12->Release();
            }
        }
        if (!m_capNormDepth && m_cachedNormDepthSRV && m_cachedNormDepthW == m_capW && m_cachedNormDepthH == m_capH) {
            m_capNormDepth = m_cachedNormDepthSRV;
            m_capNormDepth->AddRef();
        }
    }
    bool usingCachedTunnelFogCB = false;
    if (!m_ranThisFrame && !m_hasCapturedCB && m_capNormDepth && m_capAlbedoAO && m_capSpecGloss &&
        m_hasCachedFogCB && m_cachedFogCB && m_cachedFogW == m_capW && m_cachedFogH == m_capH) {
        m_cbLayout = 1;
        m_hasCapturedCB = true;
        m_hasCapturedGBuffer = true;
        usingCachedTunnelFogCB = true;
        if (!m_loggedTunnelFallback) {
            m_loggedTunnelFallback = true;
            Logger::Info("Stage3GI V25.5: Seamless tunnel continuity ACTIVE (recovered live t12 normDepth + cached 99d7c8e7 CB0 at %ux%u — zero tunnel pop!)",
                         m_capW, m_capH);
        }
    }
    if (!m_hasCapturedGBuffer || m_ranThisFrame) {
        if (!m_ranThisFrame && !m_hasCapturedGBuffer && m_skipLogCount < 6u) {
            ID3D11Resource* r0 = nullptr;
            origHdrSRV->GetResource(&r0);
            if (r0) {
                ID3D11Texture2D* t0 = nullptr;
                if (SUCCEEDED(r0->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t0)) && t0) {
                    D3D11_TEXTURE2D_DESC td0{};
                    t0->GetDesc(&td0);
                    if (td0.Width >= 1024 && td0.Height >= 576) {
                        m_skipLogCount++;
                        Logger::Warn("Stage3GI V25.5 skip tonemap (%ux%u): hasGBuf=%d hasCB=%d nd=%d alb=%d spec=%d fogC=%d cap=%ux%u",
                                     td0.Width, td0.Height, m_hasCapturedGBuffer ? 1 : 0, m_hasCapturedCB ? 1 : 0,
                                     m_capNormDepth ? 1 : 0, m_capAlbedoAO ? 1 : 0, m_capSpecGloss ? 1 : 0,
                                     m_hasCachedFogCB ? 1 : 0, m_capW, m_capH);
                    }
                    t0->Release();
                }
                r0->Release();
            }
        }
        return nullptr;
    }

    ID3D11Resource* res = nullptr;
    origHdrSRV->GetResource(&res);
    if (!res) return nullptr;
    ID3D11Texture2D* tex2 = nullptr;
    HRESULT hr = res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&tex2);
    res->Release();
    if (FAILED(hr) || !tex2) return nullptr;
    D3D11_TEXTURE2D_DESC td{};
    tex2->GetDesc(&td);
    tex2->Release();

    if (td.SampleDesc.Count > 1 || td.Width < 640 || td.Height < 360 ||
        td.Width != m_capW || td.Height != m_capH) {
        if (m_skipLogCount < 6u) {
            m_skipLogCount++;
            Logger::Warn("Stage3GI V19.3 skip tonemap size/MSAA mismatch: orig=%ux%u (msaa=%u) vs cap=%ux%u fmt=%d",
                         td.Width, td.Height, td.SampleDesc.Count, m_capW, m_capH, (int)td.Format);
        }
        return nullptr;
    }
    if (!EnsureTargets(td.Width, td.Height, cfg.s3PerfTier, displayW, displayH)) return nullptr;

    // Auto-invalidate temporal history if ETS2 paused/went to map UI or skipped > 4 frames!
    if (m_hasHistory && (frameIndex <= m_lastExecFrame || (frameIndex - m_lastExecFrame) > 4u)) {
        m_hasHistory = false;
        m_hasGIHistory = false;
        m_hasReflHistory = false;
    }

    const uint32_t curIdx     = m_histIndex;
    const uint32_t prevIdx    = m_histIndex ^ 1u;
    const bool     hasHist    = m_hasHistory;
    const bool     hasGIHist  = hasHist && m_hasGIHistory;
    const bool     hasReflHist = hasHist && m_hasReflHistory;

    MidFrameStateGuard guard(ctx, GetCachedContext1(ctx));

    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(m_vsFullscreen, nullptr, 0);
    ctx->GSSetShader(nullptr, nullptr, 0);
    ctx->HSSetShader(nullptr, nullptr, 0);
    ctx->DSSetShader(nullptr, nullptr, 0);
    ctx->CSSetShader(nullptr, nullptr, 0);
    ctx->RSSetState(m_rsNoCull);
    ctx->RSSetScissorRects(0, nullptr);
    ctx->OMSetDepthStencilState(m_dsDisable, 0);
    ctx->OMSetBlendState(m_bsOpaque, nullptr, 0xFFFFFFFF);

    ID3D11SamplerState* samps[2] = { m_linClamp, m_ptClamp };
    ctx->PSSetSamplers(0, 2, samps);
    const bool useRoadViewInB2 = (m_cbLayout == 1) && m_roadViewCapturedThisFrame && (m_capturedRoadViewCB != nullptr);
    ID3D11Buffer* mainCB = usingCachedTunnelFogCB ? m_cachedFogCB : m_capturedComposeCB;
    UINT mainCBFirst     = usingCachedTunnelFogCB ? m_cachedFogFirstConst : m_capturedCBFirstConst;
    UINT mainCBNum       = usingCachedTunnelFogCB ? m_cachedFogNumConsts  : m_capturedCBNumConsts;
    ID3D11Buffer* cbs[4] = {
        m_stage3CB,
        mainCB,
        m_worldCapturedThisFrame && m_capturedWorldCB ? m_capturedWorldCB :
            (useRoadViewInB2 ? m_capturedRoadViewCB : m_dummyWorldCB),
        (m_hasCapturedCamPosCB && m_capturedCamPosCB) ? m_capturedCamPosCB : m_dummyCamPosCB
    };
    if (guard.ctx1) {
        UINT firstArr[4] = {
            0u,
            AlignCBFirst16(mainCBFirst),
            m_worldCapturedThisFrame ? AlignCBFirst16(m_worldCBFirstConst) : (useRoadViewInB2 ? AlignCBFirst16(m_roadViewCBFirstConst) : 0u),
            (m_hasCapturedCamPosCB && m_capturedCamPosCB) ? AlignCBFirst16(m_camPosCBFirstConst) : 0u
        };
        UINT numArr[4]   = {
            16u,
            AlignCBConsts16(mainCBNum),
            m_worldCapturedThisFrame ? AlignCBConsts16(m_worldCBNumConsts) :
                (useRoadViewInB2 ? AlignCBConsts16(m_roadViewCBNumConsts) : 16u),
            (m_hasCapturedCamPosCB && m_capturedCamPosCB) ? AlignCBConsts16(m_camPosCBNumConsts) : 16u
        };
        guard.ctx1->PSSetConstantBuffers1(0, 4, cbs, firstArr, numArr);
    } else {
        ctx->PSSetConstantBuffers(0, 4, cbs);
    }

    Stage3CBData cb{};
    cb.fullSize[0] = (float)m_fullW;
    cb.fullSize[1] = (float)m_fullH;
    cb.fullSize[2] = 1.0f / (float)m_fullW;
    cb.fullSize[3] = 1.0f / (float)m_fullH;
    cb.halfSize[0] = (float)m_halfW;
    cb.halfSize[1] = (float)m_halfH;
    cb.halfSize[2] = 1.0f / (float)m_halfW;
    cb.halfSize[3] = 1.0f / (float)m_halfH;
    cb.giParams[0] = cfg.s3SSGIIntensity;
    cb.giParams[1] = cfg.s3SSGIOcclusion;
    cb.giParams[2] = cfg.s3SSGIRadius;
    cb.giParams[3] = cfg.s3SSRIntensity;
    cb.atmoParams[0] = cfg.s3SSRRoadGloss;
    cb.atmoParams[1] = cfg.s3SkyVividness;
    cb.atmoParams[2] = (float)cfg.s3DebugView;
    cb.atmoParams[3] = (float)m_cbLayout;
    cb.splitParams[0] = cfg.splitScreenCompare ? cfg.splitPosition : 0.0f;
    cb.splitParams[1] = (float)frameIndex;
    cb.splitParams[2] = cfg.s2Clearcoat;
    cb.splitParams[3] = cfg.s2SkyIBLStrength;
    cb.cabinParams[0] = cfg.s3CabinLight;
    cb.cabinParams[1] = cfg.s3GodRays;
    cb.cabinParams[2] = cfg.s3Auto24h ? 1.0f : 0.0f;
    cb.cabinParams[3] = cfg.s3NightBounce;
    cb.v8Params[0]    = cfg.s3ContactShadows;
    cb.v8Params[1]    = cfg.s3OpticalGlare;
    cb.v8Params[2]    = (float)cfg.s3AtmoMood;
    cb.v8Params[3]    = 2.0f; // Signal V14 Pure DX11 ReSTIR SSPT + SVGF Mode!
    cb.svgfParams[0]  = std::max(0.0f, std::min(0.94f, cfg.s3SVGFTemporal));
    cb.svgfParams[1]  = std::max(0.0f, std::min(1.35f, cfg.s3MultiBounce));
    cb.svgfParams[2]  = 1.0f;
    cb.svgfParams[3]  = hasHist ? 1.0f : 0.0f;
    cb.cloudParams[0] = std::max(0.0f, std::min(1.60f, cfg.s3VolumetricClouds));
    cb.cloudParams[1] = std::max(0.0f, std::min(1.60f, cfg.s3CloudShadows));
    cb.cloudParams[2] = std::max(0.15f, std::min(0.85f, cfg.s3CloudCoverage));
    cb.cloudParams[3] = (float)(GetTickCount64() - m_initTickMs) * 0.001f;
    // Decide active passes up-front so CB flags, Albedo downsample, Hi-Z & safe dummies are 100% exact!
    // V25.0 Smart Weather/Night Pass Culling: skip 22-step direct-sun soft shadows & sun shafts in pouring rain or deep night!
    const bool hasSunCap      = (m_cbLayout == 1) || m_worldCapturedThisFrame;
    const bool sunShadowValid = (m_diagFrameCounter < 4u) || (m_liveDaylight > 0.03f && m_liveRainLevel < 0.80f);
    const bool runSoftShadows = (cfg.s3ContactShadows > 0.005f || cfg.s3DistanceShadows > 0.005f) && hasSunCap &&
                                (sunShadowValid || cfg.s3DebugView == 4);
    const bool runSSR         = (cfg.s3SSRIntensity > 0.005f) || (cfg.s3DebugView == 2);
    const bool runGI          = (cfg.s3SSGIIntensity > 0.005f || cfg.s3SSGIOcclusion > 0.005f ||
                                 runSoftShadows || cfg.s3DebugView != 0);
    const bool needHalfAlbedo = runGI && (cfg.s3MultiBounce > 0.005f);
    const bool skipUE5Night   = (m_diagFrameCounter >= 4u && !m_liveHasSun && m_liveAvgLum < 0.025f && cfg.s3DebugView != 9);
    const bool useUE5Atmo     = cfg.s3UseUE5Atmo && m_ue5ShadersOK && !skipUE5Night && EnsureUE5StaticLUTs(ctx);
    const bool useVBGI        = runGI && cfg.s3UseVBGI && m_vbgiShadersOK && (m_ssgiRaw.uav != nullptr) && (m_bentNormal.uav != nullptr);
    const bool needHiZ        = runSoftShadows || runSSR || (runGI && !useVBGI);
    const float sunFwdMin     = (m_activePerfTier >= 1) ? -0.22f : -0.35f;
    const bool runGodRays     = (cfg.s3GodRays > 0.005f) && hasSunCap &&
                                ((m_activePerfTier < 2 && (m_diagFrameCounter < 4 || (m_liveHasSun && m_liveDaylight > 0.05f && m_liveRainLevel < 0.65f && m_liveSunForward > sunFwdMin))) ||
                                 cfg.s3DebugView == 5);
    cb.cabinParams[1] = runGodRays ? cfg.s3GodRays : 0.0f;
    cb.worldFlags[0]  = m_worldCapturedThisFrame ? 1.0f : 0.0f;
    cb.worldFlags[1]  = useUE5Atmo ? 1.0f : 0.0f;
    cb.worldFlags[2]  = useVBGI    ? 1.0f : 0.0f;
    cb.worldFlags[3]  = m_camPosCapturedThisFrame ? 1.0f : 0.0f;
    cb.v20Params[0]   = std::max(0.0f, std::min(1.50f, cfg.s3DistanceShadows));
    cb.v20Params[1]   = useRoadViewInB2 ? 1.0f : 0.0f;
    cb.v20Params[2]   = (m_externalJitterActive || m_ranPreAAPrevFrame) ? 1.0f : 0.0f;
    cb.v20Params[3]   = m_camPosCapturedThisFrame ? 1.0f : 0.0f;
    cb.jitterParams[0] = m_curJitX;
    cb.jitterParams[1] = m_curJitY;
    cb.jitterParams[2] = m_prevJitX;
    cb.jitterParams[3] = m_prevJitY;
    const bool useRealLightDiff = m_hasCapLightDiffThisFrame && (m_capLightDiffSRV != nullptr) &&
                                  (m_capLightDiffW == m_capW) && (m_capLightDiffH == m_capH);
    const bool usePbrIBL        = cfg.s3UsePbrIBL && EnsurePbrIblResources(ctx);
    // V24.0 Dual-State Accumulated Road Moisture (fast wet-up ~8s when raining, realistic slow drying ~45s after rain stops!)
    {
        const uint64_t nowMs = GetTickCount64();
        float dtSec = (m_lastWetTickMs > 0 && nowMs >= m_lastWetTickMs)
                    ? std::min(0.25f, (float)(nowMs - m_lastWetTickMs) * 0.001f)
                    : 0.016f;
        m_lastWetTickMs = nowMs;
        if (m_liveRainLevel > m_liveWetDeposit) {
            m_liveWetDeposit = std::min(m_liveRainLevel, m_liveWetDeposit + dtSec / 8.0f);
        } else {
            m_liveWetDeposit = std::max(m_liveRainLevel, m_liveWetDeposit - dtSec / 45.0f);
        }
        // Smooth live daylight factor (0=night .. 1=day) for independent NightExp tonemap control!
        auto smooth01 = [](float e0, float e1, float x) {
            float t = std::max(0.0f, std::min(1.0f, (x - e0) / (e1 - e0)));
            return t * t * (3.0f - 2.0f * t);
        };
        float lumDay = smooth01(0.025f, 0.24f, m_liveAvgLum);
        float sunDay = m_liveHasSun ? smooth01(-4.0f, 8.0f, m_liveSunElevDeg) : 0.0f;
        float targetDay = std::max(lumDay, sunDay * 0.90f * smooth01(0.003f, 0.015f, m_liveAvgLum));
        m_liveDaylight = m_liveDaylight + (targetDay - m_liveDaylight) * std::min(1.0f, dtSec * 3.0f);
    }
    cb.v23Params[0] = useRealLightDiff ? 1.0f : 0.0f;
    cb.v23Params[1] = 1.0f; // V23 unified wet-road physical chain active
    cb.v23Params[2] = 0.0f; // Reserved (s2BlackPoint lives in def.tonemap ol_p5.w)
    cb.v23Params[3] = std::max(0.0f, std::min(1.50f, cfg.s3WetPuddleSSR));
    cb.v24Params[0] = usePbrIBL ? 1.0f : 0.0f;
    cb.v24Params[1] = std::max(0.50f, std::min(2.20f, cfg.s3CabinExposure));
    cb.v24Params[2] = std::max(0.0f, std::min(1.0f, m_liveWetDeposit));
    cb.v24Params[3] = std::max(0.0f, std::min(1.0f, m_liveSunFraction));
    cb.v26Params[0] = (float)std::max(0, std::min(4, cfg.s2ColorProfile));
    cb.v26Params[1] = std::max(0.0f, std::min(1.60f, cfg.s2WetRoadDarken));
    cb.v26Params[2] = std::max(0.0f, std::min(1.0f, cfg.s2Clarity));
    cb.v26Params[3] = std::max(0.20f, std::min(1.20f, cfg.s3FogClear));

    // V22.5: Cache m_stage3CB uploads so consecutive passes with identical passSize/step/histFlag skip Map/Unmap!
    uint32_t lastCBSrcW = 0xFFFFFFFFu, lastCBSrcH = 0xFFFFFFFFu;
    float    lastCBStep = -999.0f, lastCBHist = -999.0f;
    auto uploadCB = [&](uint32_t srcW, uint32_t srcH, float stepParam = 1.0f, float histFlag = -1.0f) {
        const float effHist = (histFlag >= 0.0f) ? histFlag : (hasHist ? 1.0f : 0.0f);
        if (srcW == lastCBSrcW && srcH == lastCBSrcH && stepParam == lastCBStep && effHist == lastCBHist) {
            return;
        }
        lastCBSrcW = srcW; lastCBSrcH = srcH; lastCBStep = stepParam; lastCBHist = effHist;
        cb.passSize[0]   = (float)srcW;
        cb.passSize[1]   = (float)srcH;
        cb.passSize[2]   = 1.0f / (float)std::max(1u, srcW);
        cb.passSize[3]   = 1.0f / (float)std::max(1u, srcH);
        cb.svgfParams[2] = stepParam;
        cb.svgfParams[3] = effHist;
        D3D11_MAPPED_SUBRESOURCE ms{};
        if (SUCCEEDED(ctx->Map(m_stage3CB, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            std::memcpy(ms.pData, &cb, sizeof(cb));
            ctx->Unmap(m_stage3CB, 0);
        }
    };

    auto setVP = [&](uint32_t w, uint32_t h) {
        D3D11_VIEWPORT vp{ 0.0f, 0.0f, (float)w, (float)h, 0.0f, 1.0f };
        ctx->RSSetViewports(1, &vp);
    };

    ID3D11ShaderResourceView* nullSRVs[20] = {};
    ID3D11UnorderedAccessView* nullUAVs[2] = {};
    auto unbind = [&]() {
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        ctx->PSSetShaderResources(0, 20, nullSRVs);
    };
    auto unbindCS = [&]() {
        ctx->CSSetUnorderedAccessViews(0, 2, nullUAVs, nullptr);
        ctx->CSSetShaderResources(0, 8, nullSRVs);
    };

    // Prefer fresh t12 bound directly at def.tonemap (includes any late cabin interior depth/normals!)
    ID3D11ShaderResourceView* activeNormDepth = m_capNormDepth;
    if (guard.srvs[12]) {
        ID3D11Resource* nr = nullptr;
        guard.srvs[12]->GetResource(&nr);
        if (nr) {
            ID3D11Texture2D* nt = nullptr;
            if (SUCCEEDED(nr->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&nt)) && nt) {
                D3D11_TEXTURE2D_DESC ntd{};
                nt->GetDesc(&ntd);
                if (ntd.Width == m_fullW && ntd.Height == m_fullH && ntd.SampleDesc.Count == 1) {
                    activeNormDepth = guard.srvs[12];
                    if (activeNormDepth != m_capNormDepth) {
                        activeNormDepth->AddRef();
                        if (m_capNormDepth) m_capNormDepth->Release();
                        m_capNormDepth = activeNormDepth;
                    }
                }
                nt->Release();
            }
            nr->Release();
        }
    }

    ID3D11ShaderResourceView* safeEnv    = m_capEnvCube    ? m_capEnvCube    : m_dummyCubeSRV;
    ID3D11ShaderResourceView* safePacked = m_capPackedMeta ? m_capPackedMeta : m_dummyUintSRV;

    // -------------------------------------------------------------------------
    // PASS 0: 8x1 Exterior-Only Camera-Invariant Scene Luminance & Metadata -> m_histMeta[curIdx]
    // -------------------------------------------------------------------------
    {
        if (m_diagStaging && m_diagCopyPending) {
            D3D11_MAPPED_SUBRESOURCE dm{};
            if (SUCCEEDED(ctx->Map(m_diagStaging, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &dm))) {
                const float* p = (const float*)dm.pData;
                m_liveAvgLum     = p[0];
                m_liveHasSun     = (p[14] > 0.5f);
                float clampedElev = std::max(-1.0f, std::min(1.0f, p[7]));
                m_liveSunElevDeg = std::asinf(clampedElev) * 57.29578f;
                m_liveSunForward = -p[3];
                m_liveCabinRatio = p[28];
                m_liveFrustumOK  = (p[29] > 0.5f);
                m_liveRainLevel  = p[30];
                m_liveSunFraction = std::max(0.0f, std::min(1.0f, p[43]));
                int curMode = (m_liveFrustumOK ? 1 : 0) | ((m_liveHasSun ? 1 : 0) << 1) |
                              ((m_liveRainLevel > 0.02f ? 1 : 0) << 2) | ((m_liveCabinRatio > 0.25f ? 1 : 0) << 3);
                if (!m_loggedSunDiag || (curMode != m_lastLoggedMode && m_diagLogCount < 32)) {
                    m_loggedSunDiag = true;
                    m_lastLoggedMode = curMode;
                    m_diagLogCount++;
                    Logger::Info("Stage3GI V24.1 Telemetry: frustumOK=%d avgLum=%.3f hasSun=%d sunFrac=%.2f rain=%.2f wetDep=%.2f day=%.2f cabin=%.0f%% cbLayout=%.0f dualCB=%.0f elev=%.1fdeg",
                                 (int)m_liveFrustumOK, p[0], (int)m_liveHasSun, m_liveSunFraction, m_liveRainLevel, m_liveWetDeposit, m_liveDaylight, m_liveCabinRatio * 100.0f,
                                 p[15], p[31], m_liveSunElevDeg);
                }
                ctx->Unmap(m_diagStaging, 0);
                m_diagCopyPending = false;
            }
        }

        setVP(15, 1);
        uploadCB(m_fullW, m_fullH, 0.0f);
        ctx->OMSetRenderTargets(1, &m_histMeta[curIdx].rtv, nullptr);
        ctx->PSSetShader(m_psComputeAvgLum, nullptr, 0);
        ID3D11ShaderResourceView* avgSRVs[8] = {
            origHdrSRV, nullptr, nullptr, nullptr, nullptr, activeNormDepth, nullptr,
            m_capAlbedoAO ? m_capAlbedoAO : m_dummyAlphaOneSRV
        };
        ctx->PSSetShaderResources(0, 8, avgSRVs);
        // V22.6/V23.1: Bind prev 15x1 metadata at t13 + real CSM g_lightDiff at t15 for live overcast sunFraction detection!
        ID3D11ShaderResourceView* prevMetaSRV = hasHist ? m_histMeta[prevIdx].srv : m_dummySRV;
        ID3D11ShaderResourceView* pass0LD     = useRealLightDiff ? m_capLightDiffSRV : m_dummySRV;
        ctx->PSSetShaderResources(13, 1, &prevMetaSRV);
        ctx->PSSetShaderResources(15, 1, &pass0LD);
        ctx->Draw(3, 0);
        unbind();

        m_diagFrameCounter++;
        if (m_diagStaging && !m_diagCopyPending && (m_diagFrameCounter == 1 || (m_diagFrameCounter % 6) == 0)) {
            ctx->CopyResource(m_diagStaging, m_histMeta[curIdx].tex);
            m_diagCopyPending = true;
        }
    }

    // -------------------------------------------------------------------------
    // PASS 1A: 3-Level Normalized Karis-Prefiltered Linear HDR Radiance Pyramid
    // -------------------------------------------------------------------------
    ctx->PSSetShader(m_psDownsampleHDR, nullptr, 0);
    setVP(m_halfHDR[0].w, m_halfHDR[0].h);
    uploadCB(m_fullW, m_fullH, 0.0f);
    ctx->OMSetRenderTargets(1, &m_halfHDR[0].rtv, nullptr);
    ctx->PSSetShaderResources(0, 1, &origHdrSRV);
    ctx->PSSetShaderResources(9, 1, &m_histMeta[curIdx].srv);
    ctx->Draw(3, 0);
    unbind();

    setVP(m_halfHDR[1].w, m_halfHDR[1].h);
    uploadCB(m_halfHDR[0].w, m_halfHDR[0].h, 1.0f);
    ctx->OMSetRenderTargets(1, &m_halfHDR[1].rtv, nullptr);
    ctx->PSSetShaderResources(0, 1, &m_halfHDR[0].srv);
    ctx->Draw(3, 0);
    unbind();

    setVP(m_halfHDR[2].w, m_halfHDR[2].h);
    uploadCB(m_halfHDR[1].w, m_halfHDR[1].h, 1.0f);
    ctx->OMSetRenderTargets(1, &m_halfHDR[2].rtv, nullptr);
    ctx->PSSetShaderResources(0, 1, &m_halfHDR[1].srv);
    ctx->Draw(3, 0);
    unbind();

    // -------------------------------------------------------------------------
    // PASS 1B & 1C: Half-Res Depth/Norm (-> m_histDepthNorm[curIdx]) + Optional Albedo/AO (R8G8B8A8_UNORM)
    // -------------------------------------------------------------------------
    setVP(m_halfW, m_halfH);
    uploadCB(m_halfW, m_halfH);
    ctx->OMSetRenderTargets(1, &m_histDepthNorm[curIdx].rtv, nullptr);
    ctx->PSSetShader(m_psDownsampleDepthNorm, nullptr, 0);
    ctx->PSSetShaderResources(5, 1, &activeNormDepth);
    ctx->Draw(3, 0);
    unbind();

    if (needHalfAlbedo) {
        ctx->OMSetRenderTargets(1, &m_halfAlbedoAO.rtv, nullptr);
        ctx->PSSetShader(m_psDownsampleAlbSpec, nullptr, 0);
        ctx->PSSetShaderResources(7, 1, &m_capAlbedoAO);
        ctx->Draw(3, 0);
        unbind();
    }

    // -------------------------------------------------------------------------
    // PASS 1D: 2-Level Conservative Min-Distance Hi-Z Depth Pyramid (skipped when VBGI runs without shadows/SSR!)
    // -------------------------------------------------------------------------
    if (needHiZ) {
        ctx->PSSetShader(m_psBuildHiZ, nullptr, 0);
        setVP(m_hiZDepth[0].w, m_hiZDepth[0].h);
        uploadCB(m_halfW, m_halfH, 0.0f); // 0.0 = extract pos dist from DepthNorm
        ctx->OMSetRenderTargets(1, &m_hiZDepth[0].rtv, nullptr);
        ctx->PSSetShaderResources(0, 1, &m_histDepthNorm[curIdx].srv);
        ctx->Draw(3, 0);
        unbind();

        setVP(m_hiZDepth[1].w, m_hiZDepth[1].h);
        uploadCB(m_hiZDepth[0].w, m_hiZDepth[0].h, 1.0f); // 1.0 = min of R32_FLOAT
        ctx->OMSetRenderTargets(1, &m_hiZDepth[1].rtv, nullptr);
        ctx->PSSetShaderResources(0, 1, &m_hiZDepth[0].srv);
        ctx->Draw(3, 0);
        unbind();
    }

    // -------------------------------------------------------------------------
    // PASS 2: V20.0 Dual-Scale Contact (10-Step) + Hi-Z Distance Screen Space Shadows (12-Step out to 360m!)
    // -------------------------------------------------------------------------
    if (runSoftShadows) {
        setVP(m_halfW, m_halfH);
        uploadCB(m_halfW, m_halfH);
        ctx->OMSetRenderTargets(1, &m_contactShadow.rtv, nullptr);
        ctx->PSSetShader(m_psSoftShadows, nullptr, 0);
        ctx->PSSetShaderResources(1, 1, &m_histDepthNorm[curIdx].srv);
        ctx->PSSetShaderResources(9, 1, &m_histMeta[curIdx].srv);
        ctx->PSSetShaderResources(13, 1, &m_hiZDepth[0].srv);
        ctx->PSSetShaderResources(14, 1, &m_hiZDepth[1].srv);
        ctx->Draw(3, 0);
        unbind();
    }

    // -------------------------------------------------------------------------
    // PASS 2.5 (V19/V25.2): UE5 Hillaire 2020 Physical Sky-View (192x108) & 3D Volume Aerial Perspective (32^3)
    // V25.2 Fix: Always force-refresh when !m_ue5LiveValid (e.g., night->dawn wake, F9 reload, menu toggle, weather snap!)
    // -------------------------------------------------------------------------
    if (!useUE5Atmo) {
        m_ue5LiveValid = false;
    } else if (m_ue5AtmoCB && (!m_ue5LiveValid || m_activePerfTier <= 0 || m_diagFrameCounter <= 3u || (frameIndex & 1u) == 0u)) {
        UE5AtmoCBData acb{};
        acb.camParams[0] = (float)m_fullW;
        acb.camParams[1] = (float)m_fullH;
        acb.camParams[2] = cfg.s3FogClear;
        acb.camParams[3] = cfg.s3SunScatter;
        acb.flags[3]     = 0.08f; // 80m baseline altitude (km)
        D3D11_MAPPED_SUBRESOURCE ams{};
        if (SUCCEEDED(ctx->Map(m_ue5AtmoCB, 0, D3D11_MAP_WRITE_DISCARD, 0, &ams))) {
            std::memcpy(ams.pData, &acb, sizeof(acb));
            ctx->Unmap(m_ue5AtmoCB, 0);
        }

        ctx->CSSetSamplers(0, 2, samps);
        ID3D11Buffer* csCBs[2] = { m_ue5AtmoCB, m_capturedComposeCB };
        if (guard.ctx1) {
            UINT fArr[2] = { 0u, AlignCBFirst16(m_capturedCBFirstConst) };
            UINT nArr[2] = { 16u, AlignCBConsts16(m_capturedCBNumConsts) };
            guard.ctx1->CSSetConstantBuffers1(0, 2, csCBs, fArr, nArr);
        } else {
            ctx->CSSetConstantBuffers(0, 2, csCBs);
        }
        ID3D11ShaderResourceView* atmoSRVs[3] = { m_ue5Transmittance.srv, m_ue5MultiScatter.srv, m_histMeta[curIdx].srv };
        ctx->CSSetShaderResources(0, 3, atmoSRVs);

        // Live 192x108 Sky-View LUT
        ctx->CSSetShader(m_csUE5SkyView, nullptr, 0);
        ctx->CSSetUnorderedAccessViews(0, 1, &m_ue5SkyView.uav, nullptr);
        ctx->Dispatch((192u + 7u) / 8u, (108u + 7u) / 8u, 1u);
        ctx->CSSetUnorderedAccessViews(0, 1, nullUAVs, nullptr);

        // Live 32x32x32 3D Frustum Aerial Perspective Volume LUT
        ctx->CSSetShader(m_csUE5AerialVolume, nullptr, 0);
        ctx->CSSetUnorderedAccessViews(0, 1, &m_ue5AerialVolume.uav, nullptr);
        ctx->Dispatch(32u / 8u, 32u / 8u, 32u / 4u);
        unbindCS();
        m_ue5LiveValid = true;
    }

    // -------------------------------------------------------------------------
    // PASS 2.6 (V24.0): Real-Time Split-Sum PBR Prefiltered Specular (5-Mip) + Cosine Irradiance Cubemap!
    // Refreshes every 4 frames (or immediately on cubemap change -> ~0.03ms amortized, ZERO fireflies!)
    // -------------------------------------------------------------------------
    if (usePbrIBL && m_pbrIblCB) {
        const bool needIblRefresh = !m_pbrIblValid ||
                                    ((void*)m_capEnvCube != m_lastIblCubePtr) ||
                                    (frameIndex < m_lastIblUpdateFrame) ||
                                    ((frameIndex - m_lastIblUpdateFrame) >= 4u);
        if (needIblRefresh) {
            PbrIblCBData icb{};
            icb.params[2]  = (m_capEnvCube != nullptr) ? 1.0f : 0.0f;
            icb.params[3]  = (useUE5Atmo && m_ue5SkyView.srv != nullptr) ? 1.0f : 0.0f;
            const float elevRad = m_liveSunElevDeg * 0.01745329f;
            icb.sunDir[0]  = 0.35f * std::cos(elevRad);
            icb.sunDir[1]  = std::sin(elevRad);
            icb.sunDir[2]  = 0.9367f * std::cos(elevRad);
            icb.sunDir[3]  = std::sin(elevRad);
            icb.skyInfo[0] = m_liveDaylight;
            icb.skyInfo[1] = m_liveRainLevel;
            icb.skyInfo[2] = std::max(m_liveAvgLum, 0.008f) / 0.28f;
            icb.skyInfo[3] = m_liveHasSun ? 1.0f : 0.0f;

            ctx->CSSetSamplers(0, 2, samps);
            ID3D11ShaderResourceView* iblSrc[3] = {
                safeEnv,
                useUE5Atmo ? m_ue5SkyView.srv : m_dummySRV,
                m_histMeta[curIdx].srv
            };
            ctx->CSSetShaderResources(0, 3, iblSrc);
            ctx->CSSetShader(m_csPbrPrefilter, nullptr, 0);

            static constexpr float kRoughMips[5] = { 0.02f, 0.25f, 0.50f, 0.75f, 1.00f };
            for (uint32_t m = 0; m < 5u; ++m) {
                const uint32_t mDim = 64u >> m;
                icb.params[0] = kRoughMips[m];
                icb.params[1] = (float)mDim;
                D3D11_MAPPED_SUBRESOURCE ims{};
                if (SUCCEEDED(ctx->Map(m_pbrIblCB, 0, D3D11_MAP_WRITE_DISCARD, 0, &ims))) {
                    std::memcpy(ims.pData, &icb, sizeof(icb));
                    ctx->Unmap(m_pbrIblCB, 0);
                }
                ctx->CSSetConstantBuffers(0, 1, &m_pbrIblCB);
                ctx->CSSetUnorderedAccessViews(1, 1, &m_pbrPrefilterCube.mipUAV[m], nullptr);
                ctx->Dispatch((mDim + 7u) / 8u, (mDim + 7u) / 8u, 6u);
                ctx->CSSetUnorderedAccessViews(1, 1, &nullUAVs[0], nullptr);
            }
            ctx->CSSetShaderResources(0, 3, nullSRVs);

            // Convolve 16x16x6 cosine-weighted diffuse irradiance directly from prefiltered mip 2!
            ctx->CSSetShader(m_csPbrIrradiance, nullptr, 0);
            ctx->CSSetShaderResources(0, 1, &m_pbrPrefilterCube.srv);
            ctx->CSSetUnorderedAccessViews(1, 1, &m_pbrIrradianceCube.mipUAV[0], nullptr);
            ctx->Dispatch(16u / 8u, 16u / 8u, 6u);
            unbindCS();

            m_pbrIblValid        = true;
            m_lastIblCubePtr     = (void*)m_capEnvCube;
            m_lastIblUpdateFrame = frameIndex;
        }
    }

    // -------------------------------------------------------------------------
    // PASS 3 (V19): Intel XeGTAO Directional Bent Normals + Therrien 2023 32-Bit Visibility Bitmask GI (CS)
    // -------------------------------------------------------------------------
    // PASS 3..5: XeGTAO Bent Normals + VBGI / ReSTIR SSPT + SVGF Temporal + A-Trous (skipped cleanly when GI/AO/Shadows all 0!)
    // -------------------------------------------------------------------------
    if (runGI) {
    if (useVBGI && m_vbgiCB) {
        VBGICBData vcb{};
        vcb.fullSize[0] = (float)m_fullW; vcb.fullSize[1] = (float)m_fullH;
        vcb.fullSize[2] = 1.0f / (float)m_fullW; vcb.fullSize[3] = 1.0f / (float)m_fullH;
        vcb.halfSize[0] = (float)m_halfW; vcb.halfSize[1] = (float)m_halfH;
        vcb.halfSize[2] = 1.0f / (float)m_halfW; vcb.halfSize[3] = 1.0f / (float)m_halfH;
        vcb.params[0]   = cfg.s3SSGIRadius;
        vcb.params[1]   = cfg.s3MultiBounce;
        vcb.params[2]   = (float)frameIndex;
        vcb.params[3]   = hasGIHist ? 1.0f : 0.0f;
        vcb.flags[0]    = 0.14f; // 14cm cabin finite thickness (steering wheel/buttons/seams!)
        vcb.flags[1]    = 1.35f; // 1.35m exterior finite thickness (zero thin-pole/guardrail halos!)
        vcb.flags[2]    = (float)m_cbLayout;
        D3D11_MAPPED_SUBRESOURCE vms{};
        if (SUCCEEDED(ctx->Map(m_vbgiCB, 0, D3D11_MAP_WRITE_DISCARD, 0, &vms))) {
            std::memcpy(vms.pData, &vcb, sizeof(vcb));
            ctx->Unmap(m_vbgiCB, 0);
        }

        ctx->CSSetSamplers(0, 2, samps);
        ID3D11Buffer* vbCBs[2] = { m_vbgiCB, m_capturedComposeCB };
        if (guard.ctx1) {
            UINT fArr[2] = { 0u, AlignCBFirst16(m_capturedCBFirstConst) };
            UINT nArr[2] = { 16u, AlignCBConsts16(m_capturedCBNumConsts) };
            guard.ctx1->CSSetConstantBuffers1(0, 2, vbCBs, fArr, nArr);
        } else {
            ctx->CSSetConstantBuffers(0, 2, vbCBs);
        }

        ID3D11ShaderResourceView* vbSRVs[6] = {
            m_histDepthNorm[curIdx].srv,               // t0
            m_halfHDR[0].srv,                          // t1
            m_halfHDR[1].srv,                          // t2
            m_halfHDR[2].srv,                          // t3
            needHalfAlbedo ? m_halfAlbedoAO.srv : m_dummySRV, // t4
            hasGIHist ? m_ssgiDenoised.srv : m_dummySRV       // t5 (multi-bounce prev converged GI!)
        };
        ID3D11UnorderedAccessView* vbUAVs[2] = { m_ssgiRaw.uav, m_bentNormalRaw.uav };
        ctx->CSSetShader(m_csVBGIMain, nullptr, 0);
        ctx->CSSetShaderResources(0, 6, vbSRVs);
        ctx->CSSetUnorderedAccessViews(0, 2, vbUAVs, nullptr);
        ctx->Dispatch((m_halfW + 7u) / 8u, (m_halfH + 7u) / 8u, 1u);
        unbindCS();

        // Edge-stopping bilateral denoise for razor-sharp Bent Normals & finite-thickness AO -> m_bentNormal
        ctx->CSSetShader(m_csVBGIBentDenoise, nullptr, 0);
        ctx->CSSetShaderResources(0, 1, &m_histDepthNorm[curIdx].srv);
        ctx->CSSetShaderResources(6, 1, &m_bentNormalRaw.srv);
        ctx->CSSetUnorderedAccessViews(1, 1, &m_bentNormal.uav, nullptr);
        ctx->Dispatch((m_halfW + 7u) / 8u, (m_halfH + 7u) / 8u, 1u);
        unbindCS();
        ctx->CSSetShader(nullptr, nullptr, 0);
    } else {
        setVP(m_halfW, m_halfH);
        uploadCB(m_halfW, m_halfH, 1.0f, hasGIHist ? 1.0f : 0.0f);
        ctx->OMSetRenderTargets(1, &m_ssgiRaw.rtv, nullptr);
        ctx->PSSetShader(m_psReSTIRTrace, nullptr, 0);
        ID3D11ShaderResourceView* srvs[15] = {
            m_halfHDR[0].srv,                       // t0
            m_histDepthNorm[curIdx].srv,            // t1
            m_halfHDR[1].srv,                       // t2
            m_halfHDR[2].srv,                       // t3
            safeEnv,                                // t4
            nullptr,                                // t5
            nullptr,                                // t6
            needHalfAlbedo ? m_halfAlbedoAO.srv : m_dummySRV, // t7
            safePacked,                             // t8 (uint4 safe dummy)
            m_histMeta[curIdx].srv,                 // t9
            hasGIHist ? m_ssgiDenoised.srv : m_dummySRV, // t10 (multi-bounce prev converged GI!)
            nullptr,                                // t11
            nullptr,                                // t12
            m_hiZDepth[0].srv,                      // t13 (Hi-Z level 0)
            m_hiZDepth[1].srv                       // t14 (Hi-Z level 1)
        };
        ctx->PSSetShaderResources(0, 15, srvs);
        ctx->Draw(3, 0);
        unbind();
    }

    // -------------------------------------------------------------------------
    // PASS 4: ReSTIR 4-Neighbor Spatial Reuse + NVIDIA SVGF Temporal Accumulation
    // MRT -> { m_histGI[curIdx], m_histMoments[curIdx] }
    // -------------------------------------------------------------------------
    {
        setVP(m_halfW, m_halfH);
        uploadCB(m_halfW, m_halfH, 1.0f, hasGIHist ? 1.0f : 0.0f);
        ID3D11RenderTargetView* mrts[2] = { m_histGI[curIdx].rtv, m_histMoments[curIdx].rtv };
        ctx->OMSetRenderTargets(2, mrts, nullptr);
        ctx->PSSetShader(m_psReSTIRTemporal, nullptr, 0);
        ID3D11ShaderResourceView* srvs[16] = {
            m_ssgiRaw.srv,                                          // t0 (cur raw ReSTIR SSPT)
            m_histDepthNorm[curIdx].srv,                            // t1 (cur halfDepthNorm)
            hasGIHist ? m_histMoments[prevIdx].srv : m_dummyAlphaOneSRV, // t2 (prev moments)
            nullptr,                                                // t3
            safeEnv,                                                // t4
            nullptr,                                                // t5
            nullptr,                                                // t6
            nullptr,                                                // t7
            safePacked,                                             // t8
            m_histMeta[curIdx].srv,                                 // t9  (cur 15x1 meta)
            nullptr,                                                // t10
            nullptr,                                                // t11
            runSoftShadows ? m_contactShadow.srv : m_dummyAlphaOneSRV, // t12 (cur 16-step soft shadow)
            hasGIHist ? m_histMeta[prevIdx].srv      : m_dummySRV,  // t13 (prev 15x1 meta)
            hasGIHist ? m_histDepthNorm[prevIdx].srv : m_dummySRV,  // t14 (prev halfDepthNorm)
            hasGIHist ? m_histGI[prevIdx].srv        : m_dummyAlphaOneSRV // t15 (prev temporal GI)
        };
        ctx->PSSetShaderResources(0, 16, srvs);
        ctx->Draw(3, 0);
        unbind();
    }

    // -------------------------------------------------------------------------
    // PASS 5: SVGF Variance-Guided Edge-Stopping A-Trous Wavelet Filter
    // V22.0 Perf Tier: Tier 0 = full 2-level (step=1,3); Tier 1/2 = fast 1-level (step=2, ~30% faster GI!)
    // -------------------------------------------------------------------------
    {
        setVP(m_halfW, m_halfH);
        ctx->PSSetShader(m_psSVGFATrous, nullptr, 0);

        if (m_activePerfTier <= 0 && m_ssgiTemp.rtv) {
            // Level 1: step = 1
            uploadCB(m_halfW, m_halfH, 1.0f);
            ctx->OMSetRenderTargets(1, &m_ssgiTemp.rtv, nullptr);
            ctx->PSSetShaderResources(0, 1, &m_histGI[curIdx].srv);
            ctx->PSSetShaderResources(1, 1, &m_histDepthNorm[curIdx].srv);
            ctx->PSSetShaderResources(13, 1, &m_histMoments[curIdx].srv);
            ctx->Draw(3, 0);
            unbind();

            // Level 2: step = 3 -> final converged m_ssgiDenoised!
            uploadCB(m_halfW, m_halfH, 3.0f);
            ctx->OMSetRenderTargets(1, &m_ssgiDenoised.rtv, nullptr);
            ctx->PSSetShaderResources(0, 1, &m_ssgiTemp.srv);
            ctx->PSSetShaderResources(1, 1, &m_histDepthNorm[curIdx].srv);
            ctx->PSSetShaderResources(13, 1, &m_histMoments[curIdx].srv);
            ctx->Draw(3, 0);
            unbind();
        } else {
            // V22.0 Balanced / Esports: Single-level step = 2 (combined with Pass 4 5x5 ReSTIR reuse!)
            uploadCB(m_halfW, m_halfH, 2.0f);
            ctx->OMSetRenderTargets(1, &m_ssgiDenoised.rtv, nullptr);
            ctx->PSSetShaderResources(0, 1, &m_histGI[curIdx].srv);
            ctx->PSSetShaderResources(1, 1, &m_histDepthNorm[curIdx].srv);
            ctx->PSSetShaderResources(13, 1, &m_histMoments[curIdx].srv);
            ctx->Draw(3, 0);
            unbind();
        }
    }
    } // end if (runGI)

    // -------------------------------------------------------------------------
    // PASS 6: Hi-Z GGX Reflections -> SVGF Temporal -> Fast 5-Tap Polish (skip cleanly if SSR == 0!)
    // -------------------------------------------------------------------------
    if (runSSR) {
        setVP(m_halfW, m_halfH);
        uploadCB(m_halfW, m_halfH, 1.0f, hasReflHist ? 1.0f : 0.0f);

        // 6A: GGX Stochastic Trace -> m_ssrRaw
        ctx->OMSetRenderTargets(1, &m_ssrRaw.rtv, nullptr);
        ctx->PSSetShader(m_psSSPTRefl, nullptr, 0);
        ID3D11ShaderResourceView* srvsR[15] = {
            m_halfHDR[0].srv,            // t0
            m_histDepthNorm[curIdx].srv, // t1
            m_halfHDR[1].srv,            // t2
            m_halfHDR[2].srv,            // t3
            safeEnv,                     // t4
            activeNormDepth,             // t5
            m_capSpecGloss,              // t6
            m_capAlbedoAO,               // t7
            safePacked,                  // t8
            m_histMeta[curIdx].srv,      // t9
            nullptr, nullptr, nullptr,   // t10..t12
            m_hiZDepth[0].srv,           // t13
            m_hiZDepth[1].srv            // t14
        };
        ctx->PSSetShaderResources(0, 15, srvsR);
        ctx->Draw(3, 0);
        unbind();

        // 6B: SVGF Temporal Reflection Accumulation -> m_histRefl[curIdx]
        ctx->OMSetRenderTargets(1, &m_histRefl[curIdx].rtv, nullptr);
        ctx->PSSetShader(m_psSVGFReflTemporal, nullptr, 0);
        ID3D11ShaderResourceView* srvsRT[16] = {
            m_ssrRaw.srv,                               // t0
            m_histDepthNorm[curIdx].srv,                // t1
            nullptr, nullptr, safeEnv,                  // t2..t4
            nullptr, nullptr, nullptr, safePacked,      // t5..t8
            m_histMeta[curIdx].srv,                     // t9
            nullptr, nullptr, nullptr,                  // t10..t12
            hasReflHist ? m_histMeta[prevIdx].srv      : m_dummySRV, // t13
            hasReflHist ? m_histDepthNorm[prevIdx].srv : m_dummySRV, // t14
            hasReflHist ? m_histRefl[prevIdx].srv      : m_dummySRV  // t15
        };
        ctx->PSSetShaderResources(0, 16, srvsRT);
        ctx->Draw(3, 0);
        unbind();

        // 6C: Sharp 5-Tap Edge-Stopping Spatial Polish -> m_ssrDenoised
        // V22.0 Perf Tier: Full H+V on Tier 0 or rainy weather; fast single-pass H polish on dry Tier 1/2!
        const bool needVerticalSSR = (m_activePerfTier <= 0) || (m_liveRainLevel > 0.02f) || (cfg.s3DebugView == 2);
        if (needVerticalSSR) {
            ctx->OMSetRenderTargets(1, &m_ssrTemp.rtv, nullptr);
            ctx->PSSetShader(m_psDenoiseH, nullptr, 0);
            ID3D11ShaderResourceView* srvsH[2] = { m_histRefl[curIdx].srv, m_histDepthNorm[curIdx].srv };
            ctx->PSSetShaderResources(0, 2, srvsH);
            ctx->Draw(3, 0);
            unbind();

            ctx->OMSetRenderTargets(1, &m_ssrDenoised.rtv, nullptr);
            ctx->PSSetShader(m_psDenoiseV, nullptr, 0);
            ID3D11ShaderResourceView* srvsV[2] = { m_ssrTemp.srv, m_histDepthNorm[curIdx].srv };
            ctx->PSSetShaderResources(0, 2, srvsV);
            ctx->Draw(3, 0);
            unbind();
        } else {
            ctx->OMSetRenderTargets(1, &m_ssrDenoised.rtv, nullptr);
            ctx->PSSetShader(m_psDenoiseH, nullptr, 0);
            ID3D11ShaderResourceView* srvsH[2] = { m_histRefl[curIdx].srv, m_histDepthNorm[curIdx].srv };
            ctx->PSSetShaderResources(0, 2, srvsH);
            ctx->Draw(3, 0);
            unbind();
        }
    }

    // -------------------------------------------------------------------------
    // PASS 7: 1/4-Res Real-Time Volumetric Sun Shafts (CPU-skipped on rainy/backlit/Esports-tier frames!)
    // -------------------------------------------------------------------------
    if (runGodRays) {
        setVP(m_godRays.w, m_godRays.h);
        uploadCB(m_godRays.w, m_godRays.h);

        ctx->OMSetRenderTargets(1, &m_godRaysRaw.rtv, nullptr);
        ctx->PSSetShader(m_psSunShafts, nullptr, 0);
        ID3D11ShaderResourceView* srvsS[3] = { m_halfHDR[1].srv, m_histDepthNorm[curIdx].srv, m_histMeta[curIdx].srv };
        ctx->PSSetShaderResources(0, 3, srvsS);
        ctx->PSSetShaderResources(9, 1, &m_histMeta[curIdx].srv);
        ctx->Draw(3, 0);
        unbind();

        ctx->OMSetRenderTargets(1, &m_godRaysTemp.rtv, nullptr);
        ctx->PSSetShader(m_psBlurShaftsH, nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &m_godRaysRaw.srv);
        ctx->Draw(3, 0);
        unbind();

        ctx->OMSetRenderTargets(1, &m_godRays.rtv, nullptr);
        ctx->PSSetShader(m_psBlurShaftsV, nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &m_godRaysTemp.srv);
        ctx->Draw(3, 0);
        unbind();
    }

    // -------------------------------------------------------------------------
    // PASS 8: Full-Res Exposure-Invariant Linear HDR Composite -> m_hdrEnhanced!
    // V22.5: Bind m_dummyAlphaOneSRV (0,0,0,1) whenever runGI==false so skyVis/bentAO/shadow stay 1.0 (never crushed!)
    // -------------------------------------------------------------------------
    {
        setVP(m_fullW, m_fullH);
        uploadCB(m_fullW, m_fullH);
        ctx->OMSetRenderTargets(1, &m_hdrEnhanced.rtv, nullptr);
        ctx->PSSetShader(m_psCompositeHDR, nullptr, 0);
        ID3D11ShaderResourceView* safeA1 = m_dummyAlphaOneSRV ? m_dummyAlphaOneSRV : m_dummySRV;
        ID3D11ShaderResourceView* srvs[20] = {
            origHdrSRV,                                        // t0
            m_histDepthNorm[curIdx].srv,                       // t1
            runGI ? m_ssgiDenoised.srv : safeA1,               // t2 (converged SVGF VBGI multi-bounce GI!)
            runSSR ? m_ssrDenoised.srv : m_dummySRV,           // t3 (converged SVGF GGX + 2.55x wet SSR!)
            safeEnv,                                           // t4
            activeNormDepth,                                   // t5
            m_capSpecGloss,                                    // t6
            m_capAlbedoAO,                                     // t7
            safePacked,                                        // t8
            m_histMeta[curIdx].srv,                            // t9
            m_halfHDR[2].srv,                                  // t10
            runGodRays ? m_godRays.srv : m_dummySRV,           // t11
            runGI ? m_histMoments[curIdx].srv : safeA1,        // t12 (.a=softShadow, .b=histLen/32, .rg=moments)
            (runGI && useVBGI) ? m_bentNormal.srv : safeA1,    // t13 (V19 Intel XeGTAO Bent Normals + Finite AO!)
            useUE5Atmo ? m_ue5SkyView.srv : m_dummySRV,        // t14 (V19 UE5 Hillaire 192x108 Sky-View LUT!)
            useRealLightDiff ? m_capLightDiffSRV : m_dummySRV, // t15 (V23 Real ETS2 CSM g_lightDiff direct irradiance!)
            useUE5Atmo ? m_ue5AerialVolume.srv : m_dummy3DSRV, // t16 (V19 UE5 Hillaire 32^3 3D Aerial Volume LUT!)
            (usePbrIBL && m_pbrIrradianceCube.srv) ? m_pbrIrradianceCube.srv : m_dummyCubeSRV, // t17 (V24 PBR Irradiance)
            (usePbrIBL && m_pbrPrefilterCube.srv)  ? m_pbrPrefilterCube.srv  : m_dummyCubeSRV, // t18 (V24 PBR 5-Mip GGX)
            (usePbrIBL && m_pbrBrdfLUT.srv)        ? m_pbrBrdfLUT.srv        : m_dummySRV      // t19 (V24 PBR BRDF LUT)
        };
        ctx->PSSetShaderResources(0, 20, srvs);
        ctx->Draw(3, 0);
        unbind();
    }

    // Flip double-buffered SVGF history index for next frame!
    m_hasPrevMetaFrame = hasHist;
    m_hasHistory       = true;
    m_hasGIHistory     = runGI;
    m_hasReflHistory   = runSSR;
    m_histIndex        = prevIdx;
    m_lastExecFrame    = frameIndex;
    m_ranThisFrame     = true;
    return m_hdrEnhanced.srv;
}

} // namespace ol
