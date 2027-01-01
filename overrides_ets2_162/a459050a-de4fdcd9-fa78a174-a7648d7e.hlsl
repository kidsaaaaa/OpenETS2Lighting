// OpenETS2Lighting V21.2 P2.5 Native G-Buffer (defattr) Override for ETS2 1.62
// Target: eut2.dif.spec.weight / .tg0 (a459050a-de4fdcd9-fa78a174-a7648d7e | 7cea1883...sm5x.fso)
//   1. Synthesizes tactile 3x3 Sobel asphalt stone micro-normals + crevice AO (14..52m fade + UV AA)
//   2. Per-material true-gloss rain wetness (t6.a + cb0[2].x + ol_p6.y, wet shin <= 58 -> zero lamp needles!)
//   3. V21.2 ZERO-LATENCY Current-Draw VS CB0 Earth-Locked Raindrop Splash Ripples written directly into o0
//      (0-frame latency, auto-detects VS MV offset k in {0,1,2}, ground-only slope gate, mirror-accurate, zero 1d656a5d dependency!)

cbuffer CB0 : register(b0) {
    float4 cb0[4];
};

cbuffer OLRoadVSCB : register(b11) {
    float4 ol_vscb[6]; // Current-draw VS ModelView matrix rows [k+0..k+2] + (0,0,0,1) at [k+3] (RAII restored!)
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
    float4 ol_p8; // x=liveSunFraction, y=validFlag(1.0), z=s2MirrorBalance, w=s2NightExposure
    float4 ol_p9; // x=s2Shadows, y=s2Highlights, z=s2Whites, w=s2Vibrance
    float4 ol_p10;// x=liveWetDeposit(0..1), y=liveDaylight(0..1), z=s2DynamicContrast, w=p2WetGlossAA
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
};

