// OpenETS2Lighting - YCoCg Variance-Clipped Temporal Anti-Shimmer AA,
// FXAA 3.11 High-Quality Subpixel Edge AA, AMD FidelityFX CAS Sharpening, & Debug/Split-Compare
#include "common.hlsl"

Texture2D g_tex0 : register(t0); // Tonemapped current (Pass 7) OR TAA output (Pass 8)
Texture2D g_tex1 : register(t1); // TAA History (Pass 7) OR Original Scene Copy (Pass 8)
Texture2D g_tex2 : register(t2); // Linear Depth + View Normals
Texture2D g_tex3 : register(t3); // GTAO map
Texture2D g_tex4 : register(t4); // Pre-tonemap HDR + IBL
Texture2D g_tex5 : register(t5); // Bloom output

// -----------------------------------------------------------------------------
// PASS 7: Temporal Stability Blend with 3x3 YCoCg Variance Clipping
// Suppresses subpixel shimmering on distant guardrails, powerlines, and foliage
// while clamping history tightly to prevent ghosting on fast-moving trucks.
// -----------------------------------------------------------------------------
float4 PS_TemporalAA(VSOut i) : SV_Target {
    float3 cur = g_tex0.SampleLevel(g_pointClamp, i.uv, 0).rgb;
    if (g_aaParams.y < 0.5) {
        return float4(cur, 1.0);
    }

    float2 t = g_resolution.zw;
    float3 m1 = 0.0;
    float3 m2 = 0.0;
    [unroll]
    for (int y = -1; y <= 1; ++y) {
        [unroll]
        for (int x = -1; x <= 1; ++x) {
            float3 s = g_tex0.SampleLevel(g_pointClamp, i.uv + float2(x, y) * t, 0).rgb;
            float3 ycc = RGBToYCoCg(s);
            m1 += ycc;
            m2 += ycc * ycc;
        }
    }
    float3 mean = m1 / 9.0;
    float3 sigma = sqrt(max(m2 / 9.0 - mean * mean, 0.0));
    float gamma = clamp(g_aaParams.w, 0.5, 2.5);
    float3 minBox = mean - gamma * sigma;
    float3 maxBox = mean + gamma * sigma;

    float3 hist = g_tex1.SampleLevel(g_linearClamp, i.uv, 0).rgb;
    float3 histYcc = clamp(RGBToYCoCg(hist), minBox, maxBox);
    float3 clampedHist = saturate(YCoCgToRGB(histYcc));

    // Reduce feedback automatically where pixel luminance shifts strongly (motion rejection)
    float lumaDiff = abs(Luminance(cur) - Luminance(hist));
    float motionReject = saturate(lumaDiff * 5.0);
    float alpha = lerp(clamp(g_aaParams.z, 0.0, 0.92), 0.15, motionReject);

    float3 outCol = lerp(cur, clampedHist, alpha);
    return float4(saturate(outCol), 1.0);
}

