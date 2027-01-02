#include "weather_capture.h"
#include "logger.h"

#include <wincodec.h>
#include <objbase.h>
#include <shlobj.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>

namespace ol {

namespace {

std::string WideToUtf8(const std::wstring& ws) {
    if (ws.empty()) return {};
    int sz = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), nullptr, 0, nullptr, nullptr);
    if (sz <= 0) return {};
    std::string out((size_t)sz, '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), &out[0], sz, nullptr, nullptr);
    return out;
}

// Compact crisp 5x7 ASCII bitmap font (32..122) for zero-dependency header labels on comparison images!
// Each glyph is 7 rows of 5-bit masks (MSB = leftmost pixel).
static const uint8_t* GetGlyph5x7(char c) {
    static const uint8_t kBlank[7] = { 0,0,0,0,0,0,0 };
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    switch (c) {
        case '0': { static const uint8_t g[7]={0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}; return g; }
        case '1': { static const uint8_t g[7]={0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}; return g; }
        case '2': { static const uint8_t g[7]={0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}; return g; }
        case '3': { static const uint8_t g[7]={0x1E,0x01,0x01,0x0E,0x01,0x01,0x1E}; return g; }
        case '4': { static const uint8_t g[7]={0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}; return g; }
        case '5': { static const uint8_t g[7]={0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}; return g; }
        case '6': { static const uint8_t g[7]={0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}; return g; }
        case '7': { static const uint8_t g[7]={0x1F,0x01,0x02,0x04,0x08,0x08,0x08}; return g; }
        case '8': { static const uint8_t g[7]={0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}; return g; }
        case '9': { static const uint8_t g[7]={0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}; return g; }
        case 'A': { static const uint8_t g[7]={0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}; return g; }
        case 'B': { static const uint8_t g[7]={0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}; return g; }
        case 'C': { static const uint8_t g[7]={0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}; return g; }
        case 'D': { static const uint8_t g[7]={0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}; return g; }
        case 'E': { static const uint8_t g[7]={0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}; return g; }
        case 'F': { static const uint8_t g[7]={0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}; return g; }
        case 'G': { static const uint8_t g[7]={0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}; return g; }
        case 'H': { static const uint8_t g[7]={0x11,0x11,0x11,0x1F,0x11,0x11,0x11}; return g; }
        case 'I': { static const uint8_t g[7]={0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}; return g; }
        case 'J': { static const uint8_t g[7]={0x07,0x02,0x02,0x02,0x02,0x12,0x0C}; return g; }
        case 'K': { static const uint8_t g[7]={0x11,0x12,0x14,0x18,0x14,0x12,0x11}; return g; }
        case 'L': { static const uint8_t g[7]={0x10,0x10,0x10,0x10,0x10,0x10,0x1F}; return g; }
        case 'M': { static const uint8_t g[7]={0x11,0x1B,0x15,0x15,0x11,0x11,0x11}; return g; }
        case 'N': { static const uint8_t g[7]={0x11,0x19,0x15,0x13,0x11,0x11,0x11}; return g; }
        case 'O': { static const uint8_t g[7]={0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}; return g; }
        case 'P': { static const uint8_t g[7]={0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}; return g; }
        case 'Q': { static const uint8_t g[7]={0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}; return g; }
        case 'R': { static const uint8_t g[7]={0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}; return g; }
        case 'S': { static const uint8_t g[7]={0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}; return g; }
        case 'T': { static const uint8_t g[7]={0x1F,0x04,0x04,0x04,0x04,0x04,0x04}; return g; }
        case 'U': { static const uint8_t g[7]={0x11,0x11,0x11,0x11,0x11,0x11,0x0E}; return g; }
        case 'V': { static const uint8_t g[7]={0x11,0x11,0x11,0x11,0x11,0x0A,0x04}; return g; }
        case 'W': { static const uint8_t g[7]={0x11,0x11,0x11,0x15,0x15,0x1B,0x11}; return g; }
        case 'X': { static const uint8_t g[7]={0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}; return g; }
        case 'Y': { static const uint8_t g[7]={0x11,0x11,0x0A,0x04,0x04,0x04,0x04}; return g; }
        case 'Z': { static const uint8_t g[7]={0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}; return g; }
        case '.': { static const uint8_t g[7]={0x00,0x00,0x00,0x00,0x00,0x0C,0x0C}; return g; }
        case ':': { static const uint8_t g[7]={0x00,0x0C,0x0C,0x00,0x0C,0x0C,0x00}; return g; }
        case '-': { static const uint8_t g[7]={0x00,0x00,0x00,0x1F,0x00,0x00,0x00}; return g; }
        case '_': { static const uint8_t g[7]={0x00,0x00,0x00,0x00,0x00,0x00,0x1F}; return g; }
        case '=': { static const uint8_t g[7]={0x00,0x00,0x1F,0x00,0x1F,0x00,0x00}; return g; }
        case '+': { static const uint8_t g[7]={0x00,0x04,0x04,0x1F,0x04,0x04,0x00}; return g; }
        case '/': { static const uint8_t g[7]={0x01,0x02,0x02,0x04,0x08,0x08,0x10}; return g; }
        case '|': { static const uint8_t g[7]={0x04,0x04,0x04,0x04,0x04,0x04,0x04}; return g; }
        case '%': { static const uint8_t g[7]={0x19,0x19,0x02,0x04,0x08,0x13,0x13}; return g; }
        case '(': { static const uint8_t g[7]={0x02,0x04,0x08,0x08,0x08,0x04,0x02}; return g; }
        case ')': { static const uint8_t g[7]={0x08,0x04,0x02,0x02,0x02,0x04,0x08}; return g; }
        case '[': { static const uint8_t g[7]={0x0E,0x08,0x08,0x08,0x08,0x08,0x0E}; return g; }
        case ']': { static const uint8_t g[7]={0x0E,0x02,0x02,0x02,0x02,0x02,0x0E}; return g; }
        case ',': { static const uint8_t g[7]={0x00,0x00,0x00,0x00,0x04,0x04,0x08}; return g; }
        default: return kBlank;
    }
}

void DrawTextBGRA(CapturedImage& img, int x0, int y0, const std::string& text,
                  uint8_t r, uint8_t g, uint8_t b, int scale = 2) {
    int cx = x0;
    for (char ch : text) {
        if (cx + 5 * scale >= (int)img.w) break;
        const uint8_t* glyph = GetGlyph5x7(ch);
        for (int row = 0; row < 7; ++row) {
            uint8_t bits = glyph[row];
            for (int col = 0; col < 5; ++col) {
                if (bits & (1u << (4 - col))) {
                    for (int sy = 0; sy < scale; ++sy) {
                        int py = y0 + row * scale + sy;
                        if (py < 0 || py >= (int)img.h) continue;
                        for (int sx = 0; sx < scale; ++sx) {
                            int px = cx + col * scale + sx;
                            if (px < 0 || px >= (int)img.w) continue;
                            size_t idx = ((size_t)py * img.w + (size_t)px) * 4u;
                            img.bgra[idx + 0] = b;
                            img.bgra[idx + 1] = g;
                            img.bgra[idx + 2] = r;
                            img.bgra[idx + 3] = 255;
                        }
                    }
                }
            }
        }
        cx += 6 * scale;
    }
}

void FillRectBGRA(CapturedImage& img, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h,
                  uint8_t r, uint8_t g, uint8_t b) {
    uint32_t x1 = std::min(x0 + w, img.w);
    uint32_t y1 = std::min(y0 + h, img.h);
    for (uint32_t y = y0; y < y1; ++y) {
        uint8_t* row = img.bgra.data() + ((size_t)y * img.w + x0) * 4u;
        for (uint32_t x = x0; x < x1; ++x) {
            row[0] = b; row[1] = g; row[2] = r; row[3] = 255;
            row += 4;
        }
    }
}

void BlitBGRA(CapturedImage& dst, uint32_t dstX, uint32_t dstY, const CapturedImage& src) {
    uint32_t copyW = std::min(src.w, (dstX < dst.w) ? (dst.w - dstX) : 0u);
    uint32_t copyH = std::min(src.h, (dstY < dst.h) ? (dst.h - dstY) : 0u);
    for (uint32_t y = 0; y < copyH; ++y) {
        const uint8_t* sRow = src.bgra.data() + (size_t)y * src.w * 4u;
        uint8_t* dRow = dst.bgra.data() + ((size_t)(dstY + y) * dst.w + dstX) * 4u;
        std::memcpy(dRow, sRow, (size_t)copyW * 4u);
    }
}

bool SaveBGRAAsBmpFallback(const std::wstring& path, const CapturedImage& img) {
    FILE* fp = _wfopen(path.c_str(), L"wb");
    if (!fp) return false;
    const uint32_t rowBytes = ((img.w * 3u + 3u) & ~3u);
    const uint32_t imgBytes = rowBytes * img.h;
    uint8_t hdr[54] = {};
    hdr[0] = 'B'; hdr[1] = 'M';
    uint32_t fileSz = 54u + imgBytes;
    std::memcpy(hdr + 2, &fileSz, 4);
    uint32_t off = 54u;
    std::memcpy(hdr + 10, &off, 4);
    uint32_t biSz = 40u;
    std::memcpy(hdr + 14, &biSz, 4);
    int32_t bw = (int32_t)img.w;
    int32_t bh = -(int32_t)img.h; // top-down
    std::memcpy(hdr + 18, &bw, 4);
    std::memcpy(hdr + 22, &bh, 4);
    uint16_t planes = 1, bpp = 24;
    std::memcpy(hdr + 26, &planes, 2);
    std::memcpy(hdr + 28, &bpp, 2);
    std::memcpy(hdr + 34, &imgBytes, 4);
    fwrite(hdr, 1, 54, fp);
    std::vector<uint8_t> row(rowBytes, 0);
    for (uint32_t y = 0; y < img.h; ++y) {
        const uint8_t* src = img.bgra.data() + (size_t)y * img.w * 4u;
        for (uint32_t x = 0; x < img.w; ++x) {
            row[x * 3 + 0] = src[x * 4 + 0];
            row[x * 3 + 1] = src[x * 4 + 1];
            row[x * 3 + 2] = src[x * 4 + 2];
        }
        fwrite(row.data(), 1, rowBytes, fp);
    }
    fclose(fp);
    return true;
}

} // namespace

