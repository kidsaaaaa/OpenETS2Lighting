#include "ibl_generator.h"
#include "logger.h"
#include "embedded_shaders.h"
#include <d3dcompiler.h>
#include <cmath>
#include <cstring>
#include <windows.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_HDR
#include "../third_party/stb_image.h"

namespace ol {

namespace {
struct alignas(16) IBLPrecomputeCB {
    float sunDir[4];       // xyz = normalized sun dir, w = turbidity
    float params[4];       // x = faceIndex, y = roughness, z = skyIntensity, w = unused
};

HRESULT CompileFromDiskOrEmbedded(const std::wstring& diskPath, const char* fallbackSrc,
                                  const char* entry, const char* target, ID3DBlob** outBlob) {
    ID3DBlob* err = nullptr;
    HRESULT hr = E_FAIL;
    if (!diskPath.empty() && GetFileAttributesW(diskPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
        hr = D3DCompileFromFile(diskPath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
                                entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, outBlob, &err);
        if (FAILED(hr)) {
            Logger::Error("IBL shader disk compile failed (%s): %s",
                          entry, err ? (const char*)err->GetBufferPointer() : "unknown");
            if (err) { err->Release(); err = nullptr; }
        }
    }
    if (FAILED(hr) && fallbackSrc) {
        hr = D3DCompile(fallbackSrc, std::strlen(fallbackSrc), "embedded_ibl.hlsl",
                        nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, outBlob, &err);
        if (FAILED(hr)) {
            Logger::Error("IBL shader embedded compile failed (%s): %s",
                          entry, err ? (const char*)err->GetBufferPointer() : "unknown");
            if (err) { err->Release(); err = nullptr; }
        }
    }
    if (err) err->Release();
    return hr;
}
} // namespace

bool IBLGenerator::Init(ID3D11Device* device, const std::wstring& dllDir) {
    m_device = device;
    m_dllDir = dllDir;
    return CreateResources();
}

void IBLGenerator::Shutdown() {
    ReleaseResources();
    if (m_fullscreenVS) { m_fullscreenVS->Release(); m_fullscreenVS = nullptr; }
    if (m_procSkyPS) { m_procSkyPS->Release(); m_procSkyPS = nullptr; }
    if (m_equirectToCubePS) { m_equirectToCubePS->Release(); m_equirectToCubePS = nullptr; }
    if (m_irradiancePS) { m_irradiancePS->Release(); m_irradiancePS = nullptr; }
    if (m_prefilterPS) { m_prefilterPS->Release(); m_prefilterPS = nullptr; }
    if (m_brdfLutPS) { m_brdfLutPS->Release(); m_brdfLutPS = nullptr; }
    if (m_cb) { m_cb->Release(); m_cb = nullptr; }
    if (m_linearClamp) { m_linearClamp->Release(); m_linearClamp = nullptr; }
    if (m_linearWrap) { m_linearWrap->Release(); m_linearWrap = nullptr; }
    m_device = nullptr;
    m_ready = false;
}

void IBLGenerator::ReleaseResources() {
    auto rel = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
    rel(m_equirectSRV); rel(m_equirectRTV); rel(m_equirectTex);
    rel(m_customHdrSRV); rel(m_customHdrTex);
    rel(m_envCubeSRV);
    for (int i = 0; i < 6; ++i) rel(m_envCubeRTV[i]);
    rel(m_envCubeTex);
    rel(m_irradianceSRV);
    for (int i = 0; i < 6; ++i) rel(m_irradianceRTV[i]);
    rel(m_irradianceTex);
    rel(m_prefilterSRV);
    for (int m = 0; m < kPrefilterMips; ++m)
        for (int i = 0; i < 6; ++i) rel(m_prefilterRTV[m][i]);
    rel(m_prefilterTex);
    rel(m_brdfLutSRV); rel(m_brdfLutRTV); rel(m_brdfLutTex);
    m_brdfBuilt = false;
}

bool IBLGenerator::CreateResources() {
    if (!m_device) return false;
    ReleaseResources();

    // Constant buffer
    if (!m_cb) {
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = sizeof(IBLPrecomputeCB);
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(m_device->CreateBuffer(&bd, nullptr, &m_cb))) return false;
    }