// -----------------------------------------------------------------------------
// PASS 8: FXAA 3.11 + AMD FidelityFX CAS + Split-Screen Compare + Debug Views
// -----------------------------------------------------------------------------
float3 ApplyFXAA(Texture2D tex, float2 uv, float2 rcpFrame, float quality) {
    float3 rgbM  = tex.SampleLevel(g_linearClamp, uv, 0).rgb;
    float3 rgbNW = tex.SampleLevel(g_linearClamp, uv + float2(-rcpFrame.x, -rcpFrame.y), 0).rgb;
    float3 rgbNE = tex.SampleLevel(g_linearClamp, uv + float2( rcpFrame.x, -rcpFrame.y), 0).rgb;
    float3 rgbSW = tex.SampleLevel(g_linearClamp, uv + float2(-rcpFrame.x,  rcpFrame.y), 0).rgb;
    float3 rgbSE = tex.SampleLevel(g_linearClamp, uv + float2( rcpFrame.x,  rcpFrame.y), 0).rgb;

    float lumaM  = Luminance(rgbM);
    float lumaNW = Luminance(rgbNW);
    float lumaNE = Luminance(rgbNE);
    float lumaSW = Luminance(rgbSW);
    float lumaSE = Luminance(rgbSE);

    float lumaMin = min(lumaM, min(min(lumaNW, lumaNE), min(lumaSW, lumaSE)));
    float lumaMax = max(lumaM, max(max(lumaNW, lumaNE), max(lumaSW, lumaSE)));
    float lumaRange = lumaMax - lumaMin;

    if (lumaRange < max(0.0312, lumaMax * 0.125)) {
        return rgbM;
    }

    float2 dir;
    dir.x = -((lumaNW + lumaNE) - (lumaSW + lumaSE));
    dir.y =  ((lumaNW + lumaSW) - (lumaNE + lumaSE));

    float dirReduce = max((lumaNW + lumaNE + lumaSW + lumaSE) * 0.03125, 1.0 / 128.0);
    float rcpDirMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + dirReduce);
    dir = clamp(dir * rcpDirMin, float2(-8.0, -8.0), float2(8.0, 8.0)) * rcpFrame;

    float3 rgbA = 0.5 * (
        tex.SampleLevel(g_linearClamp, uv + dir * (1.0 / 3.0 - 0.5), 0).rgb +
        tex.SampleLevel(g_linearClamp, uv + dir * (2.0 / 3.0 - 0.5), 0).rgb);
    float3 rgbB = rgbA * 0.5 + 0.25 * (
        tex.SampleLevel(g_linearClamp, uv + dir * -0.5, 0).rgb +
        tex.SampleLevel(g_linearClamp, uv + dir *  0.5, 0).rgb);

    float lumaB = Luminance(rgbB);
    float3 fxaaRes = (lumaB < lumaMin || lumaB > lumaMax) ? rgbA : rgbB;
    return lerp(rgbM, fxaaRes, saturate(quality));
}

// Upgraded 9-Tap Diagonal-Aware Anti-Ringing Optical CAS (Smart De-Blur for ETS2 TAA -> DLAA-grade clarity!)
// Uses both cardinal & diagonal neighbors in luma-adaptive space with strict [min3x3, max3x3] anti-ringing clamp
// so distant powerlines, foliage, guardrails & dashboard text look razor-sharp with ZERO white halos!
float3 ApplyCAS(Texture2D tex, float2 uv, float2 rcpFrame, float3 centerCol, float sharpness) {
    float3 a = tex.SampleLevel(g_pointClamp, uv + float2(-rcpFrame.x, -rcpFrame.y), 0).rgb;
    float3 b = tex.SampleLevel(g_pointClamp, uv + float2( 0.0,        -rcpFrame.y), 0).rgb;
    float3 c = tex.SampleLevel(g_pointClamp, uv + float2( rcpFrame.x, -rcpFrame.y), 0).rgb;
    float3 d = tex.SampleLevel(g_pointClamp, uv + float2(-rcpFrame.x,  0.0),        0).rgb;
    float3 f = tex.SampleLevel(g_pointClamp, uv + float2( rcpFrame.x,  0.0),        0).rgb;
    float3 g = tex.SampleLevel(g_pointClamp, uv + float2(-rcpFrame.x,  rcpFrame.y), 0).rgb;
    float3 h = tex.SampleLevel(g_pointClamp, uv + float2( 0.0,         rcpFrame.y), 0).rgb;
    float3 j = tex.SampleLevel(g_pointClamp, uv + float2( rcpFrame.x,  rcpFrame.y), 0).rgb;

    // 5-tap cross bounds + soft 3x3 neighborhood bounds (reduces shimmering & eliminates high-contrast halo ringing!)
    float3 mnCross = min(min(min(d, centerCol), min(f, b)), h);
    float3 mxCross = max(max(max(d, centerCol), max(f, b)), h);
    float3 mnDiag  = min(min(a, c), min(g, j));
    float3 mxDiag  = max(max(a, c), max(g, j));
    float3 mnRGB   = 0.5 * (mnCross + min(mnCross, mnDiag));
    float3 mxRGB   = 0.5 * (mxCross + max(mxCross, mxDiag));

    float3 rcpMx = rcp(max(mxRGB, 1e-4));
    float3 amp   = sqrt(saturate(min(mnRGB, 2.0 - mxRGB) * rcpMx));

    // Subpixel high-contrast firefly/shimmer suppression on isolated single-pixel spikes (wires/fences/foliage!)
    float3 avgCross = (b + d + f + h) * 0.25;
    float  lCenter  = Luminance(centerCol);
    float  lAvg     = Luminance(avgCross);
    float  lRange   = Luminance(mxCross - mnCross);
    float  spikeAmt = smoothstep(0.18, 0.55, abs(lCenter - lAvg)) * smoothstep(0.25, 0.65, lRange);
    float3 stableCenter = lerp(centerCol, clamp(centerCol, mnDiag, mxDiag), spikeAmt * 0.42);

    // Slightly stronger de-blur curve matched to ETS2's soft TAA while strictly clamped to local neighborhood!
    float peak = -rcp(lerp(8.0, 4.4, saturate(sharpness)));
    float3 w   = amp * peak;
    float3 rcpWeight = rcp(1.0 + 4.0 * w);

    float3 sharpCross = ((b + d + f + h) * w + stableCenter) * rcpWeight;
    // Gentle diagonal micro-contrast recovery for foliage & asphalt texture
    float3 blur3x3    = (b + d + f + h) * 0.16 + (a + c + g + j) * 0.09;
    float3 sharpFull  = sharpCross + (stableCenter - blur3x3) * (saturate(sharpness) * 0.14);

    // Strict anti-ringing neighborhood clamp prevents bright edges around trees/wires!
    return saturate(clamp(sharpFull, mnCross, mxCross));
}

