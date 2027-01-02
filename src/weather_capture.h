#pragma once
#include "config.h"
#include "stage3_gi.h"
#include "dlss_engine.h"
#include <d3d11.h>
#include <dxgi.h>
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>

namespace ol {

struct ImageStats {
    float meanLum = 0.0f;       // 0..255 sRGB Rec.709 luminance mean
    float p05Lum = 0.0f;        // 5th percentile (shadow floor)
    float p50Lum = 0.0f;        // 50th percentile (midtone median)
    float p95Lum = 0.0f;        // 95th percentile (highlight ceiling)
    float crushBlackPct = 0.0f; // % pixels with luma < 8
    float clipWhitePct = 0.0f;  // % pixels with luma > 247
};

struct CapturedImage {
    uint32_t w = 0;
    uint32_t h = 0;
    std::vector<uint8_t> bgra; // 4 bytes/pixel BGRA8
};

enum class CaptureSuiteMode {
    CurrentOnly = 0, // Current scene only (Mod ON vs Vanilla OFF, no console required!)
    Quick6      = 1, // 6 key weather/time scenarios (~20s)
    Full10      = 2, // 10 comprehensive weather/time scenarios (~35s)
    DrtMatrix   = 3, // V27.2: Same-frame 8-mode DRT & Color Profile matrix verifier (~5s, no console!)
    FlickerDiag = 4, // V27.3: Consecutive-frame flicker capture + heatmap + 7-stage module isolation (~4s, no console!)
};

struct FlickerStats {
    float meanDelta = 0.0f;     // Global mean |F[t] - F[t-1]| (0..255)
    float p99Delta = 0.0f;      // 99th percentile per-pixel mean temporal delta
    float p999Delta = 0.0f;     // 99.9th percentile (thin horizon/road/wire flicker)
    float pctGt4 = 0.0f;        // % pixels with max frame-to-frame delta > 4
    float pctGt10 = 0.0f;       // % pixels with max frame-to-frame delta > 10 (visible flicker)
    float pctGt20 = 0.0f;       // % pixels with max frame-to-frame delta > 20 (hard strobe)
    float topMean = 0.0f;       // Top 30% band mean delta (sky/treetops)
    float midMean = 0.0f;       // Mid 40% band (30%..70% Y — distant road/horizon!)
    float botMean = 0.0f;       // Bottom 30% band (near road/cabin)
    float midPctGt10 = 0.0f;    // % pixels in mid 30%..70% band with max delta > 10
    uint32_t hotspotX = 0;      // Center X of hottest 16x16 flickering block
    uint32_t hotspotY = 0;      // Center Y of hottest 16x16 flickering block
    float maxBlockDelta = 0.0f; // Mean maxDelta of hottest 16x16 block
};

class WeatherCapture {
public:
    void Init(const std::wstring& dllDir);
    void Shutdown();

    // Checks ETS2 / ATS Documents config.cfg (read-only) for g_developer & g_console!
    void RefreshConsoleConfigStatus();
    bool IsConsoleReady() const { return m_consoleDevEnabled && m_consoleEnabled; }
    bool IsDevEnabled() const { return m_consoleDevEnabled; }
    bool IsConsoleEnabled() const { return m_consoleEnabled; }
    const std::string& GetConfigCheckNote() const { return m_configCheckNote; }

    // Start / Abort capture session (wall-clock seconds so 140+ FPS never rushes weather transitions!)
    bool StartSuite(CaptureSuiteMode mode,
                    LightingConfig& cfg,
                    bool overlayWasVisible,
                    bool includeVanilla = true,
                    bool saveSingleImages = true,
                    float settleWeatherSec = 2.0f,
                    float settleVanillaSec = 0.65f);
    void Abort(LightingConfig& cfg, const char* reason = "用户取消");

    bool IsActive() const { return m_state != State::Idle; }
    bool ShouldHideMainOverlay() const { return m_state != State::Idle; }
    bool ConsumeWantRestoreOverlay() {
        bool v = m_wantRestoreOverlay;
        m_wantRestoreOverlay = false;
        return v;
    }

    // Called once per Present() BEFORE OverlayUI::Render() so UI never appears in screenshots!
    void TickFrame(ID3D11Device* device,
                   ID3D11DeviceContext* ctx,
                   IDXGISwapChain* swapChain,
                   HWND hwnd,
                   LightingConfig& cfg,
                   Stage3GI& stage3,
                   DlssEngine& dlss,
                   float fps);

    // Live UI status / progress info
    int GetCurrentIndex() const { return m_curIdx; }
    int GetTotalCount() const { return (int)m_scenarios.size(); }
    const std::string& GetProgressText() const { return m_progressText; }
    const std::string& GetLastResultText() const { return m_lastResultText; }
    const std::string& GetLastOutputDirUtf8() const { return m_lastOutputDirUtf8; }
    const std::wstring& GetLastOutputDirW() const { return m_lastOutputDirW; }