void WeatherCapture::Init(const std::wstring& dllDir) {
    m_dllDir = dllDir;
    RefreshConsoleConfigStatus();
}

void WeatherCapture::ClearFlickerBurstState() {
    m_burstFrameIdx = 0;
    m_burstFirstFrame = {};
    m_burstPrevFrame = {};
    m_burstSavedFrames.clear();
    m_burstSumDelta.clear();
    m_burstMaxDelta.clear();
}

void WeatherCapture::Shutdown() {
    ReleaseStaging();
    m_state = State::Idle;
    m_scenarios.clear();
    m_reports.clear();
    m_sheetRows.clear();
    m_curModImg = {};
    m_drtVanillaRef = {};
    m_drtArriRef = {};
    m_drtPairLeftImg = {};
    m_drtPairLeftHdr.clear();
    m_drtHasPairLeft = false;
    ClearFlickerBurstState();
}

void WeatherCapture::ApplyScenarioLook(const Scenario& sc, LightingConfig& cfg) const {
    if (sc.flickerMask >= 0) {
        cfg = m_savedCfg;
        cfg.splitScreenCompare = false;
        cfg.enabled = true;
        switch (sc.flickerMask) {
            case 0: break; // Full ON (exact user settings)
            case 1: cfg.s3SSRIntensity = 0.0f; cfg.s3WetPuddleSSR = 0.0f; break;
            case 2: cfg.enableStage3GI = false; break;
            case 3: cfg.enableP2GbufferMaterials = false; break;
            case 4: cfg.dlssMode = 0; break;
            case 5: cfg.enableShaderOverrides = false; break;
            case 6: cfg.enabled = false; break;
            default: break;
        }
        return;
    }
    if (!sc.overrideLook) {
        cfg.enabled = true;
        return;
    }
    cfg = m_savedCfg;
    cfg.splitScreenCompare = false;
    cfg.enabled = sc.forceEnabled;
    if (sc.tonemapEngine >= 0) {
        cfg.s2TonemapEngine = sc.tonemapEngine;
        cfg.s2UseTonyMcMapface = (sc.tonemapEngine == 1);
    }
    if (sc.colorProfile >= 0) {
        cfg.s2ColorProfile = sc.colorProfile;
    }
}

void WeatherCapture::RestoreSavedConfig(LightingConfig& cfg) const {
    cfg = m_savedCfg;
}

void WeatherCapture::ReleaseStaging() {
    if (m_stagingTex) { m_stagingTex->Release(); m_stagingTex = nullptr; }
    m_stagingW = m_stagingH = 0;
    m_stagingFmt = DXGI_FORMAT_UNKNOWN;
}

void WeatherCapture::RefreshConsoleConfigStatus() {
    m_consoleDevEnabled = false;
    m_consoleEnabled = false;
    m_configCheckNote = "未找到 ETS2/ATS config.cfg";

    wchar_t docsPath[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, SHGFP_TYPE_CURRENT, docsPath))) {
        return;
    }
    std::wstring candidates[2] = {
        std::wstring(docsPath) + L"\\Euro Truck Simulator 2\\config.cfg",
        std::wstring(docsPath) + L"\\American Truck Simulator\\config.cfg"
    };
    for (int i = 0; i < 2; ++i) {
        FILE* fp = _wfopen(candidates[i].c_str(), L"rb");
        if (!fp) continue;
        char line[512];
        while (fgets(line, sizeof(line), fp)) {
            if (std::strstr(line, "uset g_developer") && std::strstr(line, "\"1\"")) m_consoleDevEnabled = true;
            if (std::strstr(line, "uset g_console ")  && std::strstr(line, "\"1\"")) m_consoleEnabled = true;
        }
        fclose(fp);
        if (m_consoleDevEnabled && m_consoleEnabled) {
            m_configCheckNote = (i == 0) ? "ETS2 控制台已就绪 (g_developer=1, g_console=1)"
                                         : "ATS 控制台已就绪 (g_developer=1, g_console=1)";
        } else {
            m_configCheckNote = "控制台未完全开启 (需 g_developer \"1\" 与 g_console \"1\")";
        }
        return;
    }
}

