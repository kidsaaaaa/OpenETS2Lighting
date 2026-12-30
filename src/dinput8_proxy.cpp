// Companion DirectInput8 proxy bootstrapper for ETS2 / ATS (1.50 - 1.62+)
// Forwards all DirectInput8 calls to System32\dinput8.dll and hooks LoadLibraryW via MinHook
// so that even if a launcher/overlay requests System32\dxgi.dll by full path, our local dxgi.dll is loaded.

#include <windows.h>
#include <string>
#include <algorithm>
#include <cwctype>
#include <mutex>
#include "../third_party/minhook/include/MinHook.h"

namespace {

HMODULE g_realDinput8 = nullptr;
std::wstring g_dllDir;
std::wstring g_localDxgiPath;
std::mutex g_mutex;

using PFN_DirectInput8Create = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, void*);
using PFN_DllCanUnloadNow = HRESULT(WINAPI*)();
using PFN_DllGetClassObject = HRESULT(WINAPI*)(REFCLSID, REFIID, LPVOID*);
using PFN_DllRegisterServer = HRESULT(WINAPI*)();
using PFN_DllUnregisterServer = HRESULT(WINAPI*)();
using PFN_GetdfDIJoystick = const void*(WINAPI*)();
using PFN_LoadLibraryW = HMODULE(WINAPI*)(LPCWSTR);

PFN_DirectInput8Create pDirectInput8Create = nullptr;
PFN_DllCanUnloadNow pDllCanUnloadNow = nullptr;
PFN_DllGetClassObject pDllGetClassObject = nullptr;
PFN_DllRegisterServer pDllRegisterServer = nullptr;
PFN_DllUnregisterServer pDllUnregisterServer = nullptr;
PFN_GetdfDIJoystick pGetdfDIJoystick = nullptr;
PFN_LoadLibraryW oLoadLibraryW = nullptr;

thread_local bool g_inRedirect = false;

HMODULE WINAPI hkLoadLibraryW(LPCWSTR lpLibFileName);

std::wstring ToLower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return (wchar_t)std::towlower(c); });
    return s;
}

bool EndsWith(const std::wstring& s, const std::wstring& suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

void EnsureRealDinput8Loaded() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_realDinput8) return;
    wchar_t sysDir[MAX_PATH] = {};
    GetSystemDirectoryW(sysDir, MAX_PATH);
    std::wstring path = std::wstring(sysDir) + L"\\dinput8.dll";
    g_realDinput8 = LoadLibraryW(path.c_str());
    if (!g_realDinput8) return;
    pDirectInput8Create = (PFN_DirectInput8Create)GetProcAddress(g_realDinput8, "DirectInput8Create");
    pDllCanUnloadNow = (PFN_DllCanUnloadNow)GetProcAddress(g_realDinput8, "DllCanUnloadNow");
    pDllGetClassObject = (PFN_DllGetClassObject)GetProcAddress(g_realDinput8, "DllGetClassObject");
    pDllRegisterServer = (PFN_DllRegisterServer)GetProcAddress(g_realDinput8, "DllRegisterServer");
    pDllUnregisterServer = (PFN_DllUnregisterServer)GetProcAddress(g_realDinput8, "DllUnregisterServer");
    pGetdfDIJoystick = (PFN_GetdfDIJoystick)GetProcAddress(g_realDinput8, "GetdfDIJoystick");

    // V22.4: Install LoadLibraryW hook OUTSIDE DllMain (never under Windows Loader Lock!)
    static bool s_hookInstalled = false;
    if (!s_hookInstalled && MH_Initialize() == MH_OK) {
        HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
        if (k32) {
            void* fn = (void*)GetProcAddress(k32, "LoadLibraryW");
            if (fn && MH_CreateHook(fn, (void*)&hkLoadLibraryW, (void**)&oLoadLibraryW) == MH_OK) {
                MH_EnableHook(fn);
                s_hookInstalled = true;
            }
        }
    }
}

