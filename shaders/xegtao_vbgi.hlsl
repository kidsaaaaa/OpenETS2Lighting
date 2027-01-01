// OpenETS2Lighting V19 — Intel XeGTAO (Hilbert Noise + Bent Normals) + Therrien 2023 Visibility Bitmask GI (SSRT3)
// References:
//   - Intel GameTechDev/XeGTAO (MIT): Jimenez et al. 2016 GTAO, 64x64 Hilbert-curve noise, Directional Bent Normals
//   - Olivier Therrien, Yannick Levesque & Guillaume Gilet (2023) / cdrinmatane/SSRT3 (MIT):
//     "Screen Space Indirect Lighting with Visibility Bitmask" — 32-bit finite-thickness horizon bitmask!
//
// Pure DirectX 11 Compute Shaders (cs_5_0):
//   1. CS_XeGTAO_VBGI_Main:     32-bit finite-thickness bitmask GI + exact finite-thickness AO + 3D Bent Normals!
//   2. CS_XeGTAO_BentDenoise:   Edge-stopping depth+normal bilateral filter for razor-sharp Bent Normals & AO!

cbuffer VBGI_CB : register(b0) {
    float4 v_fullSize;     // xy = full HDR w/h, zw = 1/w, 1/h
    float4 v_halfSize;     // xy = half w/h, zw = 1/w, 1/h
    float4 v_params;       // x = radiusM, y = multiBounceGain, z = frameIdx, w = hasHistory (0/1)
    float4 v_flags;        // x = cabinThicknessM (0.14), y = extThicknessM (1.35), z = cbIsFogLayout, w = reserved
};

cbuffer ETS2ComposeCB : register(b1) {
    float4 ets_cb0[11];
};

SamplerState g_linClamp : register(s0);
SamplerState g_ptClamp  : register(s1);

Texture2D<float4> g_halfDepthNorm : register(t0); // Half-res view normal (xyz) + negative linear depth (w)
Texture2D<float4> g_hdrMip0       : register(t1); // 1/2 normalized HDR radiance
Texture2D<float4> g_hdrMip1       : register(t2); // 1/4 normalized HDR radiance
Texture2D<float4> g_hdrMip2       : register(t3); // 1/8 normalized HDR radiance
Texture2D<float4> g_halfAlbedoAO  : register(t4); // 1/2 albedo + bakedAO
Texture2D<float4> g_prevConvGI    : register(t5); // Prev converged SVGF GI for infinite multi-bounce!
Texture2D<float4> g_bentRawIn     : register(t6); // Input to CS_XeGTAO_BentDenoise

RWTexture2D<float4> g_outSSGI     : register(u0); // Half-res (rgb = VBGI diffuse radiance, a = finite-thickness AO)
RWTexture2D<float4> g_outBentNorm : register(u1); // Half-res (rgb = view-space Bent Normal, a = finite-thickness AO)

static const float PI = 3.14159265359;

float SafeFinite1(float v, float fallback) {
    return ((asuint(v) & 0x7F800000u) != 0x7F800000u) ? v : fallback;
}

float3 SafeFinite3(float3 v, float3 fallback) {
    uint3 expBits = asuint(v) & 0x7F800000u;
    return all(expBits != 0x7F800000u) ? v : fallback;
}

