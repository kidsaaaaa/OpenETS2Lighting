// OpenETS2Lighting Stage-2/3 Native Engine Override for ETS2 1.62
// Target: def.tonemap Color-Correction-ON Variant (4b560ac1-f93ee82e-fb6a77c8-74c683b7)
// Exact contract: CB0[14], s0, s1, t0 (Linear HDR enhanced by Stage-3 SSGI+SSR!), t1 (Bloom), t12 (normDepth).
// Outputs LINEAR [0..1] into ETS2's hardware _SRGB render target (fmt=29)!

cbuffer CB0 : register(b0) {
    float4 cb0[14];
};

cbuffer OLStage2 : register(b13) {
    float4 ol_p0; // x=sunKeyBoost, y=ambientFill, z=skyIBLStrength, w=albedoDepth
    float4 ol_p1; // x=contactAO, y=specIBL, z=clearcoat, w=wetRoadDarken
    float4 ol_p2; // x=exposure, y=bloomScale, z=highlightShoulder, w=contrast
    float4 ol_p3; // x=saturation, y=temperature, z=tint, w=foliageNatural
    float4 ol_p4; // x=fogClear, y=sunScatter, z=stage3Active, w=splitPos (0=off)
    float4 ol_p5; // x=useTonyMcMapface (1=Tony 48^3 3D LUT, 0=AgX), y=useUE5Atmo, z=useVBGI, w=reserved
};

SamplerState s0     : register(s0);
SamplerState s1     : register(s1);
SamplerState s_tony : register(s15);

Texture2D<float4> g_hdrScene  : register(t0);
Texture2D<float4> g_hdrBloom  : register(t1);
Texture2D<float4> g_normDepth : register(t12);
Texture3D<float4> g_tonyLUT   : register(t15); // Official MIT h3r2tic/tony-mc-mapface 48x48x48 R9G9B9E5 3D LUT!

struct PSIn {
    float4 svPos : SV_Position;
    float4 uv0   : TEXCOORD0;
    float3 uv7   : TEXCOORD7; // xy = AA offset, z = native eye-adaptation exposure
};

float Luma(float3 c) {
    return dot(c, float3(0.212646, 0.715332, 0.072205));
}

float3 AgXDefaultContrastApprox(float3 x) {
    float3 x2 = x * x;
    float3 x4 = x2 * x2;
    return + 15.5     * x4 * x2
           - 40.14    * x4 * x
           + 31.96    * x4
           - 6.868    * x2 * x
           + 0.4298   * x2
           + 0.1191   * x
           - 0.00232;
}

float3 CinemaAgX_Linear(float3 val, float pShoulder, float pContrast, float pSaturation) {
    static const float3x3 agx_mat = float3x3(
        0.842479062253094, 0.0784335999999992, 0.0792237451477643,
        0.0423282422610123, 0.878468636469772, 0.0791661274605434,
        0.0423756549057051, 0.0784336, 0.879142973793104
    );
    static const float3x3 agx_mat_inv = float3x3(
         1.19687900512017,  -0.0980208811401368, -0.0990297440797205,
        -0.0528968517574562,  1.15190312990417,  -0.0989611768448433,
        -0.0529716355144438, -0.0980434501171241,  1.15107367264116
    );

    // V17 Sony FX6 / Real-Dashcam Luminous Filmic AgX Window (-11.35 .. +4.45 EV):
    // Bright airy exterior through truck windshield, silky unclipped overcast/sunny sky, zero black crush!
    const float min_ev = -11.35;
    const float max_ev =   4.45;

    val = max(val, 1e-6);

    float lumPre  = max(Luma(val), 1e-6);
    float lumComp = lumPre / (1.0 + lumPre / max(pShoulder, 2.0));
    val *= (lumComp / lumPre);

    float3 x = mul(agx_mat, val);
    x = clamp(log2(max(x, 1e-6)), min_ev, max_ev);
    x = (x - min_ev) / (max_ev - min_ev);

    x = AgXDefaultContrastApprox(x);
    x = mul(agx_mat_inv, x);

    float3 srgbAgX = saturate(x);

    // V16 Optical Print Contrast (deep rich shadow density, punchy sunlit midtones, radiant unclipped sky!)
    float baseLum     = dot(srgbAgX, float3(0.2126, 0.7152, 0.0722));
    float contrastExp = lerp(clamp(pContrast, 0.75, 1.55), 1.0, smoothstep(0.56, 0.92, baseLum));
    srgbAgX = pow(max(srgbAgX, 1e-6), contrastExp);

    float hiAir = smoothstep(0.76, 0.98, baseLum);
    srgbAgX = saturate(srgbAgX * lerp(1.0, 1.022, hiAir));

    // V17 True Real-Camera Neutral-Earthy Selective Color Science (matches real European dashcam footage!):
    // Restores authentic muted greens/yellows without dulling vivid vehicle LEDs or crisp sky photography!
    float luma      = dot(srgbAgX, float3(0.2126, 0.7152, 0.0722));
    float acidLime  = saturate((srgbAgX.g - srgbAgX.b * 1.32) * 2.4) * smoothstep(0.05, 0.24, srgbAgX.g - srgbAgX.r * 0.96);
    float warmMud   = saturate((min(srgbAgX.r, srgbAgX.g) - srgbAgX.b) * 2.0) * (1.0 - smoothstep(0.55, 0.90, luma));
    float blueSky   = saturate((srgbAgX.b - max(srgbAgX.r, srgbAgX.g * 0.94)) * 2.6);
    float targetSat = pSaturation * (1.0 - acidLime * 0.24 - warmMud * 0.10) + blueSky * 0.04;
    float hiRoll    = smoothstep(0.80, 0.98, luma) * (1.0 - blueSky * 0.45);
    float satBoost  = lerp(targetSat, lerp(1.0, targetSat, 0.40), hiRoll);
    srgbAgX = saturate(lerp(float3(luma, luma, luma), srgbAgX, satBoost));

    float3 lo = srgbAgX / 12.92;
    float3 hi = pow((srgbAgX + 0.055) / 1.055, 2.4);
    return lerp(lo, hi, step(0.04045, srgbAgX));
}