bool WeatherCapture::StartSuite(CaptureSuiteMode mode,
                                LightingConfig& cfg,
                                bool overlayWasVisible,
                                bool includeVanilla,
                                bool saveSingleImages,
                                float settleWeatherSec,
                                float settleVanillaSec) {
    if (m_state != State::Idle) return false;

    m_scenarios.clear();
    m_reports.clear();
    m_sheetRows.clear();
    m_curModImg = {};
    m_drtVanillaRef = {};
    m_drtArriRef = {};
    m_drtPairLeftImg = {};
    m_drtPairLeftHdr.clear();
    m_drtHasPairLeft = false;
    ClearFlickerBurstState();
    m_isDrtMatrix   = (mode == CaptureSuiteMode::DrtMatrix);
    m_isFlickerDiag = (mode == CaptureSuiteMode::FlickerDiag);

    if (mode == CaptureSuiteMode::FlickerDiag) {
        // V27.3: Consecutive-frame flicker capture + amplified temporal heatmap + 7-stage module isolation!
        m_scenarios.push_back({ "00_full_on",      "00 FULL ON (CURRENT)",    "当前全开(基准)",       false, 12, 0, 0, false, true, -1, -1, 0 });
        m_scenarios.push_back({ "01_no_ssr",       "01 NO STAGE3 SSR/PUDDLE", "关Stage3 SSR/积水反射", false, 12, 0, 0, false, true, -1, -1, 1 });
        m_scenarios.push_back({ "02_no_stage3",    "02 NO STAGE3 GI+SSR",     "关整个Stage3 GI/阴影",  false, 12, 0, 0, false, true, -1, -1, 2 });
        m_scenarios.push_back({ "03_no_p25_mat",   "03 NO P2.5 MATERIALS",    "关P2.5路面/植被材质",   false, 12, 0, 0, false, true, -1, -1, 3 });
        m_scenarios.push_back({ "04_no_dlaa_taa",  "04 NO DLAA/DLSS/TAA",     "关内置DLAA/TAA与Mip",  false, 12, 0, 0, false, true, -1, -1, 4 });
        m_scenarios.push_back({ "05_no_overrides", "05 NO STAGE2+P25 SHADER", "关全部原生着色器覆盖",   false, 12, 0, 0, false, true, -1, -1, 5 });
        m_scenarios.push_back({ "06_vanilla_off",  "06 VANILLA OFF (F10)",    "完全原版画质(F10关)",   false, 12, 0, 0, false, true, -1, -1, 6 });
    } else if (mode == CaptureSuiteMode::DrtMatrix) {
        // V27.2: Same-frame 8-mode DRT & Color Profile matrix verification (zero console needed, ~5s!)
        m_scenarios.push_back({ "00_vanilla_off",       "00 VANILLA OFF",          "原版画质 (F10关)",      false, 12, 0, 0, true, false, -1, -1 });
        m_scenarios.push_back({ "01_arri_classic",      "01 ARRI REVEAL CLASSIC",  "ARRI REVEAL 经典(默认)", false, 12, 0, 0, true, true,   0,  4 });
        m_scenarios.push_back({ "02_arri_kodak2383",    "02 ARRI KODAK 2383",      "柯达 2383 胶片印片",     false, 12, 0, 0, true, true,   0,  2 });
        m_scenarios.push_back({ "03_arri_nordic_leica", "03 ARRI NORDIC LEICA",    "北欧纪实徕卡",           false, 12, 0, 0, true, true,   0,  3 });
        m_scenarios.push_back({ "04_arri_pure_hncs",    "04 ARRI PURE HNCS",       "纯净日光哈苏",           false, 12, 0, 0, true, true,   0,  1 });
        m_scenarios.push_back({ "05_gt7_ictcp",         "05 GT7 ICTCP SIGGRAPH25", "GT7 ICtCp 金属车漆",     false, 12, 0, 0, true, true,   3,  4 });
        m_scenarios.push_back({ "06_tony_mcmapface",    "06 TONY MCMAPFACE LUT",   "Tony 3D LUT 经典",       false, 12, 0, 0, true, true,   1,  4 });
        m_scenarios.push_back({ "07_cinema_agx",        "07 CINEMA AGX",           "Cinema AgX 电影柔和",    false, 12, 0, 0, true, true,   2,  4 });
    } else if (mode == CaptureSuiteMode::CurrentOnly) {
        m_scenarios.push_back({ "01_current", "CURRENT SCENE", "当前画面", false, 12, 0, 0 });
    } else {
        m_scenarios.push_back({ "01_noon_clear",   "NOON CLEAR 12:00 W0",   "正午晴天", true, 12,  0, 0 });
        m_scenarios.push_back({ "02_noon_rain",    "NOON RAIN 12:00 W1",    "白天暴雨", true, 12,  0, 1 });
        m_scenarios.push_back({ "03_dawn_clear",   "DAWN CLEAR 06:30 W0",   "清晨逆光", true,  6, 30, 0 });
        m_scenarios.push_back({ "04_sunset_clear", "SUNSET CLEAR 18:30 W0", "黄昏日落", true, 18, 30, 0 });
        m_scenarios.push_back({ "05_dusk_rain",    "DUSK RAIN 19:30 W1",    "阴雨黄昏", true, 19, 30, 1 });
        m_scenarios.push_back({ "06_night_rain",   "NIGHT RAIN 23:30 W1",   "午夜雨夜", true, 23, 30, 1 });
        if (mode == CaptureSuiteMode::Full10) {
            m_scenarios.push_back({ "07_morning_clear",   "MORNING CLEAR 09:00 W0",   "上午晴天", true,  9,  0, 0 });
            m_scenarios.push_back({ "08_afternoon_clear", "AFTERNOON CLEAR 15:30 W0", "午后强光", true, 15, 30, 0 });
            m_scenarios.push_back({ "09_dawn_rain",       "DAWN RAIN 06:30 W1",       "清晨小雨", true,  6, 30, 1 });
            m_scenarios.push_back({ "10_night_clear",     "NIGHT CLEAR 23:30 W0",     "午夜晴夜", true, 23, 30, 0 });
        }
    }

    // Create timestamped output folder: <dllDir>\open_lighting_captures\YYYYMMDD_HHMMSS (or drt_matrix_...)
    std::wstring baseDir = m_dllDir + L"\\open_lighting_captures";
    CreateDirectoryW(baseDir.c_str(), nullptr);

    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t tsBuf[96];
    const wchar_t* prefixFmt = m_isFlickerDiag ? L"flicker_diag_%04u%02u%02u_%02u%02u%02u"
                             : (m_isDrtMatrix  ? L"drt_matrix_%04u%02u%02u_%02u%02u%02u"
                                               : L"%04u%02u%02u_%02u%02u%02u");
    swprintf(tsBuf, 96, prefixFmt,
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    m_sessionDirW = baseDir + L"\\" + tsBuf;
    CreateDirectoryW(m_sessionDirW.c_str(), nullptr);
    m_sessionDirUtf8 = WideToUtf8(m_sessionDirW);

    m_savedCfg           = cfg;
    m_overlayWasVisible  = overlayWasVisible;
    m_wantRestoreOverlay = false;
    m_includeVanilla     = (m_isDrtMatrix || m_isFlickerDiag) ? false : includeVanilla;
    m_saveSingleImages   = saveSingleImages;
    m_settleWeatherSec   = (m_isDrtMatrix || m_isFlickerDiag) ? 0.30f : std::max(1.0f, std::min(6.0f, settleWeatherSec));
    m_settleVanillaSec   = std::max(0.35f, std::min(3.0f, settleVanillaSec));
    m_curIdx             = 0;
    m_consoleCurrentlyOpen = false;
    m_settleElapsed      = 0;
    m_settleStartMs      = GetTickCount64();
    m_snappedMid         = false;
    m_snappedPreCap      = false;
    m_postSnapFrames     = 0;

    cfg.splitScreenCompare = false;
    ApplyScenarioLook(m_scenarios[0], cfg);

    m_state = State::WaitHideMenu;
    SetWait(4, 150);
    m_progressText = m_isFlickerDiag ? "准备逐帧抓拍并自动隔离定位远景频闪..."
                   : (m_isDrtMatrix  ? "准备验证 8 种 DRT 引擎与色彩风格..."
                                     : "准备开始全天候对比截图...");
    m_lastResultText.clear();
    Logger::Info("WeatherCapture: Started suite (mode=%d, %zu scenarios, vanilla=%d, wait=%.2fs/%.2fs) -> %s",
                 (int)mode, m_scenarios.size(), m_includeVanilla ? 1 : 0, m_settleWeatherSec, m_settleVanillaSec,
                 m_sessionDirUtf8.c_str());
    return true;
}

void WeatherCapture::SetWait(int minFrames, ULONGLONG minMs) {
    m_waitFrames = std::max(0, minFrames);
    m_waitUntilMs = (minMs > 0) ? (GetTickCount64() + minMs) : 0;
}

void WeatherCapture::Abort(LightingConfig& cfg, const char* reason) {
    if (m_state == State::Idle) return;
    // Only send console-close key if the game window is still focused (never leak keystrokes to other apps!)
    if (m_consoleCurrentlyOpen && m_hwnd && GetForegroundWindow() == m_hwnd) {
        SendScanKey(0x29, false);
        SendScanKey(0x29, true);
    }
    m_consoleCurrentlyOpen = false;
    RestoreSavedConfig(cfg);
    m_state = State::Idle;
    m_wantRestoreOverlay = m_overlayWasVisible;
    m_curModImg = {};
    m_drtVanillaRef = {};
    m_drtArriRef = {};
    m_drtPairLeftImg = {};
    m_drtPairLeftHdr.clear();
    m_drtHasPairLeft = false;
    ClearFlickerBurstState();
    m_sheetRows.clear();
    m_progressText.clear();
    m_lastResultText = std::string("已中止截图: ") + (reason ? reason : "取消");
    Logger::Warn("WeatherCapture: Aborted (%s).", reason ? reason : "cancel");
}

void WeatherCapture::SendScanKey(WORD scanCode, bool keyUp) {
    INPUT inp{};
    inp.type = INPUT_KEYBOARD;
    inp.ki.wScan = scanCode;
    inp.ki.dwFlags = KEYEVENTF_SCANCODE | (keyUp ? KEYEVENTF_KEYUP : 0u);
    SendInput(1, &inp, sizeof(INPUT));
}

void WeatherCapture::SendUnicodeString(const std::string& ascii) {
    if (ascii.empty()) return;
    std::vector<INPUT> inputs;
    inputs.reserve(ascii.size() * 2);
    for (char ch : ascii) {
        INPUT dn{};
        dn.type = INPUT_KEYBOARD;
        dn.ki.wScan = (WORD)(unsigned char)ch;
        dn.ki.dwFlags = KEYEVENTF_UNICODE;
        INPUT up = dn;
        up.ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
        inputs.push_back(dn);
        inputs.push_back(up);
    }
    SendInput((UINT)inputs.size(), inputs.data(), sizeof(INPUT));
}

bool WeatherCapture::ReadbackBackbuffer(ID3D11Device* device, ID3D11DeviceContext* ctx,
                                        IDXGISwapChain* sc, CapturedImage& outImg) {
    if (!device || !ctx || !sc) return false;
    ID3D11Texture2D* bb = nullptr;
    if (FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb)) || !bb) return false;

    D3D11_TEXTURE2D_DESC td{};
    bb->GetDesc(&td);
    if (td.Width == 0 || td.Height == 0 || td.SampleDesc.Count > 1) {
        bb->Release();
        return false;
    }

    if (!m_stagingTex || m_stagingW != td.Width || m_stagingH != td.Height || m_stagingFmt != td.Format) {
        ReleaseStaging();
        D3D11_TEXTURE2D_DESC sd = td;
        sd.MipLevels = 1;
        sd.ArraySize = 1;
        sd.Usage = D3D11_USAGE_STAGING;
        sd.BindFlags = 0;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        sd.MiscFlags = 0;
        if (FAILED(device->CreateTexture2D(&sd, nullptr, &m_stagingTex)) || !m_stagingTex) {
            bb->Release();
            return false;
        }
        m_stagingW = td.Width;
        m_stagingH = td.Height;
        m_stagingFmt = td.Format;
    }

    ctx->CopyResource(m_stagingTex, bb);
    bb->Release();

    D3D11_MAPPED_SUBRESOURCE ms{};
    if (FAILED(ctx->Map(m_stagingTex, 0, D3D11_MAP_READ, 0, &ms))) return false;

    outImg.w = td.Width;
    outImg.h = td.Height;
    outImg.bgra.resize((size_t)td.Width * td.Height * 4u);

    const bool isBGRA = (td.Format == DXGI_FORMAT_B8G8R8A8_UNORM || td.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
                         td.Format == DXGI_FORMAT_B8G8R8X8_UNORM || td.Format == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB);
    const bool isRGBA = (td.Format == DXGI_FORMAT_R8G8B8A8_UNORM || td.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
    const bool is1010102 = (td.Format == DXGI_FORMAT_R10G10B10A2_UNORM);

    for (uint32_t y = 0; y < td.Height; ++y) {
        const uint8_t* srcRow = (const uint8_t*)ms.pData + (size_t)y * ms.RowPitch;
        uint8_t* dstRow = outImg.bgra.data() + (size_t)y * td.Width * 4u;
        if (isBGRA) {
            std::memcpy(dstRow, srcRow, (size_t)td.Width * 4u);
            for (uint32_t x = 0; x < td.Width; ++x) dstRow[x * 4 + 3] = 255;
        } else if (isRGBA) {
            for (uint32_t x = 0; x < td.Width; ++x) {
                dstRow[x * 4 + 0] = srcRow[x * 4 + 2];
                dstRow[x * 4 + 1] = srcRow[x * 4 + 1];
                dstRow[x * 4 + 2] = srcRow[x * 4 + 0];
                dstRow[x * 4 + 3] = 255;
            }
        } else if (is1010102) {
            const uint32_t* s32 = (const uint32_t*)srcRow;
            for (uint32_t x = 0; x < td.Width; ++x) {
                uint32_t v = s32[x];
                uint8_t r = (uint8_t)((((v >>  0) & 0x3FFu) * 255u + 511u) / 1023u);
                uint8_t g = (uint8_t)((((v >> 10) & 0x3FFu) * 255u + 511u) / 1023u);
                uint8_t b = (uint8_t)((((v >> 20) & 0x3FFu) * 255u + 511u) / 1023u);
                dstRow[x * 4 + 0] = b;
                dstRow[x * 4 + 1] = g;
                dstRow[x * 4 + 2] = r;
                dstRow[x * 4 + 3] = 255;
            }
        } else {
            // Fallback copy
            std::memcpy(dstRow, srcRow, (size_t)td.Width * 4u);
        }
    }

    ctx->Unmap(m_stagingTex, 0);
    return true;
}

