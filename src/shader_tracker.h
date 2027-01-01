#pragma once
#include <d3d11.h>
#include <string>
#include <vector>
#include <unordered_map>
#include <mutex>
#include <atomic>
#include <cstdint>

namespace ol {

enum class ShaderStage {
    Vertex,
    Pixel,
    Compute
};

struct TrackedShader {
    std::string dxbcHash; // 16-byte DXBC checksum formatted as xxxxxxxx-xxxxxxxx-xxxxxxxx-xxxxxxxx
    ShaderStage stage = ShaderStage::Pixel;
    size_t bytecodeSize = 0;
    bool hasOverride = false;
    ID3D11PixelShader* overridePS = nullptr; // Live-toggleable & F9 hot-reloadable replacement PS
    uint64_t drawCount = 0;
    uint32_t lastFrameUsed = 0;
    std::vector<uint8_t> bytecode; // Optional retained bytecode for dumping
};

struct PassRecord {
    uint32_t drawIndex = 0;
    std::string vsHash;
    std::string psHash;
    uint32_t indexOrVertexCount = 0;
    uint32_t numRTVs = 0;
    uint32_t rtWidth = 0;
    uint32_t rtHeight = 0;
    DXGI_FORMAT rtFormat = DXGI_FORMAT_UNKNOWN;
    bool hasDSV = false;
    uint32_t dsvWidth = 0;
    uint32_t dsvHeight = 0;
};

class ShaderTracker {
public:
    void Init(const std::wstring& dllDir);
    void Shutdown();

    // Extract DXBC MD5 hash from compiled shader bytecode (bytes 4..19)
    static std::string ComputeDXBCHash(const void* bytecode, size_t length);

    // Called from CreateVertexShader / CreatePixelShader hooks
    // Returns true and outputs overrideBlob if an HLSL override file exists in open_lighting\overrides\<hash>.hlsl
    bool CheckAndCompileOverride(const std::string& hash, ShaderStage stage, ID3DBlob** outBlob);

    void RegisterShader(void* shaderPtr, ShaderStage stage, const void* bytecode, size_t length, bool overridden, ID3D11PixelShader* overridePS = nullptr);

    // Ultra-fast lock-free lookup for hkPSSetShader (~2ns, zero mutex!)
    ID3D11PixelShader* GetOverridePSFast(ID3D11PixelShader* origPS) const;

    // Fast lock-free checks for ALL ETS2 1.62 main pipeline stages (Sunny + Planar Rain + Non-Planar Rain + Tonemap!)
    bool IsMainComposeRainyPS(void* ps) const { return ps && ps == m_mainComposeRainyPS.load(std::memory_order_acquire); }
    bool IsMainComposeSunnyPS(void* ps) const { return ps && ps == m_mainComposeSunnyPS.load(std::memory_order_acquire); }
    bool IsMainComposeNonPlanarRainPS(void* ps) const { return ps && ps == m_mainComposeNonPlanarRainPS.load(std::memory_order_acquire); }
    bool IsMainFogPS(void* ps) const { return ps && ps == m_mainFogPS.load(std::memory_order_acquire); }
    bool IsMainTonemapPS(void* ps) const {
        if (!ps) return false;
        long cnt = m_mainTonemapCount.load(std::memory_order_acquire);
        for (long i = 0; i < cnt; ++i) {
            if (m_mainTonemapPS[i].load(std::memory_order_relaxed) == ps) return true;
        }
        return false;
    }
    bool IsAutoTonemapPS(void* ps) const {
        if (!ps) return false;
        long cnt = m_autoTonemapCount.load(std::memory_order_acquire);
        for (long i = 0; i < cnt; ++i) {
            if (m_autoTonemapPS[i].load(std::memory_order_relaxed) == ps) return true;
        }
        return false;
    }
    bool IsFoliageWorldPS(void* ps) const {
        return ps && (ps == m_foliageWorldPS1.load(std::memory_order_acquire) ||
                      ps == m_foliageWorldPS2.load(std::memory_order_acquire));
    }
    bool IsPreAAPreparePS(void* ps) const { return ps && ps == m_preAAPreparePS.load(std::memory_order_acquire); }
    bool IsFinalScaleBlitPS(void* ps) const { return ps && ps == m_finalScaleBlitPS.load(std::memory_order_acquire); }
    bool IsP2GbufferMaterialPS(void* ps) const {
        if (!ps) return false;
        long cnt = m_p2GbufferCount.load(std::memory_order_acquire);
        for (long i = 0; i < cnt; ++i) {
            if (m_p2GbufferPS[i].load(std::memory_order_relaxed) == ps) return true;
        }
        return false;
    }
    bool IsRoadRipplePS(void* ps) const {
        if (!ps) return false;
        long cnt = m_roadRippleCount.load(std::memory_order_acquire);
        for (long i = 0; i < cnt; ++i) {
            if (m_roadRipplePS[i].load(std::memory_order_relaxed) == ps) return true;
        }
        return false;
    }
    // V22.5: Lock-free guaranteed Earth-Static vs Moving-Vehicle classifier for un-hijackable 6-DOF MV!
    bool IsStaticWorldPS(void* ps) const {
        if (!ps) return false;
        long cnt = m_staticWorldCount.load(std::memory_order_acquire);
        for (long i = 0; i < cnt; ++i) {
            if (m_staticWorldPS[i].load(std::memory_order_relaxed) == ps) return true;
        }
        return false;
    }
    bool IsVehiclePS(void* ps) const {
        if (!ps) return false;
        long cnt = m_vehicleCount.load(std::memory_order_acquire);
        for (long i = 0; i < cnt; ++i) {
            if (m_vehiclePS[i].load(std::memory_order_relaxed) == ps) return true;
        }
        return false;
    }
    // V23.0: Lock-free list of 13 G-Buffer overrides that output SV_Target4 (objId, svPos.z) for exact per-object 3D MV!
    bool IsObjMvPS(void* ps) const {
        if (!ps) return false;
        long cnt = m_objMvCount.load(std::memory_order_acquire);
        for (long i = 0; i < cnt; ++i) {
            if (m_objMvPS[i].load(std::memory_order_relaxed) == ps) return true;
        }
        return false;
    }
    size_t GetP2GbufferCount() const { return (size_t)m_p2GbufferCount.load(std::memory_order_acquire); }

