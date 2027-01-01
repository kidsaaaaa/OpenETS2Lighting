// OpenETS2Lighting - Auto-Exposure Eye Adaptation, Karis Anti-Firefly Multi-Mip Bloom,
// and Filmic ACES / AgX / Khronos PBR Neutral Tonemapping + Color Grading
#include "common.hlsl"

Texture2D g_tex0 : register(t0);
Texture2D g_tex1 : register(t1);
Texture2D g_tex2 : register(t2);

float SafeFinite1_HDR(float v, float fb) {
    return ((asuint(v) & 0x7F800000u) != 0x7F800000u) ? v : fb;
}

float3 SafeFinite3_HDR(float3 v, float3 fb) {
    uint3 e = asuint(v) & 0x7F800000u;
    return all(e != 0x7F800000u) ? v : fb;
}

// -----------------------------------------------------------------------------
// PASS 4: Auto-Exposure Luminance Downsample & Exponential Temporal Adaptation
// -----------------------------------------------------------------------------
float4 PS_LumInit(VSOut i) : SV_Target {
    // Center-weighted log-luminance (focuses more on road ahead & less on bright sky edges)
    float3 c = SafeFinite3_HDR(max(g_tex0.SampleLevel(g_linearClamp, i.uv, 0).rgb, 0.0), 0.18);
    if (g_flags0.z > 0.5) c = SRGBToLinear(c);
    float lum = max(Luminance(c), 1e-4);
    float2 centered = i.uv * 2.0 - 1.0;
    float weight = lerp(0.55, 1.35, saturate(1.0 - dot(centered, centered) * 0.65));
    float logLum = log2(clamp(lum, 0.015, 16.0)) * weight;
    return float4(logLum, weight, 0.0, 1.0);
}

float4 PS_LumAdapt(VSOut i) : SV_Target {
    // Average 64x64 grid via 8x8 bilinear taps (covers full 64x64 smoothly)
    float sumLog = 0.0;
    float sumW = 0.0;
    [unroll]
    for (int y = 0; y < 8; ++y) {
        [unroll]
        for (int x = 0; x < 8; ++x) {
            float2 uv = (float2(x, y) + 0.5) / 8.0;
            float2 s = g_tex0.SampleLevel(g_linearClamp, uv, 0).rg;
            sumLog += SafeFinite1_HDR(s.x, 0.0);
            sumW += max(SafeFinite1_HDR(s.y, 1e-4), 1e-4);
        }
    }
    float avgLum = exp2(sumLog / max(sumW, 1e-4));
    float keyValue = 0.16; // Conservative middle-gray target (avoid over-brightening overcast/rainy scenes)
    float minExp = max(g_hdrParams1.x, 0.05);
    float maxExp = max(g_hdrParams1.y, minExp);
    float targetExp = clamp(keyValue / max(avgLum, 0.03), minExp, maxExp);

    float prevExp = g_tex1.SampleLevel(g_pointClamp, float2(0.5, 0.5), 0).r;
    bool  prevFinite = ((asuint(prevExp) & 0x7F800000u) != 0x7F800000u);
    // V22.5 Fix: Check g_bloomParams.w (m_lumAdaptValid) & exact IEEE-754 finiteness (catches +Inf AND fresh re-enable!)
    if (g_bloomParams.w < 0.5 || g_flags0.w < 0.5 || !prevFinite || prevExp <= 0.001 || prevExp > 64.0) {
        return float4(targetExp, targetExp, targetExp, 1.0);
    }

    float speed = max(g_hdrParams0.w, 0.1);
    float dt = g_flags1.x;
    float adapted = prevExp + (targetExp - prevExp) * (1.0 - exp(-dt * speed));
    return float4(adapted, adapted, adapted, 1.0);
}

// -----------------------------------------------------------------------------
// PASS 5: Anti-Firefly Karis-Average Bloom Brightpass, Downsample & Tent Upsample
// -----------------------------------------------------------------------------
float3 SoftThreshold(float3 c, float threshold, float knee) {
    float br = max(c.r, max(c.g, c.b));
    float soft = br - threshold + knee;
    soft = clamp(soft, 0.0, 2.0 * knee);
    soft = (soft * soft) / max(4.0 * knee, 1e-5);
    float contrib = max(soft, br - threshold) / max(br, 1e-5);
    return c * max(contrib, 0.0);
}