ImageStats WeatherCapture::ComputeImageStats(const CapturedImage& img) {
    ImageStats st{};
    if (img.w == 0 || img.h == 0 || img.bgra.size() < (size_t)img.w * img.h * 4u) return st;

    uint64_t hist[256] = {};
    double sum = 0.0;
    uint64_t total = 0;
    uint64_t blackCnt = 0, whiteCnt = 0;
    // Stride 2 for ultra-fast ~0.4ms computation on 2560x1600!
    for (uint32_t y = 0; y < img.h; y += 2) {
        const uint8_t* row = img.bgra.data() + (size_t)y * img.w * 4u;
        for (uint32_t x = 0; x < img.w; x += 2) {
            float b = row[x * 4 + 0];
            float g = row[x * 4 + 1];
            float r = row[x * 4 + 2];
            float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            int bin = std::max(0, std::min(255, (int)(lum + 0.5f)));
            hist[bin]++;
            sum += lum;
            if (bin < 8)   blackCnt++;
            if (bin > 247) whiteCnt++;
            total++;
        }
    }
    if (total == 0) return st;
    st.meanLum = (float)(sum / (double)total);
    st.crushBlackPct = (float)(100.0 * (double)blackCnt / (double)total);
    st.clipWhitePct  = (float)(100.0 * (double)whiteCnt / (double)total);

    auto findPct = [&](double p) -> float {
        uint64_t target = (uint64_t)(p * (double)total);
        uint64_t acc = 0;
        for (int i = 0; i < 256; ++i) {
            acc += hist[i];
            if (acc >= target) return (float)i;
        }
        return 255.0f;
    };
    st.p05Lum = findPct(0.05);
    st.p50Lum = findPct(0.50);
    st.p95Lum = findPct(0.95);
    return st;
}

float WeatherCapture::ComputeImageMAE(const CapturedImage& a, const CapturedImage& b) {
    if (a.w == 0 || a.h == 0 || a.w != b.w || a.h != b.h) return 0.0f;
    if (a.bgra.size() < (size_t)a.w * a.h * 4u || b.bgra.size() < (size_t)b.w * b.h * 4u) return 0.0f;
    double sumAbs = 0.0;
    uint64_t count = 0;
    for (uint32_t y = 0; y < a.h; y += 2) {
        const uint8_t* ra = a.bgra.data() + (size_t)y * a.w * 4u;
        const uint8_t* rb = b.bgra.data() + (size_t)y * b.w * 4u;
        for (uint32_t x = 0; x < a.w; x += 2) {
            sumAbs += std::abs((int)ra[x * 4 + 0] - (int)rb[x * 4 + 0])
                    + std::abs((int)ra[x * 4 + 1] - (int)rb[x * 4 + 1])
                    + std::abs((int)ra[x * 4 + 2] - (int)rb[x * 4 + 2]);
            count += 3;
        }
    }
    return (count > 0) ? (float)(sumAbs / (double)count) : 0.0f;
}

CapturedImage WeatherCapture::ResizeBilinearBGRA(const CapturedImage& src, uint32_t dstW, uint32_t dstH) {
    CapturedImage dst{};
    if (src.w == 0 || src.h == 0 || dstW == 0 || dstH == 0) return dst;
    if (src.w == dstW && src.h == dstH) return src;
    dst.w = dstW;
    dst.h = dstH;
    dst.bgra.resize((size_t)dstW * dstH * 4u);

    const float scaleX = (float)src.w / (float)dstW;
    const float scaleY = (float)src.h / (float)dstH;
    for (uint32_t y = 0; y < dstH; ++y) {
        float sy = ((float)y + 0.5f) * scaleY - 0.5f;
        int y0 = std::max(0, std::min((int)src.h - 1, (int)std::floor(sy)));
        int y1 = std::min((int)src.h - 1, y0 + 1);
        float fy = std::max(0.0f, std::min(1.0f, sy - (float)y0));
        const uint8_t* r0 = src.bgra.data() + (size_t)y0 * src.w * 4u;
        const uint8_t* r1 = src.bgra.data() + (size_t)y1 * src.w * 4u;
        uint8_t* dRow = dst.bgra.data() + (size_t)y * dstW * 4u;

        for (uint32_t x = 0; x < dstW; ++x) {
            float sx = ((float)x + 0.5f) * scaleX - 0.5f;
            int x0 = std::max(0, std::min((int)src.w - 1, (int)std::floor(sx)));
            int x1 = std::min((int)src.w - 1, x0 + 1);
            float fx = std::max(0.0f, std::min(1.0f, sx - (float)x0));

            const uint8_t* p00 = r0 + (size_t)x0 * 4u;
            const uint8_t* p10 = r0 + (size_t)x1 * 4u;
            const uint8_t* p01 = r1 + (size_t)x0 * 4u;
            const uint8_t* p11 = r1 + (size_t)x1 * 4u;
            float w00 = (1.0f - fx) * (1.0f - fy);
            float w10 = fx * (1.0f - fy);
            float w01 = (1.0f - fx) * fy;
            float w11 = fx * fy;
            for (int c = 0; c < 3; ++c) {
                float v = p00[c] * w00 + p10[c] * w10 + p01[c] * w01 + p11[c] * w11;
                dRow[x * 4 + c] = (uint8_t)std::max(0, std::min(255, (int)(v + 0.5f)));
            }
            dRow[x * 4 + 3] = 255;
        }
    }
    return dst;
}

CapturedImage WeatherCapture::BuildSideBySideCompare(const CapturedImage& vanillaImg,
                                                     const CapturedImage& modImg,
                                                     const std::string& leftHeader,
                                                     const std::string& rightHeader,
                                                     uint32_t targetHalfW,
                                                     uint32_t headerH) {
    CapturedImage out{};
    if (modImg.w == 0 || modImg.h == 0) return out;
    const uint32_t halfW = std::min(targetHalfW, modImg.w);
    const uint32_t halfH = std::max(64u, (uint32_t)std::round((double)modImg.h * (double)halfW / (double)modImg.w));
    const uint32_t gap = 4u;

    CapturedImage rightScaled = ResizeBilinearBGRA(modImg, halfW, halfH);
    CapturedImage leftScaled  = (vanillaImg.w > 0 && vanillaImg.h > 0)
        ? ResizeBilinearBGRA(vanillaImg, halfW, halfH)
        : rightScaled;

    out.w = halfW * 2u + gap;
    out.h = halfH + headerH;
    out.bgra.assign((size_t)out.w * out.h * 4u, 255);

    FillRectBGRA(out, 0, 0, out.w, headerH, 20, 24, 32);
    FillRectBGRA(out, halfW, 0, gap, out.h, 235, 195, 55); // crisp golden center divider!
    BlitBGRA(out, 0, headerH, leftScaled);
    BlitBGRA(out, halfW + gap, headerH, rightScaled);

    int textScale = (headerH >= 32u) ? 2 : 1;
    int textY = (int)((headerH - 7u * (uint32_t)textScale) / 2u);
    DrawTextBGRA(out, 12, textY, leftHeader,  235, 235, 235, textScale);
    DrawTextBGRA(out, (int)(halfW + gap + 12), textY, rightHeader, 110, 245, 175, textScale);
    return out;
}

CapturedImage WeatherCapture::BuildContactSheet(const std::vector<CapturedImage>& compareRows) {
    CapturedImage sheet{};
    if (compareRows.empty()) return sheet;
    uint32_t maxW = 0, totalH = 0;
    const uint32_t rowGap = 6u;
    for (size_t i = 0; i < compareRows.size(); ++i) {
        maxW = std::max(maxW, compareRows[i].w);
        totalH += compareRows[i].h + ((i + 1 < compareRows.size()) ? rowGap : 0u);
    }
    if (maxW == 0 || totalH == 0) return sheet;
    sheet.w = maxW;
    sheet.h = totalH;
    sheet.bgra.resize((size_t)maxW * totalH * 4u);
    FillRectBGRA(sheet, 0, 0, maxW, totalH, 14, 16, 20);

    uint32_t curY = 0;
    for (size_t i = 0; i < compareRows.size(); ++i) {
        BlitBGRA(sheet, 0, curY, compareRows[i]);
        curY += compareRows[i].h + rowGap;
    }
    return sheet;
}

bool WeatherCapture::SaveBGRAAsJpeg(const std::wstring& path, const CapturedImage& img, float quality) {
    if (img.w == 0 || img.h == 0 || img.bgra.size() < (size_t)img.w * img.h * 4u) return false;

    HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool needCoUninit = SUCCEEDED(hrCo);

    bool ok = false;
    IWICImagingFactory* factory = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&factory))) && factory) {
        IWICStream* stream = nullptr;
        IWICBitmapEncoder* encoder = nullptr;
        IWICBitmapFrameEncode* frame = nullptr;
        IPropertyBag2* props = nullptr;

        if (SUCCEEDED(factory->CreateStream(&stream)) && stream &&
            SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
            SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder)) && encoder &&
            SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) &&
            SUCCEEDED(encoder->CreateNewFrame(&frame, &props)) && frame) {
            if (props) {
                PROPBAG2 opt{};
                opt.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
                VARIANT var{};
                VariantInit(&var);
                var.vt = VT_R4;
                var.fltVal = std::max(0.50f, std::min(1.0f, quality));
                props->Write(1, &opt, &var);
            }
            if (SUCCEEDED(frame->Initialize(props)) &&
                SUCCEEDED(frame->SetSize(img.w, img.h))) {
                WICPixelFormatGUID pf = GUID_WICPixelFormat24bppBGR;
                if (SUCCEEDED(frame->SetPixelFormat(&pf))) {
                    // Convert 32bppBGRA -> 24bppBGR row-by-row for guaranteed 100% WIC compatibility
                    const uint32_t stride = ((img.w * 3u + 3u) & ~3u);
                    std::vector<uint8_t> bgr((size_t)stride * img.h, 0);
                    for (uint32_t y = 0; y < img.h; ++y) {
                        const uint8_t* s = img.bgra.data() + (size_t)y * img.w * 4u;
                        uint8_t* d = bgr.data() + (size_t)y * stride;
                        for (uint32_t x = 0; x < img.w; ++x) {
                            d[x * 3 + 0] = s[x * 4 + 0];
                            d[x * 3 + 1] = s[x * 4 + 1];
                            d[x * 3 + 2] = s[x * 4 + 2];
                        }
                    }
                    if (SUCCEEDED(frame->WritePixels(img.h, stride, (UINT)bgr.size(), bgr.data())) &&
                        SUCCEEDED(frame->Commit()) &&
                        SUCCEEDED(encoder->Commit())) {
                        ok = true;
                    }
                }
            }
        }
        if (props) props->Release();
        if (frame) frame->Release();
        if (encoder) encoder->Release();
        if (stream) stream->Release();
        factory->Release();
    }

    if (needCoUninit) CoUninitialize();
    if (!ok) {
        std::wstring bmpPath = path + L".bmp";
        Logger::Warn("WeatherCapture: WIC JPEG failed, falling back to BMP: %s", WideToUtf8(bmpPath).c_str());
        return SaveBGRAAsBmpFallback(bmpPath, img);
    }
    return true;
}

