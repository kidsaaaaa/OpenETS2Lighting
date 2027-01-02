// OpenETS2Lighting V20.2 P2 Native G-Buffer (defattr) Override for ETS2 1.62
// Target: eut2.leaves (a9d39be8-36e81145-ea37a2fc-9e5a8bad | f24259db...sm5x.fso)
// Upgrades REAL ETS2 foliage canopies directly in the G-Buffer Write Stage:
//   1. 3D Volumetric Canopy Normal Softening -> pulls colliding 2D X-card normals toward spherical macro-crown normal!
//   2. Deepens inner canopy core AO (o2.w) & boosts native backlit translucency (o3.w bits 0..6) for lush sunlit crowns!
//   3. Hardware-Derivative Toksvig Leaf Specular AA (o1) -> kills distant tree-crown firefly shimmer at the G-Buffer source!
//   4. Preserves exact Prism3D stochastic LOD cross-fade discard & bit-exact o3.zw foliage packing!

cbuffer CB0 : register(b0) {
    float4 cb0[10];
};

cbuffer OLStage2 : register(b13) {
    float4 ol_p0;
    float4 ol_p1;
    float4 ol_p2;
    float4 ol_p3;
    float4 ol_p4;
    float4 ol_p5;
    float4 ol_p6; // x=hasWorldCamPos, y=liveRainLevel, z=p2TruckCoatQuality, w=p2RoadMicroNormal
    float4 ol_p7; // x=p2FoliageVolume
};

SamplerState s0 : register(s0);
SamplerState s1 : register(s1);

Texture2D<float4> t0 : register(t0); // Foliage mask: x=canopyAO/2, y=specMask, z=translucency
Texture2D<float4> t6 : register(t6); // Leaf diffuse + alpha cutout

struct PSIn {
    float4 color0 : COLOR0;
    float4 svPos  : SV_Position;
    float4 uvFade : TEXCOORD0; // xy=UV, z=fadeOut, w=fadeIn
    float4 clipP  : TEXCOORD1; // xyzw=clip/dither coords (clipP.xyz / clipP.w)
    float3 normV  : TEXCOORD2; // v4: card view normal
    float3 viewP  : TEXCOORD3; // v5: viewZ in .z
    float2 folAux : TEXCOORD4; // v6: x=thickness/signed aux, y=canopy macro blend
};

struct PSOut {
    float4 o0 : SV_Target0;
    float4 o1 : SV_Target1;
    float4 o2 : SV_Target2;
    uint4  o3 : SV_Target3;
};

