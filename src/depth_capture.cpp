#include "depth_capture.h"
#include "logger.h"
#include <cmath>
#include <algorithm>

namespace ol {

namespace {
bool GetTypelessAndSRVFormat(DXGI_FORMAT srcFmt, DXGI_FORMAT& typelessFmt, DXGI_FORMAT& srvFmt) {
    switch (srcFmt) {
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_R32_FLOAT:
        typelessFmt = DXGI_FORMAT_R32_TYPELESS;
        srvFmt = DXGI_FORMAT_R32_FLOAT;
        return true;
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
        typelessFmt = DXGI_FORMAT_R24G8_TYPELESS;
        srvFmt = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        return true;
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
        typelessFmt = DXGI_FORMAT_R32G8X24_TYPELESS;
        srvFmt = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
        return true;
    case DXGI_FORMAT_D16_UNORM:
    case DXGI_FORMAT_R16_TYPELESS:
    case DXGI_FORMAT_R16_UNORM:
        typelessFmt = DXGI_FORMAT_R16_TYPELESS;
        srvFmt = DXGI_FORMAT_R16_UNORM;
        return true;
    default:
        return false;
    }
}
} // namespace

void DepthCapture::Init(ID3D11Device* device) {
    m_device = device;
}

void DepthCapture::Shutdown() {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto* t : m_heldTextures) if (t) t->Release();
    m_heldTextures.clear();
    if (m_depthCopySRV) { m_depthCopySRV->Release(); m_depthCopySRV = nullptr; }
    if (m_depthCopyTex) { m_depthCopyTex->Release(); m_depthCopyTex = nullptr; }
    m_activeCandidates.clear();
    m_currentPasses.clear();
    m_lastFramePasses.clear();
    m_device = nullptr;
}

void DepthCapture::OnResize(uint32_t backbufferWidth, uint32_t backbufferHeight) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_bbWidth = backbufferWidth;
    m_bbHeight = backbufferHeight;
    if (m_depthCopySRV) { m_depthCopySRV->Release(); m_depthCopySRV = nullptr; }
    if (m_depthCopyTex) { m_depthCopyTex->Release(); m_depthCopyTex = nullptr; }
    m_copyWidth = 0;
    m_copyHeight = 0;
    m_copySrcFormat = DXGI_FORMAT_UNKNOWN;
    m_knownBestTier = 0;
}

void DepthCapture::BeginFrame(int depthPassOverride) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_currentPasses.empty()) {
        m_lastFramePasses = std::move(m_currentPasses);
        m_currentPasses.clear();
    }
    for (auto* t : m_heldTextures) if (t) t->Release();
    m_heldTextures.clear();
    m_activeCandidates.clear();
    m_passOverride = depthPassOverride;
    m_hasDepthThisFrame = false;
    m_capturedScore = 0;
    m_capturedDraws = 0;
    m_selectedPassIndex = -1;
}

bool DepthCapture::IsAspectCompatible(uint32_t w, uint32_t h) const {
    if (w < 480 || h < 270) return false;
    if (m_bbWidth == 0 || m_bbHeight == 0) return true;
    // Accept normal widescreen aspect AND ETS2 200% asymmetric scaling (1x width x 2x height, e.g. 2560x2880)!
    float bbAspect = (float)m_bbWidth / (float)m_bbHeight;
    float texAspect = (float)w / (float)h;
    bool normalAspect = (std::fabs(bbAspect - texAspect) <= 0.12f);
    bool doubleHeightAspect = (w == m_bbWidth && h == m_bbHeight * 2);
    if (!normalAspect && !doubleHeightAspect) return false;
    float scaleW = (float)w / (float)m_bbWidth;
    return (scaleW >= 0.45f && scaleW <= 4.05f);
}

uint64_t DepthCapture::ComputePassScore(uint32_t w, uint32_t h, uint32_t drawCalls, uint64_t totalVertices, int passIndex) const {
    if (drawCalls < 3) return 0;

    // Resolution tier (top 4 bits) STRICTLY dominates everything else!
    // In ETS2/ATS rainy weather, Planar Rain Reflections render an upside-down scene at
    // lower resolution (e.g. 50% or 25% of screen), whereas the Main Scene renders at >= 100%
    // (exact backbuffer or 125%-400% scaling).
    uint64_t resTier = 1;
    if (m_bbWidth > 0 && m_bbHeight > 0) {
        if (w == m_bbWidth && h == m_bbHeight) {
            resTier = 4; // Exact backbuffer match
        } else if (w >= m_bbWidth && h >= m_bbHeight) {
            resTier = 5; // Supersampled main scene (ETS2 125%-400% scaling!)
        } else if (w >= (uint32_t)(m_bbWidth * 0.85f) && h >= (uint32_t)(m_bbHeight * 0.85f)) {
            resTier = 3;
        } else {
            resTier = 1; // Low-res (likely planar rain reflection or 50% scaling)
        }
    }

    // Within the same resolution tier:
    // Main exterior scene has high drawCalls & vertices; also give slight preference to later
    // substantial passes (>= 20 draws) if a full-res reflection ran before the main scene!
    uint64_t pixelAreaScore = std::min<uint64_t>((uint64_t)w * h / 4096ULL, 4095ULL);
    uint64_t drawScore = std::min<uint64_t>(drawCalls, 65535ULL);
    uint64_t vertScore = std::min<uint64_t>(totalVertices / 1024ULL, 65535ULL);
    uint64_t lateBonus = (drawCalls >= 20) ? (uint64_t)std::min(passIndex, 63) : 0ULL;

    // Pack: [resTier: 4 bits][pixelArea: 12 bits][drawScore: 20 bits][vertScore: 16 bits][lateBonus: 8 bits]
    return (resTier << 56) | (pixelAreaScore << 44) | (drawScore << 24) | (vertScore << 8) | lateBonus;
}

