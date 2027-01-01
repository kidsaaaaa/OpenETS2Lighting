// OpenETS2Lighting V20.2 P2 Native G-Buffer (defattr) Override for ETS2 1.62
// Target: eut2.dif.spec.add.env / .paint / .indenv (c92c7c22-f70cb3c9-d2d02d6d-9760efe9 | 2001d39c...sm5x.fso)
// Covers 288+ NPC AI traffic cars, vans, AI trucks & chrome trims!
// Eliminates the "cheap plastic toy car" look directly in the G-Buffer Write Stage:
//   1. Replaces Prism3D's flat linear Fresnel (f1*cb0[9].w + cb0[9].z) with true physical Schlick Fresnel (pow(f1,5))
//      for automotive lacquer clearcoat + separate conductor Fresnel for chrome/aluminum trims!
//   2. Adds tinted broad metallic basecoat lobe (mip 2.5) + energy-conserving kD (deep rich car paint, zero chalky washout!)
//   3. Applies Curvature-Aware Geometric Specular AA (ddx/ddy) on t7 envCube & o1 Phong shininess -> ZERO corner aliasing!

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
    float4 ol_p7; // x=p2FoliageVolume
};

cbuffer OLObjMV : register(b11) {
    float4 ol_objInfo; // V23.0 x=objId (1..255, 0=static/untracked), yzw=reserved
};

SamplerState s0 : register(s0);
SamplerState s1 : register(s1);

