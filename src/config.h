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

    // Stage-2 Real-Time Native Lighting Parameters (V17 Real-Dashcam / Sony FX6 + Weather 3.x Calibrated!)
    float s2SunKeyBoost       = 2.15f;  // Crisp neutral 6000K European direct daylight key (0.70 .. 3.00)
    float s2AmbientFill       = 0.66f;  // Airy neutral-cool sky shadow fill & readable dark truck paint (0.20 .. 1.30)
    float s2SkyIBLStrength    = 0.90f;  // World-space directional sky hemisphere, highway sheen & clearcoat IBL (0.00 .. 1.00)
    float s2AlbedoDepth       = 1.06f;  // Natural PBR albedo depth without darkening medium-grey asphalt (0.95 .. 1.50)
    float s2ContactAO         = 1.28f;  // Heavy anchored under-vehicle & tire contact shadows (0.00 .. 2.00)
    float s2SpecIBL           = 0.96f;  // Environmental specular IBL sheen on roads/metal (0.00 .. 2.00)
    float s2Clearcoat         = 2.10f;  // Automotive liquid-metal dual-lobe clearcoat reflection on trucks/cars (0.30 .. 3.00)
    float s2WetRoadDarken     = 1.18f;  // Rainy rough wet asphalt porosity darkening & coarse pebble contrast (0.00 .. 1.60)
    float s2Exposure          = 1.16f;  // Crisp airy real-dashcam Linear HDR exposure without windshield blowout (0.45 .. 1.80)
    float s2BloomScale        = 0.36f;  // Clean restrained optical HDR bloom (0.00 .. 1.50; zero milky haze!)
    float s2HighlightShoulder = 44.0f;  // Wide Weather 3.x 8K cloud highlight headroom (4.0 .. 50.0)
    float s2Contrast          = 1.05f;  // Authentic Sony FX6 / dashcam dynamic contrast (0.85 .. 1.50)
    float s2Saturation        = 0.94f;  // Low-saturation documentary camera color truth (0.50 .. 1.60; kills game cartoony look!)
    float s2Temperature       = -0.04f; // Crisp 6200K neutral-cool European daylight WB (-0.40 cool .. +0.40 warm)
    float s2Tint              = 0.00f;  // White-balance tint (-0.30 green .. +0.30 magenta)
    float s2FoliageNatural    = 0.88f;  // Muted earthy olive-moss grass & Nordic pine realism (0.00 .. 1.00)

    // 6. Stage-3 Pure DX11 Temporal Path Tracing (ReSTIR SSPT + SVGF Spatiotemporal Denoising + Weather 3.x Atmosphere)
    // Runs 100% natively in Linear HDR BEFORE def.tonemap, SMAA/TAA, and HUD/UI!
    bool  enableStage3GI      = true;   // Master toggle for mid-frame Linear HDR ReSTIR SSPT + SVGF + SSR + Sky engine
    float s3SSGIIntensity     = 1.90f;  // True visible multi-bounce ReSTIR SSPT indirect radiosity (0.00 .. 3.00)
    float s3SSGIOcclusion     = 1.12f;  // Grounded vehicle-chassis & sculptural sky visibility AO (0.00 .. 1.60)
    float s3SSGIRadius        = 22.0f;  // Max world-space Hi-Z path trace distance in meters (4.0 .. 36.0)
    float s3SSRIntensity      = 2.05f;  // Real-time GGX & anisotropic vertically-stretched wet road SSR (0.00 .. 2.50)
    float s3SSRRoadGloss      = 0.14f;  // Subtle realistic grazing sheen on dry asphalt (wet rain auto-boosts!)
    float s3SkyVividness      = 0.62f;  // Weather 3.x 8K photographic skybox purity + airy pale horizon (0.00 .. 1.80)
    float s3FogClear          = 0.42f;  // Airy silver-blue European optical air & rainy mountain mist (0.20 .. 1.00)
    float s3SunScatter        = 0.78f;  // Restrained physical solar Mie scatter (0.00 .. 1.50)
    float s3CabinLight        = 1.15f;  // Automotive satin-grain leather wrap & chrome cockpit sculpting (0.00 .. 2.00)
    float s3GodRays           = 0.68f;  // Tight solar-cone crepuscular sun shafts (0.00 .. 2.00; zero cabin bleed!)
    bool  s3Auto24h           = true;   // 24-hour automatic sun-elevation & twilight lighting curve
    float s3NightBounce       = 1.55f;  // Real-time night headlight/taillight/neon colored SSPT bounce (0.00 .. 2.50)
    float s3ContactShadows    = 1.08f;  // 10-step micro-contact soft-penumbra tire & under-truck contact shadows (0.00 .. 1.50)
    float s3DistanceShadows   = 1.05f;  // V20.0 12-step Hi-Z Distance Screen Space Shadows out to 360m (trees/bridges/buildings, 0.00 .. 1.50)
    float s3OpticalGlare      = 0.36f;  // Physical glass optical halation strictly on bright headlights/LEDs/sun (0.00 .. 1.50)
    float s3SVGFTemporal      = 0.86f;  // SVGF spatiotemporal accumulation stability (0.00 = spatial only .. 0.94 = max convergence)
    float s3MultiBounce       = 0.85f;  // Infinite multi-bounce GI feedback gain (0.00 = 1-bounce .. 1.35 = rich multi-bounce)
    float s3VolumetricClouds  = 0.48f;  // Gentle real-skybox cloud relief (respects Weather 3.x 8K real cloud photography!)
    float s3CloudShadows      = 0.85f;  // Multi-scale Earth-locked drifting cloud shadows (natural ~0.7-stop shade!)
    float s3CloudCoverage     = 0.48f;  // Cumulus Cloud Coverage / Sun-Break ratio (0.15 = sparse .. 0.85 = heavy clouds)
    int   s3AtmoMood          = 0;      // 0=Real-Camera Auto, 1=Golden Cinema, 2=Nordic Moody, 3=Blood Moon, 4=Neon Rain Night
    int   s3DebugView         = 0;      // 0=Final, 1=SSPT GI, 2=SVGF Refl, 3=Sky AO, 4=Soft Shadows, 5=God-Rays, 6=SVGF, 7=CloudShadows, 8=XeGTAO BentNorm, 9=UE5 3D Atmo

    // V19 Open-Source AAA Next-Gen Technology Switches (ALL pure DX11, default ON!)
    bool  s2UseTonyMcMapface  = true;   // Official MIT Tony McMapface 48^3 3D LUT perceptual display transform (vs Cinema AgX)
    bool  s3UseUE5Atmo        = true;   // UE5 Hillaire 2020 4-LUT Physical Sky + 32^3 3D Volume Aerial Perspective
    bool  s3UseVBGI           = true;   // Intel XeGTAO Bent Normals + Therrien 2023 32-Bit Finite-Thickness Visibility Bitmask GI (CS)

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
