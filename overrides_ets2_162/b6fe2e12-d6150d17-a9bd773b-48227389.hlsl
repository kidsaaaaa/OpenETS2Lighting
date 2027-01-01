// OpenETS2Lighting V20.2 P2 Native G-Buffer (defattr) Override for ETS2 1.62
// Target: eut2.truckpaint.flipflake (b6fe2e12-d6150d17-a9bd773b-48227389 | c796ff1d...sm5x.fso)
// Upgrades Metallic Flip-Flake Player Truck Paint directly in G-Buffer Write Stage (MRT x4):
//   1. Exact bit-matched Prism3D metallic flip-color + metallic flake normal sparkle (t2)
//   2. Curvature-Aware Geometric Specular AA on envCube (t7) + Phong lobe (o1) -> ZERO cab corner aliasing!
//   3. Dual-Lobe Automotive Lacquer Clearcoat + Flake-Modulated Metallic Basecoat Sheen + Energy-Conserving kD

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

cbuffer OLObjMV : register(b11) {
    float4 ol_objInfo; // V23.0 x=objId (1..255, 0=static/untracked), yzw=reserved
};

SamplerState s0 : register(s0);
SamplerState s1 : register(s1);
SamplerState s2 : register(s2);

Texture2D<float4>   t2 : register(t2); // Metallic flake noise texture
Texture2D<float4>   t6 : register(t6); // Base diffuse + gloss mask (alpha)
TextureCube<float4> t7 : register(t7); // Live dynamic vehicle environment cubemap

struct PSIn {
    float4 color0 : COLOR0;
    float4 svPos  : SV_Position;
    float4 normV  : TEXCOORD0; // xyz=view normal, w=flake falloff bias
    float3 viewP  : TEXCOORD1;
    float4 uv01   : TEXCOORD2; // xy=base UV, zw=flake UV
};

struct PSOut {
    float4 o0 : SV_Target0;
    float4 o1 : SV_Target1;
    float4 o2 : SV_Target2;
    uint4  o3 : SV_Target3;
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

    float3 N = normalize(i.normV.xyz);
    // Unconditional top-of-main angular-rate curvature variance for Geometric Specular AA
    float3 dNdx    = ddx(N);
    float3 dNdy    = ddy(N);
    float  curvVar = saturate(sqrt(max(dot(dNdx, dNdx) + dot(dNdy, dNdy), 0.0)) * 2.8 - 0.03);

    float p2Coat   = (ol_p0.x > 0.01) ? saturate(ol_p6.z * 0.85) : 0.0;
    float coatGain = (ol_p0.x > 0.01) ? clamp(ol_p6.z, 0.0, 2.0) : 0.0;

    // Exact Prism3D Flip-Flake metallic specular & color-shift computation (lines 48..98 of c796ff1d)
    float3 Ldir    = normalize(cb0[3].xyz - i.viewP);
    float3 Vdir    = normalize(-i.viewP);
    float3 Hdir    = normalize(Vdir + Ldir);
    float  litSide = (dot(N, Ldir) >= 0.0) ? 1.0 : 0.0;
    float  NdotV   = saturate(dot(N, Vdir));
    float  NdotH   = saturate(dot(N, Hdir));

    float  flakeAttn  = exp2(litSide * NdotH * cb0[1].z * 1.442943);
    float  flakeBlend = saturate(cb0[3].w) * (1.0 - saturate(flakeAttn + i.normV.w));

    float2 flakeUV    = float2(cb0[1].x, cb0[1].w * cb0[1].x) * i.uv01.zw;
    float4 flakeTex   = t2.Sample(s2, flakeUV);
    float  flakeShinW = saturate(cb0[3].w) * (1.0 - cb0[2].w * flakeTex.w);
    // Subtle metallic flake sparkle contrast + bevel anti-aliasing protection
    float  flakePop   = lerp(1.0, lerp(1.18, 0.62, curvVar), p2Coat);
    float3 specBase   = lerp(cb0[7].xyz, cb0[2].xyz * flakeTex.xyz * flakePop, flakeBlend);