// V19 Official MIT Tony McMapface 48x48x48 3D LUT Perceptual Display Transform (h3r2tic/tony-mc-mapface)!
// Models Helmholtz-Kohlrausch & Bezold-Brucke human color perception: silky natural highlight desaturation,
// crisp camera midtone separation, zero yellow/pink sky clipping! Outputs LINEAR [0..1] for hardware _SRGB RT.
float3 TonyMcMapface_Linear(float3 val, float pShoulder, float pContrast, float pSaturation) {
    val = max(val, 0.0);
    float lumPre  = max(Luma(val), 1e-6);
    float lumComp = lumPre / (1.0 + lumPre / max(pShoulder, 2.0));
    val *= (lumComp / lumPre);

    // Official h3r2tic/tony-mc-mapface lookup formula (MIT)
    float3 encoded = val / (val + 1.0);
    const float LUT_DIMS = 48.0;
    float3 uv = encoded * ((LUT_DIMS - 1.0) / LUT_DIMS) + 0.5 / LUT_DIMS;
    float3 lin = saturate(g_tonyLUT.SampleLevel(s_tony, uv, 0).rgb);

    // Subtle photographic print contrast + real-camera selective green/yellow calibration in sRGB perceptual space
    float3 srgb = lerp(lin * 12.92, 1.055 * pow(max(lin, 1e-6), 1.0 / 2.4) - 0.055, step(0.0031308, lin));
    float  baseL = dot(srgb, float3(0.2126, 0.7152, 0.0722));
    float  cExp  = lerp(clamp(pContrast, 0.75, 1.55), 1.0, smoothstep(0.58, 0.94, baseL));
    srgb = pow(max(srgb, 1e-6), cExp);

    float luma      = dot(srgb, float3(0.2126, 0.7152, 0.0722));
    float acidLime  = saturate((srgb.g - srgb.b * 1.32) * 2.4) * smoothstep(0.05, 0.24, srgb.g - srgb.r * 0.96);
    float warmMud   = saturate((min(srgb.r, srgb.g) - srgb.b) * 2.0) * (1.0 - smoothstep(0.55, 0.90, luma));
    float blueSky   = saturate((srgb.b - max(srgb.r, srgb.g * 0.94)) * 2.6);
    float targetSat = pSaturation * (1.0 - acidLime * 0.22 - warmMud * 0.08) + blueSky * 0.04;
    float hiRoll    = smoothstep(0.82, 0.98, luma) * (1.0 - blueSky * 0.45);
    float satBoost  = lerp(targetSat, lerp(1.0, targetSat, 0.45), hiRoll);
    srgb = saturate(lerp(float3(luma, luma, luma), srgb, satBoost));

    float3 lo = srgb / 12.92;
    float3 hi = pow((srgb + 0.055) / 1.055, 2.4);
    return lerp(lo, hi, step(0.04045, srgb));
}

// Faithful ETS2-style soft Reinhard shoulder for Left Side of Live Split-Screen Comparison!
float3 VanillaApprox_Linear(float3 x) {
    x = max(x, 0.0);
    return saturate(x / (x + 0.72));
}

float3 SafeHDR3(float3 v, float3 fallback) {
    uint3 expBits = asuint(v) & 0x7F800000u;
    return all(expBits != 0x7F800000u) ? max(v, 0.0) : fallback;
}