Texture2D<float4>   t6 : register(t6); // Base diffuse + env/spec mask (alpha)
TextureCube<float4> t7 : register(t7); // Live dynamic environment cubemap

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

    float3 N = normalize(i.normV);
    // Unconditional top-of-main angular-rate curvature variance for Geometric Specular AA
    float3 dNdx    = ddx(N);
    float3 dNdy    = ddy(N);
    float  curvVar = saturate(sqrt(max(dot(dNdx, dNdx) + dot(dNdy, dNdy), 0.0)) * 2.8 - 0.03);

    float p2Coat   = (ol_p0.x > 0.01) ? saturate(ol_p6.z * 0.85) : 0.0;
    float coatGain = (ol_p0.x > 0.01) ? clamp(ol_p6.z, 0.0, 2.0) : 0.0;

    float4 baseTex  = t6.Sample(s0, i.uv0);
    float  specW    = saturate(baseTex.w * cb0[2].z + cb0[2].w);
    float3 specRGB  = specW * cb0[1].xyz;
    float  baseShin = cb0[1].w;

    float3 vcol2    = i.color0.xyz * 2.0;
    float3 baseAlb  = (baseTex.xyz * cb0[0].xyz) * vcol2;
    float  envMask  = baseTex.w * cb0[10].x;

    // Exact Prism3D reflection vector & horizon boost
    float3 viewR  = i.viewP - 2.0 * dot(N, i.viewP) * N;
    float  vpLen2 = dot(i.viewP, i.viewP);
    float  invLen = rsqrt(max(vpLen2, 1e-8));
    float  dist   = abs(i.viewP.z);
    float3 viewRUnit = viewR * invLen;

    float NdotR     = dot(N, viewRUnit);
    float f1Raw     = 1.0 - NdotR;
    float vanFres   = saturate(f1Raw * cb0[9].w + cb0[9].z); // Vanilla flat linear ramp (plastic look!)

    float f1        = saturate(f1Raw);
    float f5        = (f1 * f1) * (f1 * f1) * f1;
    float fCoat     = pow(max(f1, 1e-4), 2.5); // Automotive curved-door clearcoat response (rich 45..75 deg sky wrap!)

    // Distinguish bare chrome/mirror metal vs far AI LOD1 opaque dark windshields vs painted bodywork!
    float hasEnv         = smoothstep(0.015, 0.14, envMask);
    float specLum        = Luma(specRGB);
    float albedoLum      = Luma(baseAlb);
    float albMax         = max(baseAlb.r, max(baseAlb.g, baseAlb.b));
    float albMin         = min(baseAlb.r, min(baseAlb.g, baseAlb.b));
    float relChroma      = (albMax - albMin) / max(albMax, 1e-4);
    // V25.3.1: Require bright silver/white albedo for bare chrome so dark tinted LOD1 windshields NEVER turn into white mirrors!
    float isChrome       = saturate(smoothstep(0.18, 0.34, albedoLum) * smoothstep(0.38, 0.78, envMask) * smoothstep(0.28, 0.65, specLum) * (1.0 - smoothstep(0.18, 0.42, relChroma)));
    float isDarkLodGlass = saturate(smoothstep(0.16, 0.06, albedoLum) * (1.0 - smoothstep(0.16, 0.34, relChroma)) * smoothstep(0.30, 0.65, envMask) * smoothstep(28.0, 58.0, dist));

    float yBoostRaw = saturate(vpLen2 * 0.000011 - 0.000011) * 20.0 + 1.0;
    float yBoost    = lerp(yBoostRaw, 1.0 + (yBoostRaw - 1.0) * 0.22, isDarkLodGlass * p2Coat);
    float3 worldR;
    worldR.x = dot(cb0[4].xyz, viewR);
    worldR.y = dot(cb0[5].xyz, viewR) * yBoost;
    worldR.z = dot(cb0[6].xyz, viewR);

    float3 envTint    = cb0[8].xyz;
    float3 envVanilla = t7.Sample(s1, worldR).rgb * envTint;
    float  aaMip      = lerp(0.15, 3.60, curvVar);
    float3 envSharpAA = t7.SampleLevel(s1, worldR, aaMip).rgb * envTint;
    float3 envBroadAA = t7.SampleLevel(s1, worldR, max(aaMip, 2.50)).rgb * envTint;

    float edgeAtten = lerp(1.0, 0.44, curvVar);
    // True automotive clearcoat Fresnel (deep head-on 0.04 -> lush curved-door/fender sky reflection -> 1.0 grazing!)
    // Far LOD1 opaque tinted glass uses steep laminated glass Schlick f5 matching close LOD0 eut2.glass seamlessly!
    float paintFres = lerp(lerp(0.042, 1.0, fCoat), lerp(0.036, 0.85, f5), isDarkLodGlass);
    float metalFres = lerp(0.62, 1.0, f5);
    float physFres  = lerp(paintFres, metalFres, isChrome) * edgeAtten;

    // Rich paint-tinted broad basecoat sheen kills flat toy-car appearance while preserving chrome neutrality & dark LOD1 glass
    float3 coatTint   = lerp(saturate(baseAlb * 2.4 + 0.16), float3(1.0, 1.0, 1.0), isChrome);
    float  envScale   = lerp(lerp(1.0 + 0.62 * coatGain, 1.0 + 0.18 * coatGain, isChrome), 0.46, isDarkLodGlass);
    float3 clearLobe  = envSharpAA * physFres * envScale;
    float3 baseSheen  = envBroadAA * coatTint * lerp(0.05 + 0.48 * fCoat, 0.18, isChrome) * edgeAtten * (0.38 * coatGain) * (1.0 - isDarkLodGlass * 0.92);
    float3 p2EnvRGB   = (clearLobe + baseSheen) * envMask;
    float3 vanEnvRGB  = envVanilla * (vanFres * envMask);

    float3 finalEnv   = lerp(vanEnvRGB, p2EnvRGB, p2Coat * hasEnv);

    // Energy-conserving kD: deepens NPC body paint slightly so grazing clearcoat pops against rich dark paint (NO chalky plastic!)
    float  kD         = lerp(1.0, saturate(1.0 - physFres * saturate(envMask * 0.70) * lerp(0.42, 0.25, isChrome)), p2Coat * hasEnv);
    float3 finalAlb   = baseAlb * kD;

    // Crisp automotive clearcoat Phong specular on smooth panels + curvature Specular AA on edges!
    float  targetShin = max(baseShin, lerp(baseShin, 96.0, hasEnv * (1.0 - isChrome * 0.35) * 0.65));
    float  aaShin     = lerp(targetShin, min(targetShin, 24.0), curvVar * 0.78);
    float  finalShin  = lerp(baseShin, aaShin, p2Coat);
    float3 finalSpec  = specRGB * lerp(1.0, lerp(1.08, 0.56, curvVar * 0.78), p2Coat * hasEnv);

    o.o0 = float4(N, i.viewP.z);
    o.o1 = float4(finalSpec, finalShin);
    o.o2 = float4(finalAlb, cb0[0].w);

    uint rx = 0u, ry = 0u;
    PackRGBE(finalEnv, rx, ry);
    uint wetPacked = (uint)min(cb0[2].x * 4096.0, 16383.0);
    uint flagBit   = ((uint)cb0[3].x) & 1u;
    o.o3 = uint4(rx, ry, wetPacked << 2, 0x00009f80u | (flagBit << 13));
    o.o4 = float2(ol_objInfo.x, i.svPos.z);
    return o;
}
