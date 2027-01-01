// OpenETS2Lighting Stage-2/3 Native Engine Override for ETS2 1.62
// Target: Dry/Sunny Main Scene Deferred Compose (6c5eb047-15da8dc7-70ea3bc8-891d3104)
// Upgrades ALL sunny/dry roads, terrain, buildings, & geometry with PBR Albedo De-Chalking,
// Daylight-Adaptive 4.5:1 Photographic Key-to-Fill Lighting, Cool Sky Shadows & Multi-Bounce AO!
// Paired with Stage-3 Mid-Frame Ray-Marched SSGI + Glossy SSR right before def.tonemap!

cbuffer CB0 : register(b0) {
    float4 cb0[3];
};

cbuffer OLStage2 : register(b13) {
    float4 ol_p0; // x=sunKeyBoost, y=ambientFill, z=skyIBLStrength, w=albedoDepth
    float4 ol_p1; // x=contactAO, y=specIBL, z=clearcoat, w=wetRoadDarken
    float4 ol_p2; // x=exposure, y=bloomScale, z=highlightShoulder, w=contrast
    float4 ol_p3; // x=saturation, y=temperature, z=tint, w=foliageNatural
    float4 ol_p4; // x=fogClear, y=sunScatter, z=stage3Active, w=splitPos (0=off)
    float4 ol_p5;
    float4 ol_p6;
    float4 ol_p7;
    float4 ol_p8; // V24.0: x=liveSunFraction, y=validFlag(1.0), z=s2MirrorBalance, w=s2NightExposure
};

Texture2D<float4> g_lightDiff  : register(t10);
Texture2D<float4> g_lightSpec  : register(t11);
Texture2D<float4> g_specGloss  : register(t13);
Texture2D<float4> g_albedoAO   : register(t14);
Texture2D<uint4>  g_packedMeta : register(t15);

struct PSIn {
    float4 svPos : SV_Position;
    float4 uv0   : TEXCOORD0;
};

