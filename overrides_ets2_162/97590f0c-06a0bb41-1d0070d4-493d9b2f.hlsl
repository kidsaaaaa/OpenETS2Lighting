// OpenETS2Lighting V21.2 P2.5 Native G-Buffer (defattr) Override for ETS2 1.62
// Target: eut2.dif.spec.weight.tsnmapcalc.tg0 (97590f0c-06a0bb41-1d0070d4-493d9b2f | 1201c459...sm5x.fso)
//   1. Exact Prism3D derivative cotangent-frame normal reconstruction (t14) + near-field relief clarity
//   2. Per-material true-gloss rain wetness (wet shin <= 58)
//   3. V21.2 ZERO-LATENCY Current-Draw VS CB0 Earth-Locked Raindrop Splash Ripples directly into G-Buffer o0!

cbuffer CB0 : register(b0) {
    float4 cb0[4];
};

cbuffer OLRoadVSCB : register(b11) {
    float4 ol_vscb[6];
};

cbuffer OLStage2 : register(b13) {
    float4 ol_p0;
    float4 ol_p1;
    float4 ol_p2;
    float4 ol_p3;
    float4 ol_p4;
    float4 ol_p5;
    float4 ol_p6; // x=hasWorldCamPos, y=liveRainLevel, z=p2TruckCoatQuality, w=p2RoadMicroNormal
    float4 ol_p7; // x=p2FoliageVolume, y=elapsedSec, z=enableRoadVSCB, w=p2WaterGlassQuality
    float4 ol_p8;
    float4 ol_p9;
    float4 ol_p10;
};

SamplerState s0 : register(s0);
SamplerState s1 : register(s1);

Texture2D<float4> t6  : register(t6);
Texture2D<float4> t14 : register(t14);

struct PSIn {
    float4 color0 : COLOR0;
    float4 svPos  : SV_Position;
    float3 tc0    : TEXCOORD0;
    float3 normV  : TEXCOORD1;
    float3 viewP  : TEXCOORD2;
    float3 tc3    : TEXCOORD3;
    float2 uv0    : TEXCOORD4;
};

struct PSOut {
    float4 o0 : SV_Target0;
    float4 o1 : SV_Target1;
    float4 o2 : SV_Target2;
    uint4  o3 : SV_Target3;
};

float2 WrapMod2_R(float2 x, float period) {
    return x - floor(x * (1.0 / period)) * period;
}

bool ExtractRoadMV(out float3 R0, out float3 R1, out float3 R2, out float3 t) {
    R0 = float3(1.0, 0.0, 0.0); R1 = float3(0.0, 1.0, 0.0); R2 = float3(0.0, 0.0, 1.0); t = 0.0;
    if (ol_p7.z < 0.5) return false;
    [unroll]
    for (int k = 0; k < 3; ++k) {
        float4 r0 = ol_vscb[k + 0];
        float4 r1 = ol_vscb[k + 1];
        float4 r2 = ol_vscb[k + 2];
        float4 r3 = ol_vscb[k + 3];
        bool row3OK = (abs(r3.w - 1.0) < 0.02) && (dot(r3.xyz, r3.xyz) < 1e-3);
        bool lenOK  = (abs(dot(r0.xyz, r0.xyz) - 1.0) < 0.05) &&
                      (abs(dot(r1.xyz, r1.xyz) - 1.0) < 0.05) &&
                      (abs(dot(r2.xyz, r2.xyz) - 1.0) < 0.05);
        bool ortOK  = (abs(dot(r0.xyz, r1.xyz)) < 0.05) &&
                      (abs(dot(r0.xyz, r2.xyz)) < 0.05) &&
                      (abs(dot(r1.xyz, r2.xyz)) < 0.05);
        if (row3OK && lenOK && ortOK) {
            R0 = r0.xyz; R1 = r1.xyz; R2 = r2.xyz; t = float3(r0.w, r1.w, r2.w);
            return true;
        }
    }
    return false;
}

