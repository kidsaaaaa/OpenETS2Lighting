// OpenETS2Lighting Stage-2 Native Engine Override for ETS2 1.62 (v3 Live Real-Time Tunable via b13!)
// Target: def.compose.lighting (Mirror / Non-Planar Variant: 747b5579-2f94fb3e-e7dec3b2-fceefdfd)

cbuffer CB0 : register(b0) {
    float4 cb0[9];
};

cbuffer OLStage2 : register(b13) {
    float4 ol_p0; // x=sunKeyBoost, y=ambientFill, z=skyIBLStrength, w=albedoDepth
    float4 ol_p1; // x=contactAO, y=specIBL, z=clearcoat, w=wetRoadDarken
    float4 ol_p2; // x=exposure, y=bloomScale, z=highlightShoulder, w=contrast
    float4 ol_p3; // x=saturation, y=temperature, z=tint, w=foliageNatural
};

SamplerState s0 : register(s0);

TextureCube<float4> g_envCube    : register(t1);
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

float3 MultiBounceAO(float ao, float3 albedo) {
    float3 a =  2.0404 * albedo - 0.3324;
    float3 b = -4.7951 * albedo + 0.6417;
    float3 c =  2.7552 * albedo + 0.6903;
    return max(ao, ((ao * a + b) * ao + c) * ao);
}