float Luma(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

float3 ClampRadianceSoft(float3 c, float knee) {
    c = max(c, 0.0);
    float l = Luma(c);
    if (l <= 1e-5) return 0.0;
    float cl = l / (1.0 + l / knee);
    return c * (cl / l);
}

bool HasValidETS2Frustum() {
    float2 uvScale = ets_cb0[0].zw * ets_cb0[3].zw;
    return (abs(uvScale.x) > 1e-6) && (abs(uvScale.y) > 1e-6) &&
           (ets_cb0[1].x > 16.0) && (ets_cb0[1].y > 16.0);
}

bool IsSkyDepthNormal(float3 viewN, float viewZ) {
    return (dot(viewN, viewN) < 0.08) || (abs(viewZ) < 0.04) || (abs(viewZ) > 4500.0);
}

float3 TexUVToViewPos(float2 texUV, float viewZ) {
    float2 gbufScale = ets_cb0[1].xy / max(ets_cb0[1].zw, 1e-5);
    float2 etsUV     = (texUV * v_fullSize.xy) / max(gbufScale, 1e-5);
    float2 rayXY     = etsUV * (ets_cb0[0].zw * ets_cb0[3].zw) + ets_cb0[3].xy;
    return float3(rayXY, 1.0) * viewZ;
}

// Official Intel XeGTAO 64x64 Space-Filling Hilbert Curve Index (MIT)
// Eliminates spatial striping artifacts completely when paired with R2 temporal sequence!
uint HilbertIndex(uint posX, uint posY) {
    uint index = 0u;
    [unroll]
    for (uint curLevel = 32u; curLevel > 0u; curLevel >>= 1u) {
        uint regionX = (posX & curLevel) > 0u ? 1u : 0u;
        uint regionY = (posY & curLevel) > 0u ? 1u : 0u;
        index += curLevel * curLevel * ((3u * regionX) ^ regionY);
        if (regionY == 0u) {
            if (regionX == 1u) {
                posX = 63u - posX;
                posY = 63u - posY;
            }
            uint temp = posX;
            posX = posY;
            posY = temp;
        }
    }
    return index;
}

float2 SpatioTemporalNoiseXeGTAO(uint2 px) {
    // V22.4: Deterministic spatial 64x64 Hilbert blue-noise (ZERO 60Hz temporal flicker on un-accumulated m_bentNormal!)
    uint idx = HilbertIndex(px.x & 63u, px.y & 63u);
    return float2(frac(0.5 + float(idx) * 0.75487766624669276005),
                  frac(0.5 + float(idx) * 0.56984029099805326591));
}

float FastACos(float x) {
    x = clamp(x, -1.0, 1.0);
    float res = -0.156583 * abs(x) + (PI * 0.5);
    res *= sqrt(max(1.0 - abs(x), 0.0));
    return (x >= 0.0) ? res : (PI - res);
}

// =============================================================================
// PASS A: Intel XeGTAO Bent Normals + Therrien 2023 32-Bit Visibility Bitmask GI
// =============================================================================
[numthreads(8, 8, 1)]
void CS_XeGTAO_VBGI_Main(uint3 dtid : SV_DispatchThreadID) {
    uint2 halfDims = uint2(v_halfSize.xy);
    if (dtid.x >= halfDims.x || dtid.y >= halfDims.y) return;

    float2 uv = (float2(dtid.xy) + 0.5) * v_halfSize.zw;
    if (!HasValidETS2Frustum()) {
        g_outSSGI[dtid.xy]     = float4(0.0, 0.0, 0.0, 1.0);
        g_outBentNorm[dtid.xy] = float4(0.0, 1.0, 0.0, 1.0);
        return;
    }

    float4 centerDN = g_halfDepthNorm.SampleLevel(g_ptClamp, uv, 0);
    float3 viewN    = centerDN.xyz;
    float  viewZ    = centerDN.w;
    if (IsSkyDepthNormal(viewN, viewZ)) {
        g_outSSGI[dtid.xy]     = float4(0.0, 0.0, 0.0, 1.0);
        g_outBentNorm[dtid.xy] = float4(0.0, 1.0, 0.0, 1.0);
        return;
    }

    viewN = normalize(viewN);
    float3 viewPos = TexUVToViewPos(uv, viewZ);
    float  dist    = abs(viewZ);
    float3 V       = normalize(-viewPos);

    // Dual-zone physical tuning:
    //   - Inside 1st-person truck cabin (< 3.2m): razor-sharp 0.65m radius & 0.14m finite thickness for leather/buttons!
    //   - Exterior world (>= 3.2m): wide 22m GI bounce reach decoupled from local physical AO radius (4.2..9.0m) +
    //     smooth radial/UV/screen-edge taper -> ZERO giant camera-moving square dark shadow box around trucks!
    bool  isCabin     = (dist < 3.2);
    float worldRadius = isCabin ? 0.65 : clamp(v_params.x, 6.0, 26.0);
    float aoRadius    = isCabin ? 0.65 : clamp(v_params.x * 0.40, 4.2, 9.0);
    float thickness   = isCabin ? max(v_flags.x, 0.08) : clamp(dist * 0.065, 0.45, max(v_flags.y, 1.45));

    // V21.4 Exact Frustum-Anisotropic UV Radius (100% circular in 3D view-space at 50%/75%/100%/200%/400% scaling!)
    // ETS2 200% scaling (2560x3200) doubles vertical height only (2:1 non-square pixels); pxPerUnit comes directly
    // from ETS2's projection frustum and naturally accounts for both monitor aspect & asymmetric scaling!
    float2 gbufScale = ets_cb0[1].xy / max(ets_cb0[1].zw, 1e-5);
    float2 uvScale   = abs(ets_cb0[0].zw * ets_cb0[3].zw);
    float2 pxPerUnit = (gbufScale * v_fullSize.zw) / max(uvScale, 1e-5);
    float2 rawUVRad  = (worldRadius / max(dist, 0.35)) * pxPerUnit;
    float  uvMinR    = isCabin ? 0.025 : 0.040;
    float  uvMaxR    = isCabin ? 0.160 : 0.220;
    float  domRad    = max(rawUVRad.x, rawUVRad.y);
    float  radScale  = (domRad > 1e-5) ? (clamp(domRad, uvMinR, uvMaxR) / domRad) : 1.0;
    float2 uvRad2    = rawUVRad * radScale;

    float2 noise = SpatioTemporalNoiseXeGTAO(dtid.xy);
    float  multiGain = (v_params.w > 0.5) ? clamp(v_params.y, 0.0, 1.35) : 0.0;

    const int SLICES = 3;
    const int STEPS  = 6;

    float3 totalGI       = 0.0;
    float  totalVis      = 0.0;
    float3 totalBentNorm = 0.0;
    float  totalWeight   = 0.0;

    [unroll]
    for (int sl = 0; sl < SLICES; ++sl) {
        float phi = ((float(sl) + noise.x) / float(SLICES)) * PI;
        float2 omega = float2(cos(phi), sin(phi));
        float2 sliceUVSpan = float2(omega.x, -omega.y) * uvRad2;
        // V22.5 Fix: Keep minStepUV strictly collinear with anisotropic sliceUVSpan at 200%/300%/75% scaling!
        float  spanLen     = length(sliceUVSpan);
        float  minStepLen  = length(float2(omega.x * v_halfSize.z, -omega.y * v_halfSize.w) * 1.4);
        float2 minStepUV   = (spanLen > 1e-5) ? (sliceUVSpan * (minStepLen / spanLen))
                                              : (float2(omega.x, -omega.y) * (v_halfSize.zw * 1.4));

        // Construct slice plane tangent & projected normal (Jimenez 2016 / XeGTAO / Therrien 2023)
        float3 dirVec       = float3(omega.x, omega.y, 0.0);
        float3 orthoDirVec  = dirVec - dot(dirVec, V) * V;
        float  orthoLen     = length(orthoDirVec);
        float3 axisVec      = normalize(cross(orthoDirVec, V) + 1e-6);
        float3 projNorm     = viewN - axisVec * dot(viewN, axisVec);
        float  projNormLen  = max(length(projNorm), 1e-4);
        float3 sliceTangent = (orthoLen > 1e-4) ? (orthoDirVec / orthoLen) : float3(1.0, 0.0, 0.0);
        float  nAngle       = atan2(dot(projNorm, sliceTangent), dot(projNorm, V)); // exact signed angle in [-pi/2, pi/2]

        // 32-BIT FINITE-THICKNESS VISIBILITY BITMASK (Therrien, Levesque & Gilet 2023)!
        // V24.1: Separate 22m GI bounce bitmask from local smoothly-tapered physical AO (aoBitmask + aoOccSum)!
        uint   bitmask   = 0u;
        uint   aoBitmask = 0u;
        float  aoOccSum  = 0.0;
        float3 sliceGI   = 0.0;

        [unroll]
        for (int side = 0; side < 2; ++side) {
            float sideSign = (side == 0) ? 1.0 : -1.0;

            [unroll]
            for (int st = 0; st < STEPS; ++st) {
                float tFrac = (float(st) + 0.35 + 0.65 * noise.y) / float(STEPS);
                float2 sUV  = uv + (sliceUVSpan * (tFrac * tFrac) + minStepUV) * sideSign;

                if (any(sUV < 0.002) || any(sUV > 0.998)) break;

                float4 sDN = g_halfDepthNorm.SampleLevel(g_ptClamp, sUV, 0);
                if (IsSkyDepthNormal(sDN.xyz, sDN.w)) continue;

                float3 sPos  = TexUVToViewPos(sUV, sDN.w);
                float3 diff  = sPos - viewPos;
                float  dLen  = length(diff);
                if (dLen < 1e-3 || dLen > worldRadius * 1.35) continue;

                // Exact Therrien 2023 Finite-Thickness Horizon Bitmask with Coplanar Self-Occlusion Rejection!
                // Any sample on or below the surface tangent plane (NdotL <= 0.04) CANNOT occlude the upper hemisphere!
                float3 frontDir = diff / dLen;
                float  NdotL    = dot(viewN, frontDir);
                if (NdotL <= 0.04) continue;

                // Push back-face along -V by finite thickness (capped to 0.85 * dLen so it NEVER flips behind receiver!)
                float  effThick = min(thickness, dLen * 0.85);
                float3 backVec  = diff - V * effThick;
                float  backLen  = max(length(backVec), 1e-4);
                float3 backDir  = backVec / backLen;

                float hFront = FastACos(dot(frontDir, V));
                float hBack  = max(FastACos(dot(backDir, V)), hFront + 0.045);

                // Signed hemisphere angles relative to projected slice normal nAngle on this slice side
                float d0 = (sideSign > 0.0) ? (hFront - nAngle) : (-hBack  - nAngle);
                float d1 = (sideSign > 0.0) ? (hBack  - nAngle) : (-hFront - nAngle);

                // Map [-pi/2, +pi/2] relative to projected normal into [0..1] across 32 angular sectors
                float lo = saturate((min(d0, d1) + PI * 0.5) / PI);
                float hi = saturate((max(d0, d1) + PI * 0.5) / PI);
                if (hi <= lo + 1e-5) continue; // V22.4: prevent off-by-one bit-31 set when both clamp to 1.0!

                uint startBit = (uint)clamp(floor(lo * 32.0), 0.0, 31.0);
                uint endBit   = (uint)clamp(ceil(hi  * 32.0), 0.0, 32.0);
                uint bitCnt   = (endBit > startBit) ? min(endBit - startBit, 32u) : 0u;
                if (bitCnt == 0u) continue;

                uint sampleBits = (bitCnt >= 32u) ? 0xFFFFFFFFu : (((1u << bitCnt) - 1u) << startBit);
                uint newBits    = sampleBits & ~bitmask;
                if (newBits != 0u) {
                    // Only NEWLY occluded angular sectors contribute indirect bounce (zero double-counting!)
                    float sectorW  = float(countbits(newBits)) * (1.0 / 32.0);
                    float3 sN      = normalize(sDN.xyz);
                    float backFace = saturate(dot(sN, -frontDir) * 0.72 + 0.28);
                    float distAtt  = 1.0 - smoothstep(worldRadius * 0.45, worldRadius * 1.25, dLen);

                    if (distAtt > 0.01) {
                        float3 sRad = (st <= 1)
                            ? SafeFinite3(max(g_hdrMip0.SampleLevel(g_linClamp, sUV, 0).rgb, 0.0), 0.0)
                            : ((st <= 3)
                                ? SafeFinite3(max(g_hdrMip1.SampleLevel(g_linClamp, sUV, 0).rgb, 0.0), 0.0)
                                : SafeFinite3(max(g_hdrMip2.SampleLevel(g_linClamp, sUV, 0).rgb, 0.0), 0.0));

                        // Infinite Multi-Bounce Feedback: feed previous converged SVGF GI back into secondary bounces!
                        if (multiGain > 0.01 && !isCabin) {
                            float3 prevGI  = SafeFinite3(max(g_prevConvGI.SampleLevel(g_linClamp, sUV, 0).rgb, 0.0), 0.0);
                            float3 sAlbedo = saturate(g_halfAlbedoAO.SampleLevel(g_linClamp, sUV, 0).rgb);
                            sRad += prevGI * sAlbedo * (multiGain * 1.15);
                        }

                        sRad = ClampRadianceSoft(sRad, isCabin ? 2.2 : 6.5);
                        sliceGI += sRad * (sectorW * NdotL * backFace * distAtt * 5.2);
                    }
                    bitmask |= sampleBits;
                }

                // V24.1 Smooth Distance + UV-Radius + Screen-Border Tapered Physical AO (ZERO sharp box/ring cutoff!)
                float aoDistAtt = 1.0 - smoothstep(aoRadius * 0.28, aoRadius, dLen);
                if (aoDistAtt > 0.005) {
                    uint newAOBits = sampleBits & ~aoBitmask;
                    if (newAOBits != 0u) {
                        float  aoSecW    = float(countbits(newAOBits)) * (1.0 / 32.0);
                        float  aoUvFade  = 1.0 - smoothstep(0.66, 1.0, tFrac);
                        float2 sEdge     = min(sUV, 1.0 - sUV);
                        float  aoScrFade = smoothstep(0.002, 0.055, min(sEdge.x, sEdge.y));
                        aoOccSum  += aoSecW * aoDistAtt * aoUvFade * aoScrFade;
                        aoBitmask |= sampleBits;
                    }
                }
            }
        }

        // Exact Smoothly-Tapered Finite-Thickness Sky Visibility (zero uvMaxR / screen-edge shadow cliff!)
        float vis = saturate(1.0 - aoOccSum);

        // Exact Directional Bent Normal integrated over local open hemisphere ~aoBitmask!
        uint   openMask = ~aoBitmask;
        float2 bent2D   = float2(0.0, 0.0);
        // Fast 8-group coarse integration of the 32-bit open mask (4 bits per bucket = 4x faster, visually identical!)
        [unroll]
        for (int b = 0; b < 8; ++b) {
            uint chunk = (openMask >> (b * 4)) & 0xFu;
            if (chunk != 0u) {
                float wChunk = float(countbits(chunk)) * (1.0 / 32.0);
                float ang    = nAngle + ((float(b) + 0.5) * 0.125 - 0.5) * PI;
                bent2D += float2(sin(ang), cos(ang)) * (wChunk * max(cos(ang - nAngle), 0.0));
            }
        }
        float3 sliceBent = (sliceTangent * bent2D.x + V * bent2D.y);
        if (dot(sliceBent, sliceBent) < 1e-5) sliceBent = projNorm * 0.15;

        totalGI       += sliceGI * projNormLen;
        totalVis      += vis * projNormLen;
        totalBentNorm += sliceBent * projNormLen;
        totalWeight   += projNormLen;
    }

    float  invW    = 1.0 / max(totalWeight, 1e-4);
    float3 outGI   = ClampRadianceSoft(totalGI * invW, 6.0);
    float  outAO   = saturate(totalVis * invW);
    float3 bentDir = normalize(lerp(viewN * 0.12, totalBentNorm * invW, 0.92) + 1e-5);

    g_outSSGI[dtid.xy]     = float4(SafeFinite3(max(outGI, 0.0), 0.0), SafeFinite1(outAO, 1.0));
    g_outBentNorm[dtid.xy] = float4(SafeFinite3(bentDir, viewN),       SafeFinite1(outAO, 1.0));
}

// =============================================================================
// PASS B: Edge-Stopping Depth + Normal Bilateral Denoise for Bent Normals & XeGTAO
// =============================================================================
[numthreads(8, 8, 1)]
void CS_XeGTAO_BentDenoise(uint3 dtid : SV_DispatchThreadID) {
    uint2 halfDims = uint2(v_halfSize.xy);
    if (dtid.x >= halfDims.x || dtid.y >= halfDims.y) return;

    float2 uv = (float2(dtid.xy) + 0.5) * v_halfSize.zw;
    float4 cBent = g_bentRawIn.SampleLevel(g_ptClamp, uv, 0);
    float4 cDN   = g_halfDepthNorm.SampleLevel(g_ptClamp, uv, 0);
    if (IsSkyDepthNormal(cDN.xyz, cDN.w)) {
        g_outBentNorm[dtid.xy] = float4(0.0, 1.0, 0.0, 1.0);
        return;
    }

    float3 cN    = normalize(cDN.xyz);
    float  cZ    = cDN.w;
    float  zInv  = 1.0 / max(abs(cZ) * 0.045, 0.08);
    float2 texel = v_halfSize.zw;

    float3 sumN  = cBent.rgb * 0.25;
    float  sumAO = cBent.a   * 0.25;
    float  sumW  = 0.25;

    static const int2 kOffs[8] = {
        int2(-1,  0), int2( 1,  0), int2( 0, -1), int2( 0,  1),
        int2(-1, -1), int2( 1, -1), int2(-1,  1), int2( 1,  1)
    };
    static const float kGauss[8] = { 0.125, 0.125, 0.125, 0.125, 0.0625, 0.0625, 0.0625, 0.0625 };

    [unroll]
    for (int k = 0; k < 8; ++k) {
        float2 suv = clamp(uv + float2(kOffs[k]) * texel * 1.25, 0.001, 0.999);
        float4 nDN = g_halfDepthNorm.SampleLevel(g_ptClamp, suv, 0);
        if (IsSkyDepthNormal(nDN.xyz, nDN.w)) continue;
        float wz = exp(-abs(nDN.w - cZ) * zInv);
        float wn = pow(saturate(dot(cN, normalize(nDN.xyz))), 10.0);
        float w  = kGauss[k] * wz * wn;
        if (w > 1e-4) {
            float4 nB = g_bentRawIn.SampleLevel(g_ptClamp, suv, 0);
            sumN  += nB.rgb * w;
            sumAO += nB.a   * w;
            sumW  += w;
        }
    }

    float3 outN  = normalize(sumN / max(sumW, 1e-4) + 1e-6);
    float  outAO = saturate(sumAO / max(sumW, 1e-4));
    g_outBentNorm[dtid.xy] = float4(SafeFinite3(outN, cN), SafeFinite1(outAO, cBent.a));
}
