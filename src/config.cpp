#include "config.h"
#include "logger.h"
#include <fstream>
#include <sstream>
#include <algorithm>
#include <windows.h>

namespace ol {

void LightingConfig::ResetStage2Defaults() {
    configVersion       = 31;
    s2SunKeyBoost       = 1.65f;
    s2AmbientFill       = 0.42f;
    s2SkyIBLStrength    = 0.88f;
    s2AlbedoDepth       = 1.10f;
    s2ContactAO         = 1.32f;
    s2SpecIBL           = 0.95f;
    s2Clearcoat         = 2.00f;
    s2WetRoadDarken     = 1.05f;
    s2Exposure          = 1.00f;
    s2BloomScale        = 0.16f;
    s2HighlightShoulder = 34.0f;
    s2Contrast          = 1.20f;
    s2Saturation        = 1.05f;
    s2Temperature       = 0.00f;
    s2Tint              = 0.00f;
    s2BlackPoint        = 0.44f;
    s2FoliageNatural    = 0.75f;
    s2FoliageVitality   = 0.75f;
    s2Shadows           = 0.00f;
    s2Highlights        = 0.00f;
    s2Whites            = 0.00f;
    s2Vibrance          = 1.10f;
    s2DynamicContrast   = 0.26f;
    s2NightExposure     = 1.02f;
    s2MirrorBalance     = 0.96f;
    s2Clarity           = 0.20f;
    s2ColorProfile      = 4;
    enableStage3GI      = true;
    s3SSGIIntensity     = 0.42f;
    s3SSGIOcclusion     = 1.12f;
    s3SSGIRadius        = 22.0f;
    s3SSRIntensity      = 1.05f;
    s3WetPuddleSSR      = 1.00f;
    s3SSRRoadGloss      = 0.06f;
    s3SkyVividness      = 0.55f;
    s3FogClear          = 0.65f;
    s3SunScatter        = 0.50f;
    s3CabinLight        = 0.85f;
    s3CabinExposure     = 1.22f;
    s3GodRays           = 0.22f;
    s3Auto24h           = true;
    s3NightBounce       = 1.35f;
    s3ContactShadows    = 1.08f;
    s3DistanceShadows   = 0.80f;
    s3OpticalGlare      = 0.08f;
    s3SVGFTemporal      = 0.86f;
    s3MultiBounce       = 0.65f;
    s3VolumetricClouds  = 0.00f;
    s3CloudShadows      = 0.45f;
    s3CloudCoverage     = 0.48f;
    s3AtmoMood          = 0;
    s3DebugView         = 0;
    s2TonemapEngine     = 0;
    s2UseTonyMcMapface  = true;
    s3UseUE5Atmo        = true;
    s3UseVBGI           = true;
    s3UsePbrIBL         = true;
    dlssEdgeProtect     = 0.60f;
    enableP2GbufferMaterials = true;
    p2TruckCoatQuality       = 1.15f;
    p2RoadMicroNormal        = 1.00f;
    p2FoliageVolume          = 1.00f;
    p2WaterGlassQuality      = 1.00f;
    // V22.4+: Keep legacy non-HDR Stage-1 switches disabled, and DO NOT overwrite user's AA/DLSS/PerfTier!
    enableIBL                = false;
    enableGTAO               = false;
    enableTAA                = false;
    enableFXAA               = false;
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
        // V25.4 Calibrated Kodak Golden Film Cinema Preset
        ResetStage2Defaults();
        s2ColorProfile      = 2;
        s2SunKeyBoost       = 1.68f;
        s2AmbientFill       = 0.46f;
        s2Exposure          = 1.02f;
        s2BloomScale        = 0.56f;
        s2Contrast          = 1.15f;
        s2Saturation        = 1.04f;
        s2Temperature       = 0.04f;
        s3SSGIIntensity     = 0.55f;
        s3SunScatter        = 0.85f;
        s3SkyVividness      = 0.95f;
        break;
    case PresetMode::OvercastNordic:
        // V25.4 Calibrated Nordic Cool Moody Wet-Tarmac Preset
        ResetStage2Defaults();
        s2ColorProfile      = 3;
        s2SunKeyBoost       = 1.48f;
        s2AmbientFill       = 0.56f;
        s2Exposure          = 1.02f;
        s2BloomScale        = 0.42f;
        s2Contrast          = 1.14f;
        s2Saturation        = 0.98f;
        s2Temperature       = -0.04f;
        s2WetRoadDarken     = 1.25f;
        s3SSRRoadGloss      = 0.35f;
        s3SSRIntensity      = 1.25f;
        break;
    case PresetMode::CrispNight:
        // V25.4 Calibrated Crisp Night Headlights & High-Contrast Asphalt Preset
        ResetStage2Defaults();
        s2ColorProfile      = 0;
        s2Exposure          = 1.00f;
        s2NightExposure     = 1.12f;
        s2BloomScale        = 0.58f;
        s2Contrast          = 1.16f;
        s2Saturation        = 1.02f;
        s2Temperature       = -0.03f;
        s3NightBounce       = 1.45f;
        s3SSRIntensity      = 1.25f;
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
    int loadedConfigVer = 0;
    auto parseBool = [](const std::string& v) { return v == "1" || v == "true" || v == "True"; };
    while (std::getline(iss, line)) {
        line = Trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';' || line[0] == '[') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = Trim(line.substr(0, eq));
        std::string v = Trim(line.substr(eq + 1));
        try {
            if (k == "configVersion") loadedConfigVer = std::stoi(v);
            else if (k == "enabled") enabled = parseBool(v);
            else if (k == "inputIsSRGB") inputIsSRGB = parseBool(v);
            else if (k == "toggleMenuKey") toggleMenuKey = std::stoi(v);
            else if (k == "reversedZ") reversedZ = parseBool(v);
            else if (k == "depthPassOverride") depthPassOverride = std::stoi(v);
            else if (k == "cameraNear") cameraNear = std::stof(v);
            else if (k == "cameraFar") cameraFar = std::stof(v);
            else if (k == "cameraFovY") cameraFovY = std::stof(v);
            // V22.4: Removed legacy backbuffer IBL/GTAO/post-TAA/FXAA; always keep disabled even on old INI files!
            else if (k == "enableIBL") enableIBL = false;
            else if (k == "enableGTAO") enableGTAO = false;
            else if (k == "enableTAA") enableTAA = false;
            else if (k == "enableFXAA") enableFXAA = false;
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
            else if (k == "tonemapMode") tonemapMode = (TonemapMode)std::max(0, std::min(3, std::stoi(v)));
            else if (k == "contrast") contrast = std::stof(v);
            else if (k == "saturation") saturation = std::stof(v);
            else if (k == "temperature") temperature = std::stof(v);
            else if (k == "tint") tint = std::stof(v);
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
            else if (k == "s2BlackPoint") s2BlackPoint = std::max(0.0f, std::min(1.0f, std::stof(v)));
            else if (k == "s2FoliageNatural") s2FoliageNatural = std::stof(v);
            else if (k == "s2FoliageVitality") s2FoliageVitality = std::max(0.0f, std::min(1.50f, std::stof(v)));
            else if (k == "s2Shadows") s2Shadows = std::max(-0.50f, std::min(0.50f, std::stof(v)));
            else if (k == "s2Highlights") s2Highlights = std::max(-0.50f, std::min(0.50f, std::stof(v)));
            else if (k == "s2Whites") s2Whites = std::max(-0.50f, std::min(0.50f, std::stof(v)));
            else if (k == "s2Vibrance") s2Vibrance = std::max(0.50f, std::min(1.50f, std::stof(v)));
            else if (k == "s2DynamicContrast") s2DynamicContrast = std::max(0.0f, std::min(1.0f, std::stof(v)));
            else if (k == "s2NightExposure") s2NightExposure = std::max(0.50f, std::min(2.00f, std::stof(v)));
            else if (k == "s2MirrorBalance") s2MirrorBalance = std::max(0.70f, std::min(1.30f, std::stof(v)));
            else if (k == "s2Clarity") s2Clarity = std::max(0.0f, std::min(1.0f, std::stof(v)));
            else if (k == "s2ColorProfile") s2ColorProfile = std::max(0, std::min(4, std::stoi(v)));
            else if (k == "enableStage3GI") enableStage3GI = parseBool(v);
            else if (k == "s3SSGIIntensity") s3SSGIIntensity = std::stof(v);
            else if (k == "s3SSGIOcclusion") s3SSGIOcclusion = std::stof(v);
            else if (k == "s3SSGIRadius") s3SSGIRadius = std::stof(v);
            else if (k == "s3SSRIntensity") s3SSRIntensity = std::stof(v);
            else if (k == "s3WetPuddleSSR") s3WetPuddleSSR = std::max(0.0f, std::min(1.50f, std::stof(v)));
            else if (k == "s3SSRRoadGloss") s3SSRRoadGloss = std::stof(v);
            else if (k == "s3SkyVividness") s3SkyVividness = std::stof(v);
            else if (k == "s3FogClear") s3FogClear = std::stof(v);
            else if (k == "s3SunScatter") s3SunScatter = std::stof(v);
            else if (k == "s3CabinLight") s3CabinLight = std::stof(v);
            else if (k == "s3CabinExposure") s3CabinExposure = std::max(0.50f, std::min(2.20f, std::stof(v)));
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
            else if (k == "s3AtmoMood") s3AtmoMood = std::max(0, std::min(4, std::stoi(v)));
            else if (k == "s2TonemapEngine") s2TonemapEngine = std::max(0, std::min(3, std::stoi(v)));
            else if (k == "s2UseTonyMcMapface") s2UseTonyMcMapface = parseBool(v);
            else if (k == "s3UseUE5Atmo") s3UseUE5Atmo = parseBool(v);
            else if (k == "s3UseVBGI") s3UseVBGI = parseBool(v);
            else if (k == "s3UsePbrIBL") s3UsePbrIBL = parseBool(v);
            else if (k == "enableP2GbufferMaterials") enableP2GbufferMaterials = parseBool(v);
            else if (k == "p2TruckCoatQuality") p2TruckCoatQuality = std::stof(v);
            else if (k == "p2RoadMicroNormal") p2RoadMicroNormal = std::stof(v);
            else if (k == "p2FoliageVolume") p2FoliageVolume = std::stof(v);
            else if (k == "p2WaterGlassQuality") p2WaterGlassQuality = std::stof(v);
            else if (k == "dlssMode") dlssMode = std::max(0, std::min(3, std::stoi(v)));
            else if (k == "dlssPreset") dlssPreset = std::max(0, std::min(4, std::stoi(v)));
            else if (k == "dlssSharpness") dlssSharpness = std::max(0.0f, std::min(1.0f, std::stof(v)));
            else if (k == "dlssEdgeProtect") dlssEdgeProtect = std::max(0.0f, std::min(1.0f, std::stof(v)));
            else if (k == "dlssReactiveBias") dlssReactiveBias = std::max(0.0f, std::min(1.0f, std::stof(v)));
            else if (k == "taaStability") taaStability = std::max(0.50f, std::min(0.95f, std::stof(v)));
            else if (k == "s3PerfTier") s3PerfTier = std::max(0, std::min(2, std::stoi(v)));
            else if (k == "enableHardwareDXR") enableHardwareDXR = parseBool(v);
            else if (k == "dxrShadowSoftness") dxrShadowSoftness = std::stof(v);
            else if (k == "dxrReflMaxDist") dxrReflMaxDist = std::stof(v);
        } catch (...) {}
    }
    autoExposureMin = std::max(0.05f, std::min(4.0f, autoExposureMin));
    autoExposureMax = std::max(autoExposureMin, std::min(8.0f, autoExposureMax));
    if (loadedConfigVer < 28) {
        ResetStage2Defaults();
        configVersion = 31;
        SaveToFile(path);
        Logger::Info("Config auto-migrated from v%d -> V27.0 ARRI-Style Perceptual DRT defaults (DLSS/TAA/PerfTier preserved).", loadedConfigVer);
    } else if (loadedConfigVer < 31) {
        // Non-destructive V27.0 migration: enable ARRI-Style Scene-Linear DRT & calm optical Clarity while preserving DLSS/custom sliders!
        if (loadedConfigVer < 29 && s3CabinExposure <= 0.98f) s3CabinExposure = 1.22f;
        if (loadedConfigVer < 30 && s2ColorProfile == 0) s2ColorProfile = 4;
        if (s2Clarity >= 0.40f) s2Clarity = 0.22f;
        s2TonemapEngine = 0;
        s3WetPuddleSSR = (loadedConfigVer < 30) ? 1.00f : s3WetPuddleSSR;
        configVersion = 31;
        SaveToFile(path);
        Logger::Info("Config auto-migrated from v%d -> v31 (V27.0 ARRI-Style Perceptual DRT + silky 0.22 Clarity enabled, DLSS preserved).", loadedConfigVer);
    } else {
        configVersion = loadedConfigVer;
        Logger::Info("Config loaded from file (v%d).", configVersion);
    }
    return true;
}

