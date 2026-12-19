#pragma once
#include <d3d11.h>
#include <unordered_map>
#include <vector>
#include <mutex>
#include <cstdint>

namespace ol {

struct DepthPassInfo {
    int passIndex = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint32_t drawCalls = 0;
    uint64_t totalVertices = 0;
    bool clearedMidFrame = false;
    bool selected = false;
};

struct DepthCandidateStats {
    ID3D11Texture2D* texture = nullptr; // non-owning key
    uint32_t width = 0;
    uint32_t height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint32_t drawCalls = 0;
    uint64_t totalVertices = 0;
};

class DepthCapture {
public:
    void Init(ID3D11Device* device);
    void Shutdown();
    void OnResize(uint32_t backbufferWidth, uint32_t backbufferHeight);

    void BeginFrame(int depthPassOverride = -1);

    // Called from hooked Draw / DrawIndexed when a DSV is bound
    void OnDrawWithDSV(ID3D11DeviceContext* ctx, ID3D11DepthStencilView* dsv, uint32_t vertexOrIndexCount);

    // Called BEFORE ClearDepthStencilView executes:
    // Snapshots completed pass if it beats current best score, then RESETS stats for that DSV
    // so subsequent passes reusing the same DSV (e.g. Main Scene after Rain Reflection) are tracked cleanly!
    void OnBeforeClearDSV(ID3D11DeviceContext* ctx, ID3D11DepthStencilView* dsv, UINT clearFlags);

    // Called right before our post/lighting pipeline runs at Present:
    // Evaluates all intact post-clear depth passes and overwrites any earlier low-res snapshot (like Rain Reflection)!
    void CaptureBestAtPresent(ID3D11DeviceContext* ctx);

    ID3D11ShaderResourceView* GetDepthSRV() const { return m_depthCopySRV; }
    bool HasValidDepth() const { return m_hasDepthThisFrame && m_depthCopySRV != nullptr; }
    uint32_t GetCapturedWidth() const { return m_copyWidth; }
    uint32_t GetCapturedHeight() const { return m_copyHeight; }
    DXGI_FORMAT GetCapturedSourceFormat() const { return m_copySrcFormat; }
    uint32_t GetBestDrawCount() const { return m_capturedDraws; }
    int GetSelectedPassIndex() const { return m_selectedPassIndex; }
    std::vector<DepthPassInfo> GetLastFramePasses() const;

private:
    bool IsAspectCompatible(uint32_t w, uint32_t h) const;
    // Higher score strictly prefers full-resolution main scene depth over low-res planar rain reflections!
    uint64_t ComputePassScore(uint32_t w, uint32_t h, uint32_t drawCalls, uint64_t totalVertices, int passIndex) const;
    bool EnsureCopyTexture(DXGI_FORMAT srcFormat, uint32_t w, uint32_t h);
    bool CopyDepthTexture(ID3D11DeviceContext* ctx, ID3D11Texture2D* srcTex);

    ID3D11Device* m_device = nullptr;
    uint32_t m_bbWidth = 0;
    uint32_t m_bbHeight = 0;
    int m_passOverride = -1;

    mutable std::mutex m_mutex;
    std::unordered_map<ID3D11Texture2D*, DepthCandidateStats> m_activeCandidates;
    std::vector<ID3D11Texture2D*> m_heldTextures; // AddRef'd for lifetime within current frame
    std::vector<DepthPassInfo> m_currentPasses;
    std::vector<DepthPassInfo> m_lastFramePasses;

    ID3D11Texture2D* m_depthCopyTex = nullptr;
    ID3D11ShaderResourceView* m_depthCopySRV = nullptr;
    uint32_t m_copyWidth = 0;
    uint32_t m_copyHeight = 0;
    DXGI_FORMAT m_copySrcFormat = DXGI_FORMAT_UNKNOWN;

    bool m_hasDepthThisFrame = false;
    uint64_t m_capturedScore = 0;
    uint32_t m_capturedDraws = 0;
    int m_selectedPassIndex = -1;
    uint64_t m_knownBestTier = 0; // Persists across frames (reset on resize) to avoid copying low-res rain buffers mid-frame
};

} // namespace ol
