#include "shader_tracker.h"
#include "logger.h"
#include "dxbc_cache.h"
#include "embedded_shaders.h"
#include "embedded_overrides.h"
#include <d3dcompiler.h>
#include <cstdio>
#include <cstring>
#include <windows.h>

namespace ol {

void ShaderTracker::Init(const std::wstring& dllDir) {
    m_dllDir = dllDir;
    m_overrideDir = dllDir + L"\\open_lighting\\overrides";
    m_dumpDir = dllDir + L"\\open_lighting\\dump";
    m_cacheDir = dllDir + L"\\open_lighting\\cache";
    CreateDirectoryW((dllDir + L"\\open_lighting").c_str(), nullptr);
    CreateDirectoryW(m_overrideDir.c_str(), nullptr);
    CreateDirectoryW(m_dumpDir.c_str(), nullptr);
    CreateDirectoryW(m_cacheDir.c_str(), nullptr);
}

void ShaderTracker::Shutdown() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_fastOverrideCounts[0] = 0;
    m_fastOverrideCounts[1] = 0;
    m_fastOverrideActive.store(0, std::memory_order_release);
    InterlockedExchange(&m_autoTonemapCount, 0);
    m_mainComposeRainyPS = nullptr;
    m_mainComposeSunnyPS = nullptr;
    m_mainComposeNonPlanarRainPS = nullptr;
    m_mainFogPS = nullptr;
    m_mainTonemapOffPS = nullptr;
    m_mainTonemapOnPS = nullptr;
    m_mainTonemapZoomPS = nullptr;
    m_mainTonemapRainPS = nullptr;
    m_mainTonemapSimplePS = nullptr;
    m_foliageWorldPS1 = nullptr;
    m_foliageWorldPS2 = nullptr;
    m_preAAPreparePS  = nullptr;
    m_finalScaleBlitPS = nullptr;
    InterlockedExchange(&m_p2GbufferCount, 0);
    InterlockedExchange(&m_roadRippleCount, 0);
    for (auto& kv : m_shaders) {
        if (kv.second.overridePS) {
            kv.second.overridePS->Release();
            kv.second.overridePS = nullptr;
        }
    }
    for (ID3D11PixelShader* ps : m_retiredOverrides) {
        if (ps) ps->Release();
    }
    m_retiredOverrides.clear();
    m_shaders.clear();
    m_currentPasses.clear();
    m_lastCapturedPasses.clear();
}

void ShaderTracker::RebuildFastOverrideTableLocked() {
    const int cur = m_fastOverrideActive.load(std::memory_order_relaxed);
    const int next = 1 - cur;
    long count = 0;
    for (const auto& kv : m_shaders) {
        if (kv.second.overridePS && count < (long)kMaxFastOverrides) {
            m_fastOverrides[next][count].orig = kv.first;
            m_fastOverrides[next][count].repl = kv.second.overridePS;
            count++;
        }
    }
    m_fastOverrideCounts[next] = count;
    m_fastOverrideActive.store(next, std::memory_order_release);
}

std::string ShaderTracker::ComputeDXBCHash(const void* bytecode, size_t length) {
    if (!bytecode || length < 20) return "invalid";
    const uint8_t* p = static_cast<const uint8_t*>(bytecode);
    char buf[64];
    // Standard DXBC container: bytes 0..3 == "DXBC", bytes 4..19 == 16-byte MD5 checksum
    if (p[0] == 'D' && p[1] == 'X' && p[2] == 'B' && p[3] == 'C') {
        uint32_t h0, h1, h2, h3;
        std::memcpy(&h0, p + 4, 4);
        std::memcpy(&h1, p + 8, 4);
        std::memcpy(&h2, p + 12, 4);
        std::memcpy(&h3, p + 16, 4);
        snprintf(buf, sizeof(buf), "%08x-%08x-%08x-%08x", h0, h1, h2, h3);
        return std::string(buf);
    }
    // Fallback FNV-1a 64-bit hash for non-DXBC bytecode
    uint64_t fnv = 14695981039346656037ULL;
    for (size_t i = 0; i < length; ++i) {
        fnv ^= p[i];
        fnv *= 1099511628211ULL;
    }
    snprintf(buf, sizeof(buf), "fnv-%016llx", (unsigned long long)fnv);
    return std::string(buf);
}

