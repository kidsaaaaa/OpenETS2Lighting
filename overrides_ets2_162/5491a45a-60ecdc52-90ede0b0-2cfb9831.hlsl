// OpenETS2Lighting V21.2 P2.5 Native G-Buffer (defattr) Override for ETS2 1.62
// Target: eut2.dif.spec.weight.weight.dif.spec.weight.clodblend (5491a45a-60ecdc52-90ede0b0-2cfb9831 | 160 rfx)
// Covers 160 New-DLC 2-layer clod-blended highway shoulders & terrain transitions (per-layer rain + V21.2 Zero-Latency VS CB0 Ripples)!

cbuffer CB0 : register(b0) {
    float4 cb0[7];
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
SamplerState s1 : register(s1);

Texture2D<float4> t0 : register(t0); // Layer 1 diffuse + gloss
Texture2D<float4> t6 : register(t6); // Layer 0 diffuse + gloss

struct PSIn {
    float4 color0 : COLOR0;    // xyz=vertex tint (1x!), w=layer blend
    float4 svPos  : SV_Position;
    float4 clodC  : TEXCOORD0; // xyz=clod albedo fallback, w=clod spec
    float3 normV  : TEXCOORD1;
    float3 viewP  : TEXCOORD2;
    float4 uv01   : TEXCOORD3; // xy=layer0 UV (t6), zw=layer1 UV (t0)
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

    float2 dUVx  = ddx(i.uv01.xy);
    float2 dUVy  = ddy(i.uv01.xy);
    float2 stepX = (length(dUVx) > 1e-6) ? dUVx : float2(1.0 / 512.0, 0.0);
    float2 stepY = (length(dUVy) > 1e-6) ? dUVy : float2(0.0, 1.0 / 512.0);

    float4 tex0  = t6.Sample(s0, i.uv01.xy);
    float4 tex1  = t0.Sample(s1, i.uv01.zw);
    float  g0AA  = max(t6.SampleBias(s0, i.uv01.xy, 1.8).w * 0.95, t6.SampleBias(s0, i.uv01.xy, 3.0).w * 1.10);
    float  g1AA  = max(t0.SampleBias(s1, i.uv01.zw, 1.8).w * 0.95, t0.SampleBias(s1, i.uv01.zw, 3.0).w * 1.10);

    float lL = Luma(t6.Sample(s0, i.uv01.xy - stepX).rgb);
    float lR = Luma(t6.Sample(s0, i.uv01.xy + stepX).rgb);
    float lT = Luma(t6.Sample(s0, i.uv01.xy - stepY).rgb);
    float lB = Luma(t6.Sample(s0, i.uv01.xy + stepY).rgb);
    float lC = Luma(tex0.rgb);

    float  nLen2    = dot(i.normV, i.normV);
    float3 N        = (nLen2 > 1e-8) ? (i.normV * rsqrt(nLen2)) : float3(0.0, 1.0, 0.0);
    float  dist     = abs(i.viewP.z);
    float  blend    = i.color0.w;
    bool   hasOL    = (ol_p0.x > 0.01);
    float  roadStr  = hasOL ? clamp(ol_p6.w, 0.0, 2.0) : 0.0;
    float  rain     = hasOL ? saturate(ol_p6.y) : 0.0;
    float  wetDep   = (hasOL && ol_p8.y > 0.5) ? max(rain, saturate(ol_p10.x)) : rain;
    float  wetDrive = max(rain, wetDep * 0.92);
    float  nearFade = 1.0 - smoothstep(14.0, 52.0, dist);
    float  aaBlend  = lerp(0.30, 0.95, smoothstep(14.0, 56.0, dist));

    float mask0 = saturate(cb0[2].x * 2.0);
    float mask1 = saturate(cb0[2].y * 2.0);
    float effG0 = lerp(tex0.w, max(tex0.w, g0AA), aaBlend);
    float effG1 = lerp(tex1.w, max(tex1.w, g1AA), aaBlend);
    float wet0  = saturate((effG0 - 0.005) * (7.2 + 5.2 * wetDep)) * wetDrive * mask0 * saturate(roadStr);
    float wet1  = saturate((effG1 - 0.005) * (7.2 + 5.2 * wetDep)) * wetDrive * mask1 * saturate(roadStr);
    float film0 = saturate(wetDrive * 1.12) * mask0 * saturate(roadStr);
    float film1 = saturate(wetDrive * 1.12) * mask1 * saturate(roadStr);

    // Exact 5491a45a.asm layer blend + clodblend (lines 48..64, 1x vertex tint!)
    float3 alb0 = (tex0.xyz * cb0[0].xyz) * i.color0.xyz * lerp(1.0, lerp(0.84, 0.38, wet0), film0);
    float3 alb1 = (tex1.xyz * cb0[6].xyz) * i.color0.xyz * lerp(1.0, lerp(0.84, 0.38, wet1), film1);
    float3 spc0 = (tex0.w * cb0[1].xyz) * i.color0.xyz * (1.0 + 0.55 * wet0) + (0.012 * wet0) * i.color0.xyz;
    float3 spc1 = (tex1.w * cb0[5].xyz) * i.color0.xyz * (1.0 + 0.55 * wet1) + (0.012 * wet1) * i.color0.xyz;
    float  farShinCap = lerp(56.0, 24.0, smoothstep(34.0, 115.0, dist));
    float  shn0 = lerp(cb0[1].w, max(cb0[1].w, farShinCap), wet0 * wet0);
    float  shn1 = lerp(cb0[5].w, max(cb0[5].w, farShinCap), wet1 * wet1);

    float3 bAlb  = lerp(alb0, alb1, blend);
    float3 bSpec = lerp(spc0, spc1, blend);
    float  bShin = lerp(shn0, shn1, blend);

    float  clodT     = cb0[4].x;
    float3 finalAlb  = lerp(bAlb,  i.clodC.xyz, clodT);
    float3 finalSpec = lerp(bSpec, i.clodC.www * i.color0.xyz, clodT);

    float  wetBlend = lerp(wet0, wet1, blend);
    float3 scrR     = float3(1.0, 0.0, 0.0) - N * N.x;
    float3 scrD     = float3(0.0, -1.0, 0.0) - N * (-N.y);
    float3 tanX     = (dot(scrR, scrR) > 1e-4) ? normalize(scrR) : float3(1.0, 0.0, 0.0);
    float3 tanY     = (dot(scrD, scrD) > 1e-4) ? normalize(scrD) : float3(0.0, -1.0, 0.0);
    float  uvDamp   = 1.0 / (1.0 + max(length(dUVx), length(dUVy)) * 18.0);
    float  bumpGain = roadStr * nearFade * uvDamp * (1.0 - wetBlend * 0.85) * (1.0 - blend * 0.65) * 0.72;
    float3 microNraw = N - tanX * clamp((lR - lL) * bumpGain, -0.20, 0.20)
                         - tanY * clamp((lB - lT) * bumpGain, -0.20, 0.20);
    float3 microN    = microNraw * rsqrt(max(dot(microNraw, microNraw), 1e-8));

    float ripAmt = saturate(wetBlend * 1.60) * rain * (1.0 - smoothstep(7.0, 22.0, dist)) * saturate(roadStr);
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

    float creviceAO = saturate(1.0 + clamp((lC - 0.25 * (lL + lR + lT + lB)) * 1.6, -0.14, 0.05));
    float finalAO   = cb0[0].w * lerp(1.0, creviceAO, saturate(roadStr) * nearFade * (1.0 - blend * 0.65));

    o.o0 = float4(microN, i.viewP.z);
    o.o1 = float4(finalSpec, bShin);
    o.o2 = float4(finalAlb, finalAO);

    float wetField  = lerp(cb0[2].x, cb0[2].y, blend);
    uint  wetPacked = (uint)min(wetField * 4096.0, 16383.0);
    uint  flagBit   = ((uint)cb0[3].x) & 1u;
    o.o3 = uint4(0u, 32u, wetPacked << 2, 8064u | (flagBit << 13));
    return o;
}