float2 Hash22_R(float2 p) {
    float3 p3 = frac(float3(p.xyx) * float3(0.1031, 0.1030, 0.0973));
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.xx + p3.yz) * p3.zy);
}

float2 EvalRippleLayer(float2 worldXZ, float cellScale, float period, float tSec, float seed) {
    float2 p    = worldXZ * cellScale;
    float2 cell = floor(p);
    float2 f    = frac(p);
    float2 base = cell + step(0.5, f) - 1.0;
    float2 grad = float2(0.0, 0.0);
    [unroll]
    for (int dy = 0; dy <= 1; ++dy) {
        [unroll]
        for (int dx = 0; dx <= 1; ++dx) {
            float2 c   = base + float2(dx, dy);
            float2 cw  = WrapMod2_R(c, period);
            float2 rnd = Hash22_R(cw + seed);
            float  cyc = frac(tSec * (0.85 + rnd.x * 0.55) + rnd.y);
            float2 ctr = c + float2(0.22, 0.22) + rnd * 0.56;
            float2 d   = p - ctr;
            float  r   = length(d) + 1e-4;
            float  dr  = r - cyc * 0.52;
            float  env = exp(-dr * dr * 42.0) * (1.0 - cyc) * smoothstep(0.0, 0.08, cyc) * smoothstep(0.56, 0.36, r);
            grad += (d / r) * (cos(dr * 28.0) * env);
        }
    }
    return grad;
}

float3 ApplyGBufferRainRipples(float3 baseN, float3 viewP,
                               float wetness, float rain, float dist, float roadStr) {
    float ripFade = 1.0 - smoothstep(7.0, 22.0, dist);
    float ripAmt  = saturate(wetness * 1.60) * saturate(rain) * ripFade * saturate(roadStr);
    if (ripAmt <= 0.005) return baseN;

    float3 R0, R1, R2, t;
    if (!ExtractRoadMV(R0, R1, R2, t)) return baseN;

    float nLocalY = baseN.x * R0.y + baseN.y * R1.y + baseN.z * R2.y;
    float gndMask = smoothstep(0.35, 0.65, nLocalY);
    if (gndMask <= 0.01) return baseN;
    ripAmt *= gndMask;
    float3 dv = viewP - t;
    float3 pLocal = dv.x * R0 + dv.y * R1 + dv.z * R2;
    float2 worldXZ = WrapMod2_R(pLocal.xz, 256.0);
    float3 axisX   = float3(R0.x, R1.x, R2.x);
    float3 axisZ   = float3(R0.z, R1.z, R2.z);

    float  tSec = ol_p7.y;
    float2 g0   = EvalRippleLayer(worldXZ, 1.50, 384.0, tSec, 1.7);
    float2 g1   = EvalRippleLayer(worldXZ + float2(5.3, 9.1), 2.25, 576.0, tSec * 1.18 + 0.37, 13.3);
    float2 grad = clamp((g0 * 0.72 + g1 * 0.52) * (0.155 * ripAmt), -0.16, 0.16);
    float3 rn   = baseN + axisX * grad.x + axisZ * grad.y;
    return rn * rsqrt(max(dot(rn, rn), 1e-8));
}