    // Public helpers also used by automated RTX 4070 silicon verification tests
    static ImageStats ComputeImageStats(const CapturedImage& img);
    static float ComputeImageMAE(const CapturedImage& a, const CapturedImage& b);
    static CapturedImage ResizeBilinearBGRA(const CapturedImage& src, uint32_t dstW, uint32_t dstH);
    static CapturedImage BuildSideBySideCompare(const CapturedImage& vanillaImg,
                                                const CapturedImage& modImg,
                                                const std::string& leftHeader,
                                                const std::string& rightHeader,
                                                uint32_t targetHalfW,
                                                uint32_t headerH = 34u);
    static CapturedImage BuildContactSheet(const std::vector<CapturedImage>& compareRows);
    static bool SaveBGRAAsJpeg(const std::wstring& path, const CapturedImage& img, float quality = 0.92f);

private:
    struct Scenario {
        std::string tag;       // e.g. "01_noon_clear"
        std::string labelAscii;// e.g. "NOON CLEAR 12:00 W0"
        std::string labelCn;   // e.g. "正午晴天"
        bool useConsole = true;
        int  hour = 12;
        int  minute = 0;
        int  weather = 0;      // 0=nice/clear, 1=bad/rain
        bool overrideLook = false;
        bool forceEnabled = true;
        int  tonemapEngine = -1;
        int  colorProfile  = -1;
        int  flickerMask   = -1; // >=0 enables FlickerDiag isolation stage
    };

    struct ScenarioReport {
        Scenario sc;
        float modFps = 0.0f;
        float vanFps = 0.0f;
        float avgLum = 0.0f;
        bool  hasSun = false;
        float sunFrac = 1.0f;
        float rain = 0.0f;
        float wetDep = 0.0f;
        float daylight = 1.0f;
        float cabinPct = 0.0f;
        float elevDeg = 0.0f;
        uint32_t renderW = 0, renderH = 0;
        uint32_t displayW = 0, displayH = 0;
        std::string aaMode;
        ImageStats modStats;
        ImageStats vanStats;
        bool hasVanilla = false;
        bool hasDrtDiff = false;
        float maeVsVanilla = 0.0f;
        float maeVsArri = 0.0f;
        bool hasFlicker = false;
        FlickerStats flkStats;
    };

    enum class State {
        Idle = 0,
        WaitHideMenu,
        ConsoleOpenDown,
        ConsoleOpenUp,
        ConsoleTypeTime,
        ConsoleEnterTime,
        ConsoleTypeWeather,
        ConsoleEnterWeather,
        ConsoleCloseDown,
        ConsoleCloseUp,
        SettleMod,
        CaptureMod,
        CaptureFlickerBurst,
        SettleVanilla,
        CaptureVanilla,
        Finalize
    };

    void SetWait(int minFrames, ULONGLONG minMs);
    void SendScanKey(WORD scanCode, bool keyUp);
    void SendUnicodeString(const std::string& ascii);
    bool ReadbackBackbuffer(ID3D11Device* device, ID3D11DeviceContext* ctx, IDXGISwapChain* sc, CapturedImage& outImg);
    void ReleaseStaging();
    void FinishScenarioAndAdvance(LightingConfig& cfg, Stage3GI& stage3, DlssEngine& dlss);
    void WriteReportFile() const;

    std::wstring m_dllDir;
    std::wstring m_sessionDirW;
    std::string  m_sessionDirUtf8;
    std::wstring m_lastOutputDirW;
    std::string  m_lastOutputDirUtf8;
    std::string  m_progressText;
    std::string  m_lastResultText;

    bool m_consoleDevEnabled = false;
    bool m_consoleEnabled = false;
    std::string m_configCheckNote = "未检测";

    State     m_state = State::Idle;
    int       m_waitFrames = 0;
    ULONGLONG m_waitUntilMs = 0;
    int       m_settleElapsed = 0;
    ULONGLONG m_settleStartMs = 0;
    bool      m_snappedMid = false;
    bool      m_snappedPreCap = false;
    int       m_postSnapFrames = 0;
    int       m_curIdx = 0;
    bool      m_consoleCurrentlyOpen = false;
    HWND      m_hwnd = nullptr;

    void ApplyScenarioLook(const Scenario& sc, LightingConfig& cfg) const;
    void RestoreSavedConfig(LightingConfig& cfg) const;
    void ClearFlickerBurstState();
    void FinalizeFlickerBurst(const Scenario& sc, Stage3GI& stage3, DlssEngine& dlss, const LightingConfig& cfg, float fps);

    LightingConfig m_savedCfg;
    bool  m_isDrtMatrix = false;
    bool  m_isFlickerDiag = false;
    bool  m_overlayWasVisible = false;
    bool  m_wantRestoreOverlay = false;

    int                        m_burstFrameIdx = 0;
    int                        m_burstTargetFrames = 8;
    CapturedImage              m_burstFirstFrame;
    CapturedImage              m_burstPrevFrame;
    std::vector<CapturedImage> m_burstSavedFrames;
    std::vector<float>         m_burstSumDelta;
    std::vector<float>         m_burstMaxDelta;

    bool  m_includeVanilla = true;
    bool  m_saveSingleImages = true;
    float m_settleWeatherSec = 2.0f;
    float m_settleVanillaSec = 0.65f;

    std::vector<Scenario>       m_scenarios;
    std::vector<ScenarioReport> m_reports;
    std::vector<CapturedImage>  m_sheetRows;
    CapturedImage               m_curModImg;
    CapturedImage               m_drtVanillaRef;
    CapturedImage               m_drtArriRef;
    CapturedImage               m_drtPairLeftImg;
    std::string                 m_drtPairLeftHdr;
    bool                        m_drtHasPairLeft = false;
    ScenarioReport              m_curReport;

    ID3D11Texture2D* m_stagingTex = nullptr;
    uint32_t         m_stagingW = 0;
    uint32_t         m_stagingH = 0;
    DXGI_FORMAT      m_stagingFmt = DXGI_FORMAT_UNKNOWN;
};

} // namespace ol
