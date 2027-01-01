// OpenETS2Lighting Stage-2 Native Engine Override for ETS2 1.62 (v3 Live Real-Time Tunable via b13!)
// Target: Reflective Vehicle Paint / Chrome / Glass Compose (0a1ed38a-c9b6c781-2cf79f54-7b8028c2)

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
SamplerState s1 : register(s1);
SamplerState s2 : register(s2);

Texture2D<float4>   g_flakeTex   : register(t2);
TextureCube<float4> g_envCube    : register(t3);
Texture2D<float4>   g_envMask    : register(t4);
Texture2D<float4>   g_lightDiff  : register(t10);
Texture2D<float4>   g_lightSpec  : register(t11);
Texture2D<float4>   g_normDepth  : register(t12);
Texture2D<float4>   g_specGloss  : register(t13);
Texture2D<float4>   g_albedoAO   : register(t14);
Texture2D<uint4>    g_packedMeta : register(t15);

// Exact Input Signature matching ETS2 1.62 ps_0a1ed38a (v0..v4, no COLOR0)
struct PSIn {
    float4 svPos      : SV_Position;
    float3 uv0        : TEXCOORD0;
    float3 viewVec    : TEXCOORD1;
    float2 uv2        : TEXCOORD2;
    float3 projScreen : TEXCOORD6;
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
    bool hasOL        = (ol_p0.x > 0.01);
    float pSunKey     = hasOL ? ol_p0.x : 2.15;
    float pAmbFill    = hasOL ? ol_p0.y : 0.40;
    float pSkyIBL     = hasOL ? ol_p0.z : 0.85;
    float pAlbedoExp  = hasOL ? lerp(1.0, ol_p0.w, 0.55) : 1.08;
    float pClearcoat  = hasOL ? ol_p1.z : 1.75;

    float2 screenUV = (i.projScreen.yz / max(abs(i.projScreen.x), 1e-6)) * (i.projScreen.x >= 0.0 ? 1.0 : -1.0) * cb0[6].xy;
    int2 px = int2(((1.0 / cb0[7].zw) * cb0[7].xy) * screenUV);

    float4 diffOcc    = g_lightDiff.Load(int3(px, 0));
    float3 directDiff = diffOcc.rgb;
    float  occFactor  = saturate(diffOcc.a);

    float3 directSpec = g_lightSpec.Load(int3(px, 0)).rgb;
    float4 specGloss  = g_specGloss.Load(int3(px, 0));
    float3 specColor  = specGloss.rgb;

    float4 albedoAO   = g_albedoAO.Load(int3(px, 0));
    float3 rawAlbedo  = albedoAO.rgb;
    float  bakedAO    = albedoAO.w;

    float3 viewN      = g_normDepth.Load(int3(px, 0)).xyz;
    uint4  packed     = g_packedMeta.Load(int3(px, 0));

    uint hiBits  = (packed.y & 0x1Fu) << 16;
    uint flagHi  = (packed.z & 0x03u) << 3;
    uint rgbe    = packed.x | hiBits;
    uint flags   = flagHi + ((packed.w >> 13) & 0x07u);
    float emMask = ((flags & 4u) != 0u) ? 0.0 : 1.0;

    int  expVal  = int((rgbe >> 16) & 0xFFu) - 15;
    float expMul = exp2((float)expVal);
    float3 emissive;
    emissive.r = float(rgbe & 0x1Fu) * expMul * 0.032258064;
    emissive.g = float((rgbe >> 5) & 0x3Fu) * expMul * 0.015873016;
    emissive.b = float((rgbe >> 11) & 0x1Fu) * expMul * 0.032258064;

    float4 flakeTex = g_flakeTex.Sample(s0, i.uv2);
    float  fw       = 1.0 - abs(flakeTex.a * 2.0 - 1.0);
    fw = fw * fw;
    fw = fw * fw;
    float3 flakeAdd = (flakeTex.rgb * flakeTex.rgb * 0.024994) * fw;

    float3 viewR  = i.viewVec - 2.0 * dot(viewN, i.viewVec) * viewN;
    float  vvLen2 = dot(i.viewVec, i.viewVec);
    float  invLen = rsqrt(max(vvLen2, 1e-8));
    float3 viewRUnit = viewR * invLen;

    float NdotR = saturate(dot(viewN, viewRUnit));
    float f1    = 1.0 - NdotR;
    float f5    = (f1 * f1) * (f1 * f1) * f1;