PSOut main(PSIn i) {
    PSOut o;

    float3 dp1  = ddx(i.viewP);
    float3 dp2  = ddy(i.viewP);
    float  uv1y = 1.0 - i.uv0.y;
    float  du1x = ddx(i.uv0.x);
    float  du2x = ddy(i.uv0.x);
    float  du1y = ddx(uv1y);
    float  du2y = ddy(uv1y);

    float3 Nv      = i.normV;
    float3 dp2perp = cross(dp2, Nv);
    float3 dp1perp = cross(Nv, dp1);
    float3 T       = dp2perp * du1x + dp1perp * du2x;
    float3 B       = dp2perp * du1y + dp1perp * du2y;
    float  tLen2   = dot(T, T);
    float  bLen2   = dot(B, B);
    T = (tLen2 > 1e-10) ? (T * rsqrt(tLen2)) : float3(1.0, 0.0, 0.0);
    B = (bLen2 > 1e-10) ? (B * rsqrt(bLen2)) : float3(0.0, 1.0, 0.0);

    float4 baseTex = t6.Sample(s0, i.uv0);
    float  glossM1 = t6.SampleBias(s0, i.uv0, 1.8).w;
    float  glossM2 = t6.SampleBias(s0, i.uv0, 3.0).w;
    float2 rawNmXY = t14.Sample(s1, i.uv0).xy * 2.007812 - 1.007812;

    bool  hasOL    = (ol_p0.x > 0.01);
    float roadStr  = hasOL ? clamp(ol_p6.w, 0.0, 2.0) : 0.0;
    float rain     = hasOL ? saturate(ol_p6.y) : 0.0;
    float wetDep   = (hasOL && ol_p8.y > 0.5) ? max(rain, saturate(ol_p10.x)) : rain;
    float wetDrive = max(rain, wetDep * 0.92);
    float dist     = abs(i.viewP.z);
    float nearFade = 1.0 - smoothstep(16.0, 58.0, dist);

    float matMask    = saturate(cb0[2].x * 2.0);
    float aaGloss    = max(glossM1 * 0.95, glossM2 * 1.10);
    float effGlossAA = lerp(baseTex.w, max(baseTex.w, aaGloss), lerp(0.30, 0.95, smoothstep(14.0, 56.0, dist)));
    float wetness    = saturate((effGlossAA - 0.005) * (7.2 + 5.2 * wetDep)) * wetDrive * matMask * saturate(roadStr);
    float wetFilm    = saturate(wetDrive * 1.12) * matMask * saturate(roadStr);

    float  nmScale = lerp(1.0, lerp(1.22, 0.35, wetness), saturate(roadStr) * nearFade);
    float2 nmXY    = clamp(rawNmXY * nmScale, -0.95, 0.95);
    float  nmZ     = sqrt(max(1.0 - dot(nmXY, nmXY), 0.0));
    float  nmAO    = min(nmZ * 0.399902 + 0.600098, 1.0);
    float3 nSum    = T * nmXY.x + B * nmXY.y + Nv * nmZ;
    float  nLen2   = dot(nSum, nSum);
    float3 finalN  = (nLen2 > 1e-8) ? (nSum * rsqrt(nLen2)) : float3(0.0, 1.0, 0.0);
    finalN         = ApplyGBufferRainRipples(finalN, i.viewP, wetness, rain, dist, roadStr);

    float3 vcol2   = i.color0.xyz * 2.0;
    float3 albedo  = ((baseTex.xyz * cb0[0].xyz) * vcol2) * nmAO;
    float3 specRGB = (baseTex.w * cb0[1].xyz) * vcol2;
    float  shin    = cb0[1].w;

    float rainDark   = lerp(1.0, lerp(0.84, 0.38, wetness), wetFilm);
    float farShinCap = lerp(56.0, 24.0, smoothstep(34.0, 115.0, dist));
    albedo *= rainDark;
    specRGB = specRGB * (1.0 + 0.55 * wetness) + (0.012 * wetness) * vcol2;
    shin    = lerp(shin, max(shin, farShinCap), wetness * wetness);

    o.o0 = float4(finalN, i.viewP.z);
    o.o1 = float4(specRGB, shin);
    o.o2 = float4(albedo, cb0[0].w);

    uint wetPacked = (uint)min(cb0[2].x * 4096.0, 16383.0);
    uint flagBit   = ((uint)cb0[3].x) & 1u;
    o.o3 = uint4(0u, 32u, wetPacked << 2, 8064u | (flagBit << 13));
    return o;
}