    // Samplers
    if (!m_linearClamp) {
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(m_device->CreateSamplerState(&sd, &m_linearClamp))) return false;
    }
    if (!m_linearWrap) {
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
        sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(m_device->CreateSamplerState(&sd, &m_linearWrap))) return false;
    }

    // 1. Procedural equirectangular sky (512x256 RGBA16F)
    {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = 512; td.Height = 256; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_equirectTex))) return false;
        if (FAILED(m_device->CreateRenderTargetView(m_equirectTex, nullptr, &m_equirectRTV))) return false;
        if (FAILED(m_device->CreateShaderResourceView(m_equirectTex, nullptr, &m_equirectSRV))) return false;
    }

    // 2. Environment Cubemap (256x256, 6 faces, RGBA16F)
    {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = 256; td.Height = 256; td.MipLevels = 1; td.ArraySize = 6;
        td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        td.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
        if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_envCubeTex))) return false;

        for (int f = 0; f < 6; ++f) {
            D3D11_RENDER_TARGET_VIEW_DESC rtd{};
            rtd.Format = td.Format;
            rtd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
            rtd.Texture2DArray.MipSlice = 0;
            rtd.Texture2DArray.FirstArraySlice = f;
            rtd.Texture2DArray.ArraySize = 1;
            if (FAILED(m_device->CreateRenderTargetView(m_envCubeTex, &rtd, &m_envCubeRTV[f]))) return false;
        }
        D3D11_SHADER_RESOURCE_VIEW_DESC srd{};
        srd.Format = td.Format;
        srd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
        srd.TextureCube.MostDetailedMip = 0;
        srd.TextureCube.MipLevels = 1;
        if (FAILED(m_device->CreateShaderResourceView(m_envCubeTex, &srd, &m_envCubeSRV))) return false;
    }

    // 3. Diffuse Irradiance Cubemap (32x32, 6 faces, RGBA16F)
    {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = 32; td.Height = 32; td.MipLevels = 1; td.ArraySize = 6;
        td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        td.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
        if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_irradianceTex))) return false;

        for (int f = 0; f < 6; ++f) {
            D3D11_RENDER_TARGET_VIEW_DESC rtd{};
            rtd.Format = td.Format;
            rtd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
            rtd.Texture2DArray.MipSlice = 0;
            rtd.Texture2DArray.FirstArraySlice = f;
            rtd.Texture2DArray.ArraySize = 1;
            if (FAILED(m_device->CreateRenderTargetView(m_irradianceTex, &rtd, &m_irradianceRTV[f]))) return false;
        }
        D3D11_SHADER_RESOURCE_VIEW_DESC srd{};
        srd.Format = td.Format;
        srd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
        srd.TextureCube.MostDetailedMip = 0;
        srd.TextureCube.MipLevels = 1;
        if (FAILED(m_device->CreateShaderResourceView(m_irradianceTex, &srd, &m_irradianceSRV))) return false;
    }

    // 4. Prefiltered Specular Cubemap (128x128, 5 mips, RGBA16F)
    {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = 128; td.Height = 128; td.MipLevels = kPrefilterMips; td.ArraySize = 6;
        td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        td.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
        if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_prefilterTex))) return false;

        for (int m = 0; m < kPrefilterMips; ++m) {
            for (int f = 0; f < 6; ++f) {
                D3D11_RENDER_TARGET_VIEW_DESC rtd{};
                rtd.Format = td.Format;
                rtd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
                rtd.Texture2DArray.MipSlice = m;
                rtd.Texture2DArray.FirstArraySlice = f;
                rtd.Texture2DArray.ArraySize = 1;
                if (FAILED(m_device->CreateRenderTargetView(m_prefilterTex, &rtd, &m_prefilterRTV[m][f]))) return false;
            }
        }
        D3D11_SHADER_RESOURCE_VIEW_DESC srd{};
        srd.Format = td.Format;
        srd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
        srd.TextureCube.MostDetailedMip = 0;
        srd.TextureCube.MipLevels = kPrefilterMips;
        if (FAILED(m_device->CreateShaderResourceView(m_prefilterTex, &srd, &m_prefilterSRV))) return false;
    }

    // 5. BRDF Integration LUT (256x256 RG16F)
    {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = 256; td.Height = 256; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R16G16_FLOAT;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_brdfLutTex))) return false;
        if (FAILED(m_device->CreateRenderTargetView(m_brdfLutTex, nullptr, &m_brdfLutRTV))) return false;
        if (FAILED(m_device->CreateShaderResourceView(m_brdfLutTex, nullptr, &m_brdfLutSRV))) return false;
    }

    return true;
}