bool ShaderTracker::CheckAndCompileOverride(const std::string& hash, ShaderStage stage, ID3DBlob** outBlob) {
    if (!outBlob || hash.empty()) return false;
    *outBlob = nullptr;

    const char* embeddedHlsl = nullptr;
    for (size_t i = 0; i < kEmbeddedOverrideCount; ++i) {
        if (hash == kEmbeddedOverrides[i].hash) {
            embeddedHlsl = kEmbeddedOverrides[i].hlsl;
            break;
        }
    }

    std::wstring wHash(hash.begin(), hash.end());
    std::wstring hlslPath = m_overrideDir + L"\\" + wHash + L".hlsl";
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    const bool diskExists = (GetFileAttributesExW(hlslPath.c_str(), GetFileExInfoStandard, &fad) != 0);
    bool diskNewer = false;
    if (diskExists) {
        ULARGE_INTEGER u{};
        u.LowPart  = fad.ftLastWriteTime.dwLowDateTime;
        u.HighPart = fad.ftLastWriteTime.dwHighDateTime;
        diskNewer = (u.QuadPart > kEmbeddedBuildFileTime + 20000000ULL);
    }

    if (!diskExists && !embeddedHlsl) {
        return false;
    }

    const char* target = (stage == ShaderStage::Vertex) ? "vs_5_0" :
                         (stage == ShaderStage::Pixel)  ? "ps_5_0" : "cs_5_0";
    ID3DBlob* errBlob = nullptr;
    HRESULT hr = E_FAIL;

    if (diskExists && (diskNewer || !embeddedHlsl)) {
        hr = D3DCompileFromFile(
            hlslPath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
            "main", target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, outBlob, &errBlob);
        if (SUCCEEDED(hr)) {
            if (errBlob) errBlob->Release();
            Logger::Info("Loaded custom HLSL shader override for %s (%s)", hash.c_str(), target);
            std::lock_guard<std::mutex> lock(m_mutex);
            m_overrideCount++;
            return true;
        }
        Logger::Error("Override disk compile failed for %s: %s",
                      hash.c_str(),
                      errBlob ? (const char*)errBlob->GetBufferPointer() : "unknown");
        if (errBlob) { errBlob->Release(); errBlob = nullptr; }
        if (!embeddedHlsl) return false;
    }

    if (embeddedHlsl) {
        hr = CompileHLSLCached(
            m_cacheDir, embeddedHlsl, std::strlen(embeddedHlsl), hash.c_str(),
            "main", target, D3DCOMPILE_OPTIMIZATION_LEVEL3, outBlob, &errBlob);
        if (FAILED(hr)) {
            Logger::Error("Embedded override compile failed for %s: %s",
                          hash.c_str(),
                          errBlob ? (const char*)errBlob->GetBufferPointer() : "unknown");
            if (errBlob) errBlob->Release();
            return false;
        }
        if (errBlob) errBlob->Release();
        if (diskExists) {
            Logger::Info("Loaded embedded V22.4 HLSL override for %s (skipped older disk file)", hash.c_str());
        } else {
            Logger::Info("Loaded embedded V22.4 HLSL override for %s (%s)", hash.c_str(), target);
        }
        std::lock_guard<std::mutex> lock(m_mutex);
        m_overrideCount++;
        return true;
    }
    return false;
}

