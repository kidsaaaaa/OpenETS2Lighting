#include "logger.h"
#include "d3d11_hooks.h"
#include <windows.h>
#include <dxgi1_3.h>
#include <string>
#include <mutex>

namespace {

HMODULE g_selfModule = nullptr;
HMODULE g_realDxgi = nullptr;
std::wstring g_dllDir;
std::mutex g_loadMutex;

using PFN_CreateDXGIFactory = HRESULT(WINAPI*)(REFIID, void**);
using PFN_CreateDXGIFactory1 = HRESULT(WINAPI*)(REFIID, void**);
using PFN_CreateDXGIFactory2 = HRESULT(WINAPI*)(UINT, REFIID, void**);
using PFN_DXGIDeclareAdapterRemovalSupport = HRESULT(WINAPI*)();
using PFN_DXGIGetDebugInterface1 = HRESULT(WINAPI*)(UINT, REFIID, void**);
using PFN_DXGID3D10CreateDevice = HRESULT(WINAPI*)(HMODULE, IDXGIFactory*, IDXGIAdapter*, UINT, void*, void**);
using PFN_DXGID3D10CreateLayeredDevice = HRESULT(WINAPI*)(void*, UINT, void*, REFIID, void**);
using PFN_DXGID3D10GetLayeredDeviceSize = SIZE_T(WINAPI*)(const void*, UINT);
using PFN_DXGID3D10RegisterLayers = HRESULT(WINAPI*)(const void*, UINT);

PFN_CreateDXGIFactory pCreateDXGIFactory = nullptr;
PFN_CreateDXGIFactory1 pCreateDXGIFactory1 = nullptr;
PFN_CreateDXGIFactory2 pCreateDXGIFactory2 = nullptr;
PFN_DXGIDeclareAdapterRemovalSupport pDXGIDeclareAdapterRemovalSupport = nullptr;
PFN_DXGIGetDebugInterface1 pDXGIGetDebugInterface1 = nullptr;
PFN_DXGID3D10CreateDevice pDXGID3D10CreateDevice = nullptr;
PFN_DXGID3D10CreateLayeredDevice pDXGID3D10CreateLayeredDevice = nullptr;
PFN_DXGID3D10GetLayeredDeviceSize pDXGID3D10GetLayeredDeviceSize = nullptr;
PFN_DXGID3D10RegisterLayers pDXGID3D10RegisterLayers = nullptr;

std::wstring GetModuleDir(HMODULE mod) {
    wchar_t buf[MAX_PATH] = {};
    GetModuleFileNameW(mod, buf, MAX_PATH);
    std::wstring s(buf);
    size_t pos = s.find_last_of(L"\\/");
    return (pos != std::wstring::npos) ? s.substr(0, pos) : L".";
}

void EnsureRealDxgiLoaded() {
    std::lock_guard<std::mutex> lock(g_loadMutex);
    if (g_realDxgi) return;

    // V22.4: Initialize logger & MinHook outside DllMain (zero file I/O or hooks under Windows Loader Lock!)
    static bool s_coreInited = false;
    if (!s_coreInited) {
        s_coreInited = true;
        ol::Logger::Init(g_dllDir);
        ol::Logger::Info("OpenETS2Lighting V22.4 dxgi.dll initialized.");
        ol::D3D11Hooks::Initialize(g_dllDir);
    }

    // Support optional ReShade chain-loading: if reshade\dxgi.dll exists next to us, chain it!
    std::wstring reshadePath = g_dllDir + L"\\reshade\\dxgi.dll";
    if (GetFileAttributesW(reshadePath.c_str()) != INVALID_FILE_ATTRIBUTES) {
        g_realDxgi = LoadLibraryW(reshadePath.c_str());
        if (g_realDxgi) {
            ol::Logger::Info("Chaining downstream reshade\\dxgi.dll");
        }
    }

    if (!g_realDxgi) {
        wchar_t sysDir[MAX_PATH] = {};
        GetSystemDirectoryW(sysDir, MAX_PATH);
        std::wstring sysDxgi = std::wstring(sysDir) + L"\\dxgi.dll";
        g_realDxgi = LoadLibraryW(sysDxgi.c_str());
        if (g_realDxgi) {
            ol::Logger::Info("Loaded System32\\dxgi.dll (%p)", g_realDxgi);
        } else {
            ol::Logger::Error("CRITICAL: Failed to load System32\\dxgi.dll!");
            return;
        }
    }

    pCreateDXGIFactory = (PFN_CreateDXGIFactory)GetProcAddress(g_realDxgi, "CreateDXGIFactory");
    pCreateDXGIFactory1 = (PFN_CreateDXGIFactory1)GetProcAddress(g_realDxgi, "CreateDXGIFactory1");
    pCreateDXGIFactory2 = (PFN_CreateDXGIFactory2)GetProcAddress(g_realDxgi, "CreateDXGIFactory2");
    pDXGIDeclareAdapterRemovalSupport = (PFN_DXGIDeclareAdapterRemovalSupport)GetProcAddress(g_realDxgi, "DXGIDeclareAdapterRemovalSupport");
    pDXGIGetDebugInterface1 = (PFN_DXGIGetDebugInterface1)GetProcAddress(g_realDxgi, "DXGIGetDebugInterface1");
    pDXGID3D10CreateDevice = (PFN_DXGID3D10CreateDevice)GetProcAddress(g_realDxgi, "DXGID3D10CreateDevice");
    pDXGID3D10CreateLayeredDevice = (PFN_DXGID3D10CreateLayeredDevice)GetProcAddress(g_realDxgi, "DXGID3D10CreateLayeredDevice");
    pDXGID3D10GetLayeredDeviceSize = (PFN_DXGID3D10GetLayeredDeviceSize)GetProcAddress(g_realDxgi, "DXGID3D10GetLayeredDeviceSize");
    pDXGID3D10RegisterLayers = (PFN_DXGID3D10RegisterLayers)GetProcAddress(g_realDxgi, "DXGID3D10RegisterLayers");
}

} // namespace