bool IBLGenerator::ReloadShaders(const std::wstring& shaderDir) {
    if (!m_device) return false;
    std::wstring path = shaderDir + L"\\pbr_ibl_precompute.hlsl";
    ID3DBlob *vsb = nullptr, *psSky = nullptr, *psEq = nullptr, *psIrr = nullptr, *psPre = nullptr, *psBrdf = nullptr;

    if (FAILED(CompileFromDiskOrEmbedded(path, kEmbedded_pbr_ibl_precompute_hlsl, "VS_Fullscreen", "vs_5_0", &vsb))) return false;
    if (FAILED(CompileFromDiskOrEmbedded(path, kEmbedded_pbr_ibl_precompute_hlsl, "PS_ProceduralSky", "ps_5_0", &psSky))) { vsb->Release(); return false; }
    if (FAILED(CompileFromDiskOrEmbedded(path, kEmbedded_pbr_ibl_precompute_hlsl, "PS_EquirectToCube", "ps_5_0", &psEq))) { vsb->Release(); psSky->Release(); return false; }
    if (FAILED(CompileFromDiskOrEmbedded(path, kEmbedded_pbr_ibl_precompute_hlsl, "PS_Irradiance", "ps_5_0", &psIrr))) { vsb->Release(); psSky->Release(); psEq->Release(); return false; }
    if (FAILED(CompileFromDiskOrEmbedded(path, kEmbedded_pbr_ibl_precompute_hlsl, "PS_PrefilterSpecular", "ps_5_0", &psPre))) { vsb->Release(); psSky->Release(); psEq->Release(); psIrr->Release(); return false; }
    if (FAILED(CompileFromDiskOrEmbedded(path, kEmbedded_pbr_ibl_precompute_hlsl, "PS_BRDF_LUT", "ps_5_0", &psBrdf))) { vsb->Release(); psSky->Release(); psEq->Release(); psIrr->Release(); psPre->Release(); return false; }

    auto replaceVS = [&](ID3D11VertexShader*& dst, ID3DBlob* b) {
        if (dst) dst->Release();
        m_device->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &dst);
        b->Release();
    };
    auto replacePS = [&](ID3D11PixelShader*& dst, ID3DBlob* b) {
        if (dst) dst->Release();
        m_device->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &dst);
        b->Release();
    };

    replaceVS(m_fullscreenVS, vsb);
    replacePS(m_procSkyPS, psSky);
    replacePS(m_equirectToCubePS, psEq);
    replacePS(m_irradiancePS, psIrr);
    replacePS(m_prefilterPS, psPre);
    replacePS(m_brdfLutPS, psBrdf);

    // Force regeneration next frame
    m_lastSunElev = -999.0f;
    m_brdfBuilt = false;
    m_ready = true;
    Logger::Info("IBLGenerator: Shaders compiled successfully.");
    return true;
}

bool IBLGenerator::LoadCustomHdrTexture(const std::string& path) {
    if (path.empty()) return false;
    if (path == m_loadedHdrPath && m_customHdrSRV) return true;

    std::wstring fullPath = m_dllDir + L"\\open_lighting\\sky\\" + std::wstring(path.begin(), path.end());
    FILE* fp = _wfopen(fullPath.c_str(), L"rb");
    if (!fp) {
        // Also try as direct path
        fp = fopen(path.c_str(), "rb");
        if (!fp) return false;
    }

    int w = 0, h = 0, comp = 0;
    float* rgba = stbi_loadf_from_file(fp, &w, &h, &comp, 4);
    fclose(fp);
    if (!rgba || w <= 0 || h <= 0) {
        Logger::Warn("IBLGenerator: Failed to decode HDR file: %s", path.c_str());
        return false;
    }

    if (m_customHdrSRV) { m_customHdrSRV->Release(); m_customHdrSRV = nullptr; }
    if (m_customHdrTex) { m_customHdrTex->Release(); m_customHdrTex = nullptr; }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA initData{};
    initData.pSysMem = rgba;
    initData.SysMemPitch = (UINT)(w * 4 * sizeof(float));

    HRESULT hr = m_device->CreateTexture2D(&td, &initData, &m_customHdrTex);
    stbi_image_free(rgba);
    if (FAILED(hr)) return false;

    hr = m_device->CreateShaderResourceView(m_customHdrTex, nullptr, &m_customHdrSRV);
    if (FAILED(hr)) {
        m_customHdrTex->Release(); m_customHdrTex = nullptr;
        return false;
    }

    m_loadedHdrPath = path;
    Logger::Info("IBLGenerator: Loaded custom HDR skybox %s (%dx%d)", path.c_str(), w, h);
    return true;
}