void ShaderTracker::RegisterShader(void* shaderPtr, ShaderStage stage, const void* bytecode, size_t length, bool overridden, ID3D11PixelShader* overridePS) {
    if (!shaderPtr || !bytecode || length == 0) return;
    TrackedShader info;
    info.dxbcHash = ComputeDXBCHash(bytecode, length);
    info.stage = stage;
    info.bytecodeSize = length;
    info.hasOverride = overridden || (overridePS != nullptr);
    info.overridePS = overridePS;
    if (length <= 262144) {
        info.bytecode.assign((const uint8_t*)bytecode, (const uint8_t*)bytecode + length);
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    if (stage == ShaderStage::Pixel) {
        // Clear any stale role bindings if D3D11 recycled this pointer address for a new shader
        if (m_mainComposeRainyPS == shaderPtr)        m_mainComposeRainyPS = nullptr;
        if (m_mainComposeSunnyPS == shaderPtr)        m_mainComposeSunnyPS = nullptr;
        if (m_mainComposeNonPlanarRainPS == shaderPtr) m_mainComposeNonPlanarRainPS = nullptr;
        if (m_mainFogPS == shaderPtr)                 m_mainFogPS = nullptr;
        if (m_mainTonemapOffPS == shaderPtr)          m_mainTonemapOffPS = nullptr;
        if (m_mainTonemapOnPS == shaderPtr)           m_mainTonemapOnPS = nullptr;
        if (m_mainTonemapZoomPS == shaderPtr)         m_mainTonemapZoomPS = nullptr;
        if (m_mainTonemapRainPS == shaderPtr)         m_mainTonemapRainPS = nullptr;
        if (m_mainTonemapSimplePS == shaderPtr)       m_mainTonemapSimplePS = nullptr;
        if (m_foliageWorldPS1 == shaderPtr)           m_foliageWorldPS1 = nullptr;
        if (m_foliageWorldPS2 == shaderPtr)           m_foliageWorldPS2 = nullptr;
        if (m_preAAPreparePS == shaderPtr)            m_preAAPreparePS = nullptr;
        if (m_finalScaleBlitPS == shaderPtr)          m_finalScaleBlitPS = nullptr;
        auto erasePtrFromArr = [](void** arr, volatile long& cntRef, void* ptr) {
            long cnt = cntRef;
            for (long i = 0; i < cnt; ++i) {
                if (arr[i] == ptr) {
                    arr[i] = arr[cnt - 1];
                    arr[cnt - 1] = nullptr;
                    InterlockedExchange(&cntRef, cnt - 1);
                    break;
                }
            }
        };
        erasePtrFromArr(m_p2GbufferPS, m_p2GbufferCount, shaderPtr);
        erasePtrFromArr(m_roadRipplePS, m_roadRippleCount, shaderPtr);
        erasePtrFromArr(m_autoTonemapPS, m_autoTonemapCount, shaderPtr);

        if (info.dxbcHash == "24f840f1-e1e252f6-55862bd2-9b53d1c9") {
            m_mainComposeRainyPS = shaderPtr;
        } else if (info.dxbcHash == "6c5eb047-15da8dc7-70ea3bc8-891d3104") {
            m_mainComposeSunnyPS = shaderPtr;
        } else if (info.dxbcHash == "747b5579-2f94fb3e-e7dec3b2-fceefdfd") {
            m_mainComposeNonPlanarRainPS = shaderPtr;
        } else if (info.dxbcHash == "99d7c8e7-4e11513a-92b2d1a8-6a6cd104") {
            m_mainFogPS = shaderPtr;
        } else if (info.dxbcHash == "79a2a2f2-8c74cd3a-d72e855d-773f8625") {
            m_mainTonemapOffPS = shaderPtr;
        } else if (info.dxbcHash == "4b560ac1-f93ee82e-fb6a77c8-74c683b7") {
            m_mainTonemapOnPS = shaderPtr;
        } else if (info.dxbcHash == "9fcad288-3169f75e-c958c31b-ee8db8c5") {
            m_mainTonemapZoomPS = shaderPtr;
        } else if (info.dxbcHash == "fafa556a-5e4a7458-c6e8b2bd-0e7c5f7c") {
            m_mainTonemapRainPS = shaderPtr;
        } else if (info.dxbcHash == "337e268a-536aaaca-64174e6d-1e055285") {
            m_mainTonemapSimplePS = shaderPtr;
        } else if (info.dxbcHash == "1d656a5d-12cc4e6d-7888e01c-5aef19fe") {
            m_foliageWorldPS1 = shaderPtr;
        } else if (info.dxbcHash == "a761133a-cf396c94-4c52f1ea-a375d132") {
            m_foliageWorldPS2 = shaderPtr;
        } else if (info.dxbcHash == "a7d091c8-9f069c86-2f1d45b6-973271c1") {
            m_preAAPreparePS = shaderPtr;
        } else if (info.dxbcHash == "ef1e816c-156cbe82-897fb01c-544d6bca") {
            m_finalScaleBlitPS = shaderPtr;
        } else if (
            // V20.2 + V21.0 P2.5 Native ETS2 1.62 Material Overrides (30 shaders covering >2,500 .rfx!)
            // 1. Player Truck Paint (eut2.truckpaint* — 7 variants incl. alpha-cutout & flipflake)
            info.dxbcHash == "6ff10d0c-05678a80-84261808-afa71def" ||
            info.dxbcHash == "b6fe2e12-d6150d17-a9bd773b-48227389" ||
            info.dxbcHash == "630964a6-92a248b8-843722a3-16385e09" ||
            info.dxbcHash == "58c5a7bf-b94d96af-b3c28071-396a9735" ||
            info.dxbcHash == "1a93bc49-cff85a28-ca63e870-0f23869f" ||
            info.dxbcHash == "b95f514d-2b27f4a9-30b98445-1b3db90f" ||
            info.dxbcHash == "bad925c7-0d0bed58-41116688-2a921c82" ||
            // 2. NPC AI Vehicles, Oclu Trim & Chrome/Rims (eut2.dif.spec.*add.env* — 5 variants)
            info.dxbcHash == "c92c7c22-f70cb3c9-d2d02d6d-9760efe9" ||
            info.dxbcHash == "a5577dee-2174eaca-0198eb19-60b5feaa" ||
            info.dxbcHash == "0dfea3b9-00aa8561-54893bce-4988110a" ||
            info.dxbcHash == "b388f80f-30928f25-32a57c15-1a8890d9" ||
            info.dxbcHash == "36af737f-c63e7d55-c025a670-80372af5" ||
            // 3. Roads & New DLC Parallax/Heightmap/Clodblend/Masked Terrain (7 variants w/ G-Buffer Rain Ripples!)
            info.dxbcHash == "a459050a-de4fdcd9-fa78a174-a7648d7e" ||
            info.dxbcHash == "97590f0c-06a0bb41-1d0070d4-493d9b2f" ||
            info.dxbcHash == "ce21bcc7-ff36c27d-aab3e2fa-ad64beb4" ||
            info.dxbcHash == "18e8e355-8eeac1b5-d475b889-06313532" ||
            info.dxbcHash == "7b1325b0-8c7c940c-07ba0ca8-da9fec9b" ||
            info.dxbcHash == "5491a45a-60ecdc52-90ede0b0-2cfb9831" ||
            info.dxbcHash == "0979e750-067bbe6c-d4dd47e8-e9dbd827" ||
            // 4. General Buildings / Concrete / Bridges / Lamps (507 .rfx!)
            info.dxbcHash == "b67da69f-f026275b-ee64a79a-32ca5a22" ||
            // 5. Foliage / Leaves (eut2.leaves* — ALL 4 core variants covering 100% of all 40 leaf types!)
            info.dxbcHash == "a9d39be8-36e81145-ea37a2fc-9e5a8bad" ||
            info.dxbcHash == "438d1a63-447e789a-21aea10a-407feace" ||
            info.dxbcHash == "11171dca-81aac5f6-1a9f9ab2-4cf93fd8" ||
            info.dxbcHash == "98d79536-36df965d-63a2af0d-fb0deb1c" ||
            // 6. Wet-Cohesive Road Decals (decalpost — 3 variants covering 416 .rfx!)
            info.dxbcHash == "b97c44a3-49f67c39-b76a9c05-d3ed2127" ||
            info.dxbcHash == "a5aa1c2d-6137ad37-6a913e27-a555d6e0" ||
            info.dxbcHash == "3cc84c95-a5a158b3-809f047c-056d7b38" ||
            // 7. European Water (defpost — rivers, lakes & blended streams)
            info.dxbcHash == "342baf55-c28630f7-9b40fef1-e1da0d1e" ||
            info.dxbcHash == "7c426dbc-c722318c-924578b7-c5550775" ||
            // 8. Automotive & Architectural Glass (transparent MRT — ALL 3 variants covering 18/18 .rfx!)
            info.dxbcHash == "f8ac351d-4440200e-3e8ef573-a3ab0b2d" ||
            info.dxbcHash == "871b1663-d45f3b72-9b875869-7eadf19c" ||
            info.dxbcHash == "06a6da24-f77e4f3b-aef1546a-63bfe7a0") {
            long cnt = m_p2GbufferCount;
            bool exists = false;
            for (long i = 0; i < cnt; ++i) {
                if (m_p2GbufferPS[i] == shaderPtr) { exists = true; break; }
            }
            if (!exists && cnt < (long)kMaxP2GbufferPS) {
                m_p2GbufferPS[cnt] = shaderPtr;
                InterlockedExchange(&m_p2GbufferCount, cnt + 1);
            }
            // V21.2: Track the 7 road/terrain defattr shaders separately for zero-latency VS CB0 forwarding!
            if (info.dxbcHash == "a459050a-de4fdcd9-fa78a174-a7648d7e" ||
                info.dxbcHash == "97590f0c-06a0bb41-1d0070d4-493d9b2f" ||
                info.dxbcHash == "ce21bcc7-ff36c27d-aab3e2fa-ad64beb4" ||
                info.dxbcHash == "18e8e355-8eeac1b5-d475b889-06313532" ||
                info.dxbcHash == "7b1325b0-8c7c940c-07ba0ca8-da9fec9b" ||
                info.dxbcHash == "5491a45a-60ecdc52-90ede0b0-2cfb9831" ||
                info.dxbcHash == "0979e750-067bbe6c-d4dd47e8-e9dbd827") {
                long rcnt = m_roadRippleCount;
                bool rex = false;
                for (long i = 0; i < rcnt; ++i) {
                    if (m_roadRipplePS[i] == shaderPtr) { rex = true; break; }
                }
                if (!rex && rcnt < (long)kMaxRoadRipplePS) {
                    m_roadRipplePS[rcnt] = shaderPtr;
                    InterlockedExchange(&m_roadRippleCount, rcnt + 1);
                }
            }
        }
    }
    auto it = m_shaders.find(shaderPtr);
    const bool hadOldOverride = (it != m_shaders.end() && it->second.overridePS != nullptr);
    if (hadOldOverride) {
        // Defer Release() until render-thread BeginFrame() so concurrent GetOverridePSFast() never sees a dangling ptr
        m_retiredOverrides.push_back(it->second.overridePS);
        it->second.overridePS = nullptr;
    }
    m_shaders[shaderPtr] = std::move(info);
    if (overridePS || hadOldOverride) {
        RebuildFastOverrideTableLocked();
    }
}

ID3D11PixelShader* ShaderTracker::GetOverridePSFast(ID3D11PixelShader* origPS) const {
    const int idx = m_fastOverrideActive.load(std::memory_order_acquire);
    const long cnt = m_fastOverrideCounts[idx];
    const FastOvEntry* tbl = m_fastOverrides[idx];
    for (long i = 0; i < cnt; ++i) {
        if (tbl[i].orig == (void*)origPS) {
            return tbl[i].repl;
        }
    }
    return nullptr;
}

int ShaderTracker::ReloadPixelOverrides(ID3D11Device* device) {
    if (!device) return 0;
    std::vector<std::pair<void*, std::string>> pixelShaders;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& kv : m_shaders) {
            if (kv.second.stage == ShaderStage::Pixel) {
                pixelShaders.emplace_back(kv.first, kv.second.dxbcHash);
            }
        }
    }
    int reloaded = 0;
    for (const auto& item : pixelShaders) {
        ID3DBlob* blob = nullptr;
        if (CheckAndCompileOverride(item.second, ShaderStage::Pixel, &blob) && blob) {
            ID3D11PixelShader* newPS = nullptr;
            HRESULT hr = device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &newPS);
            blob->Release();
            if (SUCCEEDED(hr) && newPS) {
                std::lock_guard<std::mutex> lock(m_mutex);
                auto it = m_shaders.find(item.first);
                if (it != m_shaders.end()) {
                    if (it->second.overridePS) {
                        m_retiredOverrides.push_back(it->second.overridePS);
                    }
                    it->second.overridePS = newPS;
                    it->second.hasOverride = true;
                    reloaded++;
                } else {
                    newPS->Release();
                }
            }
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        RebuildFastOverrideTableLocked();
    }
    Logger::Info("Hot-reloaded %d native ETS2 pixel shader overrides.", reloaded);
    return reloaded;
}

