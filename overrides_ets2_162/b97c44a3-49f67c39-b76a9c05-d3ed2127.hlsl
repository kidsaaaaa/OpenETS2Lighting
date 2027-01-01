// OpenETS2Lighting V21.0 P2.5 Road Decal (decalpost) Override for ETS2 1.62
// Target: eut2.dif.spec.weight.a.decal* (b97c44a3-49f67c39-b76a9c05-d3ed2127 | 128 rfx)
// Harmonizes asphalt patches, tire tracks, cracks & painted road markings with Stage-2 ambient and rain wetness:
//   - Dark porous patches darken naturally in rain (~0.56x) to blend seamlessly with wet tarmac
//   - Bright thermoplastic crosswalk/lane markings retain high visibility (~0.88x) with crisp wet specular sheen

cbuffer CB0 : register(b0) {
    float4 cb0[7];
};

cbuffer OLStage2 : register(b13) {
    float4 ol_p0; // x=sunKeyBoost, y=ambientFill, z=skyIBLStrength, w=albedoDepth
    float4 ol_p1; // x=contactAO, y=specIBL, z=clearcoat, w=wetRoadDarken
    float4 ol_p2;
    float4 ol_p3;
    float4 ol_p4;
    float4 ol_p5;
    float4 ol_p6; // x=hasWorldCamPos, y=liveRainLevel, z=p2TruckCoatQuality, w=p2RoadMicroNormal
    float4 ol_p7; // x=p2FoliageVolume, y=elapsedSec, z=hasRoadWorldMatrix, w=p2WaterGlassQuality
};

SamplerState s0 : register(s0);
Texture2D<float4> t6  : register(t6);  // Decal diffuse + alpha
Texture2D<float4> t10 : register(t10); // Deferred light diffuse buffer
Texture2D<float4> t11 : register(t11); // Deferred light specular buffer

struct PSIn {
    float4 color0 : COLOR0;
    float4 svPos  : SV_Position;
    float3 tc0    : TEXCOORD0;
    float3 tc1    : TEXCOORD1;
    float2 uv0    : TEXCOORD2;
    float3 projS  : TEXCOORD6;
};

float Luma(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

float4 main(PSIn i) : SV_Target0 {
    float4 baseTex = t6.Sample(s0, i.uv0);
    float  alpha   = baseTex.w * i.color0.w;
    if (alpha < 0.049988) discard;

    // Exact b97c44a3.asm screen-buffer coordinate reconstruction (lines 40..48)
    float2 scrUV = (i.projS.yz / max(abs(i.projS.x), 1e-6)) * (i.projS.x >= 0.0 ? 1.0 : -1.0) * cb0[4].xy;
    float2 pxF   = ((1.0 / cb0[5].zw) * cb0[5].xy) * scrUV;
    int3   px    = int3((int2)pxF, 0);

    float3 lightDiff = t10.Load(px).rgb;
    float3 lightSpec = t11.Load(px).rgb;

    bool  hasOL  = (ol_p0.x > 0.01);
    float decalW = hasOL ? saturate(ol_p7.w) : 0.0;
    float rain   = hasOL ? saturate(ol_p6.y) : 0.0;

    // V22.5 Stage-2 daytime sunKeyBoost + ambient harmony so crosswalks & patches match adjacent Stage-2 road brightness!
    float  ambLum    = Luma(cb0[6].xyz);
    float  dayFactor = smoothstep(0.055, 0.220, ambLum);
    float  sunBoost  = lerp(1.0, lerp(1.0, clamp(ol_p0.x, 0.70, 3.0), 0.72), dayFactor * decalW);
    float  ambScale  = lerp(1.0, clamp(ol_p0.y, 0.45, 1.25), decalW * 0.65);
    float3 totalDiff = cb0[6].xyz * (cb0[0].w * ambScale) + lightDiff * sunBoost;

    float3 vcol2   = i.color0.xyz * 2.0;
    float3 albedo  = (baseTex.xyz * cb0[0].xyz) * vcol2;
    float3 specMat = (baseTex.w * cb0[1].xyz) * vcol2;

    // Material-aware rain cohesion: porous asphalt patches darken strongly, painted markings stay crisp
    float  dLum       = Luma(albedo);
    float  paintMask  = smoothstep(0.18, 0.42, dLum);
    float  rainDarken = lerp(0.56, 0.88, paintMask);
    float  wetAmt     = rain * decalW * saturate(ol_p1.w * 0.75 + 0.25);
    albedo  *= lerp(1.0, rainDarken, wetAmt);
    specMat *= lerp(1.0, lerp(1.25, 1.48, paintMask), wetAmt);

    float3 outRGB = totalDiff * albedo + lightSpec * specMat;
    return float4(outRGB, alpha);
}
