#pragma once
#include <d3d11.h>
#include <dxgi1_2.h>
#include <string>

namespace ol {

class D3D11Hooks {
public:
    static bool Initialize(const std::wstring& dllDir);
    static void Shutdown();

    // Called from dxgi_proxy whenever a DXGIFactory is created by the game
    static void HookFactory(IDXGIFactory* factory);
    static void HookFactory2(IDXGIFactory2* factory2);

    // Directly hook a created swapchain & its owning D3D11 device/context
    static void OnSwapChainCreated(IDXGISwapChain* swapChain, IUnknown* deviceOrQueue);
};

} // namespace ol