    float yBoost = saturate(vvLen2 * 0.000011 - 0.000011) * 20.0 + 1.0;
    float3 worldR;
    worldR.x = dot(cb0[0].xyz, viewR);
    worldR.y = dot(cb0[1].xyz, viewR) * yBoost;
    worldR.z = dot(cb0[2].xyz, viewR);
    float3 worldRDir = normalize(worldR + 1e-6);

    float3 worldN = normalize(float3(
        dot(cb0[0].xyz, viewN),
        dot(cb0[1].xyz, viewN),
        dot(cb0[2].xyz, viewN)
    ) + 1e-6);

    float3 albedo = pow(max(rawAlbedo, 1e-4), pAlbedoExp);

    float3 vanillaAmb = cb0[8].xyz;
    float  ambLum     = Luma(vanillaAmb);
    float  dayFactor  = smoothstep(0.055, 0.220, ambLum);

    float3 irr = g_envCube.SampleLevel(s1, worldN, 5.5).rgb;
    float  vanLum = max(ambLum, 1e-4);
    float  irrLum = max(Luma(irr), 1e-4);
    float  upMask = saturate(worldN.y * 0.5 + 0.5);
    float  hemiGrad = lerp(0.54, 1.24, upMask);
    float  vehAmbFill = max(pAmbFill, 0.68);
    float  ambientFillScale = lerp(min(0.96, vehAmbFill + 0.25), vehAmbFill, dayFactor);
    float3 skyCoolTint      = lerp(float3(1.0, 1.0, 1.0), float3(0.88, 0.96, 1.16), dayFactor * upMask * pSkyIBL);

    float3 liveSkyAmbient = lerp(vanillaAmb, irr * (vanLum / irrLum), saturate(pSkyIBL)) * ambientFillScale * hemiGrad * skyCoolTint;
    float3 coloredAO      = MultiBounceAO(saturate(bakedAO), saturate(albedo));

    float3 sunKeyTint    = lerp(float3(1.0, 1.0, 1.0), float3(1.01, 1.005, 0.985), dayFactor);
    float3 directDiffPBR = directDiff * lerp(lerp(1.0, pSunKey, 0.35), pSunKey, dayFactor) * sunKeyTint;
    float3 directSpecPBR = directSpec * lerp(1.25, 1.15 + pSunKey * 0.42, dayFactor);

    float envMaskVal  = g_envMask.Sample(s2, i.uv2).x;
    float envStrength = envMaskVal * cb0[4].x * 3.0;

    // V20.2 Curvature-Aware Geometric Specular AA on Baked Reflective Props (eut2.baked.spec.add.env.day)
    // Eliminates 1px razor-aliased specular jaggies on sharp corners & curved frames!
    float3 dNdx      = ddx(viewN);
    float3 dNdy      = ddy(viewN);
    float  curvVar   = saturate(sqrt(max(dot(dNdx, dNdx) + dot(dNdy, dNdy), 0.0)) * 2.8 - 0.03);
    float  aaMip     = lerp(0.15, 3.60, curvVar);
    float  edgeAtten = lerp(1.0, 0.45, curvVar);

    // Exposure-invariant physical lux ceiling (NEVER clamp bright daylight cubemap at 8.0!)
    float envMax      = max(ambLum * 45.0, 20.0);
    float coatF0      = max(cb0[5].z, 0.055);
    float coatFresnel = saturate(lerp(coatF0, 1.0, f5)) * occFactor * edgeAtten;
    float3 envSharp   = min(g_envCube.SampleLevel(s1, worldRDir, aaMip).rgb, envMax);
    float3 clearcoatLobe = envSharp * (envStrength * pClearcoat) * coatFresnel;

    float3 envBroad      = min(g_envCube.SampleLevel(s1, worldRDir, max(aaMip, 2.8)).rgb, envMax * 0.75);
    float3 metallicTint  = lerp(float3(1.0, 1.0, 1.0), saturate(albedo * 2.6 + 0.16), 0.72);
    float  broadWeight   = saturate(envStrength * 0.55) * (0.20 + 0.80 * f5) * occFactor * saturate(bakedAO * 1.1) * edgeAtten;
    float3 basecoatSheen = envBroad * metallicTint * broadWeight * (0.48 * pClearcoat);

    float kD = saturate(1.0 - coatFresnel * saturate(envStrength * 0.35) * 0.48);

    float3 finalColor = albedo * (directDiffPBR * kD + liveSkyAmbient * coloredAO * kD)
                      + specColor * directSpecPBR * lerp(1.0, 0.58, curvVar)
                      + flakeAdd * 1.55 * edgeAtten
                      + clearcoatLobe
                      + basecoatSheen
                      + emissive * emMask;

    return float4(max(finalColor, 0.0), 1.0);
}
