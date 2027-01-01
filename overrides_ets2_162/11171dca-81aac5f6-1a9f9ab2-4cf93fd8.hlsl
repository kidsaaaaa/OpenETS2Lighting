// OpenETS2Lighting V20.2 P2 Native G-Buffer (defattr) Override for ETS2 1.62
// Target: eut2.leaves.recolored (11171dca-81aac5f6-1a9f9ab2-4cf93fd8 | 4bde3341...sm5x.fso)
// Preserves Prism3D's exact Oklab seasonal leaf recoloring while adding V20.2 3D canopy volumetric normals,
// inner-crown core AO, boosted native backlit translucency & Toksvig Specular AA!

cbuffer CB0 : register(b0) {
    float4 cb0[17];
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

Texture2D<float4> t0 : register(t0);
Texture2D<float4> t6 : register(t6);

struct PSIn {
    float4 color0 : COLOR0;
    float4 svPos  : SV_Position;
    float4 uvFade : TEXCOORD0;
    float4 clipP  : TEXCOORD1;
    float3 normV  : TEXCOORD2;
    float3 viewP  : TEXCOORD3;
    float2 folAux : TEXCOORD4;
};

struct PSOut {
    float4 o0 : SV_Target0;
    float4 o1 : SV_Target1;
    float4 o2 : SV_Target2;
    uint4  o3 : SV_Target3;
};

float3 LinearToOklab(float3 c) {
    float l = pow(max(dot(float3(0.412221, 0.536333, 0.051446), c), 1e-8), 0.333333);
    float m = pow(max(dot(float3(0.211903, 0.680700, 0.107397), c), 1e-8), 0.333333);
    float s = pow(max(dot(float3(0.088302, 0.281719, 0.629979), c), 1e-8), 0.333333);
    float3 lms = float3(l, m, s);
    return float3(
        dot(float3(0.210454,  0.793618, -0.004072), lms),
        dot(float3(1.977998, -2.428592,  0.450594), lms),
        dot(float3(0.025904,  0.782772, -0.808676), lms)
    );
}

float3 OklabToLinear(float3 lab) {
    float l = dot(float3(1.0,  0.396338,  0.215804), lab);
    float m = dot(float3(1.0, -0.105561, -0.063854), lab);
    float s = dot(float3(1.0, -0.089484, -1.291486), lab);
    float3 lms = float3(l * l * l, m * m * m, s * s * s);
    return saturate(float3(
        dot(float3( 4.076742, -3.307712,  0.230970), lms),
        dot(float3(-1.268438,  2.609757, -0.341319), lms),
        dot(float3(-0.004196, -0.703419,  1.707615), lms)
    ));
}

PSOut main(PSIn i) {
    PSOut o;

    float3 rawN     = normalize(i.normV + 1e-6);
    float3 dNdx     = ddx(rawN);
    float3 dNdy     = ddy(rawN);
    float  leafNVar = saturate((dot(dNdx, dNdx) + dot(dNdy, dNdy)) * 2.6);

    float4 baseTex  = t6.Sample(s0, i.uvFade.xy);
    float4 folTex   = t0.Sample(s1, i.uvFade.xy);
    float  rawTrans = folTex.z;
    float  rawAOH   = folTex.x;
    float  rawSpec  = folTex.y;
    bool   hasCanAO = (rawAOH != 0.0);

    // Exact Prism3D Oklab 2-segment piecewise seasonal recoloring (lines 45..99 of 4bde3341)
    float3 lab   = LinearToOklab(max(baseTex.rgb, 0.0));
    float3 segA  = cb0[11].xyz - cb0[10].yzw;
    float3 segB  = cb0[12].xyz - cb0[11].xyz;
    float3 relA  = lab - cb0[10].yzw;
    float3 relB  = lab - cb0[11].xyz;
    float  tA    = saturate(dot(relA, segA) / max(dot(segA, segA), 1e-8));
    float  tB    = saturate(dot(relB, segB) / max(dot(segB, segB), 1e-8));
    float  dA    = length(relA - tA * segA);
    float  dB    = length(relB - tB * segB);
    float  invR  = max(cb0[16].x, 1e-5);
    float  wA    = 1.0 - saturate(dA / invR);
    float  wB    = 1.0 - saturate(dB / invR);
    float  mGate = (cb0[16].y != 0.0) ? 1.0 : saturate(rawAOH * 255.0);
    wA *= mGate;
    wB *= mGate;

    float4 palA  = lerp(cb0[13], cb0[14], tA);
    float4 palB  = lerp(cb0[14], cb0[15], tB);
    float  wOrig = 1.0 - max(wA, wB);
    float4 labOut = (float4(lab, 1.0) * wOrig + palA * wA + palB * wB) / max(wA + wB + wOrig, 1e-6);

    float  effAlpha = min(baseTex.w, labOut.w);
    float  dithOff  = (cb0[4].x - 1.0) * 5.588238;
    float3 ndcP     = i.clipP.xyz / i.clipP.w;
    float2 dUV      = ndcP.xy * cb0[4].yz + dithOff;
    float  ignVal   = frac(52.982918 * frac(dot(dUV, float2(0.067111, 0.005837))));
    float  gIn      = (ndcP.z >= ignVal) ? 1.0 : 0.0;
    float  gOut     = (ignVal >= ndcP.z) ? 1.0 : 0.0;
    float  aTest    = saturate((effAlpha - gOut * i.uvFade.z) - gIn * i.uvFade.w);
    if (aTest < 0.049988) discard;

    bool   hasOL    = (ol_p0.x > 0.01);
    float  folVol   = hasOL ? clamp(ol_p7.x, 0.0, 2.0) : 0.0;
    float  folW     = saturate(folVol * 0.85);

    float3 macroVec = lerp(cb0[9].xyz, -cb0[6].xyz, i.folAux.y);
    float3 macroN   = normalize(macroVec + 1e-6);
    float  distFade = saturate(i.viewP.z * (-0.002501) - 0.125) - 1.0;
    float  vanBlend = hasCanAO ? (cb0[9].w * 0.75) : 0.0;
    float  cardKeep = (1.0 + vanBlend * distFade) * lerp(1.0, hasCanAO ? 0.58 : 0.72, folW);
    float3 blendedN = macroN + (rawN - macroN) * cardKeep;
    float  bnLen2   = dot(blendedN, blendedN);
    float3 finalN   = (bnLen2 > 1e-4) ? (blendedN * rsqrt(bnLen2)) : rawN;

    float  finalViewZ = i.viewP.z + 2.0 * rawTrans * i.normV.z;

    float  dist     = abs(i.viewP.z);
    float  distCalm = 1.0 - smoothstep(38.0, 125.0, dist);
    float  specAA   = lerp(1.0, lerp(0.85, 0.32, leafNVar) * lerp(0.55, 1.0, distCalm), folW);
    float3 specRGB  = (rawSpec * cb0[1].xyz) * specAA;
    float  shin     = lerp(cb0[1].w, min(cb0[1].w, 14.0), leafNVar * 0.75 * folW);

    float3 recoloredLin = OklabToLinear(labOut.xyz);
    float3 vcol2    = i.color0.xyz * 2.0;
    float3 albedo   = (recoloredLin * cb0[0].xyz) * vcol2;
    float  vanAO    = hasCanAO ? (rawAOH * 2.0) : cb0[0].w;
    float  volAO    = hasCanAO ? pow(saturate(vanAO), 1.0 + 0.32 * folW) : vanAO;
    float  finalAO  = lerp(vanAO, volAO, folW);
    float  effTrans = saturate(lerp(rawTrans, rawTrans * (1.0 + 0.42 * folW), folW));

    o.o0 = float4(finalN, finalViewZ);
    o.o1 = float4(specRGB, shin);
    o.o2 = float4(albedo, finalAO);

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