HMODULE WINAPI hkLoadLibraryW(LPCWSTR lpLibFileName) {
    if (!g_inRedirect && lpLibFileName && !g_localDxgiPath.empty()) {
        std::wstring low = ToLower(lpLibFileName);
        // Only redirect bare "dxgi.dll" or system32\dxgi.dll, NOT our own reshade\dxgi.dll or when called from our dxgi.dll!
        bool isBareDxgi = (low == L"dxgi.dll" || EndsWith(low, L"\\dxgi.dll") || EndsWith(low, L"/dxgi.dll"));
        bool isReshade = (low.find(L"reshade") != std::wstring::npos);
        bool isSystem = (low.find(L"\\system32\\dxgi.dll") != std::wstring::npos);
        if (isBareDxgi && !isReshade && !isSystem) {
            if (GetFileAttributesW(g_localDxgiPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
                g_inRedirect = true;
                HMODULE mod = oLoadLibraryW(g_localDxgiPath.c_str());
                g_inRedirect = false;
                if (mod) return mod;
            }
        }
    }
    return oLoadLibraryW(lpLibFileName);
}

} // namespace

extern "C" {

HRESULT WINAPI Proxy_DirectInput8Create(HINSTANCE hinst, DWORD dwVersion, REFIID riidltf, LPVOID* ppvOut, void* punkOuter) {
    EnsureRealDinput8Loaded();
    return pDirectInput8Create ? pDirectInput8Create(hinst, dwVersion, riidltf, ppvOut, punkOuter) : E_FAIL;
}

HRESULT WINAPI Proxy_DllCanUnloadNow() {
    EnsureRealDinput8Loaded();
    return pDllCanUnloadNow ? pDllCanUnloadNow() : S_FALSE;
}

HRESULT WINAPI Proxy_DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) {
    EnsureRealDinput8Loaded();
    return pDllGetClassObject ? pDllGetClassObject(rclsid, riid, ppv) : CLASS_E_CLASSNOTAVAILABLE;
}

HRESULT WINAPI Proxy_DllRegisterServer() {
    EnsureRealDinput8Loaded();
    return pDllRegisterServer ? pDllRegisterServer() : E_FAIL;
}

HRESULT WINAPI Proxy_DllUnregisterServer() {
    EnsureRealDinput8Loaded();
    return pDllUnregisterServer ? pDllUnregisterServer() : E_FAIL;
}

const void* WINAPI Proxy_GetdfDIJoystick() {
    EnsureRealDinput8Loaded();
    return pGetdfDIJoystick ? pGetdfDIJoystick() : nullptr;
}

DWORD WINAPI Proxy_OpenETS2_BootstrapMarker() {
    return 0x4F455453u; // 'OETS' — lets dxgi.dll distinguish our own optional bootstrapper from JRDevo dinput8.dll
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    (void)lpvReserved;
    if (fdwReason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinstDLL);
        wchar_t buf[MAX_PATH] = {};
        GetModuleFileNameW(hinstDLL, buf, MAX_PATH);
        std::wstring s(buf);
        size_t pos = s.find_last_of(L"\\/");
        g_dllDir = (pos != std::wstring::npos) ? s.substr(0, pos) : L".";
        g_localDxgiPath = g_dllDir + L"\\dxgi.dll";
        // V22.4: Never call MinHook (SuspendThread) under Loader Lock in DllMain!
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        // CRITICAL: Never call MinHook or FreeLibrary during process termination (lpvReserved != nullptr)
        // under the Windows Loader Lock — otherwise eurotrucks2.exe deadlocks on exit!
        if (lpvReserved == nullptr) {
            MH_DisableHook(MH_ALL_HOOKS);
            MH_Uninitialize();
            if (g_realDinput8) {
                FreeLibrary(g_realDinput8);
                g_realDinput8 = nullptr;
            }
        }
    }
    return TRUE;
}

} // extern "C"