float Luma(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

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
    float ripFade = 1.0 - smoothstep(9.5, 34.0, dist);
    float ripAmt  = saturate(wetness * 1.60) * saturate(rain) * ripFade * saturate(roadStr);
    if (ripAmt <= 0.005) return baseN;

    float3 R0, R1, R2, t;
    if (!ExtractRoadMV(R0, R1, R2, t)) return baseN;

    // Exact ground-only gate in static road mesh local space (never ripples vertical walls/kerbs!)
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

    float2 dUVx   = ddx(i.uv0);
    float2 dUVy   = ddy(i.uv0);
    float  uvLenX = length(dUVx);
    float  uvLenY = length(dUVy);
    float2 stepX  = (uvLenX > 1e-6) ? dUVx : float2(1.0 / 512.0, 0.0);
    float2 stepY  = (uvLenY > 1e-6) ? dUVy : float2(0.0, 1.0 / 512.0);

    float4 baseTex = t6.Sample(s0, i.uv0);
    float  glossM1 = t6.SampleBias(s0, i.uv0, 1.8).w;
    float  glossM2 = t6.SampleBias(s0, i.uv0, 3.0).w;
    float  lTL = Luma(t6.Sample(s0, i.uv0 - stepX - stepY).rgb);
    float  lT  = Luma(t6.Sample(s0, i.uv0         - stepY).rgb);
    float  lTR = Luma(t6.Sample(s0, i.uv0 + stepX - stepY).rgb);
    float  lL  = Luma(t6.Sample(s0, i.uv0 - stepX        ).rgb);
    float  lC  = Luma(baseTex.rgb);
    float  lR  = Luma(t6.Sample(s0, i.uv0 + stepX        ).rgb);
    float  lBL = Luma(t6.Sample(s0, i.uv0 - stepX + stepY).rgb);
    float  lB  = Luma(t6.Sample(s0, i.uv0         + stepY).rgb);
    float  lBR = Luma(t6.Sample(s0, i.uv0 + stepX + stepY).rgb);

    float  nLen2 = dot(i.normV, i.normV);
    float3 N     = (nLen2 > 1e-8) ? (i.normV * rsqrt(nLen2)) : float3(0.0, 1.0, 0.0);
    float  dist = abs(i.viewP.z);

    bool   hasOL    = (ol_p0.x > 0.01);
    float  roadStr  = hasOL ? clamp(ol_p6.w, 0.0, 2.0) : 0.0;
    float  rain     = hasOL ? saturate(ol_p6.y) : 0.0;
    float  wetDep   = (hasOL && ol_p8.y > 0.5) ? max(rain, saturate(ol_p10.x)) : rain;
    float  wetDrive = max(rain, wetDep * 0.92);

    // V24.0 Mip-Biased Anti-Aliased Gloss + Dual-State Moisture Deposit + Distance-Adaptive Specular AA!
    float  matMask    = saturate(cb0[2].x * 2.0);
    float  aaGloss    = max(glossM1 * 0.95, glossM2 * 1.10);
    float  effGlossAA = lerp(baseTex.w, max(baseTex.w, aaGloss), lerp(0.30, 0.95, smoothstep(14.0, 56.0, dist)));
    float  wetness    = saturate((effGlossAA - 0.005) * (7.2 + 5.2 * wetDep)) * wetDrive * matMask * saturate(roadStr);
    float  wetFilm    = saturate(wetDrive * 1.12) * matMask * saturate(roadStr);

    float gx    = (lTR + 2.0 * lR + lBR) - (lTL + 2.0 * lL + lBL);
    float gy    = (lBL + 2.0 * lB + lBR) - (lTL + 2.0 * lT + lTR);
    float avgN8 = (lTL + lT + lTR + lL + lR + lBL + lB + lBR) * 0.125;
    float creviceAO = saturate(1.0 + clamp((lC - avgN8) * 1.85, -0.18, 0.06));

    float3 scrR = float3(1.0, 0.0, 0.0) - N * N.x;
    float3 scrD = float3(0.0, -1.0, 0.0) - N * (-N.y);
    float  r2   = dot(scrR, scrR);
    float  d2   = dot(scrD, scrD);
    float3 tanX = (r2 > 1e-4) ? (scrR * rsqrt(r2)) : float3(1.0, 0.0, 0.0);
    float3 tanY = (d2 > 1e-4) ? (scrD * rsqrt(d2)) : float3(0.0, -1.0, 0.0);

    float nearFade    = 1.0 - smoothstep(14.0, 52.0, dist);
    float uvScaleDamp = 1.0 / (1.0 + max(uvLenX, uvLenY) * 18.0);
    float bumpGain    = roadStr * nearFade * uvScaleDamp * (1.0 - wetness * 0.85) * 0.48;
    float3 microNraw = N - tanX * clamp(gx * bumpGain, -0.22, 0.22)
                         - tanY * clamp(gy * bumpGain, -0.22, 0.22);
    float3 microN    = microNraw * rsqrt(max(dot(microNraw, microNraw), 1e-8));
    // V21.0: Direct G-Buffer o0 Earth-locked concentric raindrop splash ripples (lit by headlights & streetlamps!)
    microN = ApplyGBufferRainRipples(microN, i.viewP, wetness, rain, dist, roadStr);

    float3 vcol2    = i.color0.xyz * 2.0;
    float3 albedo   = (baseTex.xyz * cb0[0].xyz) * vcol2;
    float3 specRGB  = (baseTex.w * cb0[1].xyz) * vcol2;
    float  shin     = cb0[1].w;

    float rainDark  = lerp(1.0, lerp(0.84, 0.38, wetness), wetFilm);
    albedo *= rainDark;

    float finalAO   = cb0[0].w * lerp(1.0, creviceAO, saturate(roadStr) * nearFade * (1.0 - wetness * 0.5));
    float farShinCap = lerp(56.0, 24.0, smoothstep(34.0, 115.0, dist));
    specRGB = specRGB * (1.0 + 0.55 * wetness) + (0.012 * wetness) * vcol2;
    shin    = lerp(shin, max(shin, farShinCap), wetness * wetness);

    o.o0 = float4(microN, i.viewP.z);
    o.o1 = float4(specRGB, shin);
    o.o2 = float4(albedo, finalAO);

    uint wetPacked = (uint)min(cb0[2].x * 4096.0, 16383.0);
    uint flagBit   = ((uint)cb0[3].x) & 1u;
    o.o3 = uint4(0u, 32u, wetPacked << 2, 8064u | (flagBit << 13));
    return o;
}
