// OpenETS2Lighting Stage-2 Native Engine Override for ETS2 1.62 (v3 Live Real-Time Tunable via b13!)
// Target: def.compose.lighting.crefl.prefl (24f840f1-e1e252f6-55862bd2-9b53d1c9)

cbuffer CB0 : register(b0) {
    float4 cb0[11];
};

// Live real-time parameters driven directly by the Home menu sliders!
cbuffer OLStage2 : register(b13) {
    float4 ol_p0; // x=sunKeyBoost, y=ambientFill, z=skyIBLStrength, w=albedoDepth
    float4 ol_p1; // x=contactAO, y=specIBL, z=clearcoat, w=wetRoadDarken
    float4 ol_p2; // x=exposure, y=bloomScale, z=highlightShoulder, w=contrast
    float4 ol_p3; // x=saturation, y=temperature, z=tint, w=foliageNatural
    float4 ol_p4; // x=fogClear, y=sunScatter, z=stage3Active, w=splitPos
    float4 ol_p5; // x=useTonyMcMapface, y=useUE5Atmo, z=useVBGI, w=0.0f (reserved)
    float4 ol_p6; // x=hasWorldCamPos (0/1), yzw=reserved
    float4 ol_p7;
    float4 ol_p8;  // V24.0: x=liveSunFraction, y=validFlag(1.0), z=s2MirrorBalance, w=s2NightExposure
    float4 ol_p9;  // V24.0: x=s2Shadows, y=s2Highlights, z=s2Whites, w=s2Vibrance
    float4 ol_p10; // V24.0: x=liveWetDeposit(0..1), y=liveDaylight(0..1), z=s2DynamicContrast, w=p2WetGlossAA
    float4 ol_p11; // V25.3: x=s2Clarity, y=s2ColorProfile, z=liveRain, w=liveSunElevNorm
    float4 ol_p12; // V27.3: x=dlssJitterPxX, y=dlssJitterPxY, z=dlssJitterActive(0/1), w=0
};

// V20.0 Live Earth World Camera CB0 (captured from 1d656a5d/a761133a: ol_camCB[0].xyz = camWorldPos in meters)
cbuffer OLWorldCam : register(b12) {
    float4 ol_camCB[2];
};

SamplerState s0 : register(s0);
SamplerState s1 : register(s1);
SamplerState s2 : register(s2);

Texture2D<float4>   g_planarRefl : register(t0);
TextureCube<float4> g_envCube    : register(t1);
Texture2D<float4>   g_rippleTex  : register(t9);
Texture2D<float4>   g_lightDiff  : register(t10);
Texture2D<float4>   g_lightSpec  : register(t11);
Texture2D<float4>   g_normDepth  : register(t12);
Texture2D<float4>   g_specGloss  : register(t13);
Texture2D<float4>   g_albedoAO   : register(t14);
Texture2D<uint4>    g_packedMeta : register(t15);

struct PSIn {
    float4 svPos : SV_Position;
    float4 uv0   : TEXCOORD0;
};

float3 ViewToWorld(float3 v) {
    return float3(dot(cb0[4].xyz, v), dot(cb0[5].xyz, v), dot(cb0[6].xyz, v));
}

