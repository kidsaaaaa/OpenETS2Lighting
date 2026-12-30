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
    bool IsMainComposeRainyPS(void* ps) const { return ps && ps == m_mainComposeRainyPS; }
    bool IsMainComposeSunnyPS(void* ps) const { return ps && ps == m_mainComposeSunnyPS; }
    bool IsMainComposeNonPlanarRainPS(void* ps) const { return ps && ps == m_mainComposeNonPlanarRainPS; }
    bool IsMainFogPS(void* ps) const { return ps && ps == m_mainFogPS; }
    bool IsMainTonemapPS(void* ps) const { return ps && (ps == m_mainTonemapOffPS || ps == m_mainTonemapOnPS || ps == m_mainTonemapZoomPS || ps == m_mainTonemapRainPS || ps == m_mainTonemapSimplePS); }
    bool IsAutoTonemapPS(void* ps) const {
        if (!ps) return false;
        long cnt = m_autoTonemapCount;
        for (long i = 0; i < cnt; ++i) {
            if (m_autoTonemapPS[i] == ps) return true;
        }
        return false;
    }
    bool IsFoliageWorldPS(void* ps) const { return ps && (ps == m_foliageWorldPS1 || ps == m_foliageWorldPS2); }
    bool IsPreAAPreparePS(void* ps) const { return ps && ps == m_preAAPreparePS; }
    bool IsFinalScaleBlitPS(void* ps) const { return ps && ps == m_finalScaleBlitPS; }
    bool IsP2GbufferMaterialPS(void* ps) const {
        if (!ps) return false;
        long cnt = m_p2GbufferCount;
        for (long i = 0; i < cnt; ++i) {
            if (m_p2GbufferPS[i] == ps) return true;
        }
        return false;
    }
    bool IsRoadRipplePS(void* ps) const {
        if (!ps) return false;
        long cnt = m_roadRippleCount;
        for (long i = 0; i < cnt; ++i) {
            if (m_roadRipplePS[i] == ps) return true;
        }
        return false;
    }
    size_t GetP2GbufferCount() const { return (size_t)m_p2GbufferCount; }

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

    // Double-buffered lock-free cache of active pixel shader overrides (zero torn reads under multi-threaded shader creation!)
    static constexpr size_t kMaxFastOverrides = 96;
    struct FastOvEntry {
        void* orig;
        ID3D11PixelShader* repl;
    };
    FastOvEntry m_fastOverrides[2][kMaxFastOverrides] = {};
    long m_fastOverrideCounts[2] = { 0, 0 };
    std::atomic<int> m_fastOverrideActive{ 0 };
    static constexpr size_t kMaxP2GbufferPS = 48;
    void* m_p2GbufferPS[kMaxP2GbufferPS] = {};
    volatile long m_p2GbufferCount = 0;
    static constexpr size_t kMaxRoadRipplePS = 12;
    void* m_roadRipplePS[kMaxRoadRipplePS] = {};
    volatile long m_roadRippleCount = 0;
    void* m_mainComposeRainyPS = nullptr;
    void* m_mainComposeSunnyPS = nullptr;
    void* m_mainComposeNonPlanarRainPS = nullptr;
    void* m_mainFogPS = nullptr;
    void* m_mainTonemapOffPS = nullptr;
    void* m_mainTonemapOnPS = nullptr;
    void* m_mainTonemapZoomPS = nullptr;
    void* m_mainTonemapRainPS = nullptr;
    void* m_mainTonemapSimplePS = nullptr;
    void* m_foliageWorldPS1 = nullptr;
    void* m_foliageWorldPS2 = nullptr;
    void* m_preAAPreparePS  = nullptr;
    void* m_finalScaleBlitPS = nullptr;
    static constexpr size_t kMaxAutoTonemap = 8;
    void* m_autoTonemapPS[kMaxAutoTonemap] = {};
    volatile long m_autoTonemapCount = 0;
    void RebuildFastOverrideTableLocked();
};

} // namespace ol