void WeatherCapture::FinalizeFlickerBurst(const Scenario& sc, Stage3GI& stage3, DlssEngine& dlss,
                                          const LightingConfig& cfg, float fps) {
    const uint32_t w = m_burstFirstFrame.w;
    const uint32_t h = m_burstFirstFrame.h;
    const int nDiffs = std::max(1, m_burstFrameIdx - 1);
    if (w == 0 || h == 0 || m_burstMaxDelta.size() < (size_t)w * h) return;

    m_curReport.modFps   = fps;
    m_curReport.avgLum   = stage3.GetLiveAvgLum();
    m_curReport.hasSun   = stage3.HasLiveSun();
    m_curReport.sunFrac  = stage3.GetLiveSunFraction();
    m_curReport.rain     = stage3.GetLiveRainLevel();
    m_curReport.wetDep   = stage3.GetLiveWetDeposit();
    m_curReport.daylight = stage3.GetLiveDaylight();
    m_curReport.cabinPct = stage3.GetLiveCabinRatio() * 100.0f;
    m_curReport.elevDeg  = stage3.GetLiveSunElevDeg();
    m_curReport.renderW  = stage3.GetCapturedWidth() ? stage3.GetCapturedWidth() : w;
    m_curReport.renderH  = stage3.GetCapturedHeight() ? stage3.GetCapturedHeight() : h;
    m_curReport.displayW = w;
    m_curReport.displayH = h;
    m_curReport.aaMode   = dlss.RanThisFrame() ? dlss.GetQualityName() : (cfg.dlssMode > 0 ? "Ready" : "Off");
    m_curReport.modStats = ComputeImageStats(m_burstFirstFrame);

    FlickerStats fs{};
    uint64_t histMean[512] = {}; // 0.5-step histogram up to 255
    double sumAll = 0.0, sumTop = 0.0, sumMid = 0.0, sumBot = 0.0;
    uint64_t cntAll = 0, cntTop = 0, cntMid = 0, cntBot = 0;
    uint64_t cntGt4 = 0, cntGt10 = 0, cntGt20 = 0, cntMidGt10 = 0;
    const uint32_t yTopEnd = (h * 30u) / 100u;
    const uint32_t yBotBeg = (h * 70u) / 100u;

    CapturedImage heatImg{};
    heatImg.w = w;
    heatImg.h = h;
    heatImg.bgra.resize((size_t)w * h * 4u);

    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            size_t idx = (size_t)y * w + x;
            float meanD = m_burstSumDelta[idx] / (float)nDiffs;
            float maxD  = m_burstMaxDelta[idx];
            sumAll += meanD;
            cntAll++;
            int hbin = std::max(0, std::min(511, (int)(meanD * 2.0f + 0.5f)));
            histMean[hbin]++;
            if (maxD > 4.0f)  cntGt4++;
            if (maxD > 10.0f) cntGt10++;
            if (maxD > 20.0f) cntGt20++;

            if (y < yTopEnd) {
                sumTop += meanD; cntTop++;
            } else if (y < yBotBeg) {
                sumMid += meanD; cntMid++;
                if (maxD > 10.0f) cntMidGt10++;
            } else {
                sumBot += meanD; cntBot++;
            }

            // Build vivid amplified temporal flicker heatmap overlaid on 30% darkened scene!
            const uint8_t* sp = &m_burstFirstFrame.bgra[idx * 4u];
            float br = sp[2] * 0.30f;
            float bg = sp[1] * 0.30f;
            float bb = sp[0] * 0.30f;
            float hr = 0.0f, hg = 0.0f, hb = 0.0f;
            if (maxD > 2.0f) {
                float t = std::min(1.0f, (maxD - 2.0f) / 22.0f);
                if (t < 0.33f) {
                    float u = t / 0.33f;
                    hb = 255.0f; hg = 220.0f * u; hr = 0.0f;
                } else if (t < 0.66f) {
                    float u = (t - 0.33f) / 0.33f;
                    hb = 255.0f * (1.0f - u); hg = 255.0f; hr = 255.0f * u;
                } else {
                    float u = (t - 0.66f) / 0.34f;
                    hb = 180.0f * u; hg = 255.0f * (1.0f - 0.75f * u); hr = 255.0f;
                }
                float alpha = std::min(0.92f, 0.30f + 0.65f * t);
                br = br * (1.0f - alpha) + hr * alpha;
                bg = bg * (1.0f - alpha) + hg * alpha;
                bb = bb * (1.0f - alpha) + hb * alpha;
            }
            uint8_t* dp = &heatImg.bgra[idx * 4u];
            dp[0] = (uint8_t)std::max(0, std::min(255, (int)(bb + 0.5f)));
            dp[1] = (uint8_t)std::max(0, std::min(255, (int)(bg + 0.5f)));
            dp[2] = (uint8_t)std::max(0, std::min(255, (int)(br + 0.5f)));
            dp[3] = 255;
        }
    }

    auto findHistPct = [&](double p) -> float {
        uint64_t target = (uint64_t)(p * (double)cntAll);
        uint64_t acc = 0;
        for (int i = 0; i < 512; ++i) {
            acc += histMean[i];
            if (acc >= target) return (float)i * 0.5f;
        }
        return 255.0f;
    };
    fs.meanDelta  = (cntAll > 0) ? (float)(sumAll / (double)cntAll) : 0.0f;
    fs.p99Delta   = findHistPct(0.99);
    fs.p999Delta  = findHistPct(0.999);
    fs.pctGt4     = (cntAll > 0) ? (float)(100.0 * (double)cntGt4 / (double)cntAll) : 0.0f;
    fs.pctGt10    = (cntAll > 0) ? (float)(100.0 * (double)cntGt10 / (double)cntAll) : 0.0f;
    fs.pctGt20    = (cntAll > 0) ? (float)(100.0 * (double)cntGt20 / (double)cntAll) : 0.0f;
    fs.topMean    = (cntTop > 0) ? (float)(sumTop / (double)cntTop) : 0.0f;
    fs.midMean    = (cntMid > 0) ? (float)(sumMid / (double)cntMid) : 0.0f;
    fs.botMean    = (cntBot > 0) ? (float)(sumBot / (double)cntBot) : 0.0f;
    fs.midPctGt10 = (cntMid > 0) ? (float)(100.0 * (double)cntMidGt10 / (double)cntMid) : 0.0f;

    // Locate hottest 16x16 block (ignoring very edges/HUD corners: x in [5%,95%], y in [8%,88%])
    const uint32_t bx0 = (w * 5u) / 100u, bx1 = (w * 95u) / 100u;
    const uint32_t by0 = (h * 8u) / 100u, by1 = (h * 88u) / 100u;
    uint32_t bestX = w / 2, bestY = h / 2;
    float bestBlk = -1.0f;
    for (uint32_t y = by0; y + 16u <= by1; y += 16u) {
        for (uint32_t x = bx0; x + 16u <= bx1; x += 16u) {
            float bsum = 0.0f;
            for (uint32_t dy = 0; dy < 16u; dy += 2u) {
                for (uint32_t dx = 0; dx < 16u; dx += 2u) {
                    bsum += m_burstMaxDelta[(size_t)(y + dy) * w + (x + dx)];
                }
            }
            float bavg = bsum / 64.0f;
            if (bavg > bestBlk) {
                bestBlk = bavg;
                bestX = x + 8u;
                bestY = y + 8u;
            }
        }
    }
    fs.hotspotX = bestX;
    fs.hotspotY = bestY;
    fs.maxBlockDelta = std::max(0.0f, bestBlk);
    m_curReport.hasFlicker = true;
    m_curReport.flkStats   = fs;

    // Draw a crisp green target rectangle around the hottest 320x180 region on a copy of firstFrame
    CapturedImage annotated = m_burstFirstFrame;
    const uint32_t cropW = std::min(320u, w);
    const uint32_t cropH = std::min(180u, h);
    uint32_t rx0 = (bestX > cropW / 2) ? (bestX - cropW / 2) : 0u;
    uint32_t ry0 = (bestY > cropH / 2) ? (bestY - cropH / 2) : 0u;
    if (rx0 + cropW > w) rx0 = w - cropW;
    if (ry0 + cropH > h) ry0 = h - cropH;
    if (fs.maxBlockDelta > 3.5f) {
        FillRectBGRA(annotated, rx0, ry0, cropW, 3u, 40, 255, 90);
        FillRectBGRA(annotated, rx0, ry0 + cropH - 3u, cropW, 3u, 40, 255, 90);
        FillRectBGRA(annotated, rx0, ry0, 3u, cropH, 40, 255, 90);
        FillRectBGRA(annotated, rx0 + cropW - 3u, ry0, 3u, cropH, 40, 255, 90);
    }

    std::wstring wTag(sc.tag.begin(), sc.tag.end());
    char leftHdr[160], rightHdr[160];
    snprintf(leftHdr, sizeof(leftHdr), "%s | FPS=%.0f | PEAK=(%u,%u) BLK=%.1f",
             sc.labelAscii.c_str(), fps, fs.hotspotX, fs.hotspotY, fs.maxBlockDelta);
    snprintf(rightHdr, sizeof(rightHdr), "FLICKER HEATMAP | MEAN=%.2f P99=%.1f | >4=%.2f%% >10=%.2f%% MID>10=%.2f%%",
             fs.meanDelta, fs.p99Delta, fs.pctGt4, fs.pctGt10, fs.midPctGt10);

    CapturedImage pair = BuildSideBySideCompare(annotated, heatImg, leftHdr, rightHdr, 960u, 34u);
    if (m_saveSingleImages) {
        SaveBGRAAsJpeg(m_sessionDirW + L"\\" + wTag + L"_HEATMAP.jpg", pair, 0.92f);
    }
    m_sheetRows.push_back(std::move(pair));

    // For baseline 00_full_on: save 4 consecutive full-res frames + a 3x-zoomed 2x2 pixel-by-pixel hotspot strip!
    if (m_curIdx == 0 && !m_burstSavedFrames.empty()) {
        for (size_t fi = 0; fi < m_burstSavedFrames.size(); ++fi) {
            wchar_t fbuf[32];
            swprintf(fbuf, 32, L"_f%02zu.jpg", fi);
            SaveBGRAAsJpeg(m_sessionDirW + L"\\" + wTag + fbuf, m_burstSavedFrames[fi], 0.93f);
        }
        if (m_burstSavedFrames.size() >= 4u) {
            const uint32_t zScale = 3u;
            const uint32_t tileW = cropW * zScale;
            const uint32_t tileH = cropH * zScale;
            const uint32_t hdrH  = 30u;
            const uint32_t gap   = 4u;
            CapturedImage grid{};
            grid.w = tileW * 2u + gap;
            grid.h = (tileH + hdrH) * 2u + gap;
            grid.bgra.assign((size_t)grid.w * grid.h * 4u, 255);
            FillRectBGRA(grid, 0, 0, grid.w, grid.h, 18, 20, 26);

            for (size_t fi = 0; fi < 4u; ++fi) {
                uint32_t gx = (fi % 2u) * (tileW + gap);
                uint32_t gy = (uint32_t)(fi / 2u) * (tileH + hdrH + gap);
                FillRectBGRA(grid, gx, gy, tileW, hdrH, 24, 28, 38);
                char flbl[96];
                snprintf(flbl, sizeof(flbl), "FRAME %zu (3X ZOOM) | CROP (%u,%u) %ux%u", fi, rx0, ry0, cropW, cropH);
                DrawTextBGRA(grid, (int)gx + 10, (int)gy + 8, flbl, 110, 245, 175, 2);
                const CapturedImage& src = m_burstSavedFrames[fi];
                for (uint32_t cy = 0; cy < cropH; ++cy) {
                    const uint8_t* sRow = src.bgra.data() + ((size_t)(ry0 + cy) * src.w + rx0) * 4u;
                    for (uint32_t sy = 0; sy < zScale; ++sy) {
                        uint8_t* dRow = grid.bgra.data() + ((size_t)(gy + hdrH + cy * zScale + sy) * grid.w + gx) * 4u;
                        for (uint32_t cx = 0; cx < cropW; ++cx) {
                            const uint8_t* px = sRow + (size_t)cx * 4u;
                            for (uint32_t sx = 0; sx < zScale; ++sx) {
                                uint8_t* dp = dRow + (size_t)(cx * zScale + sx) * 4u;
                                dp[0] = px[0]; dp[1] = px[1]; dp[2] = px[2]; dp[3] = 255;
                            }
                        }
                    }
                }
            }
            SaveBGRAAsJpeg(m_sessionDirW + L"\\00_full_on_HOTSPOT_4FRAMES_3X.jpg", grid, 0.94f);
        }
    }
    ClearFlickerBurstState();
}

