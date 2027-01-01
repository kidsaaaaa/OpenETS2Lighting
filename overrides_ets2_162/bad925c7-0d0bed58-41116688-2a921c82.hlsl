// OpenETS2Lighting V21.0 P2.5 Native G-Buffer (defattr) Override for ETS2 1.62
// Target: eut2.truckpaint.tsnmapuv.flipflake.asafew.a (bad925c7-0d0bed58-41116688-2a921c82 | 8 rfx)
// Covers alpha-cutout normal-mapped metallic flip-flake painted truck parts & aero kits:
//   - Preserves exact Prism3D flip-flake sparkle & view-angle color flop (bad925c7.asm lines 72..122)
//   - Unconditional texture fetches & curvature derivatives strictly BEFORE alpha discard
//   - Dual-lobe automotive lacquer clearcoat + Curvature Specular AA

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
    float4 ol_p7; // x=p2FoliageVolume, y=elapsedSec, z=hasRoadWorldMatrix, w=p2WaterGlassQuality
};

cbuffer OLObjMV : register(b11) {
    float4 ol_objInfo; // V23.0 x=objId (1..255, 0=static/untracked), yzw=reserved
};

SamplerState s0 : register(s0);
SamplerState s1 : register(s1);
SamplerState s2 : register(s2);
SamplerState s3 : register(s3);

Texture2D<float4>   t2  : register(t2);  // Metallic flake noise map
Texture2D<float4>   t6  : register(t6);  // Base paint + alpha cutout/gloss
TextureCube<float4> t7  : register(t7);  // Live environment cubemap
Texture2D<float4>   t14 : register(t14); // Tangent-space normal map

struct PSIn {
    float4 color0    : COLOR0;
    float4 svPos     : SV_Position;
    float4 bitanFade : TEXCOORD0; // v2: xyz=bitangent, w=flake distance fade
    float3 normV     : TEXCOORD1; // v3
    float3 viewP     : TEXCOORD2; // v4
    float3 tanV      : TEXCOORD3; // v5
    float4 uvNB      : TEXCOORD4; // v6: xy=nmap UV, zw=base UV
    float2 uvFlake   : TEXCOORD5; // v7: metallic flake UV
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

    // Unconditional texture fetches & derivatives strictly BEFORE alpha discard
    float4 baseTex = t6.Sample(s0, i.uvNB.zw);
    float2 nmXY    = t14.Sample(s1, i.uvNB.xy).xy * 2.007812 - 1.007812;
    float  nmZ     = sqrt(max(1.0 - dot(nmXY, nmXY), 0.0));
    float  nmAO    = min(nmZ * 0.399902 + 0.600098, 1.0);
    float3 N       = normalize(i.normV * nmZ + i.tanV * nmXY.x + i.bitanFade.xyz * nmXY.y);

    float2 flakeUV  = i.uvFlake * float2(cb0[1].x, cb0[1].x * cb0[1].w);
    float4 flakeTex = t2.Sample(s3, flakeUV);

    float3 dNdx    = ddx(N);
    float3 dNdy    = ddy(N);
    float  curvVar = saturate(sqrt(max(dot(dNdx, dNdx) + dot(dNdy, dNdy), 0.0)) * 2.8 - 0.03);

    float3 viewR     = i.viewP - 2.0 * dot(N, i.viewP) * N;
    float  vpLen2    = dot(i.viewP, i.viewP);
    float  invLen    = rsqrt(max(vpLen2, 1e-8));
    float  yBoost    = saturate(vpLen2 * 0.000011 - 0.000011) * 20.0 + 1.0;
    float3 worldR;
    worldR.x = dot(cb0[10].xyz, viewR);
    worldR.y = dot(cb0[11].xyz, viewR) * yBoost;
    worldR.z = dot(cb0[12].xyz, viewR);

    float3 vcol2      = i.color0.xyz * 2.0;
    float3 envVanilla = t7.Sample(s2, worldR).rgb * vcol2;
    float  aaMip      = lerp(0.10, 3.60, curvVar);
    float3 envSharpAA = t7.SampleLevel(s2, worldR, aaMip).rgb * vcol2;
    float3 envBroadAA = t7.SampleLevel(s2, worldR, max(aaMip, 2.60)).rgb * vcol2;

    if (baseTex.w * i.color0.w < 0.049988) discard;