float4 PS_BloomBright(VSOut i) : SV_Target {
    float2 t = g_resolution.zw;
    float expScale = (g_hdrParams0.y > 0.5) ? g_tex1.SampleLevel(g_pointClamp, float2(0.5, 0.5), 0).r : 1.0;
    expScale *= exp2(g_hdrParams0.z);

    // 4-tap Karis-weighted average to kill single-pixel specular fireflies (V22.5: NaN/Inf safe!)
    float3 c0 = SafeFinite3_HDR(max(g_tex0.SampleLevel(g_linearClamp, i.uv + float2(-t.x, -t.y), 0).rgb, 0.0), 0.0);
    float3 c1 = SafeFinite3_HDR(max(g_tex0.SampleLevel(g_linearClamp, i.uv + float2( t.x, -t.y), 0).rgb, 0.0), 0.0);
    float3 c2 = SafeFinite3_HDR(max(g_tex0.SampleLevel(g_linearClamp, i.uv + float2(-t.x,  t.y), 0).rgb, 0.0), 0.0);
    float3 c3 = SafeFinite3_HDR(max(g_tex0.SampleLevel(g_linearClamp, i.uv + float2( t.x,  t.y), 0).rgb, 0.0), 0.0);
    if (g_flags0.z > 0.5) {
        c0 = SRGBToLinear(c0);
        c1 = SRGBToLinear(c1);
        c2 = SRGBToLinear(c2);
        c3 = SRGBToLinear(c3);
    }
    c0 *= expScale;
    c1 *= expScale;
    c2 *= expScale;
    c3 *= expScale;

    c0 = SoftThreshold(min(c0, 12.0), g_bloomParams.x, g_bloomParams.y);
    c1 = SoftThreshold(min(c1, 12.0), g_bloomParams.x, g_bloomParams.y);
    c2 = SoftThreshold(min(c2, 12.0), g_bloomParams.x, g_bloomParams.y);
    c3 = SoftThreshold(min(c3, 12.0), g_bloomParams.x, g_bloomParams.y);

    float w0 = 1.0 / (1.0 + Luminance(c0));
    float w1 = 1.0 / (1.0 + Luminance(c1));
    float w2 = 1.0 / (1.0 + Luminance(c2));
    float w3 = 1.0 / (1.0 + Luminance(c3));

    float3 res = (c0 * w0 + c1 * w1 + c2 * w2 + c3 * w3) / max(w0 + w1 + w2 + w3, 1e-4);
    return float4(res, 1.0);
}

// CoD:AW 13-tap Jimenez Downsample
float4 PS_BloomDownsample(VSOut i) : SV_Target {
    float2 t = g_passParams.zw;
    float3 a = g_tex0.SampleLevel(g_linearClamp, i.uv + float2(-2*t.x,  2*t.y), 0).rgb;
    float3 b = g_tex0.SampleLevel(g_linearClamp, i.uv + float2( 0.0,    2*t.y), 0).rgb;
    float3 c = g_tex0.SampleLevel(g_linearClamp, i.uv + float2( 2*t.x,  2*t.y), 0).rgb;
    float3 d = g_tex0.SampleLevel(g_linearClamp, i.uv + float2(-2*t.x,  0.0  ), 0).rgb;
    float3 e = g_tex0.SampleLevel(g_linearClamp, i.uv,                          0).rgb;
    float3 f = g_tex0.SampleLevel(g_linearClamp, i.uv + float2( 2*t.x,  0.0  ), 0).rgb;
    float3 g = g_tex0.SampleLevel(g_linearClamp, i.uv + float2(-2*t.x, -2*t.y), 0).rgb;
    float3 h = g_tex0.SampleLevel(g_linearClamp, i.uv + float2( 0.0,   -2*t.y), 0).rgb;
    float3 k = g_tex0.SampleLevel(g_linearClamp, i.uv + float2( 2*t.x, -2*t.y), 0).rgb;
    float3 j = g_tex0.SampleLevel(g_linearClamp, i.uv + float2(-t.x,    t.y  ), 0).rgb;
    float3 l = g_tex0.SampleLevel(g_linearClamp, i.uv + float2( t.x,    t.y  ), 0).rgb;
    float3 m = g_tex0.SampleLevel(g_linearClamp, i.uv + float2(-t.x,   -t.y  ), 0).rgb;
    float3 n = g_tex0.SampleLevel(g_linearClamp, i.uv + float2( t.x,   -t.y  ), 0).rgb;

    float3 sum = e * 0.125;
    sum += (a + c + g + k) * 0.03125;
    sum += (b + d + f + h) * 0.0625;
    sum += (j + l + m + n) * 0.125;
    return float4(max(sum, 0.0), 1.0);
}