float Luma(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

float3 MultiBounceAO(float ao, float3 albedo) {
    float3 a =  2.0404 * albedo - 0.3324;
    float3 b = -4.7951 * albedo + 0.6417;
    float3 c =  2.7552 * albedo + 0.6903;
    return max(ao, ((ao * a + b) * ao + c) * ao);
}

float4 main(PSIn i) : SV_Target {
    bool  hasOL       = (ol_p0.x > 0.01);
    float pSunKey     = hasOL ? ol_p0.x : 1.42;
    float pAmbFill    = hasOL ? ol_p0.y : 0.52;
    float pSkyIBL     = hasOL ? ol_p0.z : 0.85;
    float pAlbedoExp  = hasOL ? ol_p0.w : 1.08;
    float pContactAO  = hasOL ? ol_p1.x : 1.18;
    float pFoliageNat = hasOL ? ol_p3.w : 0.65;
    float s3Active    = hasOL ? ol_p4.z : 0.0;
    float pSplitPos   = hasOL ? ol_p4.w : 0.0;
    // V22.5 Fix: Use && (not ||!) so 1440p 67% DLSS (1706x960) & 1080p 75% (1440x810) are NEVER misclassified as mirrors!
    bool  isMirror    = (cb0[1].x <= 1024.0 && cb0[1].y <= 1024.0);

    int2 px = int2(((1.0 / cb0[1].zw) * cb0[1].xy) * i.uv0.xy);

    float3 specColor  = g_specGloss.Load(int3(px, 0)).rgb;
    float3 directSpec = g_lightSpec.Load(int3(px, 0)).rgb;
    float4 albedoAO   = g_albedoAO.Load(int3(px, 0));
    float3 rawAlbedo  = albedoAO.rgb;
    float  bakedAO    = saturate(albedoAO.w);
    float4 diffOcc    = g_lightDiff.Load(int3(px, 0));
    float3 directDiff = diffOcc.rgb;
    float  occFactor  = saturate(diffOcc.a);
    uint4  packed     = g_packedMeta.Load(int3(px, 0));

    // Exact Prism3D RGBE emissive unpack (matches ps_6c5eb047.asm bit-for-bit!)
    uint hiBits  = (packed.y & 0x1Fu) << 16;
    uint flagHi  = (packed.z & 0x03u) << 3;
    uint rgbe    = packed.x | hiBits;
    uint flags   = flagHi + ((packed.w >> 13) & 0x07u);
    float emOcc  = ((flags & 4u) != 0u) ? occFactor : 1.0;

    int   expVal = int((rgbe >> 16) & 0xFFu) - 15;
    float expMul = exp2((float)expVal);
    float3 emissive;
    emissive.r = float(rgbe & 0x1Fu) * expMul * 0.032258064;
    emissive.g = float((rgbe >> 5) & 0x3Fu) * expMul * 0.015873016;
    emissive.b = float((rgbe >> 11) & 0x1Fu) * expMul * 0.032258064;

    // Live Split-Screen Left Side = 100% Exact Vanilla ETS2 Compose (skip <=1024x1024 mirrors!)
    float normX = i.uv0.x / max(cb0[1].z, 1e-5);
    if (pSplitPos > 0.01 && !isMirror && normX < pSplitPos) {
        float3 vanillaCol = (cb0[2].xyz * bakedAO + directDiff) * rawAlbedo + directSpec * specColor + emissive * emOcc;
        return float4(max(vanillaCol, 0.0), 1.0);
    }

    // V21.3: Guard leafMask albedo shift with noRgbe so sunny RGBE green highway signs/truckpaint stay 100% pure!
    float3 vanillaAmb  = cb0[2].xyz;
    float  ambLum      = Luma(vanillaAmb);
    float  dayFactor   = smoothstep(0.055, 0.220, ambLum);
    float3 albedo      = pow(max(rawAlbedo, 1e-4), pAlbedoExp);
    float  albedoLum   = Luma(albedo);
    float  noRgbe      = (packed.x == 0u && (packed.y & 0x1Fu) == 0u) ? 1.0 : 0.0;
    float  leafMask    = saturate((albedo.g - albedo.b) * 2.5) * smoothstep(0.0, 0.14, albedo.g - albedo.r * 0.72)
                       * (1.0 - smoothstep(0.14, 0.28, albedoLum)) * dayFactor;
    float3 earthyLeaf  = lerp(albedoLum.xxx, albedo, 0.78) * float3(0.80, 0.92, 0.85);
    albedo = lerp(albedo, earthyLeaf, leafMask * saturate(pFoliageNat) * noRgbe);

    // V25.4 Crisp European Photographic Key-to-Fill, Early Dawn Sunrise Lift & Clean Neutral-Cool Architectural Shadows!
    float  sunFrac       = (hasOL && ol_p8.y > 0.5) ? saturate(ol_p8.x) : 1.0;
    float  mirrorBal     = (hasOL && ol_p8.y > 0.5) ? clamp(ol_p8.z, 0.70, 1.30) : 0.96;
    float  dawnSunOpen   = smoothstep(0.020, 0.105, ambLum) * sunFrac;
    float  sunKeyMix     = max(dayFactor, dawnSunOpen * 0.88);
    float  dawnGold      = dawnSunOpen * (1.0 - smoothstep(0.14, 0.24, ambLum));
    float3 sunKeyTint    = lerp(float3(1.0, 1.0, 1.0), lerp(float3(1.025, 1.010, 0.980), float3(1.08, 1.02, 0.93), dawnGold), sunKeyMix * sunFrac);
    float3 directDiffPBR = directDiff * lerp(lerp(1.0, pSunKey, 0.35), pSunKey * lerp(1.0, 1.14, dawnGold), sunKeyMix) * sunKeyTint;
    float3 directSpecPBR = directSpec * lerp(1.16, 1.18 + pSunKey * 0.34, sunKeyMix);

    float  effDayFill       = lerp(0.94, pAmbFill, sunFrac);
    float  mirrorFillMul    = (isMirror && s3Active > 0.5) ? lerp(1.0, mirrorBal, dayFactor) : 1.0;
    float  ambientFillScale = lerp(min(0.96, effDayFill + 0.18), effDayFill, dayFactor) * mirrorFillMul;
    float3 skyShadowTint    = lerp(float3(1.0, 1.0, 1.0), float3(0.94, 0.98, 1.06), dayFactor * saturate(pSkyIBL) * sunFrac);
    float3 skyAmbient       = vanillaAmb * ambientFillScale * skyShadowTint;
    float  mirrorAOExp      = (isMirror && s3Active > 0.5) ? clamp(pContactAO * 1.18, 0.20, 2.00) : clamp(pContactAO, 0.20, 2.00);
    float  shapedBakedAO    = pow(saturate(bakedAO), mirrorAOExp);
    float3 coloredAO        = MultiBounceAO(shapedBakedAO, saturate(albedo));

    float3 finalColor = albedo * (directDiffPBR + skyAmbient * coloredAO)
                      + specColor * directSpecPBR
                      + emissive * emOcc;
    if (isMirror && s3Active > 0.5) {
        finalColor *= lerp(1.0, clamp(mirrorBal * 0.97, 0.70, 1.30), dayFactor);
    }

    return float4(max(finalColor, 0.0), 1.0);
}