    float p2Coat   = (ol_p0.x > 0.01) ? saturate(ol_p6.z * 0.85) : 0.0;
    float coatGain = (ol_p0.x > 0.01) ? clamp(ol_p6.z, 0.0, 2.0) : 0.0;

    // Exact Prism3D metallic flip-flake math (bad925c7.asm lines 72..122)
    float3 Lvec      = normalize(cb0[3].xyz - i.viewP);
    float3 Vdir      = -i.viewP * invLen;
    float3 Hvec      = normalize(Vdir + Lvec);
    float  NdotL_pos = (dot(N, Lvec) >= 0.0) ? 1.0 : 0.0;
    float  NdotV     = saturate(dot(N, Vdir));
    float  NdotH     = saturate(dot(N, Hvec));

    float  flakeExp  = exp2(NdotL_pos * NdotH * cb0[1].z * 1.442943);
    float  flakeStr  = saturate(cb0[3].w);
    float  flakeMask = flakeStr * (1.0 - saturate(flakeExp + i.bitanFade.w));

    float3 specMix   = lerp(cb0[7].xyz, cb0[2].xyz * flakeTex.xyz, flakeMask);
    float  specW     = saturate(baseTex.w * cb0[8].z + cb0[8].w);
    float3 specRGB   = (specMix * specW) * vcol2;

    float  shinT     = flakeStr * (1.0 - cb0[2].w * flakeTex.w);
    float  baseShin  = lerp(cb0[7].w, cb0[1].y, shinT);

    float  w1        = cb0[4].w * (NdotV * NdotV - NdotV) + NdotV;
    float  invNV     = 1.0 - NdotV;
    float  w2        = cb0[4].w * (invNV * invNV - invNV) + invNV;
    float3 flopRGB   = w1 * cb0[5].xyz + w2 * cb0[4].xyz;

    float3 baseAlb   = (((baseTex.xyz * flopRGB) * cb0[0].xyz) * vcol2) * nmAO;
    float  envMask   = baseTex.w * cb0[16].x;

    float3 viewRUnit = viewR * invLen;
    float  f1        = 1.0 - saturate(dot(N, viewRUnit));
    float  f5        = (f1 * f1) * (f1 * f1) * f1;
    float  fCoat     = pow(max(f1, 1e-4), 2.7);
    float  vanFres   = saturate((1.0 - cb0[15].z) * f5 + cb0[15].z);

    float  edgeAtten = lerp(1.0, 0.42, curvVar);
    float  physFres  = lerp(max(cb0[15].z, 0.048), 1.0, f5) * edgeAtten;
    float3 flakeTint = saturate(baseAlb * 2.5 + flopRGB * 0.28 + 0.10);
    float3 clearLobe = envSharpAA * physFres * (1.0 + 0.70 * coatGain);
    float3 baseSheen = envBroadAA * flakeTint * (0.07 + 0.56 * fCoat) * edgeAtten * (0.48 * coatGain);

    float3 vanEnvRGB = envVanilla * (vanFres * envMask);
    float3 p2EnvRGB  = (clearLobe + baseSheen) * envMask;
    float3 finalEnv  = lerp(vanEnvRGB, p2EnvRGB, p2Coat);

    float  kD        = lerp(1.0, saturate(1.0 - physFres * saturate(envMask) * 0.44), p2Coat);
    float  aaShin    = lerp(max(baseShin, 124.0), min(baseShin, 24.0), curvVar * 0.78);
    float  finalShin = lerp(baseShin, aaShin, p2Coat);
    float3 finalSpec = specRGB * lerp(1.0, lerp(1.12, 0.54, curvVar * 0.78), p2Coat);

    o.o0 = float4(N, i.viewP.z);
    o.o1 = float4(finalSpec, finalShin);
    o.o2 = float4(baseAlb * kD, cb0[6].w);

    uint rx = 0u, ry = 0u;
    PackRGBE(finalEnv, rx, ry);
    uint wetPacked = (uint)min(cb0[8].x * 4096.0, 16383.0);
    uint flagBit   = ((uint)cb0[9].x) & 1u;
    o.o3 = uint4(rx, ry, wetPacked << 2, 0x00009f80u | (flagBit << 13));
    o.o4 = float2(ol_objInfo.x, i.svPos.z);
    return o;
}