void WeatherCapture::WriteReportFile() const {
    std::wstring rptPath = m_sessionDirW + L"\\report.txt";
    FILE* fp = _wfopen(rptPath.c_str(), L"wb");
    if (!fp) return;

    const char* hdrTitle = m_isFlickerDiag ? "Frame-by-Frame Flicker & 7-Stage Module Isolation Report"
                         : (m_isDrtMatrix  ? "DRT & Color Profile Matrix Verification Report"
                                           : "Auto Weather Benchmark Report");
    fprintf(fp, "=== OpenETS2Lighting V27.6 %s ===\n", hdrTitle);
    fprintf(fp, "OutputDir: %s\n", m_sessionDirUtf8.c_str());
    fprintf(fp, "Scenarios: %zu | IncludeVanilla: %d | DrtMatrix: %d | FlickerDiag: %d\n\n",
            m_reports.size(), m_includeVanilla ? 1 : 0, m_isDrtMatrix ? 1 : 0, m_isFlickerDiag ? 1 : 0);

    for (const auto& r : m_reports) {
        fprintf(fp, "[%s] %s (%s)\n", r.sc.tag.c_str(), r.sc.labelAscii.c_str(), r.sc.labelCn.c_str());
        fprintf(fp, "  Telemetry : avgLum=%.3f hasSun=%d sunFrac=%.2f rain=%.2f wetDep=%.2f day=%.2f cabin=%.0f%% elev=%.1fdeg\n",
                r.avgLum, r.hasSun ? 1 : 0, r.sunFrac, r.rain, r.wetDep, r.daylight, r.cabinPct, r.elevDeg);
        fprintf(fp, "  Resolution: render=%ux%u -> display=%ux%u | AA=%s\n",
                r.renderW, r.renderH, r.displayW, r.displayH, r.aaMode.c_str());
        fprintf(fp, "  CAPTURE   : FPS=%5.1f | MeanLum=%5.1f | P05=%5.1f P50=%5.1f P95=%5.1f | CrushBlk=%4.2f%% ClipWht=%4.2f%%\n",
                r.modFps, r.modStats.meanLum, r.modStats.p05Lum, r.modStats.p50Lum, r.modStats.p95Lum,
                r.modStats.crushBlackPct, r.modStats.clipWhitePct);
        if (r.hasDrtDiff) {
            fprintf(fp, "  PIXEL_DIFF: MAE_vs_Vanilla=%5.2f/255 | MAE_vs_ARRI_Classic=%5.2f/255 (non-zero proves shader change took effect!)\n",
                    r.maeVsVanilla, r.maeVsArri);
        }
        if (r.hasFlicker) {
            fprintf(fp, "  FLICKER   : MeanDelta=%.3f | P99=%.2f P99.9=%.2f | >4=%.3f%% >10=%.3f%% >20=%.3f%%\n",
                    r.flkStats.meanDelta, r.flkStats.p99Delta, r.flkStats.p999Delta,
                    r.flkStats.pctGt4, r.flkStats.pctGt10, r.flkStats.pctGt20);
            fprintf(fp, "  BANDS     : Top(0-30%%)=%.3f | Mid(30-70%%,DistantRoad)=%.3f (Mid>10=%.3f%%) | Bot(70-100%%)=%.3f | Peak=(%u,%u) BlkMax=%.2f\n",
                    r.flkStats.topMean, r.flkStats.midMean, r.flkStats.midPctGt10, r.flkStats.botMean,
                    r.flkStats.hotspotX, r.flkStats.hotspotY, r.flkStats.maxBlockDelta);
        }
        if (r.hasVanilla) {
            fprintf(fp, "  VAN (OFF) : FPS=%5.1f | MeanLum=%5.1f | P05=%5.1f P50=%5.1f P95=%5.1f | CrushBlk=%4.2f%% ClipWht=%4.2f%%\n",
                    r.vanFps, r.vanStats.meanLum, r.vanStats.p05Lum, r.vanStats.p50Lum, r.vanStats.p95Lum,
                    r.vanStats.crushBlackPct, r.vanStats.clipWhitePct);
            fprintf(fp, "  DELTA     : dFPS=%+5.1f | dMeanLum=%+5.1f | dCrushBlk=%+5.2f%% dClipWht=%+5.2f%%\n",
                    r.modFps - r.vanFps, r.modStats.meanLum - r.vanStats.meanLum,
                    r.modStats.crushBlackPct - r.vanStats.crushBlackPct,
                    r.modStats.clipWhitePct - r.vanStats.clipWhitePct);
        }
        fprintf(fp, "\n");
    }

    if (m_isFlickerDiag && m_reports.size() >= 2u && m_reports[0].hasFlicker) {
        const auto& base = m_reports[0].flkStats;
        fprintf(fp, "=== AUTO CULPRIT ISOLATION SUMMARY (vs 00_full_on: Mid>10=%.3f%%, P99=%.2f, BlkMax=%.2f) ===\n",
                base.midPctGt10, base.p99Delta, base.maxBlockDelta);
        for (size_t i = 1; i < m_reports.size(); ++i) {
            const auto& r = m_reports[i];
            if (!r.hasFlicker) continue;
            float dropMid = (base.midPctGt10 > 1e-4f) ? (100.0f * (base.midPctGt10 - r.flkStats.midPctGt10) / base.midPctGt10) : 0.0f;
            float dropP99 = (base.p99Delta > 1e-4f)   ? (100.0f * (base.p99Delta - r.flkStats.p99Delta) / base.p99Delta) : 0.0f;
            fprintf(fp, "  %-18s : Mid>10=%6.3f%% (%+6.1f%% drop) | P99=%5.2f (%+6.1f%% drop) | BlkMax=%5.2f\n",
                    r.sc.tag.c_str(), r.flkStats.midPctGt10, dropMid, r.flkStats.p99Delta, dropP99, r.flkStats.maxBlockDelta);
        }
    }
    fclose(fp);
}

void WeatherCapture::FinishScenarioAndAdvance(LightingConfig& cfg, Stage3GI& stage3, DlssEngine& dlss) {
    m_reports.push_back(m_curReport);
    m_curModImg = {};
    m_curIdx++;
    if (m_curIdx >= (int)m_scenarios.size()) {
        m_state = State::Finalize;
        m_waitFrames = 0;
        return;
    }

    const auto& nextSc = m_scenarios[(size_t)m_curIdx];
    ApplyScenarioLook(nextSc, cfg);
    if (!m_isDrtMatrix) {
        stage3.ResetHistory();
    }
    dlss.ResetHistory();

    m_curReport = {};
    m_curReport.sc = nextSc;
    m_state = nextSc.useConsole ? State::ConsoleOpenDown : State::SettleMod;
    m_settleElapsed = 0;
    m_settleStartMs = GetTickCount64();
    m_snappedMid = false;
    m_snappedPreCap = false;
    m_postSnapFrames = 0;
    SetWait(2, 60);
}

