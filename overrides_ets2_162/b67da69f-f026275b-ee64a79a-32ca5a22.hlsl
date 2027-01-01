// OpenETS2Lighting V21.0 P2.5 Native G-Buffer (defattr) Override for ETS2 1.62
// Target: eut2.dif.spec / .skinned / dif.lum.spec.lvcol / eut2.lamp (b67da69f-f026275b-ee64a79a-32ca5a22 | 507 rfx!)
// Covers 507 general ETS2 buildings, concrete walls, bridges, vehicles & lamp housings:
//   1. Subtle near-field 4-tap texture-locked micro-relief & crevice AO (< 38m) for tactile stone/concrete/brick walls
//   2. Curvature Specular AA on glossy parts (prevents 1px corner specular staircasing on buildings/lamps)
//   3. Subtle rain-aware porous darkening on rain-enabled exposed walls/structures (cb0[2].x > 0, shin <= 54)

cbuffer CB0 : register(b0) {
    float4 cb0[4];
};

cbuffer OLStage2 : register(b13) {
    float4 ol_p0;
    float4 ol_p1;
    float4 ol_p2;
    float4 ol_p3;
    float4 ol_p4;
    float4 ol_p5;
    float4 ol_p6; // x=hasWorldCamPos, y=liveRainLevel, z=p2TruckCoatQuality, w=p2RoadMicroNormal
    float4 ol_p7; // x=p2FoliageVolume, y=elapsedSec, z=hasRoadWorldMatrix, w=p2WaterGlassQuality
};

cbuffer OLObjMV : register(b11) {
    float4 ol_objInfo; // V23.0 x=objId (1..255, 0=static/untracked), yzw=reserved
};

SamplerState s0 : register(s0);
Texture2D<float4> t6 : register(t6);

struct PSIn {
    float4 color0 : COLOR0;
    float4 svPos  : SV_Position;
    float3 normV  : TEXCOORD0;
    float3 viewP  : TEXCOORD1;
    float2 uv0    : TEXCOORD2;
};

struct PSOut {
    float4 o0 : SV_Target0;
    float4 o1 : SV_Target1;
    float4 o2 : SV_Target2;
    uint4  o3 : SV_Target3;
    float2 o4 : SV_Target4; // V23.0 Per-Object 3D MV tag: (objId, svPos.z)
};

float Luma(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

PSOut main(PSIn i) {
    PSOut o;

    float3 N      = normalize(i.normV + 1e-6);
    float3 dNdx   = ddx(N);
    float3 dNdy   = ddy(N);
    float  curvVar = saturate(sqrt(max(dot(dNdx, dNdx) + dot(dNdy, dNdy), 0.0)) * 2.6 - 0.04);

    float2 dUVx  = ddx(i.uv0);
    float2 dUVy  = ddy(i.uv0);
    float2 stepX = (length(dUVx) > 1e-6) ? dUVx : float2(1.0 / 512.0, 0.0);
    float2 stepY = (length(dUVy) > 1e-6) ? dUVy : float2(0.0, 1.0 / 512.0);

    float4 baseTex = t6.Sample(s0, i.uv0);
    float  lL = Luma(t6.Sample(s0, i.uv0 - stepX).rgb);
    float  lR = Luma(t6.Sample(s0, i.uv0 + stepX).rgb);
    float  lT = Luma(t6.Sample(s0, i.uv0 - stepY).rgb);
    float  lB = Luma(t6.Sample(s0, i.uv0 + stepY).rgb);
    float  lC = Luma(baseTex.rgb);

    bool  hasOL    = (ol_p0.x > 0.01);
    float roadStr  = hasOL ? clamp(ol_p6.w, 0.0, 2.0) : 0.0;
    float coatStr  = hasOL ? saturate(ol_p6.z * 0.85) : 0.0;
    float rain     = hasOL ? saturate(ol_p6.y) : 0.0;
    float dist     = abs(i.viewP.z);
    float nearFade = 1.0 - smoothstep(10.0, 38.0, dist);

    // Subtle micro-relief ONLY on exterior rough/matte masonry & concrete (zero aliasing on glossy car/cabin parts!)
    float matteGate = (1.0 - smoothstep(28.0, 64.0, cb0[1].w)) * smoothstep(2.4, 4.2, dist);
    float3 scrR     = float3(1.0, 0.0, 0.0) - N * N.x;
    float3 scrD     = float3(0.0, -1.0, 0.0) - N * (-N.y);
    float3 tanX     = (dot(scrR, scrR) > 1e-4) ? normalize(scrR) : float3(1.0, 0.0, 0.0);
    float3 tanY     = (dot(scrD, scrD) > 1e-4) ? normalize(scrD) : float3(0.0, -1.0, 0.0);
    float  uvDamp   = 1.0 / (1.0 + max(length(dUVx), length(dUVy)) * 22.0);
    float  bumpGain = roadStr * nearFade * uvDamp * matteGate * 0.42;
    float3 microN   = normalize(N - tanX * clamp((lR - lL) * bumpGain, -0.14, 0.14)
                                  - tanY * clamp((lB - lT) * bumpGain, -0.14, 0.14));

    // Exact b67da69f.asm contract (lines 44..50: o1 = specW * cb0[1].xyz, o2 = t6*cb0[0]*(v0*2))
    float  specW   = saturate(baseTex.w * cb0[2].z + cb0[2].w);
    float3 specRGB = specW * cb0[1].xyz;
    float  shin    = cb0[1].w;
    float3 vcol2   = i.color0.xyz * 2.0;
    float3 albedo  = (baseTex.xyz * cb0[0].xyz) * vcol2;

    // Subtle rain-aware porous darkening ONLY where native material permits rain (cb0[2].x > 0)
    float matMask = saturate(cb0[2].x * 2.0) * smoothstep(2.6, 4.5, dist);
    float wetAmt  = rain * matMask * saturate(roadStr);
    albedo *= lerp(1.0, 0.78, wetAmt);
    shin    = lerp(shin, max(shin, 48.0), wetAmt * saturate(specW * 2.5));

    // Curvature Specular AA on high-shininess architectural/vehicle edges (kills sharp specular staircasing!)
    shin    = lerp(shin, min(shin, 22.0), curvVar * 0.75 * coatStr);
    specRGB *= lerp(1.0, 0.58, curvVar * 0.70 * coatStr);

    float creviceAO = saturate(1.0 + clamp((lC - 0.25 * (lL + lR + lT + lB)) * 1.4, -0.12, 0.04));
    float finalAO   = cb0[0].w * lerp(1.0, creviceAO, saturate(roadStr) * nearFade * matteGate);

    o.o0 = float4(microN, i.viewP.z);
    o.o1 = float4(specRGB, shin);
    o.o2 = float4(albedo, finalAO);

    uint wetPacked = (uint)min(cb0[2].x * 4096.0, 16383.0);
    uint flagBit   = ((uint)cb0[3].x) & 1u;
    o.o3 = uint4(0u, 0u, wetPacked << 2, 8064u | (flagBit << 13));
    o.o4 = float2(ol_objInfo.x, i.svPos.z);
    return o;
}