    // V19.3: Register an auto-discovered extra def.tonemap permutation (e.g. wet-windshield / DOF) & dump its ASM once!
    bool RegisterAutoTonemapPS(void* ps);
    bool DumpSingleShaderToDisk(void* shaderPtr, const std::string& filePrefix);

    // Live F9 hot-reload of all open_lighting/overrides/<hash>.hlsl files!
    int ReloadPixelOverrides(ID3D11Device* device);

    // Frame pass capture for ETS2/ATS Inspector
    void BeginFrame(uint32_t frameNumber);
    void RequestCaptureNextFrame() { m_captureRequested = true; }
    bool IsCapturingThisFrame() const { return m_capturingFrame; }

    void RecordDraw(ID3D11VertexShader* vs, ID3D11PixelShader* ps,
                    uint32_t elemCount, uint32_t numRTVs,
                    uint32_t rtW, uint32_t rtH, DXGI_FORMAT rtFmt,
                    bool hasDSV, uint32_t dsvW, uint32_t dsvH);

    std::string GetShaderHash(void* shaderPtr) const;
    bool GetShaderBytecode(void* shaderPtr, std::vector<uint8_t>& outBytes) const;

    // Export captured frame pass log and DXBC shaders to open_lighting/dump
    bool DumpCapturedFrameToDisk();

    // UI inspection snapshots
    std::vector<PassRecord> GetLastCapturedPasses() const;
    size_t GetTrackedShaderCount() const;
    size_t GetOverrideCount() const;

private:
    std::wstring m_dllDir;
    std::wstring m_overrideDir;
    std::wstring m_dumpDir;
    std::wstring m_cacheDir;

    mutable std::mutex m_mutex;
    std::unordered_map<void*, TrackedShader> m_shaders;
    std::vector<ID3D11PixelShader*> m_retiredOverrides; // Deferred release on render thread (BeginFrame/Shutdown)
    std::vector<PassRecord> m_currentPasses;
    std::vector<PassRecord> m_lastCapturedPasses;

    uint32_t m_frameNumber = 0;
    bool m_captureRequested = false;
    bool m_capturingFrame = false;
    size_t m_overrideCount = 0;

    // V22.5 16-slot ring lock-free cache of active pixel shader overrides (eliminates 2-slot ABA tearing under MT shader creation!)
    static constexpr size_t kFastOverrideRing = 16;
    static constexpr size_t kMaxFastOverrides = 96;
    struct FastOvEntry {
        void* orig;
        ID3D11PixelShader* repl;
    };
    FastOvEntry m_fastOverrides[kFastOverrideRing][kMaxFastOverrides] = {};
    std::atomic<long> m_fastOverrideCounts[kFastOverrideRing] = {};
    std::atomic<int>  m_fastOverrideActive{ 0 };
    static constexpr size_t kMaxP2GbufferPS = 48;
    std::atomic<void*> m_p2GbufferPS[kMaxP2GbufferPS] = {};
    std::atomic<long>  m_p2GbufferCount{ 0 };
    static constexpr size_t kMaxRoadRipplePS = 12;
    std::atomic<void*> m_roadRipplePS[kMaxRoadRipplePS] = {};
    std::atomic<long>  m_roadRippleCount{ 0 };
    static constexpr size_t kMaxStaticWorldPS = 32;
    std::atomic<void*> m_staticWorldPS[kMaxStaticWorldPS] = {};
    std::atomic<long>  m_staticWorldCount{ 0 };
    static constexpr size_t kMaxVehiclePS = 24;
    std::atomic<void*> m_vehiclePS[kMaxVehiclePS] = {};
    std::atomic<long>  m_vehicleCount{ 0 };
    static constexpr size_t kMaxObjMvPS = 24;
    std::atomic<void*> m_objMvPS[kMaxObjMvPS] = {};
    std::atomic<long>  m_objMvCount{ 0 };
    std::atomic<void*> m_mainComposeRainyPS{ nullptr };
    std::atomic<void*> m_mainComposeSunnyPS{ nullptr };
    std::atomic<void*> m_mainComposeNonPlanarRainPS{ nullptr };
    std::atomic<void*> m_mainFogPS{ nullptr };
    static constexpr size_t kMaxMainTonemapPS = 16;
    std::atomic<void*> m_mainTonemapPS[kMaxMainTonemapPS] = {};
    std::atomic<long>  m_mainTonemapCount{ 0 };
    std::atomic<void*> m_foliageWorldPS1{ nullptr };
    std::atomic<void*> m_foliageWorldPS2{ nullptr };
    std::atomic<void*> m_preAAPreparePS{ nullptr };
    std::atomic<void*> m_finalScaleBlitPS{ nullptr };
    static constexpr size_t kMaxAutoTonemap = 8;
    std::atomic<void*> m_autoTonemapPS[kMaxAutoTonemap] = {};
    std::atomic<long>  m_autoTonemapCount{ 0 };
    void* ResolveOriginalPSLocked(void* ps) const;
    void RebuildFastOverrideTableLocked();
};

} // namespace ol