bool DepthCapture::EnsureCopyTexture(DXGI_FORMAT srcFormat, uint32_t w, uint32_t h) {
    if (!m_device) return false;
    DXGI_FORMAT typelessFmt = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT srvFmt = DXGI_FORMAT_UNKNOWN;
    if (!GetTypelessAndSRVFormat(srcFormat, typelessFmt, srvFmt)) return false;

    if (m_depthCopyTex && m_depthCopySRV &&
        m_copyWidth == w && m_copyHeight == h && m_copySrcFormat == typelessFmt) {
        return true;
    }

    if (m_depthCopySRV) { m_depthCopySRV->Release(); m_depthCopySRV = nullptr; }
    if (m_depthCopyTex) { m_depthCopyTex->Release(); m_depthCopyTex = nullptr; }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = typelessFmt;
    td.SampleDesc.Count = 1;
    td.SampleDesc.Quality = 0;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    HRESULT hr = m_device->CreateTexture2D(&td, nullptr, &m_depthCopyTex);
    if (FAILED(hr)) {
        Logger::Warn("DepthCapture: CreateTexture2D failed hr=0x%08X fmt=%d %ux%u", (unsigned)hr, (int)typelessFmt, w, h);
        return false;
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = srvFmt;
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MostDetailedMip = 0;
    sd.Texture2D.MipLevels = 1;

    hr = m_device->CreateShaderResourceView(m_depthCopyTex, &sd, &m_depthCopySRV);
    if (FAILED(hr)) {
        Logger::Warn("DepthCapture: CreateSRV failed hr=0x%08X srvFmt=%d", (unsigned)hr, (int)srvFmt);
        m_depthCopyTex->Release();
        m_depthCopyTex = nullptr;
        return false;
    }

    m_copyWidth = w;
    m_copyHeight = h;
    m_copySrcFormat = typelessFmt;
    Logger::Info("DepthCapture: Created SRV-readable depth copy %ux%u (typeless=%d, srv=%d)", w, h, (int)typelessFmt, (int)srvFmt);
    return true;
}

bool DepthCapture::CopyDepthTexture(ID3D11DeviceContext* ctx, ID3D11Texture2D* srcTex) {
    if (!ctx || !srcTex) return false;
    D3D11_TEXTURE2D_DESC desc{};
    srcTex->GetDesc(&desc);
    if (desc.SampleDesc.Count > 1) return false;
    if (!EnsureCopyTexture(desc.Format, desc.Width, desc.Height)) return false;

    if (desc.MipLevels == 1 && desc.ArraySize == 1) {
        ctx->CopyResource(m_depthCopyTex, srcTex);
    } else {
        ctx->CopySubresourceRegion(m_depthCopyTex, 0, 0, 0, 0, srcTex, 0, nullptr);
    }
    m_hasDepthThisFrame = true;
    return true;
}

void DepthCapture::OnDrawWithDSV(ID3D11DeviceContext* ctx, ID3D11DepthStencilView* dsv, uint32_t vertexOrIndexCount) {
    (void)ctx;
    if (!dsv || vertexOrIndexCount < 3) return;

    ID3D11Resource* res = nullptr;
    dsv->GetResource(&res);
    if (!res) return;

    ID3D11Texture2D* tex = nullptr;
    if (FAILED(res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&tex)) || !tex) {
        res->Release();
        return;
    }
    res->Release();

    D3D11_TEXTURE2D_DESC desc{};
    tex->GetDesc(&desc);
    if (desc.SampleDesc.Count == 1 && IsAspectCompatible(desc.Width, desc.Height)) {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_activeCandidates.find(tex);
        if (it == m_activeCandidates.end()) {
            tex->AddRef();
            m_heldTextures.push_back(tex);
            DepthCandidateStats st;
            st.texture = tex;
            st.width = desc.Width;
            st.height = desc.Height;
            st.format = desc.Format;
            st.drawCalls = 1;
            st.totalVertices = vertexOrIndexCount;
            m_activeCandidates.emplace(tex, st);
        } else {
            it->second.drawCalls++;
            it->second.totalVertices += vertexOrIndexCount;
        }
    }
    tex->Release();
}

