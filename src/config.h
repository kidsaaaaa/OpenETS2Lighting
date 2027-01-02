#pragma once
#include <string>

namespace ol {

enum class TonemapMode : int {
    ACES = 0,
    AgX = 1,
    PBRNeutral = 2,
    Reinhard = 3
};

enum class PresetMode : int {
    RealisticDay = 0,
    GoldenHour = 1,
    OvercastNordic = 2,
    CrispNight = 3,
    Custom = 4
};

struct LightingConfig {
    // Master toggles
    int  configVersion = 31; // V27.0 Clean-Room ARRI-Style Scene-Linear Perceptual DRT Migration Guard
    bool enabled = true;
    bool splitScreenCompare = false;
    float splitPosition = 0.5f;
    bool inputIsSRGB = true;
    int toggleMenuKey = 0x2D; // VK_INSERT (0x2D)

    // Depth settings (ETS2 1.50+ uses Reversed-Z on many passes; auto or manual)
    bool reversedZ = true;
    int depthPassOverride = -1; // -1 = Auto (strictly prefers full-res main scene over low-res rain reflections)
    float cameraNear = 0.2f;
    float cameraFar = 1600.0f;
    float cameraFovY = 65.0f;
    int debugView = 0; // 0=Final, 1=Depth, 2=Normals, 3=AO, 4=IBL Specular/Diffuse, 5=Bloom

    // 1. Legacy Stage-1 backbuffer IBL/GTAO removed in V22.4 (always false; only Stage-1 HDR/Bloom retained!)
    bool enableIBL = false;
    float iblDiffuseStrength = 0.20f;
    float iblSpecularStrength = 0.24f;
    float skySunElevation = 28.0f;   // degrees
    float skySunAzimuth = 135.0f;    // degrees
    float skyTurbidity = 2.8f;
    float sunLightBoost = 0.10f;
    float shadowLift = 0.015f;
    float wetnessBoost = 0.0f;       // Extra road/car specular reflection for rainy weather
    float aerialFogStrength = 0.0f;  // Off by default (ETS2 already has native weather fog)
    float aerialFogStart = 180.0f;
    float aerialFogDensity = 0.0012f;
    std::string customSkyHdrPath = ""; // Optional equirectangular .hdr inside open_lighting/sky

    // 2. Legacy Stage-1 backbuffer GTAO removed in V22.4 (always false; Stage-3 XeGTAO+VBGI handles AO in Linear HDR!)
    bool enableGTAO = false;
    float aoExteriorRadius = 1.45f;
    float aoExteriorIntensity = 1.05f;
    float aoCabinDistance = 3.2f;    // View-space Z threshold for truck interior
    float aoCabinRadius = 0.28f;
    float aoCabinIntensity = 1.05f;
    float aoTemporalBlend = 0.0f;    // Spatial-only by default (zero ghosting during camera/truck motion!)
    int aoSamples = 6;               // Horizon slice steps per direction

    // 3. Optional Post-Process HDR Auto-Exposure, Bloom & Filmic Grading (Stage-1 HDR — Off by default, 0 MB VRAM when off!)
    bool enableHDRTonemap = false;
    bool enableAutoExposure = false; // Off by default (ETS2 already runs native def.adapt eye adaptation)
    float exposureBias = 0.0f;
    float autoExposureMin = 0.85f;
    float autoExposureMax = 1.20f;
    float autoExposureSpeed = 1.5f;

    bool enableBloom = false;
    float bloomThreshold = 1.25f;
    float bloomKnee = 0.20f;
    float bloomIntensity = 0.18f;
    float bloomRadius = 1.10f;

    TonemapMode tonemapMode = TonemapMode::PBRNeutral;
    float contrast = 1.03f;
    float saturation = 1.04f;
    float temperature = 0.01f;       // -1 cool, +1 warm
    float tint = 0.0f;               // -1 green, +1 magenta

    // 4. Legacy post-process TAA/FXAA removed in V22.4 (superseded by V22 DLAA/DLSS 4 + 6-DOF TAA/TAAU + RCAS!)
    bool enableTAA = false;
    float taaFeedback = 0.82f;
    float taaVarianceClamp = 1.15f;
    bool enableFXAA = false;
    float fxaaQuality = 0.75f;
    bool enableCAS = false;
    float casSharpness = 0.45f;