void ShaderTracker::BeginFrame(uint32_t frameNumber) {
    std::vector<ID3D11PixelShader*> toRelease;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_retiredOverrides.empty()) {
            toRelease.swap(m_retiredOverrides);
        }
        if (m_capturingFrame) {
            m_lastCapturedPasses = std::move(m_currentPasses);
            m_currentPasses.clear();
            m_capturingFrame = false;
            Logger::Info("Captured %zu draw passes on frame %u.", m_lastCapturedPasses.size(), m_frameNumber);
        }
        m_frameNumber = frameNumber;
        if (m_captureRequested) {
            m_captureRequested = false;
            m_capturingFrame = true;
            m_currentPasses.clear();
            m_currentPasses.reserve(1024);
        }
    }
    // Safe on render thread between frames
    for (ID3D11PixelShader* ps : toRelease) {
        if (ps) ps->Release();
    }
}

void ShaderTracker::RecordDraw(ID3D11VertexShader* vs, ID3D11PixelShader* ps,
                               uint32_t elemCount, uint32_t numRTVs,
                               uint32_t rtW, uint32_t rtH, DXGI_FORMAT rtFmt,
                               bool hasDSV, uint32_t dsvW, uint32_t dsvH) {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::string vsHash = "none";
    std::string psHash = "none";
    if (vs) {
        auto it = m_shaders.find(vs);
        if (it != m_shaders.end()) {
            it->second.drawCount++;
            it->second.lastFrameUsed = m_frameNumber;
            vsHash = it->second.dxbcHash;
        }
    }
    if (ps) {
        void* lookupPS = (void*)ps;
        const int idx = m_fastOverrideActive.load(std::memory_order_acquire);
        const long cnt = m_fastOverrideCounts[idx];
        const FastOvEntry* tbl = m_fastOverrides[idx];
        for (long i = 0; i < cnt; ++i) {
            if (tbl[i].repl == ps) {
                lookupPS = tbl[i].orig;
                break;
            }
        }
        auto it = m_shaders.find(lookupPS);
        if (it != m_shaders.end()) {
            it->second.drawCount++;
            it->second.lastFrameUsed = m_frameNumber;
            psHash = it->second.dxbcHash;
        }
    }
    if (m_capturingFrame && m_currentPasses.size() < 16384) {
        PassRecord rec;
        rec.drawIndex = (uint32_t)m_currentPasses.size();
        rec.vsHash = std::move(vsHash);
        rec.psHash = std::move(psHash);
        rec.indexOrVertexCount = elemCount;
        rec.numRTVs = numRTVs;
        rec.rtWidth = rtW;
        rec.rtHeight = rtH;
        rec.rtFormat = rtFmt;
        rec.hasDSV = hasDSV;
        rec.dsvWidth = dsvW;
        rec.dsvHeight = dsvH;
        m_currentPasses.push_back(std::move(rec));
    }
}