void DepthCapture::OnBeforeClearDSV(ID3D11DeviceContext* ctx, ID3D11DepthStencilView* dsv, UINT clearFlags) {
    if (!ctx || !dsv || !(clearFlags & D3D11_CLEAR_DEPTH)) return;

    ID3D11Resource* res = nullptr;
    dsv->GetResource(&res);
    if (!res) return;

    ID3D11Texture2D* tex = nullptr;
    if (FAILED(res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&tex)) || !tex) {
        res->Release();
        return;
    }
    res->Release();

    bool shouldSnapshot = false;
    uint64_t passScore = 0;
    uint32_t passDraws = 0;
    int passIdx = -1;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_activeCandidates.find(tex);
        if (it != m_activeCandidates.end() && it->second.drawCalls >= 5) {
            auto& st = it->second;
            passIdx = (int)m_currentPasses.size();
            passScore = ComputePassScore(st.width, st.height, st.drawCalls, st.totalVertices, passIdx);
            passDraws = st.drawCalls;

            DepthPassInfo info;
            info.passIndex = passIdx;
            info.width = st.width;
            info.height = st.height;
            info.format = st.format;
            info.drawCalls = st.drawCalls;
            info.totalVertices = st.totalVertices;
            info.clearedMidFrame = true;

            if (m_passOverride >= 0) {
                shouldSnapshot = (passIdx == m_passOverride);
            } else {
                uint64_t tier = (passScore >> 56);
                // Skip mid-frame snapshot of low-res passes (e.g. Rain Reflections) once we know a full-res pass exists
                if (tier >= m_knownBestTier && (!m_hasDepthThisFrame || passScore > m_capturedScore)) {
                    shouldSnapshot = true;
                }
            }

            if (shouldSnapshot) {
                for (auto& p : m_currentPasses) p.selected = false;
                info.selected = true;
            }
            m_currentPasses.push_back(info);

            // CRITICAL: Reset counters for this DSV! If Prism3D clears a depth buffer after
            // Planar Rain Reflections and then draws the Main Scene into it, the Main Scene
            // will be recorded as a fresh pass and WILL beat the earlier rain-reflection pass!
            st.drawCalls = 0;
            st.totalVertices = 0;
        }
    }

    if (shouldSnapshot) {
        if (CopyDepthTexture(ctx, tex)) {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_capturedScore = passScore;
            m_capturedDraws = passDraws;
            m_selectedPassIndex = passIdx;
            m_knownBestTier = std::max(m_knownBestTier, passScore >> 56);
        }
    }
    tex->Release();
}

void DepthCapture::CaptureBestAtPresent(ID3D11DeviceContext* ctx) {
    if (!ctx) return;

    ID3D11Texture2D* bestTex = nullptr;
    uint64_t bestScore = 0;
    uint32_t bestDraws = 0;
    int bestPassIdx = -1;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        // Evaluate all active (un-cleared at Present) depth buffers as final passes
        for (const auto& kv : m_activeCandidates) {
            const auto& st = kv.second;
            if (st.drawCalls < 3) continue;

            int passIdx = (int)m_currentPasses.size();
            uint64_t score = ComputePassScore(st.width, st.height, st.drawCalls, st.totalVertices, passIdx);

            DepthPassInfo info;
            info.passIndex = passIdx;
            info.width = st.width;
            info.height = st.height;
            info.format = st.format;
            info.drawCalls = st.drawCalls;
            info.totalVertices = st.totalVertices;
            info.clearedMidFrame = false;

            bool wins = false;
            if (m_passOverride >= 0) {
                wins = (passIdx == m_passOverride);
            } else {
                // Compare against BOTH earlier mid-frame snapshots AND other Present candidates!
                uint64_t threshold = bestTex ? bestScore : m_capturedScore;
                wins = (!m_hasDepthThisFrame && !bestTex) || (score > threshold);
            }

            if (wins) {
                for (auto& p : m_currentPasses) p.selected = false;
                info.selected = true;
                if (bestTex) bestTex->Release();
                bestTex = st.texture;
                bestTex->AddRef();
                bestScore = score;
                bestDraws = st.drawCalls;
                bestPassIdx = passIdx;
            }
            m_currentPasses.push_back(info);
        }
    }

    if (bestTex) {
        if (CopyDepthTexture(ctx, bestTex)) {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_capturedScore = bestScore;
            m_capturedDraws = bestDraws;
            m_selectedPassIndex = bestPassIdx;
            m_knownBestTier = std::max(m_knownBestTier, bestScore >> 56);
        }
        bestTex->Release();
    }
}

std::vector<DepthPassInfo> DepthCapture::GetLastFramePasses() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_lastFramePasses;
}

} // namespace ol
