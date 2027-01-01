#pragma once
// OpenETS2Lighting V22.4 — Zero-Overhead Lazy Post-Process HDR + Bloom + Optional CAS Pipeline
// Legacy backbuffer GTAO / IBL / post-TAA / FXAA removed; allocates 0 MB VRAM & compiles 0 shaders unless enabled!

#include "config.h"
#include <d3d11.h>
#include <d3d11_1.h>
#include <string>
#include <cstdint>

namespace ol {

class RenderPipeline {
public:
    bool Init(ID3D11Device* device, ID3D11DeviceContext* ctx, const std::wstring& dllDir);
    void Shutdown();
    bool OnResize(uint32_t width, uint32_t height, DXGI_FORMAT backbufferFmt);

    bool ReloadAllShaders();

    // Runs optional post-process HDR (Auto-Exposure + Karis Bloom + ACES/AgX/Neutral Tonemap) and/or CAS
    // Allocates GPU resources LAZILY only when actually enabled (0 MB VRAM when off!).
    void Execute(ID3D11DeviceContext* ctx,
                 ID3D11Texture2D* backbufferTex,
                 ID3D11RenderTargetView* backbufferRTV,
                 ID3D11ShaderResourceView* depthSRV,
                 const LightingConfig& cfg,
                 float deltaTimeSec);

    bool IsInitialized() const { return m_initialized; }
    uint32_t GetWidth() const { return m_width; }
    uint32_t GetHeight() const { return m_height; }
    const std::string& GetLastCompileStatus() const { return m_lastCompileStatus; }

private:
    struct RenderTarget {
        ID3D11Texture2D* tex = nullptr;
        ID3D11RenderTargetView* rtv = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
        uint32_t w = 0;
        uint32_t h = 0;
        DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;

        bool Create(ID3D11Device* dev, uint32_t width, uint32_t height, DXGI_FORMAT format);
        void Release();
    };

    bool EnsureSharedStatesAndShaders();
    bool EnsureSceneCopy(uint32_t width, uint32_t height, DXGI_FORMAT bbFmt, DXGI_FORMAT rtvFmt);
    bool EnsureHdrAuxTargets(uint32_t width, uint32_t height);
    void ReleaseSizeDependentResources();
    void ReleaseHdrAuxTargets();
    bool CompileShaderPair(const std::wstring& diskName, const char* fallbackSrc,
                           const char* psEntry, ID3D11PixelShader** outPS);

    ID3D11Device* m_device = nullptr;
    std::wstring m_dllDir;
    std::wstring m_shaderDir;
    std::wstring m_cacheDir;
    bool m_initialized = false;
    bool m_gpuStatesReady = false;
    bool m_shadersCompiled = false;
    std::string m_lastCompileStatus = "Lazy (0 MB idle)";

    uint32_t m_width = 0;
    uint32_t m_height = 0;
    DXGI_FORMAT m_bbFormat = DXGI_FORMAT_UNKNOWN;
    uint32_t m_frameIndex = 0;

    // Shared pipeline states (lazily created only if Stage-1 HDR/CAS is enabled)
    ID3D11VertexShader*      m_fullscreenVS  = nullptr;
    ID3D11SamplerState*      m_linearClamp   = nullptr;
    ID3D11SamplerState*      m_pointClamp    = nullptr;
    ID3D11RasterizerState*   m_rsNoCull      = nullptr;
    ID3D11DepthStencilState* m_dsDisable     = nullptr;
    ID3D11BlendState*        m_bsOpaque      = nullptr;
    ID3D11Buffer*            m_frameCB       = nullptr;
    ID3D11ShaderResourceView* m_dummyBlackSRV = nullptr;
    ID3D11Texture2D*          m_dummyBlackTex = nullptr;

    // HDR + Bloom + CAS Pixel Shaders (compiled lazily via DXBC cache!)
    ID3D11PixelShader* m_psLumInit     = nullptr;
    ID3D11PixelShader* m_psLumAdapt    = nullptr;
    ID3D11PixelShader* m_psBloomBright = nullptr;
    ID3D11PixelShader* m_psBloomDown   = nullptr;
    ID3D11PixelShader* m_psBloomUp     = nullptr;
    ID3D11PixelShader* m_psTonemap     = nullptr;
    ID3D11PixelShader* m_psFXAACas     = nullptr;

    // Minimal lazy render targets (ONLY allocated when HDR/CAS is enabled!)
    RenderTarget m_sceneCopy;
    static constexpr int kBloomMips = 5;
    RenderTarget m_bloomMips[kBloomMips];
    RenderTarget m_bloomUpMips[kBloomMips];
    RenderTarget m_lumDown64;
    RenderTarget m_lumAdapt[2];
    bool m_hdrAuxReady = false;
    bool m_lumAdaptValid = false;
    DXGI_FORMAT m_sceneCopySrvFmt = DXGI_FORMAT_UNKNOWN;
    uint32_t m_hdrAuxW = 0;
    uint32_t m_hdrAuxH = 0;
};

} // namespace ol