float4 PS_FXAA_CAS_Final(VSOut i) : SV_Target {
    int dbg = (int)round(g_flags1.w);
    if (dbg == 1) {
        // Linearized Depth Visualization (log scale for 0.2m..1600m readability)
        float z = g_tex2.SampleLevel(g_pointClamp, i.uv, 0).w;
        float v = saturate(log2(1.0 + z) / log2(1.0 + g_cameraParams.y));
        return float4(v, v, v, 1.0);
    } else if (dbg == 2) {
        // Reconstructed View-Space Normals
        float3 n = g_tex2.SampleLevel(g_pointClamp, i.uv, 0).xyz * 0.5 + 0.5;
        return float4(saturate(n), 1.0);
    } else if (dbg == 3) {
        // Dual-Zone GTAO
        float ao = g_tex3.SampleLevel(g_linearClamp, i.uv, 0).r;
        return float4(ao, ao, ao, 1.0);
    } else if (dbg == 4) {
        // Pre-Tonemap HDR + IBL
        float3 hdr = g_tex4.SampleLevel(g_pointClamp, i.uv, 0).rgb;
        float3 outC = (g_flags0.z > 0.5) ? LinearToSRGB(hdr / (1.0 + hdr)) : saturate(hdr / (1.0 + hdr));
        return float4(outC, 1.0);
    } else if (dbg == 5) {
        // Bloom Mip Output
        float3 bl = g_tex5.SampleLevel(g_linearClamp, i.uv, 0).rgb;
        float3 outC = (g_flags0.z > 0.5) ? LinearToSRGB(bl) : saturate(bl);
        return float4(outC, 1.0);
    }

    // Split-Screen Before/After comparison (left = original game, right = OpenETS2Lighting)
    if (g_flags1.y > 0.5) {
        float splitX = g_flags1.z;
        if (abs(i.uv.x - splitX) < g_resolution.z * 1.5) {
            return float4(1.0, 0.85, 0.25, 1.0);
        }
        if (i.uv.x < splitX) {
            return g_tex1.SampleLevel(g_pointClamp, i.uv, 0);
        }
    }

    float3 col = (g_sharpenParams.x > 0.5)
        ? ApplyFXAA(g_tex0, i.uv, g_resolution.zw, g_sharpenParams.y)
        : g_tex0.SampleLevel(g_pointClamp, i.uv, 0).rgb;

    if (g_sharpenParams.z > 0.5 && g_sharpenParams.w > 0.001) {
        col = ApplyCAS(g_tex0, i.uv, g_resolution.zw, col, g_sharpenParams.w);
    }

    // Encode back to sRGB if backbuffer isn't hardware _SRGB
    if (g_flags0.z > 0.5) {
        col = LinearToSRGB(col);
    }
    return float4(saturate(col), 1.0);
}
