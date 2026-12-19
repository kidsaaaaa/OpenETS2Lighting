#include "config.h"
#include "logger.h"
#include <fstream>
#include <sstream>
#include <algorithm>
#include <windows.h>

namespace ol {

void LightingConfig::ResetStage2Defaults() {
    s2SunKeyBoost       = 2.15f;
    s2AmbientFill       = 0.66f;
    s2SkyIBLStrength    = 0.90f;
    s2AlbedoDepth       = 1.06f;
    s2ContactAO         = 1.28f;
    s2SpecIBL           = 0.96f;
    s2Clearcoat         = 2.10f;
    s2WetRoadDarken     = 1.18f;
    s2Exposure          = 1.16f;
    s2BloomScale        = 0.36f;
    s2HighlightShoulder = 44.0f;
    s2Contrast          = 1.05f;
    s2Saturation        = 0.94f;
    s2Temperature       = -0.04f;
    s2Tint              = 0.00f;
    s2FoliageNatural    = 0.88f;
    enableStage3GI      = true;
    s3SSGIIntensity     = 1.90f;
    s3SSGIOcclusion     = 1.12f;
    s3SSGIRadius        = 22.0f;
    s3SSRIntensity      = 2.05f;
    s3SSRRoadGloss      = 0.14f;
    s3SkyVividness      = 0.62f;
    s3FogClear          = 0.42f;
    s3SunScatter        = 0.78f;
    s3CabinLight        = 1.15f;
    s3GodRays           = 0.82f;
    s3Auto24h           = true;
    s3NightBounce       = 1.55f;
    s3ContactShadows    = 1.08f;
    s3DistanceShadows   = 1.05f;
    s3OpticalGlare      = 0.36f;
    s3SVGFTemporal      = 0.86f;
    s3MultiBounce       = 0.85f;
    s3VolumetricClouds  = 0.48f;
    s3CloudShadows      = 0.85f;
    s3CloudCoverage     = 0.48f;
    s3AtmoMood          = 0;
    s3DebugView         = 0;
    s2UseTonyMcMapface  = true;
    s3UseUE5Atmo        = true;
    s3UseVBGI           = true;
    enableP2GbufferMaterials = true;
    p2TruckCoatQuality       = 1.15f;
    p2RoadMicroNormal        = 1.00f;
    p2FoliageVolume          = 1.00f;
    p2WaterGlassQuality      = 1.00f;
    enableHardwareDXR   = false;
    dxrShadowSoftness   = 1.05f;
    dxrReflMaxDist      = 180.0f;
}

void LightingConfig::ApplyPreset(PresetMode preset) {
    switch (preset) {
    case PresetMode::RealisticDay:
        ResetStage2Defaults();
        iblDiffuseStrength = 0.20f;
        iblSpecularStrength = 0.24f;
        skySunElevation = 34.0f;
        skyTurbidity = 2.6f;
        sunLightBoost = 0.10f;
        shadowLift = 0.015f;
        wetnessBoost = 0.0f;
        aerialFogStrength = 0.0f;
        aoExteriorIntensity = 1.05f;
        aoCabinIntensity = 1.05f;
        enableAutoExposure = false;
        exposureBias = 0.0f;
        bloomThreshold = 1.25f;
        bloomIntensity = 0.18f;
        tonemapMode = TonemapMode::PBRNeutral;
        contrast = 1.03f;
        saturation = 1.04f;
        temperature = 0.01f;
        break;
    case PresetMode::GoldenHour:
        // Stage-2/3: Dramatic warm golden-hour cinema sunset!
        ResetStage2Defaults();
        s2SunKeyBoost       = 2.35f;
        s2AmbientFill       = 0.36f;
        s2SkyIBLStrength    = 0.90f;
        s2AlbedoDepth       = 1.16f;
        s2ContactAO         = 1.25f;
        s2SpecIBL           = 1.00f;
        s2Clearcoat         = 1.95f;
        s2WetRoadDarken     = 1.10f;
        s2Exposure          = 1.14f;
        s2BloomScale        = 0.72f;
        s2HighlightShoulder = 24.0f;
        s2Contrast          = 1.24f;
        s2Saturation        = 1.22f;
        s2Temperature       = 0.16f;
        s2Tint              = 0.02f;
        s2FoliageNatural    = 0.55f;
        s3SSGIIntensity     = 1.75f;
        s3SunScatter        = 1.25f;
        s3SkyVividness      = 1.15f;
        break;
    case PresetMode::OvercastNordic:
        // Stage-2/3: Crisp European overcast / moody wet tarmac reflections
        ResetStage2Defaults();
        s2SunKeyBoost       = 1.65f;
        s2AmbientFill       = 0.55f;
        s2SkyIBLStrength    = 0.88f;
        s2AlbedoDepth       = 1.18f;
        s2ContactAO         = 1.20f;
        s2SpecIBL           = 1.05f;
        s2Clearcoat         = 1.85f;
        s2WetRoadDarken     = 1.30f;
        s2Exposure          = 1.18f;
        s2BloomScale        = 0.45f;
        s2HighlightShoulder = 30.0f;
        s2Contrast          = 1.18f;
        s2Saturation        = 1.06f;
        s2Temperature       = -0.07f;
        s2Tint              = 0.00f;
        s2FoliageNatural    = 0.65f;
        s3SSRRoadGloss      = 0.40f;
        s3SSRIntensity      = 1.50f;
        break;
    case PresetMode::CrispNight:
        // Stage-2/3: High-contrast crisp night headlights & dark asphalt
        ResetStage2Defaults();
        s2SunKeyBoost       = 1.82f;
        s2AmbientFill       = 0.36f;
        s2SkyIBLStrength    = 0.75f;
        s2AlbedoDepth       = 1.18f;
        s2ContactAO         = 1.30f;
        s2SpecIBL           = 0.95f;
        s2Clearcoat         = 1.90f;
        s2WetRoadDarken     = 1.25f;
        s2Exposure          = 1.15f;
        s2BloomScale        = 0.68f;
        s2HighlightShoulder = 26.0f;
        s2Contrast          = 1.24f;
        s2Saturation        = 1.12f;
        s2Temperature       = -0.05f;
        s2Tint              = 0.00f;
        s2FoliageNatural    = 0.55f;
        s3SSRRoadGloss      = 0.15f;
        s3SSRIntensity      = 1.35f;
        break;
    default:
        break;
    }
}

namespace {
std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int sz = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string out(sz, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), out.data(), sz, nullptr, nullptr);
    return out;
}
} // namespace

