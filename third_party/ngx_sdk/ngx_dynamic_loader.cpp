// Clean-room MinGW-compatible dynamic NVIDIA NGX Core (_nvngx.dll) loader for DirectX 11.
// Uses NVIDIA's official NGX Core discovery order (AppDir -> Registry NGXCore -> DriverStore fallback)
// and forwards the standard NVSDK_NGX_D3D11_* C API directly to _nvngx.dll (no MSVC static .lib needed!).

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dxgi.h>
#include <d3d11.h>
#include <mutex>
#include <string>
#include <cwchar>

#include "include/nvsdk_ngx.h"
#include "include/nvsdk_ngx_defs.h"
#include "include/nvsdk_ngx_params.h"

namespace {

std::mutex g_ngxLoaderMutex;
HMODULE    g_ngxModule = nullptr;

using PFN_CORE_D3D11_Init_Ext = NVSDK_NGX_Result (NVSDK_CONV *)(
    unsigned long long InApplicationId,
    const wchar_t *InApplicationDataPath,
    ID3D11Device *InDevice,
    NVSDK_NGX_Version InSDKVersion,
    const NVSDK_NGX_FeatureCommonInfo *InFeatureInfo);

using PFN_CORE_D3D11_Init_ProjectID = NVSDK_NGX_Result (NVSDK_CONV *)(
    const char *InProjectId,
    NVSDK_NGX_EngineType InEngineType,
    const char *InEngineVersion,
    const wchar_t *InApplicationDataPath,
    ID3D11Device *InDevice,
    NVSDK_NGX_Version InSDKVersion,
    const NVSDK_NGX_FeatureCommonInfo *InFeatureInfo);

using PFN_CORE_D3D11_Shutdown = NVSDK_NGX_Result (NVSDK_CONV *)(void);
using PFN_CORE_D3D11_Shutdown1 = NVSDK_NGX_Result (NVSDK_CONV *)(ID3D11Device *InDevice, unsigned int *OutNDevicesLeft);
using PFN_CORE_D3D11_GetParameters = NVSDK_NGX_Result (NVSDK_CONV *)(NVSDK_NGX_Parameter **OutParameters);
using PFN_CORE_D3D11_AllocateParameters = NVSDK_NGX_Result (NVSDK_CONV *)(NVSDK_NGX_Parameter **OutParameters);
using PFN_CORE_D3D11_GetCapabilityParameters = NVSDK_NGX_Result (NVSDK_CONV *)(NVSDK_NGX_Parameter **OutParameters);
using PFN_CORE_D3D11_DestroyParameters = NVSDK_NGX_Result (NVSDK_CONV *)(NVSDK_NGX_Parameter *InParameters);
using PFN_CORE_D3D11_GetScratchBufferSize = NVSDK_NGX_Result (NVSDK_CONV *)(NVSDK_NGX_Feature InFeatureId, const NVSDK_NGX_Parameter *InParameters, size_t *OutSizeInBytes);
using PFN_CORE_D3D11_CreateFeature = NVSDK_NGX_Result (NVSDK_CONV *)(ID3D11DeviceContext *InDevCtx, NVSDK_NGX_Feature InFeatureID, NVSDK_NGX_Parameter *InParameters, NVSDK_NGX_Handle **OutHandle);
using PFN_CORE_D3D11_ReleaseFeature = NVSDK_NGX_Result (NVSDK_CONV *)(NVSDK_NGX_Handle *InHandle);
using PFN_CORE_D3D11_EvaluateFeature = NVSDK_NGX_Result (NVSDK_CONV *)(ID3D11DeviceContext *InDevCtx, const NVSDK_NGX_Handle *InFeatureHandle, const NVSDK_NGX_Parameter *InParameters, PFN_NVSDK_NGX_ProgressCallback InCallback);
using PFN_CORE_D3D11_EvaluateFeature_C = NVSDK_NGX_Result (NVSDK_CONV *)(ID3D11DeviceContext *InDevCtx, const NVSDK_NGX_Handle *InFeatureHandle, const NVSDK_NGX_Parameter *InParameters, PFN_NVSDK_NGX_ProgressCallback_C InCallback);

struct NgxD3D11Api {
    PFN_CORE_D3D11_Init_Ext                Init_Ext = nullptr;
    PFN_CORE_D3D11_Init_ProjectID          Init_ProjectID = nullptr;
    PFN_CORE_D3D11_Shutdown                Shutdown = nullptr;
    PFN_CORE_D3D11_Shutdown1               Shutdown1 = nullptr;
    PFN_CORE_D3D11_GetParameters           GetParameters = nullptr;
    PFN_CORE_D3D11_AllocateParameters      AllocateParameters = nullptr;
    PFN_CORE_D3D11_GetCapabilityParameters GetCapabilityParameters = nullptr;
    PFN_CORE_D3D11_DestroyParameters       DestroyParameters = nullptr;
    PFN_CORE_D3D11_GetScratchBufferSize    GetScratchBufferSize = nullptr;
    PFN_CORE_D3D11_CreateFeature           CreateFeature = nullptr;
    PFN_CORE_D3D11_ReleaseFeature          ReleaseFeature = nullptr;
    PFN_CORE_D3D11_EvaluateFeature         EvaluateFeature = nullptr;
    PFN_CORE_D3D11_EvaluateFeature_C       EvaluateFeature_C = nullptr;
};

NgxD3D11Api g_api{};

bool ReadRegString(HKEY root, const wchar_t* subKey, const wchar_t* valName, std::wstring& out) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subKey, 0, KEY_READ | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS) {
        return false;
    }
    wchar_t buf[MAX_PATH * 2] = {};
    DWORD sz = sizeof(buf) - sizeof(wchar_t);
    DWORD type = 0;
    LONG r = RegQueryValueExW(key, valName, nullptr, &type, reinterpret_cast<LPBYTE>(buf), &sz);
    RegCloseKey(key);
    if (r != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || sz < sizeof(wchar_t)) {
        return false;
    }
    const size_t wcharCount = sz / sizeof(wchar_t);
    buf[wcharCount < (MAX_PATH * 2) ? wcharCount : (MAX_PATH * 2 - 1)] = L'\0';
    if (buf[0] == L'\0') return false;
    if (type == REG_EXPAND_SZ) {
        wchar_t expBuf[MAX_PATH * 4] = {};
        DWORD n = ExpandEnvironmentStringsW(buf, expBuf, MAX_PATH * 4);
        if (n > 0 && n < MAX_PATH * 4) {
            out = expBuf;
        } else {
            out = buf;
        }
    } else {
        out = buf;
    }
    while (!out.empty() && (out.back() == L'\\' || out.back() == L'/')) out.pop_back();
    return !out.empty();
}