float4 main(PSIn i) : SV_Target {
    bool hasOL        = (ol_p0.x > 0.01);
    float pSunKey     = hasOL ? ol_p0.x : 1.52;
    float pAmbFill    = hasOL ? ol_p0.y : 0.50;
    float pSkyIBL     = hasOL ? ol_p0.z : 0.78;
    float pAlbedoExp  = hasOL ? ol_p0.w : 1.22;
    float pSpecIBL    = hasOL ? ol_p1.y : 0.68;
    float pWetDarken  = hasOL ? ol_p1.w : 1.00;
    float pFoliageNat = hasOL ? ol_p3.w : 0.45;

    int2 px = int2(((1.0 / cb0[1].zw) * cb0[1].xy) * i.uv0.xy);

    float4 normDepth = g_normDepth.Load(int3(px, 0));
    float3 viewN = normDepth.xyz;
    float  viewZ = normDepth.w;
    float3 viewPos = float3(i.uv0.xy * cb0[0].zw * cb0[3].zw + cb0[3].xy, 1.0) * viewZ;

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

    float3 viewDir = normalize(viewPos);
    float  NdotV   = saturate(dot(-viewDir, viewN));
    float  f1      = 1.0 - NdotV;
    float  f5      = f1 * f1; f5 = f5 * f5 * f1;
    float  fresnelDielectric = f5 * 0.96 + 0.04;
    float  emissiveOcc = ((flags & 4u) != 0u) ? occFactor : 1.0;

    float3 worldN = normalize(ViewToWorld(viewN));
    float3 worldR = normalize(ViewToWorld(reflect(viewDir, viewN)));

    float3 albedo      = pow(max(rawAlbedo, 1e-4), pAlbedoExp);
    float  albedoLum   = Luma(albedo);
    float  noRgbe      = (packed.x == 0u && (packed.y & 0x1Fu) == 0u) ? 1.0 : 0.0;
    float  greenExcess = saturate((albedo.g - max(albedo.r, albedo.b)) * 3.0);
    albedo *= lerp(float3(1.0, 1.0, 1.0), float3(0.92, 0.90, 0.96), greenExcess * pFoliageNat * noRgbe);

    // V21.3 White-Leaf Root Fix in mirrors & non-planar compose (same noRgbe + hardware trans7 leafMeta + roadLike guard!)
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
    float  leafDark   = saturate((albedo.g - albedo.b) * 2.5) * smoothstep(0.0, 0.14, albedo.g - albedo.r * 0.72)
                      * (1.0 - smoothstep(0.14, 0.28, albedoLum));
    float  foliageSpecMask = saturate(max(leafMeta, max(max(greenExcess * leafGlossG, leafTint * leafLumG * leafGlossG), leafDark) * (1.0 - roadLike))) * noRgbe;

    float ambLum    = Luma(cb0[2].xyz);
    float dayFactor = smoothstep(0.055, 0.220, ambLum);

    float3 sunKeyTint    = lerp(float3(1.0, 1.0, 1.0), float3(1.065, 1.005, 0.905), dayFactor);
    float3 directDiffPBR = directDiff * lerp(lerp(1.0, pSunKey, 0.35), pSunKey, dayFactor) * sunKeyTint;
    float3 directSpecPBR = directSpec * lerp(1.18, 1.15 + pSunKey * 0.40, dayFactor);

    float3 irr    = g_envCube.SampleLevel(s0, worldN, 5.5).rgb;
    float vanLum  = max(ambLum, 1e-4);
    float irrLum  = max(Luma(irr), 1e-4);
    float upMask  = saturate(worldN.y * 0.5 + 0.5);
    float hemiGrad = lerp(0.24, 1.28, upMask);
    float ambientFillScale = lerp(min(0.92, pAmbFill + 0.35), pAmbFill, dayFactor);
    float3 skyCoolTint     = lerp(float3(1.0, 1.0, 1.0), float3(0.76, 0.91, 1.28), dayFactor * upMask * pSkyIBL);
    float3 liveSkyAmbient  = lerp(cb0[2].xyz, irr * (vanLum / irrLum), saturate(pSkyIBL * 0.92)) * ambientFillScale * hemiGrad * skyCoolTint;
    float3 coloredAO       = MultiBounceAO(saturate(bakedAO), saturate(albedo));

    float roughness = clamp(sqrt(2.0 / (max(shininess, 1.0) + 2.0)), 0.05, 0.92);
    float3 F0    = clamp(max(float3(0.035, 0.035, 0.035), specColor * 0.32), 0.035, 0.88);
    float3 F_pbr = F0 + (max(float3(1.0 - roughness, 1.0 - roughness, 1.0 - roughness), F0) - F0) * f5;
    float3 kD    = saturate(1.0 - F_pbr * 0.72);

    float envMax   = max(ambLum * 45.0, 20.0);
    float3 envSpec = min(g_envCube.SampleLevel(s0, worldR, roughness * 5.8).rgb, envMax);
    float3 pbrSpecIBL = envSpec * F_pbr * saturate((1.0 - roughness) * 1.15) * saturate(bakedAO * 1.15) * (pSpecIBL * 0.90)
                      * (1.0 - foliageSpecMask);

    float3 finalColor = albedo * (directDiffPBR * kD + liveSkyAmbient * coloredAO * kD)
                      + specColor * directSpecPBR * lerp(1.0, 0.30, foliageSpecMask)
                      + pbrSpecIBL
                      + emissive * emissiveOcc;

    float globalRain = cb0[8].z;
    if (wetRaw > 0u && globalRain > 0.001) {
        float wetDarken  = 1.0 - saturate(wetness * (1.0 - specColor.g) * globalRain * pWetDarken) * 0.62;
        float3 wetAlbedo = albedo * wetDarken;
        float3 wetSpecCol = saturate(max(specColor, (1.0 - wetDarken) * 0.14) / max(wetDarken, 0.25));
        float wetShin = (shininess < 500.0)
            ? (1.0 + (1.0 - float(wetRaw) * globalRain * 0.000098) * (saturate(shininess * 0.002) - 1.0)) * 500.0
            : shininess;
        float wetSpecGain = wetShin * 0.039795 + 0.278564;
        float wetFres     = min(fresnelDielectric, 0.68);

        float3 wetLit = wetAlbedo * (directDiffPBR + liveSkyAmbient * coloredAO) * (1.0 - wetFres)
                      + directSpecPBR * wetSpecCol * (wetSpecGain * wetFres) * lerp(1.0, 0.30, foliageSpecMask)
                      + pbrSpecIBL * 1.50
                      + emissive * emissiveOcc;
        finalColor = lerp(finalColor, wetLit, saturate(globalRain * 5.0) * wetness * (1.0 - foliageSpecMask));
    }

    float reflStrength = saturate(dot(specColor, float3(0.3, 0.3, 0.3)) + 0.10) * wetness * lerp(1.0, 0.05, foliageSpecMask);
    if (reflStrength > 0.0) {
        float3 cubeCol = g_envCube.SampleLevel(s0, worldR, 0.4).rgb;
        finalColor += cubeCol * (reflStrength * fresnelDielectric * cb0[8].x);
    }

    return float4(max(finalColor, 0.0), 1.0);
}