    // 5. ETS2/ATS Pass Injection & Stage-2 Real-Time Engine Shader Parameters (bound to register(b13)!)
    std::string injectBeforePSHash = ""; // e.g., HUD/UI shader hash captured via Inspector
    bool enableShaderOverrides = true;

    // Stage-2 Real-Time Native Lighting Parameters (V25.0 Commercial OKLab Color Science + Filmic Dynamic Range!)
    float s2SunKeyBoost       = 1.65f;  // Crisp European direct daylight key (0.70 .. 3.00)
    float s2AmbientFill       = 0.42f;  // Deep grounded sunny shadow fill (0.20 .. 1.30; overcast auto-lifts to 0.94 via real t10!)
    float s2SkyIBLStrength    = 0.88f;  // World-space directional sky hemisphere & clearcoat IBL (0.00 .. 1.00)
    float s2AlbedoDepth       = 1.10f;  // Rich PBR albedo depth without darkening grey asphalt (0.95 .. 1.50)
    float s2ContactAO         = 1.32f;  // Grounded under-vehicle & guardrail contact shadows (0.00 .. 2.00)
    float s2SpecIBL           = 0.95f;  // Environmental specular IBL sheen on roads/metal (0.00 .. 2.00)
    float s2Clearcoat         = 2.00f;  // Automotive dual-lobe clearcoat reflection on trucks/cars (0.30 .. 3.00)
    float s2WetRoadDarken     = 1.05f;  // Unified wet asphalt porosity darkening (0.00 .. 1.60; harmonized with P2.5!)
    float s2Exposure          = 1.00f;  // Grounded photographic Linear HDR exposure paired with V25.1 OKLab curve (0.45 .. 1.80)
    float s2BloomScale        = 0.16f;  // Polarised-lens restrained HDR bloom (0.00 .. 1.50; zero milky veil!)
    float s2HighlightShoulder = 34.0f;  // Pure luminous cloud highlight preservation (4.0 .. 50.0)
    float s2Contrast          = 1.20f;  // True OKLab Filmic S-curve dynamic contrast (0.85 .. 1.50)
    float s2Saturation        = 1.05f;  // True crisp camera color purity (0.50 .. 1.60)
    float s2Temperature       = 0.00f;  // Pure neutral optical daylight WB (-0.40 cool .. +0.40 warm)
    float s2Tint              = 0.00f;  // White-balance tint (-0.30 green .. +0.30 magenta)
    float s2BlackPoint        = 0.44f;  // V25.1 OKLab shadow-toe black-point anchor (0.00 .. 1.00; zero night crush!)
    float s2FoliageNatural    = 0.75f;  // Lush natural European forest olive-emerald calibration (0.00 .. 1.00)
    float s2FoliageVitality   = 0.75f;  // V27.6 Real UK chlorophyll-a/b foliage vitality (0.00..1.50; 440nm blue absorption, zero neon!)
    // V24.0/V25.1 Complete OKLab 6-Band Photographic Grading + Local Clarity + Color Profiles
    float s2Shadows           = 0.00f;  // Smooth mid-shadow lift/depth (-0.50 .. +0.50)
    float s2Highlights        = 0.00f;  // Smooth highlight shoulder roll/punch (-0.50 .. +0.50)
    float s2Whites            = 0.00f;  // Top white-point sparkle (-0.50 .. +0.50)
    float s2Vibrance          = 1.10f;  // Perceptual OKLCh vibrance without clipping foliage/brake lights (0.50 .. 1.50)
    float s2DynamicContrast   = 0.26f;  // Filmic midtone-to-highlight expansion (0.00 .. 1.00)
    float s2NightExposure     = 1.02f;  // Independent nighttime exposure multiplier (0.50 .. 2.00; preserves moody dark night fog!)
    float s2MirrorBalance     = 0.96f;  // Dedicated physical mirror brightness parity (0.70 .. 1.30)
    float s2Clarity           = 0.20f;  // V27.1 Silky Optical Linear HDR Micro-Contrast (0.00 .. 1.00; zero crunchy HDR edges!)
    int   s2ColorProfile      = 4;      // V27.1 Studio Preset: 0=Euro Depth, 1=Pure Daylight (HNCS), 2=Kodak 2383, 3=Nordic Leica, 4=ARRI REVEAL Classic