// 9-tap Tent Filter Upsample + Progressive Accumulate
float4 PS_BloomUpsample(VSOut i) : SV_Target {
    float2 t = g_passParams.zw * g_bloomParams.z;
    float3 cur = g_tex0.SampleLevel(g_linearClamp, i.uv, 0).rgb;

    float3 up = 0.0;
    up += g_tex1.SampleLevel(g_linearClamp, i.uv + float2(-t.x,  t.y), 0).rgb * 1.0;
    up += g_tex1.SampleLevel(g_linearClamp, i.uv + float2( 0.0,  t.y), 0).rgb * 2.0;
    up += g_tex1.SampleLevel(g_linearClamp, i.uv + float2( t.x,  t.y), 0).rgb * 1.0;
    up += g_tex1.SampleLevel(g_linearClamp, i.uv + float2(-t.x,  0.0), 0).rgb * 2.0;
    up += g_tex1.SampleLevel(g_linearClamp, i.uv,                      0).rgb * 4.0;
    up += g_tex1.SampleLevel(g_linearClamp, i.uv + float2( t.x,  0.0), 0).rgb * 2.0;
    up += g_tex1.SampleLevel(g_linearClamp, i.uv + float2(-t.x, -t.y), 0).rgb * 1.0;
    up += g_tex1.SampleLevel(g_linearClamp, i.uv + float2( 0.0, -t.y), 0).rgb * 2.0;
    up += g_tex1.SampleLevel(g_linearClamp, i.uv + float2( t.x, -t.y), 0).rgb * 1.0;
    up *= (1.0 / 16.0);

    return float4(cur + up, 1.0);
}

// -----------------------------------------------------------------------------
// PASS 6: Filmic Tonemapping (ACES / AgX / Khronos PBR Neutral / Reinhard) + Grading
// -----------------------------------------------------------------------------
float3 TonemapACES(float3 x) {
    // Narkowicz / Stephen Hill fitted ACES Filmic
    static const float3x3 ACESInputMat = float3x3(
        0.59719, 0.35458, 0.04823,
        0.07600, 0.90834, 0.01566,
        0.02840, 0.13383, 0.83777
    );
    static const float3x3 ACESOutputMat = float3x3(
         1.60475, -0.53108, -0.07367,
        -0.10208,  1.10813, -0.00605,
        -0.00327, -0.07276,  1.07602
    );
    x = mul(ACESInputMat, x);
    float3 a = x * (x + 0.0245786) - 0.000090537;
    float3 b = x * (0.983729 * x + 0.4329510) + 0.238081;
    return saturate(mul(ACESOutputMat, a / b));
}

float3 TonemapAgX(float3 val) {
    // Modern AgX approximation (preserves bright headlight/sunset hue without neon clipping)
    static const float3x3 agxMat = float3x3(
        0.842479062253094, 0.0784335999999992, 0.0792237451477643,
        0.0423282422610123, 0.878468636469772, 0.0791661274605434,
        0.0423756549057051, 0.0784336, 0.879142973793104
    );
    static const float3x3 agxMatInv = float3x3(
         1.19687900512017,  -0.0980208811401368, -0.0990297440797205,
        -0.0528968517574562,  1.15190312990417,  -0.0989611768448433,
        -0.0529716355144438, -0.0980434501171241,  1.15107367264116
    );
    val = mul(agxMat, max(val, 1e-6));
    val = clamp(log2(val), -12.47393, 4.026069);
    val = (val + 12.47393) / (4.026069 + 12.47393);
    float3 x2 = val * val;
    float3 x4 = x2 * x2;
    val = + 15.5 * x4 * x2 - 40.14 * x4 * val + 31.96 * x4 - 6.868 * x2 * val + 0.4298 * x2 + 0.1191 * val - 0.00232;
    val = mul(agxMatInv, val);
    return saturate(pow(max(val, 0.0), 2.2));
}