float4 main(PSIn i) : SV_Target {
    bool  hasOL        = (ol_p2.x > 0.01);
    float pExposure    = hasOL ? ol_p2.x : 1.02;
    float pBloom       = hasOL ? ol_p2.y : 0.45;
    float pShoulder    = hasOL ? ol_p2.z : 38.0;
    float pContrast    = hasOL ? ol_p2.w : 1.13;
    float pSaturation  = hasOL ? ol_p3.x : 0.98;
    float pTemperature = hasOL ? ol_p3.y : -0.02;
    float pTint        = hasOL ? ol_p3.z : 0.00;
    float pSplitPos    = hasOL ? ol_p4.w : 0.00;

    int2 px = int2(((1.0 / cb0[1].zw) * cb0[1].xy) * i.uv0.xy);
    float linearZ = g_normDepth.Load(int3(px, 0)).w;

    float3 hdr = SafeHDR3(g_hdrScene.Sample(s0, i.uv0.xy).rgb, float3(0.0, 0.0, 0.0));
    float exposure = max(i.uv7.z * cb0[6].x, 0.0);

    // Extended Karis Specular Anti-Aliasing (stabilizes mid/far chrome, guardrails & road sign shimmer down to -2.2m!)
    if (linearZ < -2.2) {
        float k = exposure * cb0[13].x;
        float maxC = max(hdr.r, max(hdr.g, hdr.b));
        float w0 = 0.5 / (k * maxC + 1.0);

        float2 offA = i.uv7.xy * float2(1.0, 0.5);
        float2 offB = i.uv7.xy * float2(0.5, -1.0);
        float3 s1c = SafeHDR3(g_hdrScene.SampleLevel(s0, i.uv0.xy + offA, 0).rgb, hdr);
        float3 s2c = SafeHDR3(g_hdrScene.SampleLevel(s0, i.uv0.xy - offA, 0).rgb, hdr);
        float3 s3c = SafeHDR3(g_hdrScene.SampleLevel(s0, i.uv0.xy + offB, 0).rgb, hdr);
        float3 s4c = SafeHDR3(g_hdrScene.SampleLevel(s0, i.uv0.xy - offB, 0).rgb, hdr);

        float w1 = 0.125 / (k * max(s1c.r, max(s1c.g, s1c.b)) + 1.0);
        float w2 = 0.125 / (k * max(s2c.r, max(s2c.g, s2c.b)) + 1.0);
        float w3 = 0.125 / (k * max(s3c.r, max(s3c.g, s3c.b)) + 1.0);
        float w4 = 0.125 / (k * max(s4c.r, max(s4c.g, s4c.b)) + 1.0);

        float3 filtered = hdr * w0 + s1c * w1 + s2c * w2 + s3c * w3 + s4c * w4;
        float maxF = max(filtered.r, max(filtered.g, filtered.b));
        filtered /= max(1.0 - k * maxF, 1e-4);

        float blend = saturate((abs(linearZ) - 2.2) * 0.075) * saturate(maxC * exposure * 2.0);
        hdr = lerp(hdr, filtered, blend);
    }

    hdr = SafeHDR3(hdr, float3(0.0, 0.0, 0.0));

    // Exact scotopic night vision blue-desaturation
    float lum = Luma(hdr);
    float nightBlend = saturate((lum - cb0[4].x) * cb0[4].y);
    hdr = lerp(lum * cb0[5].xyz, hdr, nightBlend);

    float3 bloom = g_hdrBloom.Sample(s1, i.uv0.xy).rgb;

    // Live Split-Screen divider & Left = Vanilla comparison!
    float normX = i.uv0.x / max(cb0[1].z, 1e-5);
    if (pSplitPos > 0.01) {
        if (abs(normX - pSplitPos) < 0.0012) {
            return float4(0.95, 0.72, 0.10, 1.0);
        }
        if (normX < pSplitPos) {
            float3 vanHDR = max(hdr * exposure + bloom, 0.0);
            return float4(VanillaApprox_Linear(vanHDR), 1.0);
        }
    }

    // Exact linear exposure scaling (works across all ETS2 physical lux ranges 1e-5..100 without strobing!)
    float3 exposedHDR = max(hdr * (exposure * pExposure) + bloom * pBloom, 0.0);

    // V17 True Real-Camera 6200K Clean Neutral-Cool Optical White Balance (ZERO fake warm-yellow cast!)
    float3 wb = float3(
        0.984 * (1.0 + pTemperature * 0.25 + pTint * 0.08),
        0.995 * (1.0 - pTint * 0.14),
        1.021 * (1.0 - pTemperature * 0.25 + pTint * 0.08)
    );
    exposedHDR = max(exposedHDR * wb, 0.0);

    bool useTony = (!hasOL || ol_p5.x >= 0.5) && (Luma(g_tonyLUT.SampleLevel(s_tony, float3(0.5, 0.5, 0.5), 0).rgb) > 0.05);
    float3 mappedLinear = useTony
        ? TonyMcMapface_Linear(exposedHDR, pShoulder, pContrast, pSaturation)
        : CinemaAgX_Linear(exposedHDR, pShoulder, pContrast, pSaturation);
    return float4(saturate(mappedLinear), 1.0);
}
