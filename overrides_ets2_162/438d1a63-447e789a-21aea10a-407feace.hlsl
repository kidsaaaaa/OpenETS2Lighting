// OpenETS2Lighting V20.2 P2 Native G-Buffer (defattr) Override for ETS2 1.62
// Target: eut2.leaves.tsnmapcalc (438d1a63-447e789a-21aea10a-407feace | b0138349...sm5x.fso)
// Upgrades normal-mapped ETS2 foliage with 3D spherical canopy normal softening, deepened crown AO,
// boosted native backlit translucency (o3.w) & unconditional Toksvig Specular AA (ZERO X4121)!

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
SamplerState s2 : register(s2);

Texture2D<float4> t0  : register(t0);  // Foliage mask: x=ao/2, y=spec, z=translucency, w=canopyBlend
Texture2D<float4> t6  : register(t6);  // Leaf diffuse + alpha cutout
Texture2D<float4> t14 : register(t14); // Leaf tangent-space normal map

struct PSIn {
    float4 color0 : COLOR0;
    float4 svPos  : SV_Position;
    float4 uvFade : TEXCOORD0; // v2: xy=UV, z=fadeOut, w=fadeIn
    float4 clipP  : TEXCOORD1; // v3: clip coords for LOD dither
    float3 tc2    : TEXCOORD2; // v4: unused
    float3 normV  : TEXCOORD3; // v5: card view normal
    float3 viewP  : TEXCOORD4; // v6: view position
    float3 tc5    : TEXCOORD5; // v7: unused
    float2 folAux : TEXCOORD6; // v8: x=thickness/signed aux
};

struct PSOut {
    float4 o0 : SV_Target0;
    float4 o1 : SV_Target1;
    float4 o2 : SV_Target2;
    uint4  o3 : SV_Target3;
};

PSOut main(PSIn i) {
    PSOut o;

    // ALL screen derivatives computed unconditionally BEFORE discard (ZERO X4121 & valid 2x2 quad edges!)
    float3 dp1      = ddx(i.viewP);
    float3 dp2      = ddy(i.viewP);
    float  uv1y     = 1.0 - i.uvFade.y;
    float  du1x     = ddx(i.uvFade.x);
    float  du2x     = ddy(i.uvFade.x);
    float  du1y     = ddx(uv1y);
    float  du2y     = ddy(uv1y);
    float3 rawN     = normalize(i.normV + 1e-6);
    float3 dNdx     = ddx(rawN);
    float3 dNdy     = ddy(rawN);
    float  leafNVar = saturate((dot(dNdx, dNdx) + dot(dNdy, dNdy)) * 2.6);

    float4 baseTex  = t6.Sample(s0, i.uvFade.xy);
    float2 nmXY     = t14.Sample(s1, i.uvFade.xy).xy * 2.007812 - 1.007812;
    float4 folTex   = t0.Sample(s2, i.uvFade.xy);

    // Exact Prism3D stochastic LOD cross-fade & alpha cutout discard
    float  dithOff  = (cb0[4].x - 1.0) * 5.588238;
    float3 ndcP     = i.clipP.xyz / i.clipP.w;
    float2 dUV      = ndcP.xy * cb0[4].yz + dithOff;
    float  ignVal   = frac(52.982918 * frac(dot(dUV, float2(0.067111, 0.005837))));
    float  gIn      = (ndcP.z >= ignVal) ? 1.0 : 0.0;
    float  gOut     = (ignVal >= ndcP.z) ? 1.0 : 0.0;
    float  aTest    = saturate((baseTex.w - gOut * i.uvFade.z) - gIn * i.uvFade.w);
    if (aTest < 0.049988) discard;

    float  rawTrans = folTex.z;
    float  rawAOH   = folTex.x;
    float  rawSpec  = folTex.y;
    float  canopyW  = folTex.w;
    bool   hasCanW  = (canopyW != 0.0);

    bool   hasOL    = (ol_p0.x > 0.01);
    float  folVol   = hasOL ? clamp(ol_p7.x, 0.0, 2.0) : 0.0;
    float  folW     = saturate(folVol * 0.85);

    // Canopy normal blend + derivative cotangent frame (exact match to b0138349 lines 67..125)
    float  effCanW  = lerp(canopyW, saturate(canopyW + 0.24 * folW), hasCanW ? folW : 0.0);
    float3 canBlend = lerp(rawN, cb0[9].xyz, effCanW);
    float3 Ncan     = (dot(canBlend, canBlend) > 1e-4) ? normalize(canBlend) : rawN;

    float3 dp2perp  = cross(dp2, Ncan);
    float3 dp1perp  = cross(Ncan, dp1);
    float3 T        = dp2perp * du1x + dp1perp * du2x;
    float3 B        = dp2perp * du1y + dp1perp * du2y;
    T = (dot(T, T) > 1e-10) ? normalize(T) : float3(1.0, 0.0, 0.0);
    B = (dot(B, B) > 1e-10) ? normalize(B) : float3(0.0, 1.0, 0.0);

    float  nmZ      = sqrt(max(1.0 - dot(nmXY, nmXY), 0.0));
    float  nmAO     = min(nmZ * 0.399902 + 0.600098, 1.0);
    float3 Nmap     = T * nmXY.x + B * nmXY.y + Ncan * nmZ;

    float3 faceN    = cross(dp1, dp2);
    faceN = (dot(faceN, faceN) > 1e-12) ? normalize(faceN) : Ncan;
    float  nmBlend  = saturate(dot(Ncan, faceN) * 3.0);
    float  specFace = saturate(dot(rawN, faceN));
    float3 fBlend   = lerp(Ncan, Nmap, nmBlend * lerp(1.0, 0.78, folW));
    float3 finalN   = (dot(fBlend, fBlend) > 1e-4) ? normalize(fBlend) : Ncan;

    float  finalViewZ = i.viewP.z + 2.0 * rawTrans * i.normV.z;

    float  dist     = abs(i.viewP.z);
    float  distCalm = 1.0 - smoothstep(38.0, 125.0, dist);
    float  specAA   = lerp(1.0, lerp(0.85, 0.32, leafNVar) * lerp(0.55, 1.0, distCalm), folW);
    float3 specRGB  = ((rawSpec * cb0[1].xyz) * specFace) * specAA;
    float  shin     = lerp(cb0[1].w, min(cb0[1].w, 14.0), leafNVar * 0.75 * folW);

    float3 vcol2    = i.color0.xyz * 2.0;
    float3 albedo   = ((baseTex.xyz * cb0[0].xyz) * vcol2) * nmAO;
    float  vanAO    = rawAOH * 2.0;
    float  finalAO  = lerp(vanAO, pow(saturate(vanAO), 1.0 + 0.10 * folW), folW);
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
    uint  mid6     = hasCanW ? (mag6 << 7) : 8064u;
    uint  trans7   = (uint)(effTrans * 127.0);
    uint  wetPack  = (uint)min(cb0[2].x * 4096.0, 16383.0);

    o.o3 = uint4(0u, 0u, (wetPack << 2) | midFlag1, top3 + mid6 + trans7);
    return o;
}