float Luma(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

float3 ClampPlanarTap(float3 c, float knee) {
    float l = max(Luma(c), 1e-5);
    return (l > knee) ? (c * ((knee + (l - knee) / (1.0 + (l - knee) / max(knee, 0.25))) / l)) : c;
}

float2 WrapMod2(float2 x, float period) {
    return x - floor(x * (1.0 / period)) * period;
}

float2 SafeCamXZ(float period) {
    if (ol_p6.x < 0.5) return float2(0.0, 0.0);
    float2 c = ol_camCB[0].xz;
    uint2 expBits = asuint(c) & 0x7F800000u;
    if (any(expBits == 0x7F800000u)) return float2(0.0, 0.0);
    return WrapMod2(c, period);
}

// V24.1 Dual-Layer Earth-Locked Raindrop Ripple Sampler (strictly gated on fresh camPos so depot camera orbits NEVER drift!)
// Uses exact .xy channels (verified against ETS2 1.62 DXBC t9.xy!); P2.5 road shaders also write 0-latency mesh-local ripples into o0!
float2 SampleEarthRainRipples(float2 earthXZ_256, float dist) {
    if (ol_p6.x < 0.5) return float2(0.0, 0.0);
    float ripFade = 1.0 - smoothstep(18.0, 46.0, dist);
    if (ripFade <= 0.002) return float2(0.0, 0.0);
    float2 r0 = g_rippleTex.SampleLevel(s0, earthXZ_256 * 0.375, 0).xy;
    float2 r1 = g_rippleTex.SampleLevel(s0, (earthXZ_256 + float2(11.3, 17.9)) * 0.25, 0).xy;
    return (r0 * 0.62 + r1 * 0.45) * ripFade;
}

// V19.6 Empirical ETS2 1.62 Ground Material Classifier (calibrated so light-grey city asphalt lum 0.22..0.35 stays asphalt!)
// Returns float4(wVeg, wPaint, wAsphalt, wConcreteOrTile)
float4 ClassifyGroundMaterial(float3 rawAlb, float shininess, float worldNY, float3 specCol) {
    float groundCandidate = smoothstep(0.55, 0.72, worldNY) * (1.0 - smoothstep(72.0, 86.0, shininess));
    if (groundCandidate <= 0.001) return float4(0.0, 0.0, 0.0, 0.0);

    float lum       = Luma(rawAlb);
    float cMax      = max(rawAlb.r, max(rawAlb.g, rawAlb.b));
    float cMin      = min(rawAlb.r, min(rawAlb.g, rawAlb.b));
    float relChroma = (cMax - cMin) / max(cMax, 1e-4);

    float normGreen = rawAlb.g / max(rawAlb.r + rawAlb.b, 1e-4);
    float vegChroma = smoothstep(0.38, 0.68, relChroma);
    float wVeg = saturate(max(smoothstep(0.56, 0.78, normGreen) * (1.0 - smoothstep(0.14, 0.28, lum)),
                              saturate((rawAlb.g - max(rawAlb.r, rawAlb.b)) * 5.0))) * groundCandidate * vegChroma;

    float wWhitePaint  = smoothstep(0.36, 0.52, lum) * smoothstep(0.24, 0.12, relChroma);
    float wYellowPaint = smoothstep(0.15, 0.26, lum) * smoothstep(0.08, 0.18, rawAlb.r - rawAlb.b) * (1.0 - smoothstep(0.02, 0.08, rawAlb.b));
    float wPaint       = saturate(max(wWhitePaint, wYellowPaint)) * groundCandidate * (1.0 - wVeg);

    float wConcrete = smoothstep(0.32, 0.46, lum) * smoothstep(0.16, 0.08, Luma(specCol)) * smoothstep(0.24, 0.10, relChroma);
    float wTile     = smoothstep(48.0, 74.0, shininess) * smoothstep(0.28, 0.40, lum) * smoothstep(0.24, 0.10, relChroma);
    float wConcTile = saturate(max(wConcrete, wTile)) * groundCandidate * (1.0 - wVeg);

    float wAsphalt = groundCandidate * (1.0 - wVeg) * (1.0 - wPaint) * (1.0 - wConcTile * 0.70)
                   * (1.0 - smoothstep(0.34, 0.46, lum)) * smoothstep(0.38, 0.16, relChroma);

    return float4(wVeg, wPaint, wAsphalt, wConcTile);
}

float3 MultiBounceAO(float ao, float3 albedo) {
    float3 a =  2.0404 * albedo - 0.3324;
    float3 b = -4.7951 * albedo + 0.6417;
    float3 c =  2.7552 * albedo + 0.6903;
    return max(ao, ((ao * a + b) * ao + c) * ao);
}

// Fast 6-tap Cache-Coherent Vogel-Spiral Contact AO directly on Prism3D linear depth & bumped normals (t12)
// Zero temporal ghosting & runs BEFORE HUD/UI/mirrors!
float ComputeFastContactAO(int2 px, float3 viewPos, float3 viewN, float2 gbufScale, int2 texDims, float aoStrength, float2 jitterPx) {
    if (aoStrength <= 0.005) return 1.0;
    float dist = abs(viewPos.z);
    if (dist < 0.05 || dist > 165.0) return 1.0;

    float cabinMask   = 1.0 - smoothstep(2.4, 4.2, dist);
    float worldRadius = lerp(1.35, 0.28, cabinMask);
    float distFade    = 1.0 - smoothstep(95.0, 165.0, dist);

    float pxRadius = clamp((worldRadius / max(dist, 0.25)) * float(texDims.y) * 0.38, 2.0, 14.0);
    float angle0   = frac(52.9829189 * frac(dot((float2)px, float2(0.06711056, 0.00583715)))) * 6.2831853;

    float r2Inv = 1.0 / (worldRadius * worldRadius * 2.0);
    float bias  = 0.065 + 0.0035 * dist;
    float occ   = 0.0;

    [unroll]
    for (int k = 0; k < 6; ++k) {
        float t   = (float(k) + 0.5) / 6.0;
        float rad = pxRadius * sqrt(t);
        float ang = angle0 + float(k) * 2.39996323;
        float2 off = float2(cos(ang), sin(ang)) * rad;

        int2 spx = clamp(px + int2(off), int2(0, 0), texDims - 1);
        float sz = g_normDepth.Load(int3(spx, 0)).w;
        if (abs(sz) < 0.01) continue;

        float2 suv  = ((float2)spx + 0.5 - jitterPx) / gbufScale;
        float3 spos = float3(suv * cb0[0].zw * cb0[3].zw + cb0[3].xy, 1.0) * sz;
        float3 diff = spos - viewPos;
        float  d2   = dot(diff, diff);

        float rangeAtten = saturate(1.0 - d2 * r2Inv);
        if (d2 > 1e-5 && rangeAtten > 0.0) {
            float ndotd = dot(viewN, diff * rsqrt(d2)) - bias;
            occ += saturate(ndotd) * rangeAtten * rangeAtten;
        }
    }

    float ao = saturate(1.0 - (occ * (1.0 / 6.0)) * 3.10 * aoStrength);
    ao = lerp(0.07, 1.0, ao);
    return lerp(1.0, ao, distFade);
}

float3 SampleLiveDiffuseIBL(float3 worldN, float3 vanillaAmbient, float dayFactor, float pAmbFill, float pSkyIBL, float sunFrac) {
    float3 nZenith  = normalize(worldN + float3(0.0, 0.55, 0.0));
    float3 nHorizon = normalize(float3(worldN.x, worldN.y * 0.35, worldN.z) + float3(0.0, 0.001, 0.0));

    float3 irr = g_envCube.SampleLevel(s2, worldN,   5.5).rgb * 0.50
               + g_envCube.SampleLevel(s2, nZenith,  5.5).rgb * 0.28
               + g_envCube.SampleLevel(s2, nHorizon, 5.5).rgb * 0.22;

    float vanLum = max(Luma(vanillaAmbient), 1e-4);
    float irrLum = max(Luma(irr), 1e-4);
    float3 normalizedIrr = irr * (vanLum / irrLum);

    float upMask   = saturate(worldN.y * 0.5 + 0.5);
    float hemiGrad = lerp(0.56, 1.18, upMask);
    // V23.1 Real-SunFraction Overcast/Rain Parity: overcast skyboxes stay bright & clean (0.94x) without blue cast!
    float overcastBoost = max(saturate(cb0[10].z * 2.4), 1.0 - sunFrac);
    float dayFill       = lerp(pAmbFill, max(pAmbFill, 0.92), overcastBoost);
    float ambientFillScale = lerp(min(0.96, dayFill + 0.20), dayFill, dayFactor);
    float3 skyCoolTint     = lerp(float3(1.0, 1.0, 1.0), float3(0.95, 0.98, 1.05), dayFactor * upMask * pSkyIBL * sunFrac);

    return lerp(vanillaAmbient, normalizedIrr, saturate(pSkyIBL)) * ambientFillScale * hemiGrad * skyCoolTint;
}

float4 main(PSIn i) : SV_Target {
    // Live Stage-2 Home menu parameters with safe defaults
    bool hasOL        = (ol_p0.x > 0.01);
    float pSunKey     = hasOL ? ol_p0.x : 1.52;
    float pAmbFill    = hasOL ? ol_p0.y : 0.50;
    float pSkyIBL     = hasOL ? ol_p0.z : 0.78;
    float pAlbedoExp  = hasOL ? ol_p0.w : 1.22;
    float pContactAO  = hasOL ? ol_p1.x : 1.00;
    // V22.5 Fix: Use && (not ||!) so 1440p 67% DLSS (1706x960) & 1080p 75% (1440x810) are NEVER misclassified as mirrors!
    float s3Active     = hasOL ? ol_p4.z : 0.0;
    bool  isMirror     = (cb0[1].x <= 1024.0 && cb0[1].y <= 1024.0);
    float effContactAO = (!isMirror && s3Active > 0.5) ? (pContactAO * 0.35) : pContactAO;
    float pSpecIBL    = hasOL ? ol_p1.y : 0.68;
    float pWetDarken  = hasOL ? ol_p1.w : 1.00;
    float pFoliageNat = hasOL ? ol_p3.w : 0.45;
    float pSplitPos   = hasOL ? ol_p4.w : 0.00;

    float2 gbufScale = (1.0 / cb0[1].zw) * cb0[1].xy;
    int2 px = int2(gbufScale * i.uv0.xy);
    uint texW = 1, texH = 1;
    g_normDepth.GetDimensions(texW, texH);
    int2 texDims = int2(texW, texH);

    // V27.3 Root Fix for Distant Wet-Road Flicker under DLAA/DLSS/TAA:
    // Main G-Buffer was rasterized with viewport TopLeft += (jx, jy); fullscreen compose runs unshifted.
    // Subtracting jitterPx/gbufScale recovers the EXACT unjittered screen ray for viewPos, eliminating the
    // +/-0.18m vertical elevation oscillation in planeDist = |dot(cb0[9], viewPos)| on 100..300m distant roads!
    float2 jitterPx = (hasOL && !isMirror && ol_p12.z > 0.5) ? ol_p12.xy : float2(0.0, 0.0);
    float2 uvUnjit  = i.uv0.xy - (jitterPx / max(gbufScale, float2(1.0, 1.0)));

    float4 normDepth = g_normDepth.Load(int3(px, 0));
    float3 viewN = normDepth.xyz;
    float  viewZ = normDepth.w;
    // V24.0 Hoisted Uniform-Flow Geometric Specular AA (kills distant guardrail/roof/wet-road cubemap fireflies!)
    float3 dNdxQ = ddx_fine(viewN);
    float3 dNdyQ = ddy_fine(viewN);
    float  specAAVar24 = saturate((dot(dNdxQ, dNdxQ) + dot(dNdyQ, dNdyQ)) * 0.24);
    float3 viewPos = float3(uvUnjit * cb0[0].zw * cb0[3].zw + cb0[3].xy, 1.0) * viewZ;

    float4 specGloss = g_specGloss.Load(int3(px, 0));
    float3 specColor = specGloss.rgb;
    float  shininess = specGloss.w;

    float4 albedoAO  = g_albedoAO.Load(int3(px, 0));
    float3 rawAlbedo = albedoAO.rgb;
    float  bakedAO   = albedoAO.w;

    uint4 packed = g_packedMeta.Load(int3(px, 0));

    uint hiBits  = (packed.y & 0x1Fu) << 16;
    uint flagHi  = (packed.z & 0x03u) << 3;
    uint rgbe    = packed.x | hiBits;
    int  expVal  = int((rgbe >> 16) & 0xFFu) - 15;
    float expMul = exp2((float)expVal);
    float3 emissive;
    emissive.r = float(rgbe & 0x1Fu) * expMul * 0.032258064;
    emissive.g = float((rgbe >> 5) & 0x3Fu) * expMul * 0.015873016;
    emissive.b = float((rgbe >> 11) & 0x1Fu) * expMul * 0.032258064;

    uint wetRaw   = (packed.z >> 2) & 0x3FFFu;
    float wetness = float(wetRaw) * 0.000244140625;
    uint flags    = flagHi + ((packed.w >> 13) & 0x07u);

    float4 diffOcc    = g_lightDiff.Load(int3(px, 0));
    float3 directDiff = diffOcc.rgb;
    float  occFactor  = saturate(diffOcc.a);
    float3 directSpec = g_lightSpec.Load(int3(px, 0)).rgb;

    float3 viewDir = normalize(viewPos + 1e-6);
    float3 V = -viewDir;
    float  NdotV = saturate(dot(V, viewN));

    float fresnel1 = 1.0 - NdotV;
    float fresnel5 = fresnel1 * fresnel1;
    fresnel5 = fresnel5 * fresnel5 * fresnel1;
    float fresnelDielectric = fresnel5 * 0.96 + 0.04;

    float emissiveOcc = ((flags & 4u) != 0u) ? occFactor : 1.0;

    // V22.5: Authentic Left-Side Vanilla Rainy Split-Screen Comparison (skip <=1024x1024 mirrors!)
    // Non-foldable runtime-zero anchor keeps ddx_fine/ddy_fine strictly in depth-0 uniform flow under FXC -O3!
    float normX = i.uv0.x / max(cb0[1].z, 1e-5);
    if (pSplitPos > 0.01 && !isMirror && normX < pSplitPos) {
        float3 vanCol = (cb0[2].xyz * bakedAO + directDiff) * rawAlbedo + directSpec * specColor + emissive * emissiveOcc;
        return float4(max(vanCol, 0.0), 1.0 + specAAVar24 * max(ol_p8.y - 2.0, 0.0));
    }

    float3 worldN = normalize(ViewToWorld(viewN) + 1e-6);
    float3 viewR  = reflect(viewDir, viewN);
    float3 worldR = normalize(ViewToWorld(viewR) + 1e-6);

    // V21.3 White-Leaf Root Fix:
    //   - Native ETS2 def.compose only reflects g_envCube on RGBE surfaces (truckpaint/chrome/signs), NEVER on leaves!
    //   - noRgbe uses (packed.y & 0x1Fu) because 7 road shaders write 32u (bit5) outside the 5-bit RGBE exponent!
    //   - leafMeta reads hardware trans7 (packed.w & 0x7Fu) written exclusively by eut2.leaves* -> catches green, olive,
    //     bright birch AND autumn yellow/orange leaves while leaving RGBE signs/truckpaint & greenish wet asphalt 100% intact!
    float  ambLum      = Luma(cb0[2].xyz);
    float  dayFactor   = smoothstep(0.055, 0.220, ambLum);
    float  leafMetaPre = ((packed.w & 0x7Fu) != 0u) ? 1.0 : 0.0;
    float  effAlbExp   = lerp(pAlbedoExp, min(pAlbedoExp, 1.03), leafMetaPre);
    float3 albedo      = pow(max(rawAlbedo, 1e-4), effAlbExp);
    float  albedoLum   = Luma(albedo);
    float  noRgbe      = (packed.x == 0u && (packed.y & 0x1Fu) == 0u) ? 1.0 : 0.0;
    float  pFolVit     = (hasOL && ol_p8.y > 0.5) ? clamp(ol_p12.w, 0.0, 1.50) : 0.75;
    float  leafMask    = saturate((albedo.g - albedo.b) * 2.5) * smoothstep(0.0, 0.14, albedo.g - albedo.r * 0.72)
                       * (1.0 - smoothstep(0.14, 0.28, albedoLum)) * dayFactor;
    float3 naturalLeaf = lerp(albedoLum.xxx, albedo, lerp(0.78, 1.00, saturate(pFolVit * 0.85)))
                       * lerp(float3(0.80, 0.92, 0.85), float3(0.82, 1.06, 0.64), saturate(pFolVit * 0.75));
    albedo = lerp(albedo, naturalLeaf, leafMask * saturate(pFoliageNat) * noRgbe);

    float  cMaxA      = max(albedo.r, max(albedo.g, albedo.b));
    float  cMinA      = min(albedo.r, min(albedo.g, albedo.b));
    float  relChromaA = (cMaxA - cMinA) / max(cMaxA, 1e-4);
    float  normGreenA = albedo.g / max(albedo.r + albedo.b, 1e-4);
    float  leafTint   = max(smoothstep(0.006, 0.038, albedo.g - albedo.b),
                            0.85 * smoothstep(0.68, 0.88, normGreenA));
    float  leafLumG   = 1.0 - smoothstep(0.85, 1.15, albedoLum);
    float  leafGlossG = 1.0 - smoothstep(62.0, 78.0, shininess);
    float  leafMeta   = ((packed.w & 0x7Fu) != 0u) ? 1.0 : 0.0;
    float  roadLike   = saturate(smoothstep(0.50, 0.75, worldN.y)
                        * (1.0 - smoothstep(0.14, 0.30, relChromaA))
                        * (1.0 - smoothstep(0.34, 0.46, albedoLum)) * 1.40) * (1.0 - leafMeta);
    float  foliageSpecMask = saturate(max(leafMeta, max(leafMask, leafTint * leafLumG * leafGlossG) * (1.0 - roadLike))) * noRgbe;

    float gtao = ComputeFastContactAO(px, viewPos, viewN, gbufScale, texDims, effContactAO, jitterPx);
    float combinedAO = saturate(bakedAO) * gtao;
    float3 coloredAO = MultiBounceAO(combinedAO, saturate(albedo));

    float3 sunKeyTint     = lerp(float3(1.0, 1.0, 1.0), float3(1.01, 1.005, 0.985), dayFactor);
    float3 directDiffPBR  = directDiff * lerp(lerp(1.0, pSunKey, 0.35), pSunKey, dayFactor) * sunKeyTint;
    float3 directSpecPBR  = directSpec * lerp(1.12, 1.10 + pSunKey * 0.28, dayFactor);
    float  sunFrac        = (hasOL && ol_p8.y > 0.5) ? saturate(ol_p8.x) : 1.0;
    float  mirrorBal      = (hasOL && ol_p8.y > 0.5) ? clamp(ol_p8.z, 0.70, 1.30) : 0.96;
    float  mirrorFillCal  = (isMirror && s3Active > 0.5) ? lerp(1.0, mirrorBal, dayFactor) : 1.0;
    float3 liveSkyAmbient = SampleLiveDiffuseIBL(worldN, cb0[2].xyz, dayFactor, pAmbFill * mirrorFillCal, pSkyIBL, sunFrac);

    float baseRough = clamp(sqrt(2.0 / (max(shininess, 1.0) + 2.0)), 0.05, 0.92);
    float roughness = sqrt(saturate(baseRough * baseRough + specAAVar24));
    float3 F0    = clamp(max(float3(0.035, 0.035, 0.035), specColor * 0.32), 0.035, 0.88);
    float3 F_pbr = F0 + (max(float3(1.0 - roughness, 1.0 - roughness, 1.0 - roughness), F0) - F0) * fresnel5;
    float3 kD    = saturate(1.0 - F_pbr * 0.72);

    float envMax   = max(ambLum * 45.0, 20.0);
    float specMip  = roughness * 5.8;
    float3 envSpec = min(g_envCube.SampleLevel(s2, worldR, specMip).rgb, envMax);
    float skyVis   = saturate(bakedAO * 1.15);
    float specAO   = saturate(pow(NdotV + combinedAO, exp2(-16.0 * roughness - 1.0)) - 1.0 + combinedAO);

    float  globalRain = cb0[10].z;
    float  roadUpMask = smoothstep(0.60, 0.88, worldN.y);
    float4 gmat       = ClassifyGroundMaterial(rawAlbedo, shininess, worldN.y, specColor);
    float  gVeg       = gmat.x;
    float  gPaint     = gmat.y;
    float  gAsphalt   = gmat.z;
    float  gConcTile  = gmat.w;
    float  groundCand = smoothstep(0.55, 0.72, worldN.y) * (1.0 - smoothstep(72.0, 86.0, shininess));
    float  nonGround  = 1.0 - groundCand;

    float specSmoothWeight = saturate((1.0 - roughness) * 1.15);
    float roadGrazingSheen = saturate(worldN.y - 0.55) * 2.2 * fresnel5 * 0.22 * lerp(1.0, gAsphalt, groundCand);
    float3 pbrSpecIBL = envSpec * (F_pbr * specSmoothWeight * pSpecIBL * (1.0 - foliageSpecMask)
                      + roadGrazingSheen * (pSpecIBL / 0.68) * (1.0 - saturate(foliageSpecMask * 0.90))) * specAO * skyVis;

    float3 colorDry = albedo * (directDiffPBR * kD + liveSkyAmbient * coloredAO * kD)
                    + specColor * directSpecPBR * lerp(0.42, 1.0, gtao) * lerp(1.0, 0.30, foliageSpecMask)
                    + pbrSpecIBL
                    + emissive * emissiveOcc;

    float3 finalColor = colorDry;

    float nonFoliage = saturate(1.0 - max(foliageSpecMask * 1.4, gVeg));
    float cabinMask  = 1.0 - smoothstep(2.40, 3.80, abs(viewZ));
    float extWetMask = (1.0 - cabinMask) * nonFoliage;

    // V27.2 Anti-Flicker Smooth Wet Road Evaluation (ZERO 1px roadGrain DLAA shimmer, ZERO pebbleGlint strobe!)
    float wetDeposit24  = (hasOL && ol_p8.y > 0.5) ? saturate(ol_p10.x) : 0.0;
    float rainIntensity = saturate(max(globalRain * 5.0, wetDeposit24 * 0.90));
    float roadDist      = abs(viewZ);
    // 4-tap smooth albedo average eliminates 1px asphalt texture jitter under DLAA sub-pixel Halton sampling!
    float rawLum0       = 0.25 * (
        Luma(rawAlbedo) +
        Luma(g_albedoAO.Load(int3(min(px + int2(1, 0), texDims - 1), 0)).rgb) +
        Luma(g_albedoAO.Load(int3(min(px + int2(0, 1), texDims - 1), 0)).rgb) +
        Luma(g_albedoAO.Load(int3(max(px - int2(1, 1), int2(0, 0)), 0)).rgb)
    );
    float roadGrain     = 0.0;

    // V25.0 Separate deep midnight from dusk/overcast rain so 19:30 dusk & 12:00 rain keep vibrant wet reflections!
    float  deepNight      = smoothstep(0.032, 0.004, ambLum);
    float  brightWet      = 1.0 - deepNight;
    float  nightFactor    = 1.0 - dayFactor;
    float  underCarOcc    = smoothstep(0.14, 0.50, bakedAO) * smoothstep(0.24, 0.72, gtao);
    float  npcShadowGate  = lerp(0.22, 1.0, smoothstep(0.06, 0.32, bakedAO));
    float2 relWorldXZ     = ViewToWorld(viewPos).xz;
    float2 earthXZ_rip    = relWorldXZ + SafeCamXZ(256.0);
    float  planeDist      = abs(dot(cb0[9], float4(viewPos, 1.0)));
    float  planeSlope     = lerp(3.0, 1.55, smoothstep(35.0, 140.0, roadDist) * roadUpMask);
    float  planarWeight   = smoothstep(1.0, 0.0, saturate(planeDist * planeSlope));
    float  scsPuddle      = smoothstep(0.025, 0.32, wetness) * (1.0 - gVeg) * (1.0 - gPaint * 0.85);
    // V24.1 100% UV/G-Buffer-Locked Damp Pool Variation (ZERO world-XZ procedural puddles -> ZERO camera-orbit sliding!):
    // Relies exclusively on ETS2's native UV-mapped wetness + smooth worn asphalt G-Buffer micro-attributes!
    float  wornAspPool    = smoothstep(0.28, 0.05, rawLum0) * (1.0 - roadGrain * 0.65)
                          * saturate(0.32 + Luma(specColor) * 2.8 + saturate((shininess - 18.0) / 40.0) * 0.55)
                          * gAsphalt * smoothstep(0.10, 0.45, rainIntensity);
    float  puddleMask     = saturate(max(scsPuddle, wornAspPool * 0.48));
    float  dampFilm       = saturate(max(wetness * 1.35 * saturate(gAsphalt + nonGround),
                                         roadUpMask * lerp(0.72, 0.44, saturate(gConcTile + gVeg))) * rainIntensity) * extWetMask;
    float  isPorousNonAsp = saturate(gConcTile + gVeg);
    float3 wetWorldR      = worldR;
    float2 earthRip       = float2(0.0, 0.0);

    if (rainIntensity > 0.005 && (wetRaw > 0u || roadUpMask > 0.10)) {
        // V23.0 Unified Single-Source Wet Road Chain:
        // Bit5 of packed.y (32u) marks P2.5 G-Buffer roads that ALREADY applied physical per-layer porous wet darkening
        // & Earth-locked raindrop ripples -> never double-darken P2.5 roads; only deepen true standing puddles!
        float isP2Road   = ((packed.y & 32u) != 0u) ? 1.0 : 0.0;
        float darkFactor = saturate(dampFilm * (1.0 - specColor.g * 0.5) * pWetDarken) * (1.0 - gPaint * 0.85);
        float p2DarkMul  = lerp(1.0, lerp(0.32, 0.62, puddleMask), isP2Road);
        float wetDarken  = 1.0 - darkFactor * lerp(lerp(0.36, 0.60, puddleMask), 0.22, isPorousNonAsp) * p2DarkMul;
        float3 wetAlbedo = albedo * wetDarken;

        // 2. V25.0 Physical Wet Specular & Glistening Silver-Sky Fresnel Contrast (vibrant in dusk & daytime rain!)
        float3 wetSpecCol  = max(specColor, float3(0.068, 0.068, 0.068) * dampFilm * (1.0 - isPorousNonAsp * 0.55) * (1.0 - gPaint * 0.80));
        float  nightSpecD  = 1.0 - smoothstep(42.0, 125.0, roadDist) * (0.62 * deepNight);
        float  wetSpecGain = lerp(1.0, lerp(1.65, 2.75, puddleMask), dampFilm) * lerp(0.58, 1.15, brightWet) * nightSpecD;
        float  waterF      = clamp(0.042 + 0.958 * pow(fresnel1, 3.6), 0.042, 0.94);

        // 3. V27.2 Calm Anti-Flicker Wet Reflection (removes triple-stacked ripple shimmer & pebbleGlint strobe!)
        float  nearRipGate = 1.0 - smoothstep(10.0, 26.0, roadDist);
        earthRip          = SampleEarthRainRipples(earthXZ_rip, roadDist) * (0.35 * nearRipGate);
        float2 ripN       = earthRip * (0.040 * rainIntensity * roadUpMask * max(puddleMask, 0.18));
        float  microRough = lerp(lerp(0.62, 0.84, isPorousNonAsp), 0.16, puddleMask);
        wetWorldR         = normalize(worldR + float3(ripN.x, 0.0, ripN.y));
        float  wetEnvMip  = lerp(0.85, 3.10, saturate(microRough));
        float3 wetEnvCol  = min(g_envCube.SampleLevel(s2, wetWorldR, wetEnvMip).rgb, envMax);
        float  wetEnvL    = Luma(wetEnvCol);
        wetEnvCol         = lerp(wetEnvL.xxx, wetEnvCol, 0.52);
        float  pebbleGlint   = 0.0;
        float  waterReflW    = waterF * lerp(0.26 * gAsphalt, 0.72, puddleMask) * dampFilm * underCarOcc;
        float  wetGrazingDim = max(waterReflW * 0.42, min(fresnelDielectric, 0.54) * dampFilm * 0.72);

        float3 wetLit = wetAlbedo * (directDiffPBR + liveSkyAmbient * coloredAO) * (1.0 - wetGrazingDim)
                      + directSpecPBR * wetSpecCol * (wetSpecGain * lerp(0.24, 0.78, waterF)) * underCarOcc
                      + wetEnvCol * ((waterReflW * lerp(0.65, 1.08, brightWet) * (1.0 - planarWeight * 0.35)) + pebbleGlint * 0.52 * dampFilm * underCarOcc)
                      + emissive * emissiveOcc;

        finalColor = lerp(finalColor, wetLit, saturate(dampFilm));
    }

    // V25.0 Physical Anisotropic Rough-Bitumen 7-Tap Planar Reflection (vibrant at noon & dusk rain, calm at deep midnight!)
    float planarMask     = (1.0 - gVeg) * (1.0 - gPaint * 0.85) * saturate(1.0 - gConcTile * 0.55 * (1.0 - smoothstep(0.01, 0.18, wetness)));
    float vanillaReflStr = saturate(dot(specColor, float3(0.300049, 0.300049, 0.300049)) + 0.099976) * wetness;
    float nightSynScale  = lerp(0.45, 1.08, brightWet);
    float reflStrength   = max(vanillaReflStr * lerp(1.05, 1.48, brightWet) * npcShadowGate,
                               puddleMask * rainIntensity * (0.72 * nightSynScale) * extWetMask * planarMask * npcShadowGate);
    reflStrength *= lerp(1.0, 0.05, foliageSpecMask);
    if (reflStrength > 0.002) {
        // V27.3 Exact Unjittered Deterministic 7-Tap Planar Reflection (locks unjittered g_planarRefl to jittered G-Buffer!)
        float2 ripple    = (rainIntensity > 0.005) ? earthRip : float2(0.0, 0.0);
        float2 reflUV    = min(ripple * cb0[8].zw + uvUnjit, cb0[1].zw);
        float2 planarUV  = float2(reflUV.x * cb0[8].x, saturate(cb0[8].y - reflUV.y * cb0[8].y));

        float  surfRough      = clamp(lerp(0.30, 0.11, puddleMask), 0.11, 0.50);
        float  distKernelCalm = 1.0 - smoothstep(28.0, 105.0, roadDist) * lerp(0.75, 0.88, deepNight);
        float  hSpread        = surfRough * 0.0095 * max(cb0[8].x, 0.25) * distKernelCalm;
        float  vSpread        = surfRough * 0.0280 * max(cb0[8].y, 0.25) * distKernelCalm;
        float2 uvMax          = min(float2(max(cb0[1].z * cb0[8].x, 0.01), max(cb0[8].y, 0.01)), float2(1.0, 1.0));
        float2 uv0            = clamp(planarUV, float2(0.0, 0.0), uvMax);

        float  tapKnee   = lerp(2.20, 18.0, brightWet);
        float3 planarCol = ClampPlanarTap(g_planarRefl.SampleLevel(s1, uv0, 0).rgb, tapKnee) * 0.26;
        planarCol += ClampPlanarTap(g_planarRefl.SampleLevel(s1, clamp(uv0 + float2( hSpread * 0.55,  vSpread * 0.42), float2(0.0, 0.0), uvMax), 0).rgb, tapKnee) * 0.19;
        planarCol += ClampPlanarTap(g_planarRefl.SampleLevel(s1, clamp(uv0 + float2(-hSpread * 0.55, -vSpread * 0.42), float2(0.0, 0.0), uvMax), 0).rgb, tapKnee) * 0.19;
        planarCol += ClampPlanarTap(g_planarRefl.SampleLevel(s1, clamp(uv0 + float2(-hSpread * 0.90,  vSpread * 0.95), float2(0.0, 0.0), uvMax), 0).rgb, tapKnee) * 0.11;
        planarCol += ClampPlanarTap(g_planarRefl.SampleLevel(s1, clamp(uv0 + float2( hSpread * 0.90, -vSpread * 0.95), float2(0.0, 0.0), uvMax), 0).rgb, tapKnee) * 0.11;
        planarCol += ClampPlanarTap(g_planarRefl.SampleLevel(s1, clamp(uv0 + float2( hSpread * 0.35,  vSpread * 1.60), float2(0.0, 0.0), uvMax), 0).rgb, tapKnee) * 0.07;
        planarCol += ClampPlanarTap(g_planarRefl.SampleLevel(s1, clamp(uv0 + float2(-hSpread * 0.35, -vSpread * 1.60), float2(0.0, 0.0), uvMax), 0).rgb, tapKnee) * 0.07;

        // Crushed-stone micro-aggregate breakup + deep-midnight-only distance calm (dusk & daytime stay rich & glossy!)
        float  poreBreak     = lerp(1.0 - roadGrain * 0.32, 1.0 - roadGrain * 0.10, puddleMask);
        float  roughAtten    = lerp(0.92, 1.24, puddleMask) * poreBreak;
        float  nightReflCalm = lerp(lerp(0.65, 0.18, smoothstep(28.0, 105.0, roadDist)), 1.0, brightWet);
        float  waterFres     = clamp(0.042 + 0.958 * pow(fresnel1, 3.6), 0.042, 0.94);
        float2 reflF         = max(fresnelDielectric * cb0[10].yx * 1.35, float2(waterFres * 0.78, waterFres * 0.58))
                             * (reflStrength * roughAtten * nightReflCalm);
        finalColor += planarCol * (reflF.x * planarWeight);

        float cubeWeight = (1.0 - planarWeight) * reflF.y * 1.05;
        float3 cubeCol   = min(g_envCube.SampleLevel(s2, wetWorldR, lerp(0.85, 2.45, surfRough)).rgb, envMax);
        finalColor += cubeCol * cubeWeight;
    }

    if (isMirror && s3Active > 0.5) {
        finalColor *= lerp(1.0, clamp(mirrorBal * 0.97, 0.70, 1.30), dayFactor);
    }

    return float4(max(finalColor, 0.0), 1.0);
}
