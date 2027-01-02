// OpenETS2Lighting V21.2 P2.5 Native G-Buffer (defattr) Override for ETS2 1.62
// Target: eut2.dif.spec.weight.a.clodblend (0979e750-067bbe6c-d4dd47e8-e9dbd827 | 256 rfx)
// Covers 256 alpha-cutout clod-blended road/terrain variants with micro-normals, rain wetness & V21.2 Zero-Latency VS CB0 Ripples!

cbuffer CB0 : register(b0) {
    float4 cb0[6];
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
    float4 ol_p6;
    float4 ol_p7;
    float4 ol_p8;
    float4 ol_p9;
    float4 ol_p10;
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

float Luma(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }
float2 WrapMod2_R(float2 x, float period) { return x - floor(x * (1.0 / period)) * period; }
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
    float2 p = worldXZ * cellScale;
    float2 cell = floor(p);
    float2 f = frac(p);
    float2 base = cell + step(0.5, f) - 1.0;
    float2 grad = float2(0.0, 0.0);
    [unroll]
    for (int dy = 0; dy <= 1; ++dy) {
        [unroll]
        for (int dx = 0; dx <= 1; ++dx) {
            float2 c = base + float2(dx, dy);
            float2 rnd = Hash22_R(WrapMod2_R(c, period) + seed);
            float  cyc = frac(tSec * (0.85 + rnd.x * 0.55) + rnd.y);
            float2 d   = p - (c + float2(0.22, 0.22) + rnd * 0.56);
            float  r   = length(d) + 1e-4;
            float  dr  = r - cyc * 0.52;
            float  env = exp(-dr * dr * 42.0) * (1.0 - cyc) * smoothstep(0.0, 0.08, cyc) * smoothstep(0.56, 0.36, r);
            grad += (d / r) * (cos(dr * 28.0) * env);
        }
    }
    return grad;
}

