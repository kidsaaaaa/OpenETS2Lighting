#pragma once
#include <d3d11.h>
#include <string>

namespace ol {

class IBLGenerator {
public:
    bool Init(ID3D11Device* device, const std::wstring& dllDir);
    void Shutdown();

    // Compiles (or hot-reloads) pbr_ibl_precompute.hlsl
    bool ReloadShaders(const std::wstring& shaderDir);

    // Regenerates sky equirect/cubemap -> diffuse irradiance cubemap -> prefiltered specular cubemap (5 mips) -> BRDF LUT
    // If customHdrPath is non-empty and exists, loads it via stb_image; otherwise renders procedural Nishita physical sky!
    bool UpdateIBL(ID3D11DeviceContext* ctx,
                   float sunElevationDeg, float sunAzimuthDeg, float turbidity,
                   const std::string& customHdrPath);

    ID3D11ShaderResourceView* GetIrradianceSRV() const { return m_irradianceSRV; }
    ID3D11ShaderResourceView* GetPrefilterSRV() const { return m_prefilterSRV; }
    ID3D11ShaderResourceView* GetBrdfLutSRV() const { return m_brdfLutSRV; }
    ID3D11ShaderResourceView* GetEnvCubeSRV() const { return m_envCubeSRV; }
    bool IsReady() const { return m_ready && m_irradianceSRV && m_prefilterSRV && m_brdfLutSRV; }

private:
    bool CreateResources();
    void ReleaseResources();
    bool LoadCustomHdrTexture(const std::string& path);

    ID3D11Device* m_device = nullptr;
    std::wstring m_dllDir;

    ID3D11VertexShader* m_fullscreenVS = nullptr;
    ID3D11PixelShader* m_procSkyPS = nullptr;
    ID3D11PixelShader* m_equirectToCubePS = nullptr;
    ID3D11PixelShader* m_irradiancePS = nullptr;
    ID3D11PixelShader* m_prefilterPS = nullptr;
    ID3D11PixelShader* m_brdfLutPS = nullptr;

    ID3D11Buffer* m_cb = nullptr;
    ID3D11SamplerState* m_linearClamp = nullptr;
    ID3D11SamplerState* m_linearWrap = nullptr;

    // Equirectangular HDR source (either procedural sky or loaded .hdr)
    ID3D11Texture2D* m_equirectTex = nullptr;
    ID3D11RenderTargetView* m_equirectRTV = nullptr;
    ID3D11ShaderResourceView* m_equirectSRV = nullptr;

    ID3D11Texture2D* m_customHdrTex = nullptr;
    ID3D11ShaderResourceView* m_customHdrSRV = nullptr;
    std::string m_loadedHdrPath;

    // Environment Cubemap (256x256, RGBA16F)
    ID3D11Texture2D* m_envCubeTex = nullptr;
    ID3D11RenderTargetView* m_envCubeRTV[6] = {};
    ID3D11ShaderResourceView* m_envCubeSRV = nullptr;

    // Diffuse Irradiance Cubemap (32x32, RGBA16F)
    ID3D11Texture2D* m_irradianceTex = nullptr;
    ID3D11RenderTargetView* m_irradianceRTV[6] = {};
    ID3D11ShaderResourceView* m_irradianceSRV = nullptr;

    // Prefiltered Specular Cubemap (128x128, 5 mips, RGBA16F)
    static constexpr int kPrefilterMips = 5;
    ID3D11Texture2D* m_prefilterTex = nullptr;
    ID3D11RenderTargetView* m_prefilterRTV[kPrefilterMips][6] = {};
    ID3D11ShaderResourceView* m_prefilterSRV = nullptr;

    // BRDF Integration LUT (256x256, RG16F)
    ID3D11Texture2D* m_brdfLutTex = nullptr;
    ID3D11RenderTargetView* m_brdfLutRTV = nullptr;
    ID3D11ShaderResourceView* m_brdfLutSRV = nullptr;

    bool m_ready = false;
    bool m_brdfBuilt = false;
    float m_lastSunElev = -999.0f;
    float m_lastSunAzim = -999.0f;
    float m_lastTurbidity = -999.0f;
    std::string m_lastHdrPath;
};

} // namespace ol