bool LightingConfig::LoadFromFile(const std::wstring& path) {
    FILE* fp = _wfopen(path.c_str(), L"rb");
    if (!fp) return false;
    fseek(fp, 0, SEEK_END);
    long len = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    std::string content(len > 0 ? len : 0, '\0');
    if (len > 0) fread(content.data(), 1, len, fp);
    fclose(fp);

    std::istringstream iss(content);
    std::string line;
    auto parseBool = [](const std::string& v) { return v == "1" || v == "true" || v == "True"; };
    while (std::getline(iss, line)) {
        line = Trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';' || line[0] == '[') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = Trim(line.substr(0, eq));
        std::string v = Trim(line.substr(eq + 1));
        try {
            if (k == "enabled") enabled = parseBool(v);
            else if (k == "inputIsSRGB") inputIsSRGB = parseBool(v);
            else if (k == "toggleMenuKey") toggleMenuKey = std::stoi(v);
            else if (k == "reversedZ") reversedZ = parseBool(v);
            else if (k == "depthPassOverride") depthPassOverride = std::stoi(v);
            else if (k == "cameraNear") cameraNear = std::stof(v);
            else if (k == "cameraFar") cameraFar = std::stof(v);
            else if (k == "cameraFovY") cameraFovY = std::stof(v);
            else if (k == "enableIBL") enableIBL = parseBool(v);
            else if (k == "iblDiffuseStrength") iblDiffuseStrength = std::stof(v);
            else if (k == "iblSpecularStrength") iblSpecularStrength = std::stof(v);
            else if (k == "skySunElevation") skySunElevation = std::stof(v);
            else if (k == "skySunAzimuth") skySunAzimuth = std::stof(v);
            else if (k == "skyTurbidity") skyTurbidity = std::stof(v);
            else if (k == "sunLightBoost") sunLightBoost = std::stof(v);
            else if (k == "shadowLift") shadowLift = std::stof(v);
            else if (k == "wetnessBoost") wetnessBoost = std::stof(v);
            else if (k == "aerialFogStrength") aerialFogStrength = std::stof(v);
            else if (k == "aerialFogStart") aerialFogStart = std::stof(v);
            else if (k == "aerialFogDensity") aerialFogDensity = std::stof(v);
            else if (k == "customSkyHdrPath") customSkyHdrPath = v;
            else if (k == "enableGTAO") enableGTAO = parseBool(v);
            else if (k == "aoExteriorRadius") aoExteriorRadius = std::stof(v);
            else if (k == "aoExteriorIntensity") aoExteriorIntensity = std::stof(v);
            else if (k == "aoCabinDistance") aoCabinDistance = std::stof(v);
            else if (k == "aoCabinRadius") aoCabinRadius = std::stof(v);
            else if (k == "aoCabinIntensity") aoCabinIntensity = std::stof(v);
            else if (k == "aoTemporalBlend") aoTemporalBlend = std::stof(v);
            else if (k == "aoSamples") aoSamples = std::stoi(v);
            else if (k == "enableHDRTonemap") enableHDRTonemap = parseBool(v);
            else if (k == "enableAutoExposure") enableAutoExposure = parseBool(v);
            else if (k == "exposureBias") exposureBias = std::stof(v);
            else if (k == "autoExposureMin") autoExposureMin = std::stof(v);
            else if (k == "autoExposureMax") autoExposureMax = std::stof(v);
            else if (k == "autoExposureSpeed") autoExposureSpeed = std::stof(v);
            else if (k == "enableBloom") enableBloom = parseBool(v);
            else if (k == "bloomThreshold") bloomThreshold = std::stof(v);
            else if (k == "bloomKnee") bloomKnee = std::stof(v);
            else if (k == "bloomIntensity") bloomIntensity = std::stof(v);
            else if (k == "bloomRadius") bloomRadius = std::stof(v);
            else if (k == "tonemapMode") tonemapMode = (TonemapMode)std::stoi(v);
            else if (k == "contrast") contrast = std::stof(v);
            else if (k == "saturation") saturation = std::stof(v);
            else if (k == "temperature") temperature = std::stof(v);
            else if (k == "tint") tint = std::stof(v);
            else if (k == "enableTAA") enableTAA = parseBool(v);
            else if (k == "taaFeedback") taaFeedback = std::stof(v);
            else if (k == "taaVarianceClamp") taaVarianceClamp = std::stof(v);
            else if (k == "enableFXAA") enableFXAA = parseBool(v);
            else if (k == "fxaaQuality") fxaaQuality = std::stof(v);
            else if (k == "enableCAS") enableCAS = parseBool(v);
            else if (k == "casSharpness") casSharpness = std::stof(v);
            else if (k == "injectBeforePSHash") injectBeforePSHash = v;
            else if (k == "enableShaderOverrides") enableShaderOverrides = parseBool(v);
            else if (k == "s2SunKeyBoost") s2SunKeyBoost = std::stof(v);
            else if (k == "s2AmbientFill") s2AmbientFill = std::stof(v);
            else if (k == "s2SkyIBLStrength") s2SkyIBLStrength = std::stof(v);
            else if (k == "s2AlbedoDepth") s2AlbedoDepth = std::stof(v);
            else if (k == "s2ContactAO") s2ContactAO = std::stof(v);
            else if (k == "s2SpecIBL") s2SpecIBL = std::stof(v);
            else if (k == "s2Clearcoat") s2Clearcoat = std::stof(v);
            else if (k == "s2WetRoadDarken") s2WetRoadDarken = std::stof(v);
            else if (k == "s2Exposure") s2Exposure = std::stof(v);
            else if (k == "s2BloomScale") s2BloomScale = std::stof(v);
            else if (k == "s2HighlightShoulder") s2HighlightShoulder = std::stof(v);
            else if (k == "s2Contrast") s2Contrast = std::stof(v);
            else if (k == "s2Saturation") s2Saturation = std::stof(v);
            else if (k == "s2Temperature") s2Temperature = std::stof(v);
            else if (k == "s2Tint") s2Tint = std::stof(v);
            else if (k == "s2FoliageNatural") s2FoliageNatural = std::stof(v);
            else if (k == "enableStage3GI") enableStage3GI = parseBool(v);
            else if (k == "s3SSGIIntensity") s3SSGIIntensity = std::stof(v);
            else if (k == "s3SSGIOcclusion") s3SSGIOcclusion = std::stof(v);
            else if (k == "s3SSGIRadius") s3SSGIRadius = std::stof(v);
            else if (k == "s3SSRIntensity") s3SSRIntensity = std::stof(v);
            else if (k == "s3SSRRoadGloss") s3SSRRoadGloss = std::stof(v);
            else if (k == "s3SkyVividness") s3SkyVividness = std::stof(v);
            else if (k == "s3FogClear") s3FogClear = std::stof(v);
            else if (k == "s3SunScatter") s3SunScatter = std::stof(v);
            else if (k == "s3CabinLight") s3CabinLight = std::stof(v);
            else if (k == "s3GodRays") s3GodRays = std::stof(v);
            else if (k == "s3Auto24h") s3Auto24h = parseBool(v);
            else if (k == "s3NightBounce") s3NightBounce = std::stof(v);
            else if (k == "s3ContactShadows") s3ContactShadows = std::stof(v);
            else if (k == "s3DistanceShadows") s3DistanceShadows = std::stof(v);
            else if (k == "s3OpticalGlare") s3OpticalGlare = std::stof(v);
            else if (k == "s3SVGFTemporal") s3SVGFTemporal = std::stof(v);
            else if (k == "s3MultiBounce") s3MultiBounce = std::stof(v);
            else if (k == "s3VolumetricClouds") s3VolumetricClouds = std::stof(v);
            else if (k == "s3CloudShadows") s3CloudShadows = std::stof(v);
            else if (k == "s3CloudCoverage") s3CloudCoverage = std::stof(v);
            else if (k == "s3AtmoMood") s3AtmoMood = std::stoi(v);
            else if (k == "s2UseTonyMcMapface") s2UseTonyMcMapface = parseBool(v);
            else if (k == "s3UseUE5Atmo") s3UseUE5Atmo = parseBool(v);
            else if (k == "s3UseVBGI") s3UseVBGI = parseBool(v);
            else if (k == "enableP2GbufferMaterials") enableP2GbufferMaterials = parseBool(v);
            else if (k == "p2TruckCoatQuality") p2TruckCoatQuality = std::stof(v);
            else if (k == "p2RoadMicroNormal") p2RoadMicroNormal = std::stof(v);
            else if (k == "p2FoliageVolume") p2FoliageVolume = std::stof(v);
            else if (k == "p2WaterGlassQuality") p2WaterGlassQuality = std::stof(v);
            else if (k == "enableHardwareDXR") enableHardwareDXR = parseBool(v);
            else if (k == "dxrShadowSoftness") dxrShadowSoftness = std::stof(v);
            else if (k == "dxrReflMaxDist") dxrReflMaxDist = std::stof(v);
        } catch (...) {}
    }
    Logger::Info("Config loaded from file.");
    return true;
}