HMODULE TryLoadFromDir(const std::wstring& dir) {
    if (dir.empty()) return nullptr;
    const wchar_t* names[2] = { L"\\_nvngx.dll", L"\\nvngx.dll" };
    for (const wchar_t* nm : names) {
        std::wstring full = dir + nm;
        if (GetFileAttributesW(full.c_str()) != INVALID_FILE_ATTRIBUTES) {
            HMODULE h = LoadLibraryExW(full.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
            if (h) return h;
        }
    }
    return nullptr;
}

bool EnsureNgxCoreLoadedLocked() {
    if (g_ngxModule && g_api.CreateFeature && g_api.EvaluateFeature) {
        return true;
    }

    // 1. Check directory of executable / DLL
    wchar_t exePath[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0) {
        std::wstring s(exePath);
        size_t p = s.find_last_of(L"\\/");
        if (p != std::wstring::npos) {
            g_ngxModule = TryLoadFromDir(s.substr(0, p));
        }
    }

    // 2. Official NVIDIA NGXCore registry locations
    if (!g_ngxModule) {
        const struct { const wchar_t* key; const wchar_t* val; } regCandidates[] = {
            { L"SYSTEM\\CurrentControlSet\\Services\\nvlddmkm\\Parameters\\NGXCore", L"NGXPath" },
            { L"SYSTEM\\CurrentControlSet\\Services\\nvlddmkm\\NGXCore",             L"NGXPath" },
            { L"SOFTWARE\\NVIDIA Corporation\\Global\\NGXCore",                      L"FullPath" },
        };
        for (const auto& c : regCandidates) {
            std::wstring dir;
            if (ReadRegString(HKEY_LOCAL_MACHINE, c.key, c.val, dir)) {
                g_ngxModule = TryLoadFromDir(dir);
                if (g_ngxModule) break;
            }
        }
    }

    // 3. Fallback: System32
    if (!g_ngxModule) {
        wchar_t sysDir[MAX_PATH] = {};
        if (GetSystemDirectoryW(sysDir, MAX_PATH) > 0) {
            g_ngxModule = TryLoadFromDir(sysDir);
        }
    }

    if (!g_ngxModule) return false;

    auto resolve = [&](const char* name) -> FARPROC {
        return GetProcAddress(g_ngxModule, name);
    };
    g_api.Init_Ext                = reinterpret_cast<PFN_CORE_D3D11_Init_Ext>(resolve("NVSDK_NGX_D3D11_Init_Ext"));
    g_api.Init_ProjectID          = reinterpret_cast<PFN_CORE_D3D11_Init_ProjectID>(resolve("NVSDK_NGX_D3D11_Init_ProjectID"));
    g_api.Shutdown                = reinterpret_cast<PFN_CORE_D3D11_Shutdown>(resolve("NVSDK_NGX_D3D11_Shutdown"));
    g_api.Shutdown1               = reinterpret_cast<PFN_CORE_D3D11_Shutdown1>(resolve("NVSDK_NGX_D3D11_Shutdown1"));
    g_api.GetParameters           = reinterpret_cast<PFN_CORE_D3D11_GetParameters>(resolve("NVSDK_NGX_D3D11_GetParameters"));
    g_api.AllocateParameters      = reinterpret_cast<PFN_CORE_D3D11_AllocateParameters>(resolve("NVSDK_NGX_D3D11_AllocateParameters"));
    g_api.GetCapabilityParameters = reinterpret_cast<PFN_CORE_D3D11_GetCapabilityParameters>(resolve("NVSDK_NGX_D3D11_GetCapabilityParameters"));
    g_api.DestroyParameters       = reinterpret_cast<PFN_CORE_D3D11_DestroyParameters>(resolve("NVSDK_NGX_D3D11_DestroyParameters"));
    g_api.GetScratchBufferSize    = reinterpret_cast<PFN_CORE_D3D11_GetScratchBufferSize>(resolve("NVSDK_NGX_D3D11_GetScratchBufferSize"));
    g_api.CreateFeature           = reinterpret_cast<PFN_CORE_D3D11_CreateFeature>(resolve("NVSDK_NGX_D3D11_CreateFeature"));
    g_api.ReleaseFeature          = reinterpret_cast<PFN_CORE_D3D11_ReleaseFeature>(resolve("NVSDK_NGX_D3D11_ReleaseFeature"));
    g_api.EvaluateFeature         = reinterpret_cast<PFN_CORE_D3D11_EvaluateFeature>(resolve("NVSDK_NGX_D3D11_EvaluateFeature"));
    g_api.EvaluateFeature_C       = reinterpret_cast<PFN_CORE_D3D11_EvaluateFeature_C>(resolve("NVSDK_NGX_D3D11_EvaluateFeature_C"));

    const bool ok = (g_api.CreateFeature != nullptr && g_api.EvaluateFeature != nullptr && g_api.ReleaseFeature != nullptr);
    if (!ok) {
        FreeLibrary(g_ngxModule);
        g_ngxModule = nullptr;
        g_api = {};
    }
    return ok;
}

} // namespace