void WeatherCapture::TickFrame(ID3D11Device* device,
                               ID3D11DeviceContext* ctx,
                               IDXGISwapChain* swapChain,
                               HWND hwnd,
                               LightingConfig& cfg,
                               Stage3GI& stage3,
                               DlssEngine& dlss,
                               float fps) {
    if (m_state == State::Idle) return;
    m_hwnd = hwnd;

    const bool isGameFocused = (hwnd != nullptr && GetForegroundWindow() == hwnd);
    // Allow instant Esc abort at any point during the capture sequence
    if (isGameFocused && (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0) {
        Abort(cfg, "按下 Esc 取消");
        return;
    }
    // Safety guard: if player Alt-Tabs out during any console-input state, abort immediately so SendInput NEVER types into other apps!
    const bool inConsoleInputState =
        (m_state == State::ConsoleOpenDown || m_state == State::ConsoleOpenUp ||
         m_state == State::ConsoleTypeTime || m_state == State::ConsoleEnterTime ||
         m_state == State::ConsoleTypeWeather || m_state == State::ConsoleEnterWeather ||
         m_state == State::ConsoleCloseDown || m_state == State::ConsoleCloseUp);
    if (inConsoleInputState && !isGameFocused) {
        Abort(cfg, "游戏窗口失去焦点，已自动安全中止以防误输入");
        return;
    }

    if (m_waitFrames > 0) m_waitFrames--;
    if (m_waitFrames > 0 || (m_waitUntilMs != 0 && GetTickCount64() < m_waitUntilMs)) {
        return;
    }
    m_waitUntilMs = 0;

    if (m_state == State::WaitHideMenu) {
        const auto& sc = m_scenarios[(size_t)m_curIdx];
        m_curReport = {};
        m_curReport.sc = sc;
        m_settleElapsed = 0;
        m_settleStartMs = GetTickCount64();
        m_snappedMid = false;
        m_snappedPreCap = false;
        m_postSnapFrames = 0;
        if (sc.useConsole) {
            m_state = State::ConsoleOpenDown;
        } else {
            ApplyScenarioLook(sc, cfg);
            if (!m_isDrtMatrix) stage3.ResetHistory();
            dlss.ResetHistory();
            m_state = State::SettleMod;
        }
        return;
    }

    if (m_state == State::Finalize) {
        if (m_isDrtMatrix && m_drtHasPairLeft && m_drtPairLeftImg.w > 0) {
            CapturedImage row = BuildSideBySideCompare(m_drtPairLeftImg, m_drtPairLeftImg,
                                                       m_drtPairLeftHdr, m_drtPairLeftHdr, 960u, 34u);
            m_sheetRows.push_back(std::move(row));
            m_drtHasPairLeft = false;
        }
        if (m_sheetRows.size() >= 2u) {
            CapturedImage sheet = BuildContactSheet(m_sheetRows);
            std::wstring sheetName = m_isFlickerDiag ? L"\\SUMMARY_FLICKER_DIAG.jpg" : L"\\SUMMARY_CONTACT_SHEET.jpg";
            SaveBGRAAsJpeg(m_sessionDirW + sheetName, sheet, 0.90f);
        }
        WriteReportFile();

        m_lastOutputDirW    = m_sessionDirW;
        m_lastOutputDirUtf8 = m_sessionDirUtf8;
        RestoreSavedConfig(cfg);
        m_wantRestoreOverlay   = m_overlayWasVisible;
        m_state                = State::Idle;
        m_sheetRows.clear();
        m_curModImg = {};
        m_drtVanillaRef = {};
        m_drtArriRef = {};
        m_drtPairLeftImg = {};
        m_drtPairLeftHdr.clear();
        m_drtHasPairLeft = false;
        ClearFlickerBurstState();

        char doneBuf[256];
        if (m_isFlickerDiag) {
            snprintf(doneBuf, sizeof(doneBuf), "逐帧频闪诊断完成! (%zu组隔离热力图 + 3倍局部逐帧放大图 + report.txt)", m_reports.size());
        } else if (m_isDrtMatrix) {
            snprintf(doneBuf, sizeof(doneBuf), "全部 %zu 种 DRT/色彩风格同帧验证已完成! (含 2x4 总览拼图 + 像素差 report.txt)", m_reports.size());
        } else {
            snprintf(doneBuf, sizeof(doneBuf), "全部 %zu 组天气对比截图已完成! (含总览拼图 + report.txt)", m_reports.size());
        }
        m_lastResultText = doneBuf;
        m_progressText.clear();
        Logger::Info("WeatherCapture: Completed %zu scenarios -> %s", m_reports.size(), m_lastOutputDirUtf8.c_str());
        return;
    }

    const auto& sc = m_scenarios[(size_t)m_curIdx];
    char progBuf[192];

    switch (m_state) {
        case State::ConsoleOpenDown:
            snprintf(progBuf, sizeof(progBuf), "[%d/%zu] 切换天气: %s (打开控制台)...", m_curIdx + 1, m_scenarios.size(), sc.labelCn.c_str());
            m_progressText = progBuf;
            SendScanKey(0x29, false); // `~ key down
            m_consoleCurrentlyOpen = true;
            SetWait(2, 40);
            m_state = State::ConsoleOpenUp;
            break;

        case State::ConsoleOpenUp:
            SendScanKey(0x29, true); // `~ key up
            SetWait(4, 150);
            m_state = State::ConsoleTypeTime;
            break;

        case State::ConsoleTypeTime: {
            char cmd[64];
            snprintf(cmd, sizeof(cmd), "g_set_time %d %d", sc.hour, sc.minute);
            SendUnicodeString(cmd);
            SetWait(2, 50);
            m_state = State::ConsoleEnterTime;
            break;
        }

        case State::ConsoleEnterTime:
            SendScanKey(0x1C, false); // Enter
            SendScanKey(0x1C, true);
            SetWait(4, 140);
            m_state = State::ConsoleTypeWeather;
            break;

        case State::ConsoleTypeWeather: {
            char cmd[64];
            snprintf(cmd, sizeof(cmd), "g_set_weather %d f", sc.weather);
            SendUnicodeString(cmd);
            SetWait(2, 50);
            m_state = State::ConsoleEnterWeather;
            break;
        }

        case State::ConsoleEnterWeather:
            SendScanKey(0x1C, false);
            SendScanKey(0x1C, true);
            SetWait(4, 140);
            m_state = State::ConsoleCloseDown;
            break;

        case State::ConsoleCloseDown:
            SendScanKey(0x29, false);
            SetWait(2, 40);
            m_state = State::ConsoleCloseUp;
            break;

        case State::ConsoleCloseUp:
            SendScanKey(0x29, true);
            m_consoleCurrentlyOpen = false;
            cfg.enabled = true;
            stage3.ResetHistory();
            dlss.ResetHistory();
            m_curReport = {};
            m_curReport.sc = sc;
            m_settleElapsed = 0;
            m_settleStartMs = GetTickCount64() + 200; // starts right after console slide-up completes
            m_snappedMid = false;
            m_snappedPreCap = false;
            m_postSnapFrames = 0;
            SetWait(4, 200);
            m_state = State::SettleMod;
            break;

        case State::SettleMod: {
            ApplyScenarioLook(sc, cfg);
            m_settleElapsed++;
            const ULONGLONG nowMs = GetTickCount64();
            if (m_settleStartMs == 0 || nowMs < m_settleStartMs) m_settleStartMs = nowMs;
            const float elapsedSec = (float)(nowMs - m_settleStartMs) * 0.001f;

            if (m_isFlickerDiag) {
                snprintf(progBuf, sizeof(progBuf), "[%d/%zu] 频闪隔离: %s (稳定中...)",
                         m_curIdx + 1, m_scenarios.size(), sc.labelCn.c_str());
                m_progressText = progBuf;
                if (elapsedSec >= 0.28f && m_settleElapsed >= 10) {
                    ClearFlickerBurstState();
                    m_burstTargetFrames = 8;
                    m_state = State::CaptureFlickerBurst;
                }
                break;
            }

            if (m_isDrtMatrix) {
                snprintf(progBuf, sizeof(progBuf), "[%d/%zu] DRT验证: %s (等待画面稳定...)",
                         m_curIdx + 1, m_scenarios.size(), sc.labelCn.c_str());
                m_progressText = progBuf;
                if (elapsedSec >= 0.35f && m_settleElapsed >= 10) {
                    m_state = State::CaptureMod;
                }
                break;
            }

            const float baseTargetSec = sc.useConsole ? m_settleWeatherSec : std::min(0.60f, m_settleWeatherSec);
            const int minFrames = sc.useConsole ? 30 : 16;

            // Mid-wait snap once ETS2 has begun applying the new time/weather
            if (!m_snappedMid && elapsedSec >= baseTargetSec * 0.55f) {
                stage3.SnapLiveStateForCapture();
                m_snappedMid = true;
            }

            // Smart rain arrival guard: if this is a rain scenario and rain is still ramping up,
            // extend wait by up to +1.5s until rain telemetry arrives so we never shoot a dry "rain" frame!
            const bool waitingRainRamp = (sc.useConsole && sc.weather == 1 && stage3.GetLiveRainLevel() < 0.25f);
            const float effectiveTargetSec = waitingRainRamp ? (baseTargetSec + 2.5f) : baseTargetSec;

            if (!m_snappedPreCap) {
                if (waitingRainRamp && elapsedSec >= baseTargetSec) {
                    snprintf(progBuf, sizeof(progBuf), "[%d/%zu] %s — 等待雨势完全切换 (%.1fs / %.1fs)...",
                             m_curIdx + 1, m_scenarios.size(), sc.labelCn.c_str(), elapsedSec, effectiveTargetSec);
                } else {
                    snprintf(progBuf, sizeof(progBuf), "[%d/%zu] %s — 等待天气与光影稳定 (%.1fs / %.1fs)...",
                             m_curIdx + 1, m_scenarios.size(), sc.labelCn.c_str(), elapsedSec, baseTargetSec);
                }
                m_progressText = progBuf;
                if (elapsedSec >= effectiveTargetSec && m_settleElapsed >= minFrames) {
                    // Final wetness/IBL snap right after weather has fully settled, then let 8 frames converge
                    stage3.SnapLiveStateForCapture();
                    m_snappedPreCap = true;
                    m_postSnapFrames = 0;
                }
            } else {
                m_postSnapFrames++;
                snprintf(progBuf, sizeof(progBuf), "[%d/%zu] %s — 正在同步 IBL 并准备截图...",
                         m_curIdx + 1, m_scenarios.size(), sc.labelCn.c_str());
                m_progressText = progBuf;
                if (m_postSnapFrames >= 8) {
                    m_state = State::CaptureMod;
                }
            }
            break;
        }

        case State::CaptureFlickerBurst: {
            ApplyScenarioLook(sc, cfg);
            snprintf(progBuf, sizeof(progBuf), "[%d/%zu] 频闪抓拍: %s (第 %d/%d 连续帧)",
                     m_curIdx + 1, m_scenarios.size(), sc.labelCn.c_str(),
                     m_burstFrameIdx + 1, m_burstTargetFrames);
            m_progressText = progBuf;

            CapturedImage frameImg;
            if (ReadbackBackbuffer(device, ctx, swapChain, frameImg) && frameImg.w > 0 && frameImg.h > 0) {
                if (m_burstFrameIdx == 0) {
                    m_burstFirstFrame = frameImg;
                    m_burstPrevFrame  = frameImg;
                    m_burstSumDelta.assign((size_t)frameImg.w * frameImg.h, 0.0f);
                    m_burstMaxDelta.assign((size_t)frameImg.w * frameImg.h, 0.0f);
                } else if (frameImg.w == m_burstPrevFrame.w && frameImg.h == m_burstPrevFrame.h) {
                    const size_t nPx = (size_t)frameImg.w * frameImg.h;
                    const uint8_t* a = m_burstPrevFrame.bgra.data();
                    const uint8_t* b = frameImg.bgra.data();
                    for (size_t i = 0; i < nPx; ++i) {
                        float d = (float)(std::abs((int)a[i * 4 + 0] - (int)b[i * 4 + 0])
                                        + std::abs((int)a[i * 4 + 1] - (int)b[i * 4 + 1])
                                        + std::abs((int)a[i * 4 + 2] - (int)b[i * 4 + 2])) * (1.0f / 3.0f);
                        m_burstSumDelta[i] += d;
                        if (d > m_burstMaxDelta[i]) m_burstMaxDelta[i] = d;
                    }
                    m_burstPrevFrame = frameImg;
                }
                if (m_curIdx == 0 && m_burstSavedFrames.size() < 4u) {
                    m_burstSavedFrames.push_back(std::move(frameImg));
                }
                m_burstFrameIdx++;
            } else {
                // If readback transiently fails, bail out of this burst gracefully
                m_burstFrameIdx = m_burstTargetFrames;
            }

            if (m_burstFrameIdx >= m_burstTargetFrames) {
                FinalizeFlickerBurst(sc, stage3, dlss, cfg, fps);
                FinishScenarioAndAdvance(cfg, stage3, dlss);
            }
            break;
        }

        case State::CaptureMod: {
            CapturedImage modImg;
            if (ReadbackBackbuffer(device, ctx, swapChain, modImg)) {
                m_curReport.modFps   = fps;
                m_curReport.avgLum   = stage3.GetLiveAvgLum();
                m_curReport.hasSun   = stage3.HasLiveSun();
                m_curReport.sunFrac  = stage3.GetLiveSunFraction();
                m_curReport.rain     = stage3.GetLiveRainLevel();
                m_curReport.wetDep   = stage3.GetLiveWetDeposit();
                m_curReport.daylight = stage3.GetLiveDaylight();
                m_curReport.cabinPct = stage3.GetLiveCabinRatio() * 100.0f;
                m_curReport.elevDeg  = stage3.GetLiveSunElevDeg();
                m_curReport.renderW  = stage3.GetCapturedWidth() ? stage3.GetCapturedWidth() : modImg.w;
                m_curReport.renderH  = stage3.GetCapturedHeight() ? stage3.GetCapturedHeight() : modImg.h;
                m_curReport.displayW = modImg.w;
                m_curReport.displayH = modImg.h;
                m_curReport.aaMode   = dlss.RanThisFrame() ? dlss.GetQualityName() : (cfg.dlssMode > 0 ? "Ready" : "Off");
                m_curReport.modStats = ComputeImageStats(modImg);

                std::wstring wTag(sc.tag.begin(), sc.tag.end());
                if (m_isDrtMatrix) {
                    if (m_saveSingleImages) {
                        SaveBGRAAsJpeg(m_sessionDirW + L"\\" + wTag + L".jpg", modImg, 0.92f);
                    }
                    if (m_curIdx == 0) {
                        m_drtVanillaRef = modImg;
                    } else if (m_curIdx == 1) {
                        m_drtArriRef = modImg;
                    }
                    m_curReport.hasDrtDiff = true;
                    m_curReport.maeVsVanilla = (m_drtVanillaRef.w > 0) ? ComputeImageMAE(modImg, m_drtVanillaRef) : 0.0f;
                    m_curReport.maeVsArri    = (m_drtArriRef.w > 0)    ? ComputeImageMAE(modImg, m_drtArriRef)    : 0.0f;

                    char hdr[160];
                    snprintf(hdr, sizeof(hdr), "%s | LUM=%.0f P05=%.0f P95=%.0f | dVAN=%.1f dARRI=%.1f",
                             sc.labelAscii.c_str(), m_curReport.modStats.meanLum,
                             m_curReport.modStats.p05Lum, m_curReport.modStats.p95Lum,
                             m_curReport.maeVsVanilla, m_curReport.maeVsArri);
                    if (!m_drtHasPairLeft) {
                        m_drtPairLeftImg = std::move(modImg);
                        m_drtPairLeftHdr = hdr;
                        m_drtHasPairLeft = true;
                    } else {
                        CapturedImage row = BuildSideBySideCompare(m_drtPairLeftImg, modImg,
                                                                   m_drtPairLeftHdr, hdr, 960u, 34u);
                        m_sheetRows.push_back(std::move(row));
                        m_drtPairLeftImg = {};
                        m_drtPairLeftHdr.clear();
                        m_drtHasPairLeft = false;
                    }
                } else {
                    if (m_saveSingleImages || !m_includeVanilla) {
                        SaveBGRAAsJpeg(m_sessionDirW + L"\\" + wTag + L"_MOD.jpg", modImg, 0.92f);
                    }
                    m_curModImg = std::move(modImg);
                }
            }
            if (m_includeVanilla) {
                cfg.enabled = false;
                stage3.ResetHistory();
                dlss.ResetHistory();
                m_settleElapsed = 0;
                m_settleStartMs = GetTickCount64();
                m_state = State::SettleVanilla;
            } else {
                FinishScenarioAndAdvance(cfg, stage3, dlss);
            }
            break;
        }

        case State::SettleVanilla: {
            cfg.enabled = false;
            m_settleElapsed++;
            const ULONGLONG nowMs = GetTickCount64();
            if (m_settleStartMs == 0 || nowMs < m_settleStartMs) m_settleStartMs = nowMs;
            const float elapsedSec = (float)(nowMs - m_settleStartMs) * 0.001f;
            snprintf(progBuf, sizeof(progBuf), "[%d/%zu] %s — 等待原版画质稳定 (%.1fs / %.1fs)...",
                     m_curIdx + 1, m_scenarios.size(), sc.labelCn.c_str(), elapsedSec, m_settleVanillaSec);
            m_progressText = progBuf;
            if (elapsedSec >= m_settleVanillaSec && m_settleElapsed >= 16) {
                m_state = State::CaptureVanilla;
            }
            break;
        }

        case State::CaptureVanilla: {
            CapturedImage vanImg;
            if (ReadbackBackbuffer(device, ctx, swapChain, vanImg)) {
                m_curReport.hasVanilla = true;
                m_curReport.vanFps     = fps;
                m_curReport.vanStats   = ComputeImageStats(vanImg);

                std::wstring wTag(sc.tag.begin(), sc.tag.end());
                if (m_saveSingleImages) {
                    SaveBGRAAsJpeg(m_sessionDirW + L"\\" + wTag + L"_VANILLA.jpg", vanImg, 0.92f);
                }

                char leftHdr[160], rightHdr[160];
                snprintf(leftHdr, sizeof(leftHdr), "VANILLA (OFF) | %s | FPS=%.0f | LUM=%.0f BLK=%.1f%% WHT=%.1f%%",
                         sc.labelAscii.c_str(), m_curReport.vanFps, m_curReport.vanStats.meanLum,
                         m_curReport.vanStats.crushBlackPct, m_curReport.vanStats.clipWhitePct);
                snprintf(rightHdr, sizeof(rightHdr), "V27.6 (ON) | FPS=%.0f | LUM=%.0f SUN=%.0f%% RAIN=%.0f%% ELEV=%.0f | %s",
                         m_curReport.modFps, m_curReport.modStats.meanLum,
                         m_curReport.sunFrac * 100.0f, m_curReport.rain * 100.0f, m_curReport.elevDeg,
                         m_curReport.aaMode.c_str());

                CapturedImage cmp = BuildSideBySideCompare(vanImg, m_curModImg, leftHdr, rightHdr, 1280u, 36u);
                SaveBGRAAsJpeg(m_sessionDirW + L"\\" + wTag + L"_COMPARE.jpg", cmp, 0.92f);

                if (m_scenarios.size() >= 2u) {
                    CapturedImage row = BuildSideBySideCompare(vanImg, m_curModImg, leftHdr, rightHdr, 960u, 34u);
                    m_sheetRows.push_back(std::move(row));
                }
            }
            FinishScenarioAndAdvance(cfg, stage3, dlss);
            break;
        }

        default:
            break;
    }
}

} // namespace ol