std::string ShaderTracker::GetShaderHash(void* shaderPtr) const {
    if (!shaderPtr) return {};
    std::lock_guard<std::mutex> lock(m_mutex);
    void* lookup = shaderPtr;
    const int idx = m_fastOverrideActive.load(std::memory_order_acquire);
    const long cnt = m_fastOverrideCounts[idx];
    const FastOvEntry* tbl = m_fastOverrides[idx];
    for (long i = 0; i < cnt; ++i) {
        if ((void*)tbl[i].repl == shaderPtr) {
            lookup = tbl[i].orig;
            break;
        }
    }
    auto it = m_shaders.find(lookup);
    if (it != m_shaders.end()) return it->second.dxbcHash;
    return {};
}

bool ShaderTracker::GetShaderBytecode(void* shaderPtr, std::vector<uint8_t>& outBytes) const {
    if (!shaderPtr) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_shaders.find(shaderPtr);
    if (it != m_shaders.end() && !it->second.bytecode.empty()) {
        outBytes = it->second.bytecode;
        return true;
    }
    return false;
}

bool ShaderTracker::DumpCapturedFrameToDisk() {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::wstring reportPath = m_dumpDir + L"\\frame_passes.txt";
    FILE* fp = _wfopen(reportPath.c_str(), L"w");
    if (!fp) return false;

    fprintf(fp, "# OpenETS2Lighting Captured Frame Passes (count=%zu)\n", m_lastCapturedPasses.size());
    fprintf(fp, "# DrawIdx | Count | RTVs | RT_Size | RT_Fmt | DSV_Size | VS_DXBC_Hash | PS_DXBC_Hash\n");
    for (const auto& p : m_lastCapturedPasses) {
        fprintf(fp, "%04u | %7u | %u | %4ux%-4u | fmt=%3d | %4ux%-4u | VS=%s | PS=%s\n",
                p.drawIndex, p.indexOrVertexCount, p.numRTVs,
                p.rtWidth, p.rtHeight, (int)p.rtFormat,
                p.hasDSV ? p.dsvWidth : 0, p.hasDSV ? p.dsvHeight : 0,
                p.vsHash.c_str(), p.psHash.c_str());
    }
    fclose(fp);

    // Also dump disassembled HLSL/ASM of shaders used in recent frames using D3DDisassemble
    int dumped = 0;
    for (const auto& kv : m_shaders) {
        const auto& s = kv.second;
        if (s.bytecode.empty() || s.drawCount == 0) continue;
        std::wstring prefix = (s.stage == ShaderStage::Vertex) ? L"vs_" : L"ps_";
        std::wstring whash(s.dxbcHash.begin(), s.dxbcHash.end());
        std::wstring asmPath = m_dumpDir + L"\\" + prefix + whash + L".asm";

        ID3DBlob* disasm = nullptr;
        if (SUCCEEDED(D3DDisassemble(s.bytecode.data(), s.bytecode.size(),
                                     D3D_DISASM_ENABLE_DEFAULT_VALUE_PRINTS, nullptr, &disasm)) && disasm) {
            FILE* af = _wfopen(asmPath.c_str(), L"wb");
            if (af) {
                fwrite(disasm->GetBufferPointer(), 1, disasm->GetBufferSize(), af);
                fclose(af);
                dumped++;
            }
            disasm->Release();
        }
    }
    Logger::Info("Dumped %zu passes and %d shader disassemblies to open_lighting\\dump\\", m_lastCapturedPasses.size(), dumped);
    return true;
}