float3 TonemapPBRNeutral(float3 color) {
    const float startCompression = 0.8 - 0.04;
    const float desaturation = 0.15;
    float x = min(color.r, min(color.g, color.b));
    float offset = x < 0.08 ? x - 6.25 * x * x : 0.04;
    color -= offset;
    float peak = max(color.r, max(color.g, color.b));
    if (peak < startCompression) return saturate(color);
    const float d = 1.0 - startCompression;
    float newPeak = 1.0 - d * d / (peak + d - startCompression);
    color *= newPeak / peak;
    float g = 1.0 - 1.0 / (desaturation * (peak - newPeak) + 1.0);
    return saturate(lerp(color, float3(newPeak, newPeak, newPeak), g));
}

float3 ApplyColorGrade(float3 c) {
    // Temperature & Tint white balance
    float temp = g_gradeParams.w;
    float tint = g_aaParams.x;
    float3 wb = float3(1.0 + temp * 0.22 + tint * 0.08,
                       1.0 - tint * 0.12,
                       1.0 - temp * 0.22 + tint * 0.08);
    c = max(c * wb, 0.0);

    // Contrast around perceptual mid-gray (0.18 linear)
    float contrast = g_gradeParams.y;
    c = max(0.18 * pow(max(c / 0.18, 1e-5), contrast), 0.0);

    // Saturation
    float lum = Luminance(c);
    c = max(lerp(float3(lum, lum, lum), c, g_gradeParams.z), 0.0);
    return c;
}

float4 PS_TonemapCombine(VSOut i) : SV_Target {
    float3 raw = g_tex0.SampleLevel(g_pointClamp, i.uv, 0).rgb;

    if ((int)round(g_flags1.w) == 5) {
        float3 bl = g_tex1.SampleLevel(g_linearClamp, i.uv, 0).rgb;
        if (g_flags0.z > 0.5) bl = LinearToSRGB(bl);
        return float4(saturate(bl), 1.0);
    }
    if (g_flags1.y > 0.5) {
        float splitX = g_flags1.z;
        if (abs(i.uv.x - splitX) < g_resolution.z * 1.5) {
            return float4(1.0, 0.85, 0.25, 1.0);
        }
        if (i.uv.x < splitX) {
            return float4(saturate(raw), 1.0);
        }
    }

    float3 hdr = (g_flags0.z > 0.5) ? SRGBToLinear(raw) : raw;

    if (g_hdrParams0.x < 0.5) {
        return float4(saturate(raw), 1.0);
    }

    float exposure = (g_hdrParams0.y > 0.5) ? g_tex2.SampleLevel(g_pointClamp, float2(0.5, 0.5), 0).r : 1.0;
    exposure *= exp2(g_hdrParams0.z);
    float3 col = hdr * exposure;

    if (g_hdrParams1.z > 0.5 && g_hdrParams1.w > 0.001) {
        float3 bloom = g_tex1.SampleLevel(g_linearClamp, i.uv, 0).rgb;
        col += bloom * g_hdrParams1.w;
    }

    col = ApplyColorGrade(col);

    // White-point normalized tonemapping so already-tonemapped SDR scenes don't get crushed or dimmed,
    // while true HDR highlights (>1.0) roll off smoothly like cinema film!
    int mode = (int)round(g_gradeParams.x);
    if (mode == 0) {
        float3 acesWhite = max(TonemapACES(float3(1.6, 1.6, 1.6)), 1e-4);
        col = saturate(TonemapACES(col) / acesWhite);
    } else if (mode == 1) {
        float3 agxWhite = max(TonemapAgX(float3(1.8, 1.8, 1.8)), 1e-4);
        col = saturate(TonemapAgX(col) / agxWhite);
    } else if (mode == 2) {
        col = TonemapPBRNeutral(col);
    } else {
        float w = 1.6;
        col = saturate((col / (1.0 + col)) * ((1.0 + w) / w));
    }

    if (g_flags0.z > 0.5) {
        col = LinearToSRGB(col);
    }
    return float4(saturate(col), 1.0);
}
