// OpenETS2Lighting V20.3 Native Engine Override for ETS2 1.62
// Target: eut2.retroreflective Deferred Compose (1d656a5d-12cc4e6d-7888e01c-5aef19fe | 3768ede7...sm5x.fso)
// Authentic Prism3D Retroreflective Highway Sign & Bollard Shader:
//   1. Preserves 100% of native nighttime & daytime headlight retroreflection (cb0[1]/cb0[2] -> scalar vanRetro)
//      at ALL hours (ZERO dayFactor gating, ZERO leafMask green-crushing -> green/blue/yellow highway signs stay vivid!)
//   2. Harmonizes daytime sun/ambient balance with Stage-2 while leaving sign hues 100% accurate and crisp!
//   3. Preserves live cb0[0] world camera position capture for V20.0+ P0 Earth-locked world coordinates!

cbuffer CB0 : register(b0) {
    float4 cb0[15];
};

cbuffer OLStage2 : register(b13) {
    float4 ol_p0; // x=sunKeyBoost, y=ambientFill, z=skyIBLStrength, w=albedoDepth
    float4 ol_p1;
    float4 ol_p2;
    float4 ol_p3;
    float4 ol_p4; // w=splitPos
};

Texture2D<float4> g_lightDiff  : register(t10);
Texture2D<float4> g_lightSpec  : register(t11);
Texture2D<float4> g_specGloss  : register(t13);
Texture2D<float4> g_albedoAO   : register(t14);
Texture2D<uint4>  g_packedMeta : register(t15);

// Exact Input Signature matching ps_1d656a5d.asm (v0..v3)
struct PSIn {
    float4 svPos      : SV_Position;
    float4 worldPosW  : TEXCOORD0;
    float3 worldNorm  : TEXCOORD1;
    float3 projScreen : TEXCOORD6;
};

float Luma(float3 c) {
    return dot(c, float3(0.212646, 0.715332, 0.072205));
}

float4 main(PSIn i) : SV_Target {
    bool  hasOL     = (ol_p0.x > 0.01);
    float pSunKey   = hasOL ? ol_p0.x : 2.15;
    float pAmbFill  = hasOL ? ol_p0.y : 0.66;
    float pSplitPos = hasOL ? ol_p4.w : 0.00;

    // Exact Prism3D retroreflection geometry (matching 3768ede7.sm5x.fso lines 28..45 bit-for-bit!)
    float3 toCam   = cb0[0].xyz - i.worldPosW.xyz;
    float3 viewDir = normalize(toCam + 1e-6);
    float  backDot = saturate(dot(-viewDir, cb0[1].xyz));
    float  vanLobe = exp2(log2(max(backDot, 1e-6)) * 64.0) * backDot;
    float  vanMask = max(dot(viewDir, i.worldNorm) * 2.0 - 1.0, 0.0);
    float3 retroRGB = (vanLobe * vanMask * i.worldPosW.w * 0.002501) * cb0[2].xyz;
    float  vanRetro = Luma(retroRGB);

    float2 screenUV = (i.projScreen.yz / max(abs(i.projScreen.x), 1e-6)) * (i.projScreen.x >= 0.0 ? 1.0 : -1.0) * cb0[12].xy;
    int2   px       = int2(((1.0 / cb0[13].zw) * cb0[13].xy) * screenUV);

    float3 directDiff = g_lightDiff.Load(int3(px, 0)).rgb;
    float4 albedoAO   = g_albedoAO.Load(int3(px, 0));
    float3 rawAlbedo  = albedoAO.rgb;
    float  bakedAO    = saturate(albedoAO.w);
    float3 directSpec = g_lightSpec.Load(int3(px, 0)).rgb;
    float3 specColor  = g_specGloss.Load(int3(px, 0)).rgb;
    uint4  packed     = g_packedMeta.Load(int3(px, 0));

    // Exact RGBE emissive unpack
    uint  hiBits = (packed.y & 0x1Fu) << 16;
    uint  flagHi = (packed.z & 0x03u) << 3;
    uint  rgbe   = packed.x | hiBits;
    uint  flags  = flagHi + ((packed.w >> 13) & 0x07u);
    float emMask = ((flags & 4u) != 0u) ? 0.0 : 1.0;

    int   expVal = int((rgbe >> 16) & 0xFFu) - 15;
    float expMul = exp2((float)expVal);
    float3 emissive;
    emissive.r = float(rgbe & 0x1Fu) * expMul * 0.032258064;
    emissive.g = float((rgbe >> 5) & 0x3Fu) * expMul * 0.015873016;
    emissive.b = float((rgbe >> 11) & 0x1Fu) * expMul * 0.032258064;

    // Live Split-Screen Left Side = 100% Exact Vanilla ETS2 Retroreflective Sign (skip <=1024x1024 mirrors!)
    float normX = screenUV.x / max(cb0[13].z, 1e-5);
    if (pSplitPos > 0.01 && (cb0[13].x > 1024.0 || cb0[13].y > 1024.0) && normX < pSplitPos) {
        float3 vanLit = rawAlbedo * (directDiff + vanRetro.xxx + cb0[14].xyz * bakedAO) + directSpec * specColor + emissive * emMask;
        return float4(max(vanLit, 0.0), 1.0);
    }

    float3 vanillaAmb = cb0[14].xyz;
    float  ambLum     = Luma(vanillaAmb);
    float  dayFactor  = smoothstep(0.055, 0.220, ambLum);

    // Harmonize daytime sunlight & ambient with Stage-2 while preserving 100% authentic sign hues & nighttime retroreflection!
    float3 sunKeyTint    = lerp(float3(1.0, 1.0, 1.0), float3(1.01, 1.005, 0.985), dayFactor);
    float3 directDiffPBR = directDiff * lerp(1.0, lerp(1.0, pSunKey, 0.65), dayFactor) * sunKeyTint;
    float  ambScale      = lerp(1.0, max(pAmbFill, 0.68), dayFactor);

    // Subtle real-world 3M retroreflective bead enhancement at night (preserves exact vanRetro + clean crisp legibility!)
    float  nightRetroBoost = lerp(1.08, 1.0, dayFactor);
    float3 lit = rawAlbedo * (directDiffPBR + (vanRetro * nightRetroBoost).xxx + vanillaAmb * (bakedAO * ambScale))
               + directSpec * specColor
               + emissive * emMask;

    return float4(max(lit, 0.0), 1.0);
}