bool LightingConfig::SaveToFile(const std::wstring& path) const {
    FILE* fp = _wfopen(path.c_str(), L"wb");
    if (!fp) return false;
    fprintf(fp, "[General]\n");
    fprintf(fp, "enabled=%d\n", enabled ? 1 : 0);
    fprintf(fp, "inputIsSRGB=%d\n", inputIsSRGB ? 1 : 0);
    fprintf(fp, "toggleMenuKey=%d\n", toggleMenuKey);
    fprintf(fp, "reversedZ=%d\n", reversedZ ? 1 : 0);
    fprintf(fp, "depthPassOverride=%d\n", depthPassOverride);
    fprintf(fp, "cameraNear=%.4f\n", cameraNear);
    fprintf(fp, "cameraFar=%.4f\n", cameraFar);
    fprintf(fp, "cameraFovY=%.2f\n", cameraFovY);

    fprintf(fp, "\n[PBR_IBL]\n");
    fprintf(fp, "enableIBL=%d\n", enableIBL ? 1 : 0);
    fprintf(fp, "iblDiffuseStrength=%.4f\n", iblDiffuseStrength);
    fprintf(fp, "iblSpecularStrength=%.4f\n", iblSpecularStrength);
    fprintf(fp, "skySunElevation=%.2f\n", skySunElevation);
    fprintf(fp, "skySunAzimuth=%.2f\n", skySunAzimuth);
    fprintf(fp, "skyTurbidity=%.3f\n", skyTurbidity);
    fprintf(fp, "sunLightBoost=%.4f\n", sunLightBoost);
    fprintf(fp, "shadowLift=%.4f\n", shadowLift);
    fprintf(fp, "wetnessBoost=%.4f\n", wetnessBoost);
    fprintf(fp, "aerialFogStrength=%.4f\n", aerialFogStrength);
    fprintf(fp, "aerialFogStart=%.2f\n", aerialFogStart);
    fprintf(fp, "aerialFogDensity=%.6f\n", aerialFogDensity);
    fprintf(fp, "customSkyHdrPath=%s\n", customSkyHdrPath.c_str());

    fprintf(fp, "\n[GTAO]\n");
    fprintf(fp, "enableGTAO=%d\n", enableGTAO ? 1 : 0);
    fprintf(fp, "aoExteriorRadius=%.4f\n", aoExteriorRadius);
    fprintf(fp, "aoExteriorIntensity=%.4f\n", aoExteriorIntensity);
    fprintf(fp, "aoCabinDistance=%.4f\n", aoCabinDistance);
    fprintf(fp, "aoCabinRadius=%.4f\n", aoCabinRadius);
    fprintf(fp, "aoCabinIntensity=%.4f\n", aoCabinIntensity);
    fprintf(fp, "aoTemporalBlend=%.4f\n", aoTemporalBlend);
    fprintf(fp, "aoSamples=%d\n", aoSamples);

    fprintf(fp, "\n[HDR_Tonemap]\n");
    fprintf(fp, "enableHDRTonemap=%d\n", enableHDRTonemap ? 1 : 0);
    fprintf(fp, "enableAutoExposure=%d\n", enableAutoExposure ? 1 : 0);
    fprintf(fp, "exposureBias=%.4f\n", exposureBias);
    fprintf(fp, "autoExposureMin=%.4f\n", autoExposureMin);
    fprintf(fp, "autoExposureMax=%.4f\n", autoExposureMax);
    fprintf(fp, "autoExposureSpeed=%.4f\n", autoExposureSpeed);
    fprintf(fp, "enableBloom=%d\n", enableBloom ? 1 : 0);
    fprintf(fp, "bloomThreshold=%.4f\n", bloomThreshold);
    fprintf(fp, "bloomKnee=%.4f\n", bloomKnee);
    fprintf(fp, "bloomIntensity=%.4f\n", bloomIntensity);
    fprintf(fp, "bloomRadius=%.4f\n", bloomRadius);
    fprintf(fp, "tonemapMode=%d\n", (int)tonemapMode);
    fprintf(fp, "contrast=%.4f\n", contrast);
    fprintf(fp, "saturation=%.4f\n", saturation);
    fprintf(fp, "temperature=%.4f\n", temperature);
    fprintf(fp, "tint=%.4f\n", tint);

    fprintf(fp, "\n[AA_CAS]\n");
    fprintf(fp, "enableTAA=%d\n", enableTAA ? 1 : 0);
    fprintf(fp, "taaFeedback=%.4f\n", taaFeedback);
    fprintf(fp, "taaVarianceClamp=%.4f\n", taaVarianceClamp);
    fprintf(fp, "enableFXAA=%d\n", enableFXAA ? 1 : 0);
    fprintf(fp, "fxaaQuality=%.4f\n", fxaaQuality);
    fprintf(fp, "enableCAS=%d\n", enableCAS ? 1 : 0);
    fprintf(fp, "casSharpness=%.4f\n", casSharpness);

    fprintf(fp, "\n[ETS2_Pipeline]\n");
    fprintf(fp, "injectBeforePSHash=%s\n", injectBeforePSHash.c_str());
    fprintf(fp, "enableShaderOverrides=%d\n", enableShaderOverrides ? 1 : 0);

    fprintf(fp, "\n[Stage2_Photorealistic]\n");
    fprintf(fp, "s2SunKeyBoost=%.3f\n", s2SunKeyBoost);
    fprintf(fp, "s2AmbientFill=%.3f\n", s2AmbientFill);
    fprintf(fp, "s2SkyIBLStrength=%.3f\n", s2SkyIBLStrength);
    fprintf(fp, "s2AlbedoDepth=%.3f\n", s2AlbedoDepth);
    fprintf(fp, "s2ContactAO=%.3f\n", s2ContactAO);
    fprintf(fp, "s2SpecIBL=%.3f\n", s2SpecIBL);
    fprintf(fp, "s2Clearcoat=%.3f\n", s2Clearcoat);
    fprintf(fp, "s2WetRoadDarken=%.3f\n", s2WetRoadDarken);
    fprintf(fp, "s2Exposure=%.3f\n", s2Exposure);
    fprintf(fp, "s2BloomScale=%.3f\n", s2BloomScale);
    fprintf(fp, "s2HighlightShoulder=%.2f\n", s2HighlightShoulder);
    fprintf(fp, "s2Contrast=%.3f\n", s2Contrast);
    fprintf(fp, "s2Saturation=%.3f\n", s2Saturation);
    fprintf(fp, "s2Temperature=%.3f\n", s2Temperature);
    fprintf(fp, "s2Tint=%.3f\n", s2Tint);
    fprintf(fp, "s2FoliageNatural=%.3f\n", s2FoliageNatural);

    fprintf(fp, "\n[Stage3_SSGI_SSR]\n");
    fprintf(fp, "enableStage3GI=%d\n", enableStage3GI ? 1 : 0);
    fprintf(fp, "s3SSGIIntensity=%.3f\n", s3SSGIIntensity);
    fprintf(fp, "s3SSGIOcclusion=%.3f\n", s3SSGIOcclusion);
    fprintf(fp, "s3SSGIRadius=%.2f\n", s3SSGIRadius);
    fprintf(fp, "s3SSRIntensity=%.3f\n", s3SSRIntensity);
    fprintf(fp, "s3SSRRoadGloss=%.3f\n", s3SSRRoadGloss);
    fprintf(fp, "s3SkyVividness=%.3f\n", s3SkyVividness);
    fprintf(fp, "s3FogClear=%.3f\n", s3FogClear);
    fprintf(fp, "s3SunScatter=%.3f\n", s3SunScatter);
    fprintf(fp, "s3CabinLight=%.3f\n", s3CabinLight);
    fprintf(fp, "s3GodRays=%.3f\n", s3GodRays);
    fprintf(fp, "s3Auto24h=%d\n", s3Auto24h ? 1 : 0);
    fprintf(fp, "s3NightBounce=%.3f\n", s3NightBounce);
    fprintf(fp, "s3ContactShadows=%.3f\n", s3ContactShadows);
    fprintf(fp, "s3DistanceShadows=%.3f\n", s3DistanceShadows);
    fprintf(fp, "s3OpticalGlare=%.3f\n", s3OpticalGlare);
    fprintf(fp, "s3SVGFTemporal=%.3f\n", s3SVGFTemporal);
    fprintf(fp, "s3MultiBounce=%.3f\n", s3MultiBounce);
    fprintf(fp, "s3VolumetricClouds=%.3f\n", s3VolumetricClouds);
    fprintf(fp, "s3CloudShadows=%.3f\n", s3CloudShadows);
    fprintf(fp, "s3CloudCoverage=%.3f\n", s3CloudCoverage);
    fprintf(fp, "s3AtmoMood=%d\n", s3AtmoMood);
    fprintf(fp, "s2UseTonyMcMapface=%d\n", s2UseTonyMcMapface ? 1 : 0);
    fprintf(fp, "s3UseUE5Atmo=%d\n", s3UseUE5Atmo ? 1 : 0);
    fprintf(fp, "s3UseVBGI=%d\n", s3UseVBGI ? 1 : 0);
    fprintf(fp, "enableP2GbufferMaterials=%d\n", enableP2GbufferMaterials ? 1 : 0);
    fprintf(fp, "p2TruckCoatQuality=%.3f\n", p2TruckCoatQuality);
    fprintf(fp, "p2RoadMicroNormal=%.3f\n", p2RoadMicroNormal);
    fprintf(fp, "p2FoliageVolume=%.3f\n", p2FoliageVolume);
    fprintf(fp, "p2WaterGlassQuality=%.3f\n", p2WaterGlassQuality);

    fprintf(fp, "\n[Stage4_Hardware_DXR]\n");
    fprintf(fp, "enableHardwareDXR=%d\n", enableHardwareDXR ? 1 : 0);
    fprintf(fp, "dxrShadowSoftness=%.3f\n", dxrShadowSoftness);
    fprintf(fp, "dxrReflMaxDist=%.1f\n", dxrReflMaxDist);

    fclose(fp);
    Logger::Info("Config saved.");
    return true;
}

} // namespace ol