bool IBLGenerator::UpdateIBL(ID3D11DeviceContext* ctx,
                             float sunElevationDeg, float sunAzimuthDeg, float turbidity,
                             const std::string& customHdrPath) {
    if (!ctx || !m_ready) return false;

    bool dirty = (std::fabs(sunElevationDeg - m_lastSunElev) > 0.05f) ||
                 (std::fabs(sunAzimuthDeg - m_lastSunAzim) > 0.05f) ||
                 (std::fabs(turbidity - m_lastTurbidity) > 0.01f) ||
                 (customHdrPath != m_lastHdrPath) || !m_brdfBuilt;
    if (!dirty) return true;

    m_lastSunElev = sunElevationDeg;
    m_lastSunAzim = sunAzimuthDeg;
    m_lastTurbidity = turbidity;
    m_lastHdrPath = customHdrPath;

    float elevRad = sunElevationDeg * 3.14159265f / 180.0f;
    float azimRad = sunAzimuthDeg * 3.14159265f / 180.0f;
    float sunX = std::cos(elevRad) * std::sin(azimRad);
    float sunY = std::sin(elevRad);
    float sunZ = std::cos(elevRad) * std::cos(azimRad);

    auto writeCB = [&](int faceIdx, float roughness) {
        D3D11_MAPPED_SUBRESOURCE ms{};
        if (SUCCEEDED(ctx->Map(m_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            auto* cb = static_cast<IBLPrecomputeCB*>(ms.pData);
            cb->sunDir[0] = sunX; cb->sunDir[1] = sunY; cb->sunDir[2] = sunZ; cb->sunDir[3] = turbidity;
            cb->params[0] = (float)faceIdx; cb->params[1] = roughness; cb->params[2] = 1.0f; cb->params[3] = 0.0f;
            ctx->Unmap(m_cb, 0);
        }
    };

    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(m_fullscreenVS, nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, &m_cb);
    ID3D11SamplerState* samps[2] = { m_linearClamp, m_linearWrap };
    ctx->PSSetSamplers(0, 2, samps);
    ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    ctx->OMSetDepthStencilState(nullptr, 0);
    ctx->RSSetState(nullptr);

    ID3D11ShaderResourceView* nullSRV = nullptr;

    // Step 1: Equirectangular HDR source (either custom .hdr or procedural Nishita physical sky)
    ID3D11ShaderResourceView* equirectSource = m_equirectSRV;
    if (!customHdrPath.empty() && LoadCustomHdrTexture(customHdrPath)) {
        equirectSource = m_customHdrSRV;
    } else {
        D3D11_VIEWPORT vp{ 0, 0, 512, 256, 0.0f, 1.0f };
        ctx->RSSetViewports(1, &vp);
        ctx->OMSetRenderTargets(1, &m_equirectRTV, nullptr);
        writeCB(0, 0.0f);
        ctx->PSSetShader(m_procSkyPS, nullptr, 0);
        ctx->Draw(3, 0);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
    }

    // Step 2: Equirectangular -> Environment Cubemap (256x256 x 6 faces)
    {
        D3D11_VIEWPORT vp{ 0, 0, 256, 256, 0.0f, 1.0f };
        ctx->RSSetViewports(1, &vp);
        ctx->PSSetShader(m_equirectToCubePS, nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &equirectSource);
        for (int f = 0; f < 6; ++f) {
            ctx->OMSetRenderTargets(1, &m_envCubeRTV[f], nullptr);
            writeCB(f, 0.0f);
            ctx->Draw(3, 0);
        }
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        ctx->PSSetShaderResources(0, 1, &nullSRV);
    }

    // Step 3: Diffuse Irradiance Cubemap (32x32 x 6 faces)
    {
        D3D11_VIEWPORT vp{ 0, 0, 32, 32, 0.0f, 1.0f };
        ctx->RSSetViewports(1, &vp);
        ctx->PSSetShader(m_irradiancePS, nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &m_envCubeSRV);
        for (int f = 0; f < 6; ++f) {
            ctx->OMSetRenderTargets(1, &m_irradianceRTV[f], nullptr);
            writeCB(f, 0.0f);
            ctx->Draw(3, 0);
        }
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        ctx->PSSetShaderResources(0, 1, &nullSRV);
    }

    // Step 4: Prefiltered Specular Environment Map (128x128 down to 8x8, 5 mips)
    {
        ctx->PSSetShader(m_prefilterPS, nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &m_envCubeSRV);
        for (int m = 0; m < kPrefilterMips; ++m) {
            float dim = (float)(128 >> m);
            float roughness = (float)m / (float)(kPrefilterMips - 1);
            D3D11_VIEWPORT vp{ 0, 0, dim, dim, 0.0f, 1.0f };
            ctx->RSSetViewports(1, &vp);
            for (int f = 0; f < 6; ++f) {
                ctx->OMSetRenderTargets(1, &m_prefilterRTV[m][f], nullptr);
                writeCB(f, roughness);
                ctx->Draw(3, 0);
            }
        }
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        ctx->PSSetShaderResources(0, 1, &nullSRV);
    }

    // Step 5: BRDF Integration LUT (once)
    if (!m_brdfBuilt) {
        D3D11_VIEWPORT vp{ 0, 0, 256, 256, 0.0f, 1.0f };
        ctx->RSSetViewports(1, &vp);
        ctx->OMSetRenderTargets(1, &m_brdfLutRTV, nullptr);
        ctx->PSSetShader(m_brdfLutPS, nullptr, 0);
        ctx->Draw(3, 0);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        m_brdfBuilt = true;
    }

    return true;
}

} // namespace ol