extern "C" {

NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_D3D11_Init(
    unsigned long long InApplicationId,
    const wchar_t *InApplicationDataPath,
    ID3D11Device *InDevice,
    const NVSDK_NGX_FeatureCommonInfo *InFeatureInfo,
    NVSDK_NGX_Version InSDKVersion) {
    std::lock_guard<std::mutex> lock(g_ngxLoaderMutex);
    if (!EnsureNgxCoreLoadedLocked() || !g_api.Init_Ext) return NVSDK_NGX_Result_FAIL_FeatureNotSupported;
    return g_api.Init_Ext(InApplicationId, InApplicationDataPath, InDevice, InSDKVersion, InFeatureInfo);
}

NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_D3D11_Init_with_ProjectID(
    const char *InProjectId,
    NVSDK_NGX_EngineType InEngineType,
    const char *InEngineVersion,
    const wchar_t *InApplicationDataPath,
    ID3D11Device *InDevice,
    const NVSDK_NGX_FeatureCommonInfo *InFeatureInfo,
    NVSDK_NGX_Version InSDKVersion) {
    std::lock_guard<std::mutex> lock(g_ngxLoaderMutex);
    if (!EnsureNgxCoreLoadedLocked() || !g_api.Init_ProjectID) return NVSDK_NGX_Result_FAIL_FeatureNotSupported;
    return g_api.Init_ProjectID(InProjectId, InEngineType, InEngineVersion, InApplicationDataPath, InDevice, InSDKVersion, InFeatureInfo);
}

NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_D3D11_Shutdown(void) {
    std::lock_guard<std::mutex> lock(g_ngxLoaderMutex);
    if (!g_api.Shutdown) return NVSDK_NGX_Result_Success;
    return g_api.Shutdown();
}

NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_D3D11_Shutdown1(ID3D11Device *InDevice) {
    std::lock_guard<std::mutex> lock(g_ngxLoaderMutex);
    if (g_api.Shutdown1) {
        unsigned int nDevicesLeft = 0;
        return g_api.Shutdown1(InDevice, &nDevicesLeft);
    }
    if (g_api.Shutdown) return g_api.Shutdown();
    return NVSDK_NGX_Result_Success;
}

NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_D3D11_GetParameters(NVSDK_NGX_Parameter **OutParameters) {
    if (!g_api.GetParameters) return NVSDK_NGX_Result_FAIL_NotInitialized;
    return g_api.GetParameters(OutParameters);
}

NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_D3D11_AllocateParameters(NVSDK_NGX_Parameter **OutParameters) {
    if (!g_api.AllocateParameters) return NVSDK_NGX_Result_FAIL_NotInitialized;
    return g_api.AllocateParameters(OutParameters);
}

NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_D3D11_GetCapabilityParameters(NVSDK_NGX_Parameter **OutParameters) {
    if (!g_api.GetCapabilityParameters) return NVSDK_NGX_Result_FAIL_NotInitialized;
    return g_api.GetCapabilityParameters(OutParameters);
}

NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_D3D11_DestroyParameters(NVSDK_NGX_Parameter *InParameters) {
    if (!g_api.DestroyParameters) return NVSDK_NGX_Result_FAIL_NotInitialized;
    return g_api.DestroyParameters(InParameters);
}

NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_D3D11_GetScratchBufferSize(
    NVSDK_NGX_Feature InFeatureId,
    const NVSDK_NGX_Parameter *InParameters,
    size_t *OutSizeInBytes) {
    if (!g_api.GetScratchBufferSize) return NVSDK_NGX_Result_FAIL_NotInitialized;
    return g_api.GetScratchBufferSize(InFeatureId, InParameters, OutSizeInBytes);
}

NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_D3D11_CreateFeature(
    ID3D11DeviceContext *InDevCtx,
    NVSDK_NGX_Feature InFeatureID,
    NVSDK_NGX_Parameter *InParameters,
    NVSDK_NGX_Handle **OutHandle) {
    if (!g_api.CreateFeature) return NVSDK_NGX_Result_FAIL_NotInitialized;
    return g_api.CreateFeature(InDevCtx, InFeatureID, InParameters, OutHandle);
}

NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_D3D11_ReleaseFeature(NVSDK_NGX_Handle *InHandle) {
    if (!g_api.ReleaseFeature) return NVSDK_NGX_Result_FAIL_NotInitialized;
    return g_api.ReleaseFeature(InHandle);
}

NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_D3D11_EvaluateFeature(
    ID3D11DeviceContext *InDevCtx,
    const NVSDK_NGX_Handle *InFeatureHandle,
    const NVSDK_NGX_Parameter *InParameters,
    PFN_NVSDK_NGX_ProgressCallback InCallback) {
    if (!g_api.EvaluateFeature) return NVSDK_NGX_Result_FAIL_NotInitialized;
    return g_api.EvaluateFeature(InDevCtx, InFeatureHandle, InParameters, InCallback);
}

NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_D3D11_EvaluateFeature_C(
    ID3D11DeviceContext *InDevCtx,
    const NVSDK_NGX_Handle *InFeatureHandle,
    const NVSDK_NGX_Parameter *InParameters,
    PFN_NVSDK_NGX_ProgressCallback_C InCallback) {
    if (g_api.EvaluateFeature_C) {
        return g_api.EvaluateFeature_C(InDevCtx, InFeatureHandle, InParameters, InCallback);
    }
    if (!g_api.EvaluateFeature) return NVSDK_NGX_Result_FAIL_NotInitialized;
    return g_api.EvaluateFeature(InDevCtx, InFeatureHandle, InParameters, nullptr);
}

// Standard C parameter wrappers forwarding directly into NVSDK_NGX_Parameter virtual interface
void NVSDK_CONV NVSDK_NGX_Parameter_SetULL(NVSDK_NGX_Parameter *p, const char *n, unsigned long long v) { if (p) p->Set(n, v); }
void NVSDK_CONV NVSDK_NGX_Parameter_SetF  (NVSDK_NGX_Parameter *p, const char *n, float v)              { if (p) p->Set(n, v); }
void NVSDK_CONV NVSDK_NGX_Parameter_SetD  (NVSDK_NGX_Parameter *p, const char *n, double v)             { if (p) p->Set(n, v); }
void NVSDK_CONV NVSDK_NGX_Parameter_SetUI (NVSDK_NGX_Parameter *p, const char *n, unsigned int v)       { if (p) p->Set(n, v); }
void NVSDK_CONV NVSDK_NGX_Parameter_SetI  (NVSDK_NGX_Parameter *p, const char *n, int v)                { if (p) p->Set(n, v); }
void NVSDK_CONV NVSDK_NGX_Parameter_SetVoidPointer(NVSDK_NGX_Parameter *p, const char *n, void *v)      { if (p) p->Set(n, v); }
void NVSDK_CONV NVSDK_NGX_Parameter_SetD3d11Resource(NVSDK_NGX_Parameter *p, const char *n, ID3D11Resource *v) { if (p) p->Set(n, v); }

NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_Parameter_GetULL(NVSDK_NGX_Parameter *p, const char *n, unsigned long long *v) { return p ? p->Get(n, v) : NVSDK_NGX_Result_FAIL_InvalidParameter; }
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_Parameter_GetF  (NVSDK_NGX_Parameter *p, const char *n, float *v)              { return p ? p->Get(n, v) : NVSDK_NGX_Result_FAIL_InvalidParameter; }
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_Parameter_GetD  (NVSDK_NGX_Parameter *p, const char *n, double *v)             { return p ? p->Get(n, v) : NVSDK_NGX_Result_FAIL_InvalidParameter; }
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_Parameter_GetUI (NVSDK_NGX_Parameter *p, const char *n, unsigned int *v)       { return p ? p->Get(n, v) : NVSDK_NGX_Result_FAIL_InvalidParameter; }
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_Parameter_GetI  (NVSDK_NGX_Parameter *p, const char *n, int *v)                { return p ? p->Get(n, v) : NVSDK_NGX_Result_FAIL_InvalidParameter; }
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_Parameter_GetVoidPointer(NVSDK_NGX_Parameter *p, const char *n, void **v)      { return p ? p->Get(n, v) : NVSDK_NGX_Result_FAIL_InvalidParameter; }
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_Parameter_GetD3d11Resource(NVSDK_NGX_Parameter *p, const char *n, ID3D11Resource **v) { return p ? p->Get(n, v) : NVSDK_NGX_Result_FAIL_InvalidParameter; }

const wchar_t* NVSDK_CONV GetNGXResultAsString(NVSDK_NGX_Result r) {
    switch (r) {
    case NVSDK_NGX_Result_Success:                       return L"Success";
    case NVSDK_NGX_Result_Fail:                          return L"Fail";
    case NVSDK_NGX_Result_FAIL_FeatureNotSupported:      return L"FeatureNotSupported";
    case NVSDK_NGX_Result_FAIL_PlatformError:            return L"PlatformError";
    case NVSDK_NGX_Result_FAIL_FeatureAlreadyExists:     return L"FeatureAlreadyExists";
    case NVSDK_NGX_Result_FAIL_FeatureNotFound:          return L"FeatureNotFound";
    case NVSDK_NGX_Result_FAIL_InvalidParameter:         return L"InvalidParameter";
    case NVSDK_NGX_Result_FAIL_ScratchBufferTooSmall:    return L"ScratchBufferTooSmall";
    case NVSDK_NGX_Result_FAIL_NotInitialized:           return L"NotInitialized";
    case NVSDK_NGX_Result_FAIL_UnsupportedInputFormat:   return L"UnsupportedInputFormat";
    case NVSDK_NGX_Result_FAIL_RWFlagMissing:            return L"RWFlagMissing";
    case NVSDK_NGX_Result_FAIL_MissingInput:             return L"MissingInput";
    case NVSDK_NGX_Result_FAIL_UnableToInitializeFeature:return L"UnableToInitializeFeature";
    case NVSDK_NGX_Result_FAIL_OutOfDate:                return L"OutOfDate";
    case NVSDK_NGX_Result_FAIL_OutOfGPUMemory:           return L"OutOfGPUMemory";
    case NVSDK_NGX_Result_FAIL_UnsupportedFormat:        return L"UnsupportedFormat";
    case NVSDK_NGX_Result_FAIL_UnableToWriteToAppDataPath:return L"UnableToWriteToAppDataPath";
    case NVSDK_NGX_Result_FAIL_UnsupportedParameter:     return L"UnsupportedParameter";
    case NVSDK_NGX_Result_FAIL_Denied:                   return L"Denied";
    default:                                             return L"UnknownNGXError";
    }
}

} // extern "C"