extern "C" {

HRESULT WINAPI Proxy_CreateDXGIFactory(REFIID riid, void** ppFactory) {
    EnsureRealDxgiLoaded();
    if (!pCreateDXGIFactory) return E_FAIL;
    HRESULT hr = pCreateDXGIFactory(riid, ppFactory);
    if (SUCCEEDED(hr) && ppFactory && *ppFactory) {
        IDXGIFactory* fac = nullptr;
        if (SUCCEEDED(((IUnknown*)(*ppFactory))->QueryInterface(__uuidof(IDXGIFactory), (void**)&fac)) && fac) {
            ol::D3D11Hooks::HookFactory(fac);
            fac->Release();
        }
    }
    return hr;
}

HRESULT WINAPI Proxy_CreateDXGIFactory1(REFIID riid, void** ppFactory) {
    EnsureRealDxgiLoaded();
    if (!pCreateDXGIFactory1) return E_FAIL;
    HRESULT hr = pCreateDXGIFactory1(riid, ppFactory);
    if (SUCCEEDED(hr) && ppFactory && *ppFactory) {
        IDXGIFactory* fac = nullptr;
        if (SUCCEEDED(((IUnknown*)(*ppFactory))->QueryInterface(__uuidof(IDXGIFactory), (void**)&fac)) && fac) {
            ol::D3D11Hooks::HookFactory(fac);
            fac->Release();
        }
    }
    return hr;
}

HRESULT WINAPI Proxy_CreateDXGIFactory2(UINT Flags, REFIID riid, void** ppFactory) {
    EnsureRealDxgiLoaded();
    if (!pCreateDXGIFactory2) return E_FAIL;
    HRESULT hr = pCreateDXGIFactory2(Flags, riid, ppFactory);
    if (SUCCEEDED(hr) && ppFactory && *ppFactory) {
        IDXGIFactory2* fac2 = nullptr;
        if (SUCCEEDED(((IUnknown*)(*ppFactory))->QueryInterface(__uuidof(IDXGIFactory2), (void**)&fac2)) && fac2) {
            ol::D3D11Hooks::HookFactory2(fac2);
            fac2->Release();
        }
    }
    return hr;
}

HRESULT WINAPI Proxy_DXGIDeclareAdapterRemovalSupport() {
    EnsureRealDxgiLoaded();
    return pDXGIDeclareAdapterRemovalSupport ? pDXGIDeclareAdapterRemovalSupport() : E_NOTIMPL;
}

HRESULT WINAPI Proxy_DXGIGetDebugInterface1(UINT Flags, REFIID riid, void** pDebug) {
    EnsureRealDxgiLoaded();
    return pDXGIGetDebugInterface1 ? pDXGIGetDebugInterface1(Flags, riid, pDebug) : E_NOTIMPL;
}

HRESULT WINAPI Proxy_DXGID3D10CreateDevice(HMODULE hModule, IDXGIFactory* pFactory, IDXGIAdapter* pAdapter, UINT Flags, void* pUnknown, void** ppDevice) {
    EnsureRealDxgiLoaded();
    return pDXGID3D10CreateDevice ? pDXGID3D10CreateDevice(hModule, pFactory, pAdapter, Flags, pUnknown, ppDevice) : E_NOTIMPL;
}

HRESULT WINAPI Proxy_DXGID3D10CreateLayeredDevice(void* a, UINT b, void* c, REFIID d, void** e) {
    EnsureRealDxgiLoaded();
    return pDXGID3D10CreateLayeredDevice ? pDXGID3D10CreateLayeredDevice(a, b, c, d, e) : E_NOTIMPL;
}

SIZE_T WINAPI Proxy_DXGID3D10GetLayeredDeviceSize(const void* a, UINT b) {
    EnsureRealDxgiLoaded();
    return pDXGID3D10GetLayeredDeviceSize ? pDXGID3D10GetLayeredDeviceSize(a, b) : 0;
}

HRESULT WINAPI Proxy_DXGID3D10RegisterLayers(const void* a, UINT b) {
    EnsureRealDxgiLoaded();
    return pDXGID3D10RegisterLayers ? pDXGID3D10RegisterLayers(a, b) : E_NOTIMPL;
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    (void)lpvReserved;
    if (fdwReason == DLL_PROCESS_ATTACH) {
        g_selfModule = hinstDLL;
        DisableThreadLibraryCalls(hinstDLL);
        g_dllDir = GetModuleDir(hinstDLL);
        // V22.4: Defer Logger/Config/MinHook init to first DXGI export call (outside Windows Loader Lock!)
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        // CRITICAL: When lpvReserved != nullptr, the process is terminating (ExitProcess).
        // Calling MinHook (SuspendThread/Toolhelp32), D3D11 Release(), SetWindowLongPtrW,
        // or FreeLibrary() under the Windows Loader Lock causes eurotrucks2.exe to deadlock
        // and hang Steam on "Stopping"! Only run full teardown on explicit FreeLibrary (lpvReserved == nullptr).
        if (lpvReserved == nullptr) {
            ol::D3D11Hooks::Shutdown();
            if (g_realDxgi) {
                FreeLibrary(g_realDxgi);
                g_realDxgi = nullptr;
            }
            ol::Logger::Shutdown();
        }
    }
    return TRUE;
}

} // extern "C"