PSOut main(PSIn i) {
    PSOut o;

    // Unconditional top-of-main derivatives & samples BEFORE discard (ZERO X4121 warnings!)
    float2 dUVx   = ddx(i.uv0);
    float2 dUVy   = ddy(i.uv0);
    float2 stepX  = (length(dUVx) > 1e-6) ? dUVx : float2(1.0 / 512.0, 0.0);
    float2 stepY  = (length(dUVy) > 1e-6) ? dUVy : float2(0.0, 1.0 / 512.0);
    float4 baseTex = t6.Sample(s0, i.uv0);
    float  glossM1 = t6.SampleBias(s0, i.uv0, 1.8).w;
    float  glossM2 = t6.SampleBias(s0, i.uv0, 3.0).w;
    float  lL = Luma(t6.Sample(s0, i.uv0 - stepX).rgb);
    float  lR = Luma(t6.Sample(s0, i.uv0 + stepX).rgb);
    float  lT = Luma(t6.Sample(s0, i.uv0 - stepY).rgb);
    float  lB = Luma(t6.Sample(s0, i.uv0 + stepY).rgb);
    float  lC = Luma(baseTex.rgb);

    if (baseTex.w * i.color0.w < 0.049988) discard;

    float  nLen2    = dot(i.normV, i.normV);
    float3 N        = (nLen2 > 1e-8) ? (i.normV * rsqrt(nLen2)) : float3(0.0, 1.0, 0.0);
    float  dist     = abs(i.viewP.z);
    bool   hasOL    = (ol_p0.x > 0.01);
    float  roadStr  = hasOL ? clamp(ol_p6.w, 0.0, 2.0) : 0.0;
    float  rain     = hasOL ? saturate(ol_p6.y) : 0.0;
    float  wetDep   = (hasOL && ol_p8.y > 0.5) ? max(rain, saturate(ol_p10.x)) : rain;
    float  wetDrive = max(rain, wetDep * 0.92);
    float  nearFade = 1.0 - smoothstep(14.0, 52.0, dist);

    float matMask  = saturate(cb0[2].x * 2.0);
    float aaGloss  = max(glossM1 * 0.95, glossM2 * 1.10);
    float baseGAA  = lerp(baseTex.w, max(baseTex.w, aaGloss), lerp(0.30, 0.95, smoothstep(14.0, 56.0, dist)));
    float effGloss = lerp(baseGAA, cb0[4].w, cb0[5].x);
    float wetness  = saturate((effGloss - 0.005) * (7.2 + 5.2 * wetDep)) * wetDrive * matMask * saturate(roadStr);
    float wetFilm  = saturate(wetDrive * 1.12) * matMask * saturate(roadStr);

    float3 scrR     = float3(1.0, 0.0, 0.0) - N * N.x;
    float3 scrD     = float3(0.0, -1.0, 0.0) - N * (-N.y);
    float3 tanX     = (dot(scrR, scrR) > 1e-4) ? normalize(scrR) : float3(1.0, 0.0, 0.0);
    float3 tanY     = (dot(scrD, scrD) > 1e-4) ? normalize(scrD) : float3(0.0, -1.0, 0.0);
    float  uvDamp   = 1.0 / (1.0 + max(length(dUVx), length(dUVy)) * 18.0);
    float  bumpGain = roadStr * nearFade * uvDamp * (1.0 - wetness * 0.85) * 0.65;
    float3 microNraw = N - tanX * clamp((lR - lL) * bumpGain, -0.20, 0.20)
                         - tanY * clamp((lB - lT) * bumpGain, -0.20, 0.20);
    float3 microN    = microNraw * rsqrt(max(dot(microNraw, microNraw), 1e-8));

    float ripAmt = saturate(wetness * 1.60) * rain * (1.0 - smoothstep(7.0, 22.0, dist)) * saturate(roadStr);
    if (ripAmt > 0.005) {
        float3 R0, R1, R2, t;
        if (ExtractRoadMV(R0, R1, R2, t)) {
            float nLocalY = microN.x * R0.y + microN.y * R1.y + microN.z * R2.y;
            float gndMask = smoothstep(0.35, 0.65, nLocalY);
            if (gndMask > 0.01) {
                float3 dv      = i.viewP - t;
                float3 pLocal  = dv.x * R0 + dv.y * R1 + dv.z * R2;
                float2 worldXZ = WrapMod2_R(pLocal.xz, 256.0);
                float3 axisX   = float3(R0.x, R1.x, R2.x);
                float3 axisZ   = float3(R0.z, R1.z, R2.z);
                float2 g0      = EvalRippleLayer(worldXZ, 1.50, 384.0, ol_p7.y, 1.7);
                float2 g1      = EvalRippleLayer(worldXZ + float2(5.3, 9.1), 2.25, 576.0, ol_p7.y * 1.18 + 0.37, 13.3);
                float2 grad    = clamp((g0 * 0.72 + g1 * 0.52) * (0.052 * ripAmt * gndMask), -0.055, 0.055);
                float3 rn      = microN + axisX * grad.x + axisZ * grad.y;
                microN = rn * rsqrt(max(dot(rn, rn), 1e-8));
            }
        }
    }

    float3 vcol2   = i.color0.xyz * 2.0;
    float3 rawSpec = lerp(baseTex.w * cb0[1].xyz, cb0[4].www * cb0[1].xxx, cb0[5].x) * vcol2;
    float3 rawAlb  = lerp(baseTex.xyz * cb0[0].xyz, cb0[4].xyz, cb0[5].x) * vcol2;
    float  shin    = cb0[1].w;

    float3 albedo     = rawAlb * lerp(1.0, lerp(0.84, 0.38, wetness), wetFilm);
    float3 specRGB    = rawSpec * (1.0 + 0.55 * wetness) + (0.012 * wetness) * vcol2;
    float  farShinCap = lerp(56.0, 24.0, smoothstep(34.0, 115.0, dist));
    shin              = lerp(shin, max(shin, farShinCap), wetness * wetness);

    float creviceAO = saturate(1.0 + clamp((lC - 0.25 * (lL + lR + lT + lB)) * 1.5, -0.14, 0.05));
    float finalAO   = cb0[0].w * lerp(1.0, creviceAO, saturate(roadStr) * nearFade);

    o.o0 = float4(microN, i.viewP.z);
    o.o1 = float4(specRGB, shin);
    o.o2 = float4(albedo, finalAO);

    uint wetPacked = (uint)min(cb0[2].x * 4096.0, 16383.0);
    uint flagBit   = ((uint)cb0[3].x) & 1u;
    o.o3 = uint4(0u, 32u, wetPacked << 2, 8064u | (flagBit << 13));
    return o;
}
