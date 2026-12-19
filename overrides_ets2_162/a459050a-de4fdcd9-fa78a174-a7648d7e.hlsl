// OpenETS2Lighting V21.0 P2.5 Native G-Buffer (defattr) Override for ETS2 1.62
// Target: eut2.dif.spec.weight / .tg0 (a459050a-de4fdcd9-fa78a174-a7648d7e | 7cea1883...sm5x.fso)
//   1. Synthesizes tactile 3x3 Sobel asphalt stone micro-normals + crevice AO (14..52m fade + UV AA)
//   2. Per-material true-gloss rain wetness (t6.a + cb0[2].x + ol_p6.y, wet shin <= 58 -> zero lamp needles!)
//   3. V21.0 Earth-Locked Dual-Layer Concentric Raindrop Splash Ripples written DIRECTLY into G-Buffer o0
//      -> ETS2 native headlights (39305a30), brake lights & nearby streetlamps illuminate real water ripples!

cbuffer CB0 : register(b0) {
    float4 cb0[4];
};

cbuffer OLViewToWorld : register(b11) {
    float4 ol_v2w[11]; // rows 4, 5, 6 = ViewToWorld 3x3 rotation matrix (from 24f840f1)
};

cbuffer OLWorldCam : register(b12) {
    float4 ol_camCB[2]; // [0].xz = Earth world camera XZ in meters (from 1d656a5d/a761133a)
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

float2 SafeCamXZ_R(float period) {
    if (ol_p6.x < 0.5) return float2(0.0, 0.0);
    float2 c = ol_camCB[0].xz;
    uint2 expBits = asuint(c) & 0x7F800000u;
    if (any(expBits == 0x7F800000u)) return float2(0.0, 0.0);
    return WrapMod2_R(c, period);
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

float3 ApplyGBufferRainRipples(float3 baseN, float3 viewP, float2 uvFallback, float3 tanX, float3 tanY,
                               float wetness, float rain, float dist, float roadStr) {
    float ripFade = 1.0 - smoothstep(8.0, 28.0, dist);
    float ripAmt  = saturate(wetness * 1.45) * saturate(rain) * ripFade * saturate(roadStr);
    if (ripAmt <= 0.005) return baseN;

    float  tSec = ol_p7.y;
    float2 worldXZ;
    bool   useWorld = (ol_p7.z > 0.5);
    if (useWorld) {
        worldXZ = float2(dot(ol_v2w[4].xyz, viewP), dot(ol_v2w[6].xyz, viewP)) + SafeCamXZ_R(256.0);
    } else {
        worldXZ = uvFallback * 4.0;
    }
    float2 g0   = EvalRippleLayer(worldXZ, 1.50, 384.0, tSec, 1.7);
    float2 g1   = EvalRippleLayer(worldXZ + float2(5.3, 9.1), 2.25, 576.0, tSec * 1.18 + 0.37, 13.3);
    float2 grad = clamp((g0 * 0.72 + g1 * 0.52) * (0.115 * ripAmt), -0.12, 0.12);

    float3 ripOff = useWorld
        ? (ol_v2w[4].xyz * grad.x + ol_v2w[6].xyz * grad.y)
        : (tanX * grad.x + tanY * grad.y);
    return normalize(baseN + ripOff);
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
    float  lTL = Luma(t6.Sample(s0, i.uv0 - stepX - stepY).rgb);
    float  lT  = Luma(t6.Sample(s0, i.uv0         - stepY).rgb);
    float  lTR = Luma(t6.Sample(s0, i.uv0 + stepX - stepY).rgb);
    float  lL  = Luma(t6.Sample(s0, i.uv0 - stepX        ).rgb);
    float  lC  = Luma(baseTex.rgb);
    float  lR  = Luma(t6.Sample(s0, i.uv0 + stepX        ).rgb);
    float  lBL = Luma(t6.Sample(s0, i.uv0 - stepX + stepY).rgb);
    float  lB  = Luma(t6.Sample(s0, i.uv0         + stepY).rgb);
    float  lBR = Luma(t6.Sample(s0, i.uv0 + stepX + stepY).rgb);

    float3 N    = normalize(i.normV);
    float  dist = abs(i.viewP.z);

    bool   hasOL   = (ol_p0.x > 0.01);
    float  roadStr = hasOL ? clamp(ol_p6.w, 0.0, 2.0) : 0.0;
    float  rain    = hasOL ? saturate(ol_p6.y) : 0.0;

    float matMask  = saturate(cb0[2].x * 2.0);
    float wetness  = saturate((baseTex.w - 0.005) * (7.5 + 4.5 * rain)) * rain * matMask * saturate(roadStr);
    float wetFilm  = saturate(rain * 1.15) * matMask * saturate(roadStr);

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
    float3 microN     = normalize(N - tanX * clamp(gx * bumpGain, -0.22, 0.22)
                                    - tanY * clamp(gy * bumpGain, -0.22, 0.22));
    // V21.0: Direct G-Buffer o0 Earth-locked concentric raindrop splash ripples (lit by headlights & streetlamps!)
    microN = ApplyGBufferRainRipples(microN, i.viewP, i.uv0, tanX, tanY, wetness, rain, dist, roadStr);

    float3 vcol2    = i.color0.xyz * 2.0;
    float3 albedo   = (baseTex.xyz * cb0[0].xyz) * vcol2;
    float3 specRGB  = (baseTex.w * cb0[1].xyz) * vcol2;
    float  shin     = cb0[1].w;

    float rainDark  = lerp(1.0, lerp(0.84, 0.38, wetness), wetFilm);
    albedo *= rainDark;

    float finalAO   = cb0[0].w * lerp(1.0, creviceAO, saturate(roadStr) * nearFade * (1.0 - wetness * 0.5));
    specRGB = specRGB * (1.0 + 0.55 * wetness) + (0.012 * wetness) * vcol2;
    shin    = lerp(shin, max(shin, 58.0), wetness * wetness);

    o.o0 = float4(microN, i.viewP.z);
    o.o1 = float4(specRGB, shin);
    o.o2 = float4(albedo, finalAO);

    uint wetPacked = (uint)min(cb0[2].x * 4096.0, 16383.0);
    uint flagBit   = ((uint)cb0[3].x) & 1u;
    o.o3 = uint4(0u, 32u, wetPacked << 2, 8064u | (flagBit << 13));
    return o;
}
