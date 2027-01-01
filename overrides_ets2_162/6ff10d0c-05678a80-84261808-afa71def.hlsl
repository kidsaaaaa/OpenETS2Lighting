// OpenETS2Lighting V20.2 P2 Native G-Buffer (defattr) Override for ETS2 1.62
// Target: eut2.truckpaint (6ff10d0c-05678a80-84261808-afa71def | 76c69fc7...sm5x.fso)
// Upgrades Player Truck Paint directly in the G-Buffer Write Stage (MRT x4):
//   1. Curvature-Aware Geometric Specular AA (ddx/ddy normal variance -> dynamic envCube mip + edge spike damping + o1.w edge AA!)
//      Eliminates 1px jagged specular staircases along cab corners, A-pillars, window frames & wheel arches!
//   2. True Dual-Lobe Automotive Clearcoat + Tinted Basecoat Sheen + Energy-Conserving kD (deep, rich, photorealistic paint!)
//   3. Exact bit-compatible ETS2 1.62 RGBE565+Exp5 & packedMeta encoding (p2TruckCoatQuality=0 -> 100% vanilla match!)

cbuffer CB0 : register(b0) {
    float4 cb0[12];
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

cbuffer OLObjMV : register(b11) {
    float4 ol_objInfo; // V23.0 x=objId (1..255, 0=static/untracked), yzw=reserved
};

SamplerState s0 : register(s0);
SamplerState s1 : register(s1);

Texture2D<float4>   t6 : register(t6); // Base diffuse + gloss mask (alpha)
TextureCube<float4> t7 : register(t7); // Live dynamic vehicle environment cubemap

struct PSIn {
    float4 color0 : COLOR0;
    float4 svPos  : SV_Position;
    float3 normV  : TEXCOORD0;
    float3 viewP  : TEXCOORD1;
    float2 uv0    : TEXCOORD2;
};

struct PSOut {
    float4 o0 : SV_Target0; // View normal + viewZ
    float4 o1 : SV_Target1; // Specular color + shininess
    float4 o2 : SV_Target2; // Albedo + bakedAO
    uint4  o3 : SV_Target3; // RGBE env reflection + wetness + flags
    float2 o4 : SV_Target4; // V23.0 Per-Object 3D MV tag: (objId, svPos.z)
};

void PackRGBE(float3 rgb, out uint outX, out uint outY) {
    rgb = max(rgb, 0.0);
    float maxC = max(rgb.r, max(rgb.g, rgb.b));
    if (maxC <= 1e-7) {
        outX = 0u;
        outY = 0u;
        return;
    }
    int e = clamp((int)floor(log2(maxC) + 16.0), 0, 31);
    float invScale = exp2((float)(15 - e));
    float3 s = rgb * invScale;
    uint r5 = (uint)clamp((int)(s.r * 31.0 + 0.5), 0, 31);
    uint g6 = (uint)clamp((int)(s.g * 63.0 + 0.5), 0, 63);
    uint b5 = (uint)clamp((int)(s.b * 31.0 + 0.5), 0, 31);
    outX = ((b5 << 11) | (g6 << 5) | r5) & 0xFFFFu;
    outY = (uint)e;
}

PSOut main(PSIn i) {
    PSOut o;

    float3 N = normalize(i.normV);
    // Unconditional top-of-main angular-rate curvature variance for Geometric Specular AA (ZERO X4121 warnings!)
    // Zero impact on flat hoods (<0.01 rad/px), smoothly anti-aliases real 4..12px truck cab corners & A-pillars!
    float3 dNdx    = ddx(N);
    float3 dNdy    = ddy(N);
    float  curvVar = saturate(sqrt(max(dot(dNdx, dNdx) + dot(dNdy, dNdy), 0.0)) * 2.8 - 0.03);

    float p2Coat = (ol_p0.x > 0.01) ? saturate(ol_p6.z * 0.85) : 0.0;
    float coatGain = (ol_p0.x > 0.01) ? clamp(ol_p6.z, 0.0, 2.0) : 0.0;

    float4 baseTex = t6.Sample(s0, i.uv0);
    float  specW   = saturate(baseTex.w * cb0[3].z + cb0[3].w);
    float3 vcol2   = i.color0.xyz * 2.0;

    float3 specRGB = (specW * cb0[2].xyz) * vcol2;
    float  baseShin = cb0[2].w;
    float3 baseAlb = (baseTex.xyz * cb0[1].xyz * cb0[0].xyz) * vcol2;
    float  envMask = baseTex.w * cb0[11].x;

    // Exact Prism3D view-space reflection vector & horizon boost
    float3 viewR  = i.viewP - 2.0 * dot(N, i.viewP) * N;
    float  vpLen2 = dot(i.viewP, i.viewP);
    float  invLen = rsqrt(max(vpLen2, 1e-8));
    float  yBoost = saturate(vpLen2 * 0.000011 - 0.000011) * 20.0 + 1.0;
    float3 viewRUnit = viewR * invLen;

    float NdotR = saturate(dot(N, viewRUnit));
    float f1    = 1.0 - NdotR;
    float f5    = (f1 * f1) * (f1 * f1) * f1;
    float vanFres = saturate(lerp(cb0[10].z, 1.0, f5));

    float3 worldR;
    worldR.x = dot(cb0[5].xyz, viewR);
    worldR.y = dot(cb0[6].xyz, viewR) * yBoost;
    worldR.z = dot(cb0[7].xyz, viewR);

    // Sample envCube: vanilla raw vs V20.2 P2 Curvature-AA Dual-Lobe Automotive Clearcoat
    float3 envVanilla = t7.Sample(s1, worldR).rgb;
    float  aaMip      = lerp(0.15, 3.60, curvVar);
    float3 envSharpAA = t7.SampleLevel(s1, worldR, aaMip).rgb;
    float3 envBroadAA = t7.SampleLevel(s1, worldR, max(aaMip, 2.60)).rgb;

    float  edgeAtten  = lerp(1.0, 0.42, curvVar);
    float  coatF0     = max(cb0[10].z, 0.046);
    float  coatFres   = saturate(lerp(coatF0, 1.0, f5)) * edgeAtten;

    // Dual-lobe automotive paint: colorless sharp clearcoat + rich paint-tinted broad metallic sheen
    float3 paintTint  = lerp(float3(1.0, 1.0, 1.0), saturate(baseAlb * 2.5 + 0.14), 0.72);
    float3 clearLobe  = envSharpAA * coatFres * (1.0 + 0.28 * coatGain);
    float3 baseSheen  = envBroadAA * paintTint * (0.12 + 0.46 * f5) * edgeAtten * (0.34 * coatGain);
    float3 p2EnvRGB   = (clearLobe + baseSheen) * envMask * vcol2;
    float3 vanEnvRGB  = envVanilla * (vanFres * envMask) * vcol2;

    float3 finalEnv   = lerp(vanEnvRGB, p2EnvRGB, p2Coat);

    // Energy-conserving kD: slightly deepens basecoat at strong grazing clearcoat angles (kills chalky plastic edges!)
    float kD = lerp(1.0, saturate(1.0 - coatFres * saturate(envMask * 0.65) * 0.36), p2Coat);
    float3 finalAlb = baseAlb * kD;

    // Curvature Specular AA on G-Buffer Phong lobe (o1): eliminates blazing 1px sun-specular staircasing on cab corners!
    float finalShin = lerp(baseShin, min(baseShin, 24.0), curvVar * 0.78 * p2Coat);
    float3 finalSpec = specRGB * lerp(1.0, 0.56, curvVar * 0.72 * p2Coat);

    o.o0 = float4(N, i.viewP.z);
    o.o1 = float4(finalSpec, finalShin);
    o.o2 = float4(finalAlb, cb0[1].w);

    uint rx = 0u, ry = 0u;
    PackRGBE(finalEnv, rx, ry);
    uint wetPacked = (uint)min(cb0[3].x * 4096.0, 16383.0);
    uint flagBit   = ((uint)cb0[4].x) & 1u;
    o.o3 = uint4(rx, ry, wetPacked << 2, 0x00009f80u | (flagBit << 13));
    o.o4 = float2(ol_objInfo.x, i.svPos.z);
    return o;
}