PSOut main(PSIn i) {
    PSOut o;

    // Unconditional top-of-main normal derivatives BEFORE discard (ZERO X4121 warnings!)
    float3 rawN     = normalize(i.normV + 1e-6);
    float3 dNdx     = ddx(rawN);
    float3 dNdy     = ddy(rawN);
    float  leafNVar = saturate((dot(dNdx, dNdx) + dot(dNdy, dNdy)) * 2.6);

    // Exact Prism3D stochastic LOD cross-fade & alpha cutout discard (lines 45..61 of f24259db)
    float  dithOff  = (cb0[4].x - 1.0) * 5.588238;
    float3 ndcP     = i.clipP.xyz / i.clipP.w;
    float2 dUV      = ndcP.xy * cb0[4].yz + dithOff;
    float  ignVal   = frac(52.982918 * frac(dot(dUV, float2(0.067111, 0.005837))));
    float  gIn      = (ndcP.z >= ignVal) ? 1.0 : 0.0;
    float  gOut     = (ignVal >= ndcP.z) ? 1.0 : 0.0;

    float4 baseTex  = t6.Sample(s0, i.uvFade.xy);
    float  aTest    = saturate((baseTex.w - gOut * i.uvFade.z) - gIn * i.uvFade.w);
    if (aTest < 0.049988) discard;

    // Sample foliage attribute texture t0 (exact swizzle t0.zxy -> x=trans, y=aoHalf, z=spec)
    float4 folTex   = t0.Sample(s1, i.uvFade.xy);
    float  rawTrans = folTex.z;
    float  rawAOH   = folTex.x;
    float  rawSpec  = folTex.y;
    bool   hasCanAO = (rawAOH != 0.0);

    bool   hasOL    = (ol_p0.x > 0.01);
    float  folVol   = hasOL ? clamp(ol_p7.x, 0.0, 2.0) : 0.0;
    float  folW     = saturate(folVol * 0.85);

    // Exact Prism3D spherical canopy macro-normal blend + P2 3D Volumetric Crown Softening!
    float3 macroVec = lerp(cb0[9].xyz, -cb0[6].xyz, i.folAux.y);
    float3 macroN   = normalize(macroVec + 1e-6);
    float  distFade = saturate(i.viewP.z * (-0.002501) - 0.125) - 1.0;
    float  vanBlend = hasCanAO ? (cb0[9].w * 0.75) : 0.0;
    float  cardKeep = 1.0 + vanBlend * distFade;
    // Pull flat 2D card normals more smoothly toward spherical canopy normal when folVol > 0
    // V22.5 Fix: Guard against opposing-card cancellation (macroN + (rawN - macroN) * 0.5 == 0 -> NaN!)
    cardKeep *= lerp(1.0, hasCanAO ? 0.82 : 0.88, folW);
    float3 blendedN = macroN + (rawN - macroN) * cardKeep;
    float  bnLen2   = dot(blendedN, blendedN);
    float3 finalN   = (bnLen2 > 1e-4) ? (blendedN * rsqrt(bnLen2)) : rawN;

    float  finalViewZ = i.viewP.z + 2.0 * rawTrans * i.normV.z;

    // Toksvig Leaf Specular AA + distance specular calm (prevents sunlit distant leaf sparkle!)
    float  dist     = abs(i.viewP.z);
    float  distCalm = 1.0 - smoothstep(38.0, 125.0, dist);
    float  specAA   = lerp(1.0, lerp(0.85, 0.32, leafNVar) * lerp(0.55, 1.0, distCalm), folW);
    float3 specRGB  = (rawSpec * cb0[1].xyz) * specAA;
    float  shin     = lerp(cb0[1].w, min(cb0[1].w, 14.0), leafNVar * 0.75 * folW);

    // Rich botanical albedo & deepened inner-crown AO (kills flat construction-paper look!)
    float3 vcol2    = i.color0.xyz * 2.0;
    float3 albedo   = (baseTex.xyz * cb0[0].xyz) * vcol2;
    float  vanAO    = hasCanAO ? (rawAOH * 2.0) : cb0[0].w;
    float  volAO    = hasCanAO ? pow(saturate(vanAO), 1.0 + 0.10 * folW) : vanAO;
    float  finalAO  = lerp(vanAO, volAO, folW);

    // Enhanced native backlit translucency packed directly into o3.w bits [0..6] for ETS2 sun lighting pass!
    float  effTrans = saturate(lerp(rawTrans, rawTrans * (1.0 + 0.42 * folW), folW));

    o.o0 = float4(finalN, finalViewZ);
    o.o1 = float4(specRGB, shin);
    o.o2 = float4(albedo, finalAO);

    // Exact Prism3D o3.zw foliage bit-packing (lines 89..111 of f24259db)
    bool  midZ     = (ndcP.z >= 0.001) && (ndcP.z <= 0.999023);
    uint  midFlag8 = midZ ? 8u : 0u;
    uint  midFlag1 = midZ ? 1u : 0u;
    uint  signBit  = (i.folAux.x < 0.0) ? 2u : 0u;
    uint  fLow     = (signBit & ~1u) | (((uint)cb0[3].x) & 1u);
    uint  top3     = ((midFlag8 + fLow) & 7u) << 13;
    uint  mag6     = (uint)(min(abs(i.folAux.x), 1.0) * 63.0);
    uint  mid6     = hasCanAO ? (mag6 << 7) : 8064u;
    uint  trans7   = (uint)(effTrans * 127.0);
    uint  wetPack  = (uint)min(cb0[2].x * 4096.0, 16383.0);

    o.o3 = uint4(0u, 0u, (wetPack << 2) | midFlag1, top3 + mid6 + trans7);
    return o;
}