bool LightingConfig::SaveToFile(const std::wstring& path) const {
    FILE* fp = _wfopen(path.c_str(), L"wb");
    if (!fp) return false;
    fprintf(fp, "[General]\n");
    fprintf(fp, "configVersion=%d\n", configVersion);
    fprintf(fp, "enabled=%d\n", enabled ? 1 : 0);
    fprintf(fp, "inputIsSRGB=%d\n", inputIsSRGB ? 1 : 0);
    fprintf(fp, "toggleMenuKey=%d\n", toggleMenuKey);
    fprintf(fp, "reversedZ=%d\n", reversedZ ? 1 : 0);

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
    fprintf(fp, "s2BlackPoint=%.3f\n", s2BlackPoint);
    fprintf(fp, "s2FoliageNatural=%.3f\n", s2FoliageNatural);
    fprintf(fp, "s2FoliageVitality=%.3f\n", s2FoliageVitality);
    fprintf(fp, "s2Shadows=%.3f\n", s2Shadows);
    fprintf(fp, "s2Highlights=%.3f\n", s2Highlights);
    fprintf(fp, "s2Whites=%.3f\n", s2Whites);
    fprintf(fp, "s2Vibrance=%.3f\n", s2Vibrance);
    fprintf(fp, "s2DynamicContrast=%.3f\n", s2DynamicContrast);
    fprintf(fp, "s2NightExposure=%.3f\n", s2NightExposure);
    fprintf(fp, "s2MirrorBalance=%.3f\n", s2MirrorBalance);
    fprintf(fp, "s2Clarity=%.3f\n", s2Clarity);
    fprintf(fp, "s2ColorProfile=%d\n", s2ColorProfile);

    fprintf(fp, "\n[Stage3_SSGI_SSR]\n");
    fprintf(fp, "enableStage3GI=%d\n", enableStage3GI ? 1 : 0);
    fprintf(fp, "s3SSGIIntensity=%.3f\n", s3SSGIIntensity);
    fprintf(fp, "s3SSGIOcclusion=%.3f\n", s3SSGIOcclusion);
    fprintf(fp, "s3SSGIRadius=%.2f\n", s3SSGIRadius);
    fprintf(fp, "s3SSRIntensity=%.3f\n", s3SSRIntensity);
    fprintf(fp, "s3WetPuddleSSR=%.3f\n", s3WetPuddleSSR);
    fprintf(fp, "s3SSRRoadGloss=%.3f\n", s3SSRRoadGloss);
    fprintf(fp, "s3SkyVividness=%.3f\n", s3SkyVividness);
    fprintf(fp, "s3FogClear=%.3f\n", s3FogClear);
    fprintf(fp, "s3SunScatter=%.3f\n", s3SunScatter);
    fprintf(fp, "s3CabinLight=%.3f\n", s3CabinLight);
    fprintf(fp, "s3CabinExposure=%.3f\n", s3CabinExposure);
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
    fprintf(fp, "s2TonemapEngine=%d\n", s2TonemapEngine);
    fprintf(fp, "s2UseTonyMcMapface=%d\n", s2UseTonyMcMapface ? 1 : 0);
    fprintf(fp, "s3UseUE5Atmo=%d\n", s3UseUE5Atmo ? 1 : 0);
    fprintf(fp, "s3UseVBGI=%d\n", s3UseVBGI ? 1 : 0);
    fprintf(fp, "s3UsePbrIBL=%d\n", s3UsePbrIBL ? 1 : 0);
    fprintf(fp, "enableP2GbufferMaterials=%d\n", enableP2GbufferMaterials ? 1 : 0);
    fprintf(fp, "p2TruckCoatQuality=%.3f\n", p2TruckCoatQuality);
    fprintf(fp, "p2RoadMicroNormal=%.3f\n", p2RoadMicroNormal);
    fprintf(fp, "p2FoliageVolume=%.3f\n", p2FoliageVolume);
    fprintf(fp, "p2WaterGlassQuality=%.3f\n", p2WaterGlassQuality);

    fprintf(fp, "\n[V22_DLSS_Performance]\n");
    fprintf(fp, "dlssMode=%d\n", dlssMode);
    fprintf(fp, "dlssPreset=%d\n", dlssPreset);
    fprintf(fp, "dlssSharpness=%.3f\n", dlssSharpness);
    fprintf(fp, "dlssEdgeProtect=%.3f\n", dlssEdgeProtect);
    fprintf(fp, "dlssReactiveBias=%.3f\n", dlssReactiveBias);
    fprintf(fp, "taaStability=%.3f\n", taaStability);
    fprintf(fp, "s3PerfTier=%d\n", s3PerfTier);

    fprintf(fp, "\n[Stage4_Hardware_DXR]\n");
    fprintf(fp, "enableHardwareDXR=%d\n", enableHardwareDXR ? 1 : 0);
    fprintf(fp, "dxrShadowSoftness=%.3f\n", dxrShadowSoftness);
    fprintf(fp, "dxrReflMaxDist=%.1f\n", dxrReflMaxDist);

    fclose(fp);
    Logger::Info("Config saved.");
    return true;
}

} // namespace ol