    // 6. Stage-3 Pure DX11 Temporal Path Tracing (ReSTIR SSPT + SVGF + Real t10 CSM Shadows + Clean Atmosphere)
    // Runs 100% natively in Linear HDR BEFORE def.tonemap, SMAA/TAA, and HUD/UI!
    bool  enableStage3GI      = true;   // Master toggle for mid-frame Linear HDR ReSTIR SSPT + SVGF + SSR + Sky engine
    float s3SSGIIntensity     = 0.42f;  // Restrained chromatic indirect bounce (0.00 .. 3.00; zero shadow washout!)
    float s3SSGIOcclusion     = 1.12f;  // Grounded vehicle-chassis, guardrail & 3D canopy occlusion (0.00 .. 1.60)
    float s3SSGIRadius        = 22.0f;  // Max world-space Hi-Z path trace distance in meters (4.0 .. 36.0)
    float s3SSRIntensity      = 1.05f;  // Crisp vehicle & close puddle SSR (0.00 .. 2.50; unified wet chain!)
    float s3WetPuddleSSR      = 1.00f;  // V26.0 UV-locked sharp rain-yard puddle SSR & wet porosity contrast (0.00 .. 1.50; 0=V25.5)
    float s3SSRRoadGloss      = 0.06f;  // Subtle realistic matte-satin sheen on dry asphalt
    float s3SkyVividness      = 0.55f;  // Clean photographic skybox purity (0.00 .. 1.80)
    float s3FogClear          = 0.65f;  // Density-adaptive European air (0.65x clear haze; 1.00x auto on heavy fog!)
    float s3SunScatter        = 0.50f;  // Restrained physical solar Mie scatter (0.00 .. 1.50)
    float s3CabinLight        = 0.85f;  // Deep velvety charcoal cab + crisp top-arc steering wheel skylight (0.00 .. 2.00)
    float s3CabinExposure     = 1.22f;  // V25.4.1 Dedicated 24h interior cabin brightness (0.50 .. 2.20; decoupled from exterior!)
    float s3GodRays           = 0.22f;  // Subtle tight solar-cone sun shafts (0.00 .. 2.00; zero milky veil!)
    bool  s3Auto24h           = true;   // 24-hour automatic sun-elevation & twilight lighting curve
    float s3NightBounce       = 1.35f;  // Real-time night headlight/taillight/neon colored SSPT bounce (0.00 .. 2.50)
    float s3ContactShadows    = 1.08f;  // Micro-contact soft-penumbra tire & guardrail contact shadows (0.00 .. 1.50)
    float s3DistanceShadows   = 0.80f;  // Hi-Z Distance Screen Space Shadows gated by real t10 CSM (0.00 .. 1.50)
    float s3OpticalGlare      = 0.08f;  // Crisp pinpoint lens halation strictly on headlights/sun (0.00 .. 1.50)
    float s3SVGFTemporal      = 0.86f;  // SVGF spatiotemporal accumulation stability (0.00 .. 0.94)
    float s3MultiBounce       = 0.65f;  // Restrained multi-bounce GI feedback gain (0.00 .. 1.35)
    float s3VolumetricClouds  = 0.00f;  // 0.00 = 100% pure untouched luminous skybox clouds (raise only for extra relief!)
    float s3CloudShadows      = 0.45f;  // Natural Earth-locked cloud shadows strictly on real t10 sunlit pixels!
    float s3CloudCoverage     = 0.48f;  // Cumulus Cloud Coverage / Sun-Break ratio (0.15 .. 0.85)
    int   s3AtmoMood          = 0;      // 0=Real-Camera Auto, 1=Golden Cinema, 2=Nordic Moody, 3=Blood Moon, 4=Neon Rain Night
    int   s3DebugView         = 0;      // 0=Final, 1=SSPT GI, 2=SVGF Refl, 3=Sky AO, 4=Soft Shadows, 5=God-Rays, 6=SVGF, 7=CloudShadows, 8=XeGTAO BentNorm, 9=UE5 3D Atmo

