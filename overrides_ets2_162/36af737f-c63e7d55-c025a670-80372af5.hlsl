// OpenETS2Lighting V21.0 P2.5 Native G-Buffer (defattr) Override for ETS2 1.62
// Target: eut2.dif.spec.oclu.weight.add.env.tsnmapuv (36af737f-c63e7d55-c025a670-80372af5 | 8 rfx)
// Covers vertex-weighted occlusion-mapped vehicle/truck trim & metallic parts:
//   - Preserves exact v0*2 weighting on o1, o2 & envTint AND exact o3.y = exp5 + 32u (36af737f.asm line 121!)
//   - Upgrades reflection to true Schlick Fresnel clearcoat / chrome separation + Curvature Specular AA

cbuffer CB0 : register(b0) {
    float4 cb0[11];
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

Texture2D<float4>   t0  : register(t0);  // Baked occlusion scalar map
Texture2D<float4>   t6  : register(t6);  // Base diffuse + gloss mask (alpha)
TextureCube<float4> t7  : register(t7);  // Live environment cubemap
Texture2D<float4>   t14 : register(t14); // Tangent-space normal map

struct PSIn {
    float4 color0 : COLOR0;
    float4 svPos  : SV_Position;
    float3 bitanV : TEXCOORD0; // v2
    float3 normV  : TEXCOORD1; // v3
    float3 viewP  : TEXCOORD2; // v4
    float3 tanV   : TEXCOORD3; // v5
    float4 uvNB   : TEXCOORD4; // v6: xy=nmap UV, zw=base UV
    float2 uvOclu : TEXCOORD5; // v7: occlusion map UV
};

struct PSOut {
    float4 o0 : SV_Target0;
    float4 o1 : SV_Target1;
    float4 o2 : SV_Target2;
    uint4  o3 : SV_Target3;
    float2 o4 : SV_Target4; // V23.0 Per-Object 3D MV tag: (objId, svPos.z)
};

float Luma(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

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

    float2 nmXY = t14.Sample(s1, i.uvNB.xy).xy * 2.007812 - 1.007812;
    float  nmZ  = sqrt(max(1.0 - dot(nmXY, nmXY), 0.0));
    float  nmAO = min(nmZ * 0.399902 + 0.600098, 1.0);
    float3 N    = normalize(i.normV * nmZ + i.tanV * nmXY.x + i.bitanV * nmXY.y);

    float3 dNdx    = ddx(N);
    float3 dNdy    = ddy(N);
    float  curvVar = saturate(sqrt(max(dot(dNdx, dNdx) + dot(dNdy, dNdy), 0.0)) * 2.8 - 0.03);

    float p2Coat   = (ol_p0.x > 0.01) ? saturate(ol_p6.z * 0.85) : 0.0;
    float coatGain = (ol_p0.x > 0.01) ? clamp(ol_p6.z, 0.0, 2.0) : 0.0;

    float4 baseTex  = t6.Sample(s0, i.uvNB.zw);
    float  oclu     = t0.Sample(s3, i.uvOclu).x;
    float4 baseOclu = baseTex * oclu;

    // Exact 36af737f.asm contract (lines 74..80): v0*2 multiplies o1, o2 AND envTint!
    float3 vcol2    = i.color0.xyz * 2.0;
    float3 specRGB  = (baseOclu.w * cb0[1].xyz) * vcol2;
    float  baseShin = cb0[1].w;
    float3 baseAlb  = ((baseOclu.xyz * cb0[0].xyz) * vcol2) * nmAO;
    float  envMask  = (baseTex.w * cb0[10].x) * oclu;

    float3 viewR     = i.viewP - 2.0 * dot(N, i.viewP) * N;
    float  vpLen2    = dot(i.viewP, i.viewP);
    float  invLen    = rsqrt(max(vpLen2, 1e-8));
    float  dist      = abs(i.viewP.z);
    float3 viewRUnit = viewR * invLen;

    float NdotR   = dot(N, viewRUnit);
    float f1Raw   = 1.0 - NdotR;
    float vanFres = saturate(f1Raw * cb0[9].w + cb0[9].z);

    float f1    = saturate(f1Raw);
    float f5    = (f1 * f1) * (f1 * f1) * f1;
    float fCoat = pow(max(f1, 1e-4), 2.5);

    float hasEnv         = smoothstep(0.015, 0.14, envMask);
    float specLum        = Luma(specRGB);
    float albedoLum      = Luma(baseAlb);
    float albMax         = max(baseAlb.r, max(baseAlb.g, baseAlb.b));
    float albMin         = min(baseAlb.r, min(baseAlb.g, baseAlb.b));
    float relChroma      = (albMax - albMin) / max(albMax, 1e-4);
    float isChrome       = saturate(smoothstep(0.18, 0.34, albedoLum) * smoothstep(0.38, 0.78, envMask) * smoothstep(0.28, 0.65, specLum) * (1.0 - smoothstep(0.18, 0.42, relChroma)));
    float isDarkLodGlass = saturate(smoothstep(0.16, 0.06, albedoLum) * (1.0 - smoothstep(0.16, 0.34, relChroma)) * smoothstep(0.30, 0.65, envMask) * smoothstep(28.0, 58.0, dist));

    float yBoostRaw = saturate(vpLen2 * 0.000011 - 0.000011) * 20.0 + 1.0;
    float yBoost    = lerp(yBoostRaw, 1.0 + (yBoostRaw - 1.0) * 0.22, isDarkLodGlass * p2Coat);
    float3 worldR;
    worldR.x = dot(cb0[4].xyz, viewR);
    worldR.y = dot(cb0[5].xyz, viewR) * yBoost;
    worldR.z = dot(cb0[6].xyz, viewR);

    float3 envTint    = cb0[8].xyz * vcol2;
    float3 envVanilla = t7.Sample(s2, worldR).rgb * envTint;
    float  aaMip      = lerp(0.15, 3.60, curvVar);
    float3 envSharpAA = t7.SampleLevel(s2, worldR, aaMip).rgb * envTint;
    float3 envBroadAA = t7.SampleLevel(s2, worldR, max(aaMip, 2.50)).rgb * envTint;

    float edgeAtten = lerp(1.0, 0.44, curvVar);
    float paintFres = lerp(lerp(0.042, 1.0, fCoat), lerp(0.036, 0.85, f5), isDarkLodGlass);
    float metalFres = lerp(0.62, 1.0, f5);
    float physFres  = lerp(paintFres, metalFres, isChrome) * edgeAtten;

    float3 coatTint  = lerp(saturate(baseAlb * 2.4 + 0.16), float3(1.0, 1.0, 1.0), isChrome);
    float  envScale  = lerp(lerp(1.0 + 0.62 * coatGain, 1.0 + 0.18 * coatGain, isChrome), 0.46, isDarkLodGlass);
    float3 clearLobe = envSharpAA * physFres * envScale;
    float3 baseSheen = envBroadAA * coatTint * lerp(0.05 + 0.48 * fCoat, 0.18, isChrome) * edgeAtten * (0.38 * coatGain) * (1.0 - isDarkLodGlass * 0.92);
    float3 p2EnvRGB  = (clearLobe + baseSheen) * envMask;
    float3 vanEnvRGB = envVanilla * (vanFres * envMask);

    float3 finalEnv = lerp(vanEnvRGB, p2EnvRGB, p2Coat * hasEnv);
    float  kD       = lerp(1.0, saturate(1.0 - physFres * saturate(envMask * 0.70) * lerp(0.42, 0.25, isChrome)), p2Coat * hasEnv);

    float  targetShin = max(baseShin, lerp(baseShin, 96.0, hasEnv * (1.0 - isChrome * 0.35) * 0.65));
    float  aaShin     = lerp(targetShin, min(targetShin, 24.0), curvVar * 0.78);
    float  finalShin  = lerp(baseShin, aaShin, p2Coat);
    float3 finalSpec  = specRGB * lerp(1.0, lerp(1.08, 0.56, curvVar * 0.78), p2Coat * hasEnv);

    o.o0 = float4(N, i.viewP.z);
    o.o1 = float4(finalSpec, finalShin);
    o.o2 = float4(baseAlb * kD, cb0[0].w);

    uint rx = 0u, ry = 0u;
    PackRGBE(finalEnv, rx, ry);
    uint wetPacked = (uint)min(cb0[2].x * 4096.0, 16383.0);
    uint flagBit   = ((uint)cb0[3].x) & 1u;
    // Exact 36af737f.asm line 121: iadd o3.y, exp5, l(32)
    o.o3 = uint4(rx, ry + 32u, wetPacked << 2, 0x00009f80u | (flagBit << 13));
    o.o4 = float2(ol_objInfo.x, i.svPos.z);
    return o;
}
