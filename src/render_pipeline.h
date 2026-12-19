#pragma once
#include "config.h"
#include "ibl_generator.h"
#include <d3d11.h>
#include <string>
#include <cstdint>

namespace ol {

class RenderPipeline {
public:
    bool Init(ID3D11Device* device, ID3D11DeviceContext* ctx, const std::wstring& dllDir);
    void Shutdown();
    bool OnResize(uint32_t width, uint32_t height, DXGI_FORMAT backbufferFmt);

    bool ReloadAllShaders();

    // Runs the complete lighting + GTAO + HDR Bloom/Tonemap + TAA/FXAA/CAS pipeline on backbuffer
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

    bool CreateSizeDependentResources(uint32_t width, uint32_t height, DXGI_FORMAT bbFmt);
    void ReleaseSizeDependentResources();
    bool CompileShaderPair(const std::wstring& diskName, const char* fallbackSrc,
                           const char* psEntry, ID3D11PixelShader** outPS);

    ID3D11Device* m_device = nullptr;
    std::wstring m_dllDir;
    std::wstring m_shaderDir;
    bool m_initialized = false;
    std::string m_lastCompileStatus = "Not compiled";

    uint32_t m_width = 0;
    uint32_t m_height = 0;
    DXGI_FORMAT m_bbFormat = DXGI_FORMAT_UNKNOWN;
    uint32_t m_frameIndex = 0;

    IBLGenerator m_ibl;

    // Shared pipeline states
    ID3D11VertexShader* m_fullscreenVS = nullptr;
    ID3D11SamplerState* m_linearClamp = nullptr;
    ID3D11SamplerState* m_pointClamp = nullptr;
    ID3D11RasterizerState* m_rsNoCull = nullptr;
    ID3D11DepthStencilState* m_dsDisable = nullptr;
    ID3D11BlendState* m_bsOpaque = nullptr;
    ID3D11Buffer* m_frameCB = nullptr;

    // Pixel shaders
    ID3D11PixelShader* m_psDepthNorm = nullptr;       // Linear depth + view-space normal reconstruction
    ID3D11PixelShader* m_psGTAO = nullptr;            // Dual-zone horizon-based GTAO
    ID3D11PixelShader* m_psGTAOBlurH = nullptr;       // Depth-aware bilateral blur H
    ID3D11PixelShader* m_psGTAOBlurV = nullptr;       // Depth-aware bilateral blur V + Temporal blend
    ID3D11PixelShader* m_psLightingIBL = nullptr;     // PBR + IBL sky ambient/specular + aerial fog
    ID3D11PixelShader* m_psLumInit = nullptr;         // Log-luminance downsample
    ID3D11PixelShader* m_psLumAdapt = nullptr;        // 1x1 eye adaptation exponential smoothing
    ID3D11PixelShader* m_psBloomBright = nullptr;     // Karis-average anti-firefly brightpass
    ID3D11PixelShader* m_psBloomDown = nullptr;       // 13-tap Kawase/Jimenez downsample
    ID3D11PixelShader* m_psBloomUp = nullptr;         // 9-tap tent upsample + accumulate
    ID3D11PixelShader* m_psTonemap = nullptr;         // Auto-exposure + Bloom combine + ACES/AgX/Neutral + Grade
    ID3D11PixelShader* m_psTemporalAA = nullptr;      // YCoCg variance-clipped temporal blend
    ID3D11PixelShader* m_psFXAACas = nullptr;         // FXAA 3.11 + FidelityFX CAS + Split-Screen / Debug View

    // Size-dependent render targets
    RenderTarget m_sceneCopy;       // Exact format copy of backbuffer with SRV
    RenderTarget m_linearDepthNorm; // RGBA16F: xyz = view-space normal, w = linear depth (meters)
    RenderTarget m_aoRaw;           // R16F: raw GTAO
    RenderTarget m_aoBlurTemp;      // R16F: bilateral H temp
    RenderTarget m_aoHistory[2];    // R16F: ping-pong temporal AO
    RenderTarget m_hdrLit;          // RGBA16F: HDR linear lit + AO + IBL + fog
    static constexpr int kBloomMips = 5;
    RenderTarget m_bloomMips[kBloomMips];
    RenderTarget m_bloomUpMips[kBloomMips];
    RenderTarget m_lumDown64;       // R16F 64x64
    RenderTarget m_lumAdapt[2];     // R16F 1x1 ping-pong adapted exposure
    RenderTarget m_tonemapped;      // RGBA16F post-tonemap ldr/hdr-clean
    RenderTarget m_taaHistory[2];   // RGBA16F ping-pong temporal color
    ID3D11ShaderResourceView* m_dummyBlackSRV = nullptr;
    ID3D11Texture2D* m_dummyBlackTex = nullptr;
};

} // namespace ol