    // V19/V27 Open-Source AAA Next-Gen Technology Switches (ALL pure DX11, default ON!)
    int   s2TonemapEngine     = 0;      // V27.1 DRT Engine: 0=ARRI REVEAL V27.1 (Default), 1=Tony 3D LUT, 2=Cinema AgX, 3=GT7 ICtCp (MIT)
    bool  s2UseTonyMcMapface  = true;   // Legacy compat mirror (kept in sync with s2TonemapEngine)
    bool  s3UseUE5Atmo        = true;   // UE5 Hillaire 2020 4-LUT Physical Sky + 32^3 3D Volume Aerial Perspective
    bool  s3UseVBGI           = true;   // Intel XeGTAO Bent Normals + Therrien 2023 32-Bit Finite-Thickness Visibility Bitmask GI (CS)
    bool  s3UsePbrIBL         = true;   // V24.0 Real-Time Split-Sum PBR Prefiltered 5-Mip GGX Cubemap + Irradiance + BRDF LUT!

    // V21.0 P2.5 Native ETS2 1.62 Full Material Engine (30 Material Overrides / >2,500 .rfx + G-Buffer Rain Ripples + Water/Glass/Decals!)
    bool  enableP2GbufferMaterials = true;  // Master toggle for all 30 P2/P2.5 native material overrides (OFF = 100% vanilla materials)
    float p2TruckCoatQuality       = 1.15f; // Player truckpaint & NPC/oclu add.env dual-layer clearcoat + curvature Specular AA (0.00 .. 2.00)
    float p2RoadMicroNormal        = 1.00f; // Road micro-normals + G-Buffer Earth-locked raindrop splash ripples + wet gloss (0.00 .. 2.00)
    float p2FoliageVolume          = 1.00f; // eut2.leaves* 3D canopy normal softening + backlit translucency + Toksvig leaf AA (0.00 .. 2.00)
    float p2WaterGlassQuality      = 1.00f; // European water Schlick Fresnel, automotive glass AA & wet-cohesive road decals (0.00 .. 2.00)

    // V22.0 Integrated Single-DLL NVIDIA DLAA / DLSS 4 + Stage-3 Performance Tiers
    // Built on JRDevo's DlaaProcessor (PolyForm Noncommercial 1.0.0 — Copyright (c) 2026 JRDevo) + MinGW NGX Loader
    int   dlssMode         = 2;     // 0=Off, 1=DLAA, 2=DLSS, 3=Built-in 6-DOF TAA / TAAU (All GPUs, ~0.4ms!)
    int   dlssPreset       = 3;     // 0=Default, 1=K (DLSS 4 Transformer), 2=J, 3=E (CNN 2x Faster FPS Default!), 4=M
    float dlssSharpness    = 0.35f; // AMD FidelityFX RCAS anti-ringing sharpening strength (0.00 .. 1.00)
    float dlssEdgeProtect  = 0.60f; // V24.0 Edge-masked silhouette protection (sharpenmasked: kills sky/wire/treetop halos!)
    float dlssReactiveBias = 0.75f; // Moving-vehicle / disocclusion reactive mask strength (0.00 .. 1.00)
    float taaStability     = 0.88f; // Built-in 6-DOF TAA/TAAU temporal stability (0.50=crispest .. 0.95=calmest wires)
    int   s3PerfTier       = 1;     // Stage-3 GI/SSR Perf Tier: 0=Ultra (V21.4 full), 1=Balanced (Recommended), 2=Esports Max FPS

    // 7. Legacy Experimental Hardware DXR Interop (Disabled by default in V14 Pure DX11 ReSTIR SSPT + SVGF!)
    bool  enableHardwareDXR   = false;  // Keep false for rock-solid pure DX11 stability & max FPS
    float dxrShadowSoftness   = 1.05f;  // Physical solar disc angular penumbra softness (0.20 .. 3.00)
    float dxrReflMaxDist      = 180.0f; // Max 3D hardware reflection ray distance in meters (40.0 .. 300.0)

    void ResetStage2Defaults();

    void ApplyPreset(PresetMode preset);
    bool LoadFromFile(const std::wstring& path);
    bool SaveToFile(const std::wstring& path) const;
};

} // namespace ol