    float4 baseTex    = t6.Sample(s0, i.uv01.xy);
    float  specW      = saturate(baseTex.w * cb0[8].z + cb0[8].w);
    float3 vcol2      = i.color0.xyz * 2.0;

    float3 specRGB    = (specBase * specW) * vcol2;
    float  baseShin   = lerp(cb0[7].w, cb0[1].y, flakeShinW);

    // Two-tone metallic flip color shift across viewing angle (exact Prism3D quadratic curve!)
    float  flip1      = cb0[4].w * (NdotV * NdotV - NdotV) + NdotV;
    float  invNV      = 1.0 - NdotV;
    float  flip0      = cb0[4].w * (invNV * invNV - invNV) + invNV;
    float3 flipColor  = flip1 * cb0[5].xyz + flip0 * cb0[4].xyz;
    float3 baseAlb    = (flipColor * baseTex.xyz * cb0[0].xyz) * vcol2;
    float  envMask    = baseTex.w * cb0[16].x;

    // Exact Prism3D view-space reflection vector & horizon boost
    float3 viewR  = i.viewP - 2.0 * dot(N, i.viewP) * N;
    float  vpLen2 = dot(i.viewP, i.viewP);
    float  invLen = rsqrt(max(vpLen2, 1e-8));
    float  yBoost = saturate(vpLen2 * 0.000011 - 0.000011) * 20.0 + 1.0;
    float3 viewRUnit = viewR * invLen;

    float NdotR   = saturate(dot(N, viewRUnit));
    float f1      = 1.0 - NdotR;
    float f5      = (f1 * f1) * (f1 * f1) * f1;
    float vanFres = saturate(lerp(cb0[15].z, 1.0, f5));

    float3 worldR;
    worldR.x = dot(cb0[10].xyz, viewR);
    worldR.y = dot(cb0[11].xyz, viewR) * yBoost;
    worldR.z = dot(cb0[12].xyz, viewR);

    float3 envVanilla = t7.Sample(s1, worldR).rgb;
    float  aaMip      = lerp(0.15, 3.60, curvVar);
    float3 envSharpAA = t7.SampleLevel(s1, worldR, aaMip).rgb;
    float3 envBroadAA = t7.SampleLevel(s1, worldR, max(aaMip, 2.40)).rgb;

    float  edgeAtten  = lerp(1.0, 0.42, curvVar);
    float  coatF0     = max(cb0[15].z, 0.048);
    float  coatFres   = saturate(lerp(coatF0, 1.0, f5)) * edgeAtten;

    float3 metallicTint = lerp(float3(1.0, 1.0, 1.0), saturate(baseAlb * 2.6 + 0.14), 0.74);
    float3 clearLobe    = envSharpAA * coatFres * (1.0 + 0.30 * coatGain);
    float3 baseSheen    = envBroadAA * metallicTint * (0.16 + 0.48 * f5) * edgeAtten * (0.38 * coatGain);
    float3 p2EnvRGB     = (clearLobe + baseSheen) * envMask * vcol2;
    float3 vanEnvRGB    = envVanilla * (vanFres * envMask) * vcol2;

    float3 finalEnv = lerp(vanEnvRGB, p2EnvRGB, p2Coat);
    float  kD       = lerp(1.0, saturate(1.0 - coatFres * saturate(envMask * 0.65) * 0.36), p2Coat);

    o.o0 = float4(N, i.viewP.z);
    o.o1 = float4(specRGB * lerp(1.0, 0.56, curvVar * 0.72 * p2Coat),
                  lerp(baseShin, min(baseShin, 24.0), curvVar * 0.78 * p2Coat));
    o.o2 = float4(baseAlb * kD, cb0[6].w);

    uint rx = 0u, ry = 0u;
    PackRGBE(finalEnv, rx, ry);
    uint wetPacked = (uint)min(cb0[8].x * 4096.0, 16383.0);
    uint flagBit   = ((uint)cb0[9].x) & 1u;
    o.o3 = uint4(rx, ry, wetPacked << 2, 0x00009f80u | (flagBit << 13));
    o.o4 = float2(ol_objInfo.x, i.svPos.z);
    return o;
}