bool ShaderTracker::RegisterAutoTonemapPS(void* ps) {
    if (!ps) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (ps == m_mainTonemapOffPS || ps == m_mainTonemapOnPS || ps == m_mainTonemapZoomPS || ps == m_mainTonemapRainPS || ps == m_mainTonemapSimplePS) return false;
    long cnt = m_autoTonemapCount;
    for (long i = 0; i < cnt; ++i) {
        if (m_autoTonemapPS[i] == ps) return false;
    }
    if (cnt >= (long)kMaxAutoTonemap) return false;
    m_autoTonemapPS[cnt] = ps;
    InterlockedExchange(&m_autoTonemapCount, cnt + 1);
    return true;
}

bool ShaderTracker::DumpSingleShaderToDisk(void* shaderPtr, const std::string& filePrefix) {
    if (!shaderPtr) return false;
    std::vector<uint8_t> bytes;
    std::string hash;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_shaders.find(shaderPtr);
        if (it == m_shaders.end() || it->second.bytecode.empty()) return false;
        bytes = it->second.bytecode;
        hash  = it->second.dxbcHash;
    }
    ID3DBlob* disasm = nullptr;
    if (FAILED(D3DDisassemble(bytes.data(), bytes.size(),
                              D3D_DISASM_ENABLE_DEFAULT_VALUE_PRINTS, nullptr, &disasm)) || !disasm) {
        return false;
    }
    std::wstring wPrefix(filePrefix.begin(), filePrefix.end());
    std::wstring wHash(hash.begin(), hash.end());
    std::wstring asmPath = m_dumpDir + L"\\" + wPrefix + wHash + L".asm";
    bool ok = false;
    FILE* af = _wfopen(asmPath.c_str(), L"wb");
    if (af) {
        fwrite(disasm->GetBufferPointer(), 1, disasm->GetBufferSize(), af);
        fclose(af);
        ok = true;
    }
    disasm->Release();
    return ok;
}

std::vector<PassRecord> ShaderTracker::GetLastCapturedPasses() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_lastCapturedPasses;
}

size_t ShaderTracker::GetTrackedShaderCount() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_shaders.size();
}

size_t ShaderTracker::GetOverrideCount() const {
    const int idx = m_fastOverrideActive.load(std::memory_order_acquire);
    return static_cast<size_t>(m_fastOverrideCounts[idx]);
}

} // namespace ol
