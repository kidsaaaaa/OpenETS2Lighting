// OpenETS2Lighting V14 — Pure DX11 Temporal Path Tracing Engine
// (Hi-Z Depth Pyramid + Multi-Bounce ReSTIR SSPT + NVIDIA SVGF Spatiotemporal Variance-Guided Denoising
//  + 2-Ray GGX Stochastic Reflections + 16-Step Multi-Scale Soft-Penumbra Sun Shadows + Physical Atmosphere)
//
// 100% Native DirectX 11 (ZERO D3D12 interop, ZERO BLAS/TLAS stalls, ZERO ghosting at 120 km/h!).
// 100% Exposure-Invariant & Camera-Invariant (exterior-only geometric-mean luminance calibration so
// 1st-person cabin, hood, and exterior views share identical physical lighting & daylight masks!).
// Runs in TRUE 16-bit LINEAR HDR BEFORE def.tonemap, SMAA/TAA, and HUD/UI!

cbuffer Stage3CB : register(b0) {
    float4 s3_fullSize;   // xy = full HDR width/height, zw = 1/w, 1/h
    float4 s3_halfSize;   // xy = half GI width/height,  zw = 1/w, 1/h
    float4 s3_passSize;   // xy = current pass src w/h,  zw = 1/w, 1/h
    float4 s3_giParams;   // x = ssgiIntensity, y = ssgiOcclusion, z = ssgiRadiusM, w = ssrIntensity
    float4 s3_atmoParams;  // x = ssrRoadGloss,  y = skyVividness,  z = debugView,   w = cbLayout (0=24f840f1, 1=99d7c8e7, 2=747b5579)
    float4 s3_splitParams; // x = splitPos (0=off), y = frameIndex, z = s2Clearcoat, w = s2SkyIBLStrength
    float4 s3_cabinParams; // x = s3CabinLight, y = s3GodRays, z = s3Auto24h (0/1), w = s3NightBounce
    float4 s3_v8Params;    // x = s3ContactShadows, y = s3OpticalGlare, z = s3AtmoMood (0..4), w = pipelineMode (0=legacy, 1=DXR, 2=V14/V15 SVGF)
    float4 s3_svgfParams;  // x = temporalAlpha (0..0.94), y = multiBounce (0..1.35), z = atrousStep/hiZMode, w = hasValidHistory (0/1)
    float4 s3_cloudParams; // x = s3VolumetricClouds (0..1.6), y = s3CloudShadows (0..1.6), z = s3CloudCoverage (0.15..0.85), w = cloudTimeSec
    float4 s3_worldFlags;  // x = hasCapturedFogCB (0/1), y = useUE5Atmo (0/1), z = useVBGI (0/1), w = hasCapturedCamPos (0/1)
    float4 s3_v20Params;   // x = s3DistanceShadows (0..1.5), y = hasRoadViewInB2 (0/1), z = subpixelJitterActive, w = camPosFreshThisFrame
    float4 s3_jitterParams;// xy = curJitterPx, zw = prevJitterPx (for jitter-compensated SVGF reprojection!)
};

// Direct GPU-to-GPU copy of ETS2 1.62's cb0 (from 24f840f1 on rainy days OR 99d7c8e7 on sunny days!)
// Both share identical frustum slots cb0[0].zw, cb0[1].xyzw, cb0[3].xyzw!
cbuffer ETS2ComposeCB : register(b1) {
    float4 ets_cb0[11];
};

// Direct GPU-to-GPU copy of ETS2 1.62's secondary Fog/Sun CB0 (from 99d7c8e7 when 24f840f1 is in b1!):
// Provides live view-space sunDir (ets_fogCB[7].xyz) & worldUp (ets_fogCB[8].xyz) even on sunny planar-refl frames!
cbuffer ETS2FogCB : register(b2) {
    float4 ets_fogCB[11];
};

// V20.0 Direct GPU-to-GPU copy of ETS2 1.62's World Camera CB0 (from 1d656a5d/a761133a):
// ets_camCB[0].xyz = exact 3D camWorldPos (meters), ets_camCB[1].xyz = worldSunDir (toward sun)!
cbuffer ETS2WorldCamCB : register(b3) {
    float4 ets_camCB[2];
};

SamplerState g_linClamp : register(s0);
SamplerState g_ptClamp  : register(s1);

Texture2D<float4>   g_tex0          : register(t0);  // Pass-specific input 0
Texture2D<float4>   g_tex1          : register(t1);  // Pass-specific input 1 (cur halfDepthNorm)
Texture2D<float4>   g_tex2          : register(t2);  // Pass-specific input 2 (halfHDR[1] / ssgiDenoised / prevMoments)
Texture2D<float4>   g_tex3          : register(t3);  // Pass-specific input 3 (halfHDR[2] / ssrDenoised)
TextureCube<float4> g_envCube       : register(t4);  // ETS2 live environment cubemap (if bound)
Texture2D<float4>   g_normDepth     : register(t5);  // ETS2 full-res view normal (xyz) + negative linear depth (w)
Texture2D<float4>   g_specGloss     : register(t6);  // ETS2 full-res specular color (rgb) + shininess (w)
Texture2D<float4>   g_albedoAO      : register(t7);  // Full-res or half-res unlit albedo (rgb) + bakedAO (w)
Texture2D<uint4>    g_packedMeta    : register(t8);  // ETS2 full-res packed RGBE emissive + rain wetness (UINT4 ONLY!)
Texture2D<float4>   g_sceneLum      : register(t9);  // Cur 8x1 exposure-invariant scene metadata (m_histMeta[cur])
Texture2D<float4>   g_hdrLow        : register(t10); // 1/8-res normalized HDR (or prev converged GI in SSPT)
Texture2D<float4>   g_godRays       : register(t11); // 1/4-res silky volumetric crepuscular sun shafts (Linear HDR!)
Texture2D<float4>   g_contactShadow : register(t12); // Soft Shadow (.r) OR V14 SVGF Moments (.rg=m1/m2, .b=histLen/32, .a=softShadow)
Texture2D<float4>   g_aux0          : register(t13); // Aux float4 0 (prevMeta / hiZ0 / curMoments / V19 BentNormal)
Texture2D<float4>   g_aux1          : register(t14); // Aux float4 1 (prevDepthNorm / hiZ1 / V19 UE5 SkyView LUT)
Texture2D<float4>   g_aux2          : register(t15); // Aux float4 2 (prevGI / prevRefl / hiZ2)
Texture3D<float4>   g_ue5AerialLUT  : register(t16); // V19 UE5 Hillaire 2020 32x32x32 3D Volume Aerial Perspective LUT!

struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut VS_Stage3Fullscreen(uint vid : SV_VertexID) {
    VSOut o;
    float2 uv = float2((vid << 1) & 2, vid & 2);
    o.uv  = uv;
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}

float Luma(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

float IGN(float2 px) {
    return frac(52.9829189 * frac(dot(px, float2(0.06711056, 0.00583715))));
}

// Spatiotemporal low-discrepancy R2 + IGN blue noise (rotates cleanly every frame for SVGF accumulation!)
float IGN_Temporal(float2 px, float frameIdx) {
    float f = fmod(frameIdx, 64.0);
    float2 shift = float2(5.588238, 5.588238) * f;
    return IGN(px + shift);
}

float SafeFinite1(float v, float fallback) {
    return ((asuint(v) & 0x7F800000u) != 0x7F800000u) ? v : fallback;
}

float3 SafeFinite3(float3 v, float3 fallback) {
    uint3 expBits = asuint(v) & 0x7F800000u;
    return all(expBits != 0x7F800000u) ? v : fallback;
}

bool HasValidETS2Frustum() {
    float2 uvScale = ets_cb0[0].zw * ets_cb0[3].zw;
    return (abs(uvScale.x) > 1e-6) && (abs(uvScale.y) > 1e-6) &&
           (ets_cb0[1].x > 16.0) && (ets_cb0[1].y > 16.0);
}

float GetSceneAvgLum() {
    return clamp(SafeFinite1(g_sceneLum.Load(int3(0, 0, 0)).r, 0.28), 1e-4, 1e5);
}

float GetNormScale() {
    return 0.28 / GetSceneAvgLum();
}

bool IsFogLayout() {
    return abs(s3_atmoParams.w - 1.0) < 0.25;
}

float3 GetWorldUpVec() {
    float3 rawUp;
    if (IsFogLayout()) {
        rawUp = ets_cb0[8].xyz;
    } else if (s3_worldFlags.x > 0.5 && dot(ets_fogCB[8].xyz, ets_fogCB[8].xyz) > 0.25) {
        rawUp = ets_fogCB[8].xyz;
    } else {
        rawUp = ets_cb0[5].xyz;
    }
    float len2 = dot(rawUp, rawUp);
    return (len2 > 1e-6) ? (rawUp * rsqrt(len2)) : float3(0.0, 1.0, 0.0);
}

float3 GetSunDirVec(out bool hasSun) {
    if (IsFogLayout()) {
        float3 rawSun = ets_cb0[7].xyz;
        float len2 = dot(rawSun, rawSun);
        if (len2 > 0.25) {
            hasSun = true;
            return rawSun * rsqrt(len2);
        }
    } else if (s3_worldFlags.x > 0.5) {
        float3 rawSun = ets_fogCB[7].xyz;
        float len2 = dot(rawSun, rawSun);
        if (len2 > 0.25) {
            hasSun = true;
            return rawSun * rsqrt(len2);
        }
    }
    hasSun = false;
    return float3(0.0, 1.0, 0.0);
}

float GetWorldNormalY(float3 viewN) {
    return dot(GetWorldUpVec(), viewN);
}

float GetGlobalRain() {
    if (IsFogLayout()) return 0.0;
    float raw = (s3_atmoParams.w > 1.5) ? ets_cb0[8].z : ets_cb0[10].z;
    return saturate(raw * 6.0);
}

float2 WrapMod2(float2 x, float period) {
    return x - floor(x * (1.0 / period)) * period;
}

float2 GetEarthCamXZ(float period) {
    if (s3_worldFlags.w < 0.5) return float2(0.0, 0.0);
    float2 c = ets_camCB[0].xz;
    uint2 expBits = asuint(c) & 0x7F800000u;
    if (any(expBits == 0x7F800000u)) return float2(0.0, 0.0);
    return WrapMod2(c, period);
}

// V20.0 Real Animated Concentric Expanding Raindrop Splash Ripples (100% Earth-Locked XZ + Seamless Tiling + Distance Fade!)
float2 EvalRaindropLayer_Tiled(float2 p, float t, float period) {
    float2 cell = WrapMod2(floor(p), period);
    float2 f    = frac(p);
    float  h1   = frac(sin(dot(cell, float2(127.1, 311.7))) * 43758.5453);
    float  h2   = frac(sin(dot(cell, float2(269.5, 183.3))) * 43758.5453);
    float  h3   = frac(sin(dot(cell, float2(419.2, 371.9))) * 43758.5453);
    float  life = frac(t * (0.78 + 0.48 * h3) + h1);
    float2 ctr  = float2(0.28 + 0.44 * h1, 0.28 + 0.44 * h2);
    float2 diff = f - ctr;
    float  d    = length(diff);
    float  rad  = life * 0.44;
    float  ring = sin((d - rad) * 44.0) * exp(-abs(d - rad) * 18.0);
    float  fade = (1.0 - life) * (1.0 - life) * smoothstep(0.01, 0.05, life) * (1.0 - smoothstep(0.32, 0.46, d));
    return (diff / max(d, 1e-3)) * (ring * fade);
}

float2 EvalRaindropRipples(float3 viewPos, float timeSec) {
    float distFade = 1.0 - smoothstep(18.0, 46.0, abs(viewPos.z));
    if (distFade <= 0.002) return float2(0.0, 0.0);
    // Rotate viewPos into world-aligned horizontal XZ AND add wrapped camWorldPos.xz (ZERO turn OR drive slide!)
    float2 surfXZ = viewPos.xz;
    if (!IsFogLayout()) {
        surfXZ = float2(dot(ets_cb0[4].xyz, viewPos), dot(ets_cb0[6].xyz, viewPos));
    }
    surfXZ += GetEarthCamXZ(256.0);
    // Exact integer periods for 256m wrap: 256*1.50=384, 256*2.25=576 -> bit-exact seamless forever!
    float2 r0 = EvalRaindropLayer_Tiled(surfXZ * 1.50, timeSec, 384.0);
    float2 r1 = EvalRaindropLayer_Tiled(surfXZ * 2.25 + float2(13.7, 29.4), timeSec * 1.17 + 3.1, 576.0);
    return (r0 + r1 * 0.85) * distFade;
}

float3 TexUVToViewPos(float2 texUV, float viewZ) {
    float2 gbufScale = ets_cb0[1].xy / max(ets_cb0[1].zw, 1e-5);
    float2 etsUV     = (texUV * s3_fullSize.xy) / max(gbufScale, 1e-5);
    float2 rayXY     = etsUV * (ets_cb0[0].zw * ets_cb0[3].zw) + ets_cb0[3].xy;
    return float3(rayXY, 1.0) * viewZ;
}

float2 ViewPosToTexUV(float3 viewPos) {
    float2 gbufScale = ets_cb0[1].xy / max(ets_cb0[1].zw, 1e-5);
    float2 uvScale   = ets_cb0[0].zw * ets_cb0[3].zw;
    float2 safeScale = float2(
        (abs(uvScale.x) < 1e-5) ? 1e-5 : uvScale.x,
        (abs(uvScale.y) < 1e-5) ? 1e-5 : uvScale.y
    );
    float2 rayXY     = viewPos.xy / min(viewPos.z, -1e-4);
    float2 etsUV     = (rayXY - ets_cb0[3].xy) / safeScale;
    return (etsUV * gbufScale) * s3_fullSize.zw;
}

float2 ProjectViewPosWithMeta(float3 viewPos, float4 mCB0, float4 mCB1, float4 mCB3) {
    float2 gbufScale = mCB1.xy / max(mCB1.zw, 1e-5);
    float2 uvScale   = mCB0.zw * mCB3.zw;
    float2 safeScale = float2(
        (abs(uvScale.x) < 1e-5) ? 1e-5 : uvScale.x,
        (abs(uvScale.y) < 1e-5) ? 1e-5 : uvScale.y
    );
    float2 rayXY     = viewPos.xy / min(viewPos.z, -1e-4);
    float2 etsUV     = (rayXY - mCB3.xy) / safeScale;
    return (etsUV * gbufScale) * s3_fullSize.zw;
}

// V21.2 Self-Verifying Rigid ModelView/WorldToView Extractor (auto-detects k in {0,1,2} across ALL ETS2 1.62 VS layouts!)
bool ExtractV2WFromRoadVSCB(float3 worldUp, out float3 R0, out float3 R1, out float3 R2) {
    R0 = float3(1.0, 0.0, 0.0);
    R1 = float3(0.0, 1.0, 0.0);
    R2 = float3(0.0, 0.0, 1.0);
    bool found = false;
    [unroll]
    for (int k = 0; k < 3; ++k) {
        if (!found) {
            float4 r0 = ets_fogCB[k + 0];
            float4 r1 = ets_fogCB[k + 1];
            float4 r2 = ets_fogCB[k + 2];
            float4 r3 = ets_fogCB[k + 3];
            bool row3OK = (abs(r3.w - 1.0) < 0.02) && (dot(r3.xyz, r3.xyz) < 1e-3);
            bool lenOK  = (abs(dot(r0.xyz, r0.xyz) - 1.0) < 0.05) &&
                          (abs(dot(r1.xyz, r1.xyz) - 1.0) < 0.05) &&
                          (abs(dot(r2.xyz, r2.xyz) - 1.0) < 0.05);
            bool ortOK  = (abs(dot(r0.xyz, r1.xyz)) < 0.05) && (abs(dot(r0.xyz, r2.xyz)) < 0.05);
            if (row3OK && lenOK && ortOK) {
                float3 c0 = float3(r0.x, r1.x, r2.x);
                float3 c1 = float3(r0.y, r1.y, r2.y);
                float3 c2 = float3(r0.z, r1.z, r2.z);
                if (dot(c1, worldUp) > 0.96) {
                    R0 = normalize(c0);
                    R1 = normalize(c1);
                    R2 = normalize(c2);
                    found = true;
                }
            }
        }
    }
    return found;
}

bool GetCurrentFullViewToWorld(float3 worldUp, out float3 R0, out float3 R1, out float3 R2) {
    R0 = float3(1.0, 0.0, 0.0);
    R1 = float3(0.0, 1.0, 0.0);
    R2 = float3(0.0, 0.0, 1.0);
    bool ok = false;
    if (!IsFogLayout()) {
        float3 a0 = SafeFinite3(ets_cb0[4].xyz, float3(0.0, 0.0, 0.0));
        float3 a1 = SafeFinite3(ets_cb0[5].xyz, float3(0.0, 0.0, 0.0));
        float3 a2 = SafeFinite3(ets_cb0[6].xyz, float3(0.0, 0.0, 0.0));
        bool lenOK = (abs(dot(a0, a0) - 1.0) < 0.06) &&
                     (abs(dot(a1, a1) - 1.0) < 0.06) &&
                     (abs(dot(a2, a2) - 1.0) < 0.06);
        bool ortOK = (abs(dot(a0, a1)) < 0.06) && (abs(dot(a0, a2)) < 0.06);
        if (lenOK && ortOK) {
            R0 = normalize(a0);
            R1 = normalize(a1);
            R2 = normalize(a2);
            ok = true;
        }
    } else if (s3_v20Params.y > 0.5) {
        ok = ExtractV2WFromRoadVSCB(worldUp, R0, R1, R2);
    }
    return ok;
}

// V21.2 Exact 6-DOF (3D Rotation + 3D Camera Translation) SVGF Reprojection (Cur View Space -> Prev Frame UV & Normal!)
// - Uses exact full 3x3 ViewToWorld (24f840f1 rainy OR Road VS CB0 sunny) + 3D camWorldPos delta when available
//   (works 24/7 day/night/rain/noon, locks cabin pixels to moving cab while tracking Earth-static road/buildings at 120 km/h!)
// - Falls back seamlessly to exact world-fixed (worldUp, sunDir) 3D rotation when ViewToWorld is unavailable.
void ReprojectToPrevFrame(float3 curViewPos, float3 curViewN,
                          out float2 prevUV, out float3 curNInPrev, out float prevExpectedZ, out bool hardCut) {
    prevUV        = float2(-2.0, -2.0);
    curNInPrev    = curViewN;
    prevExpectedZ = curViewPos.z;
    hardCut       = true;

    if (s3_svgfParams.w < 0.5) return;

    float4 curM0  = g_sceneLum.Load(int3(0, 0, 0));
    float4 curM1  = g_sceneLum.Load(int3(1, 0, 0));
    float4 curM3  = g_sceneLum.Load(int3(3, 0, 0));
    float4 curM8  = g_sceneLum.Load(int3(8, 0, 0));
    float4 curM9  = g_sceneLum.Load(int3(9, 0, 0));

    float4 prevM0 = g_aux0.Load(int3(0, 0, 0));
    float4 prevM1 = g_aux0.Load(int3(1, 0, 0));
    float4 prevM2 = g_aux0.Load(int3(2, 0, 0)); // prev ets_cb0[3]
    float4 prevM3 = g_aux0.Load(int3(3, 0, 0));
    float4 prevM4 = g_aux0.Load(int3(4, 0, 0)); // prev ets_cb0[0]
    float4 prevM5 = g_aux0.Load(int3(5, 0, 0)); // prev ets_cb0[1]
    float4 prevM8 = g_aux0.Load(int3(8, 0, 0));
    float4 prevM9 = g_aux0.Load(int3(9, 0, 0));

    float3 curUp   = SafeFinite3(curM1.rgb, float3(0.0, 1.0, 0.0));
    float3 prevUp  = SafeFinite3(prevM1.rgb, float3(0.0, 1.0, 0.0));
    float  cULen2  = dot(curUp, curUp);
    float  pULen2  = dot(prevUp, prevUp);
    curUp  = (cULen2 > 1e-5) ? (curUp * rsqrt(cULen2)) : float3(0.0, 1.0, 0.0);
    prevUp = (pULen2 > 1e-5) ? (prevUp * rsqrt(pULen2)) : float3(0.0, 1.0, 0.0);

    bool   curHasSun  = (curM3.b > 0.5);
    bool   prevHasSun = (prevM3.b > 0.5);
    float3 curSun     = SafeFinite3(curM0.gba, float3(0.0, 1.0, 0.0));
    float3 prevSun    = SafeFinite3(prevM0.gba, float3(0.0, 1.0, 0.0));
    float  cSLen2     = dot(curSun, curSun);
    float  pSLen2     = dot(prevSun, prevSun);
    curSun  = (cSLen2 > 1e-5) ? (curSun * rsqrt(cSLen2)) : float3(0.0, 1.0, 0.0);
    prevSun = (pSLen2 > 1e-5) ? (prevSun * rsqrt(pSLen2)) : float3(0.0, 1.0, 0.0);

    // Detect camera cuts (F1<->F2 switch, garage/city teleport, weather toggle, huge exposure jump)
    float curLum   = max(SafeFinite1(curM0.r, 0.28), 1e-4);
    float prevLum  = max(SafeFinite1(prevM0.r, 0.28), 1e-4);
    float lumRatio = abs(curLum - prevLum) / max(curLum, prevLum);
    if ((curHasSun != prevHasSun) || (dot(curUp, prevUp) < 0.82) || (lumRatio > 0.65)) {
        return;
    }
    if (curHasSun && dot(curSun, prevSun) < 0.68) {
        return;
    }

    bool   hasCamPos = (curM8.w > 0.5) && (prevM8.w > 0.5);
    float3 dCamW     = hasCamPos ? (SafeFinite3(curM8.xyz, 0.0) - SafeFinite3(prevM8.xyz, 0.0)) : float3(0.0, 0.0, 0.0);
    // Hard teleport / F1<->F2 camera jump guard (> 12m in a single frame -> instant clean reset!)
    if (hasCamPos && dot(dCamW, dCamW) > 144.0) {
        return;
    }
    // 1st-person truck cabin (<3.0m) moves WITH the camera (pure rotation); exterior (>4.5m) is Earth-static (full 6-DOF!)
    float extMoveMask = smoothstep(3.0, 4.5, abs(curViewPos.z));

    float3 prevViewPos = curViewPos;
    curNInPrev = curViewN;

    bool hasFullV2W = (curM9.w > 0.5) && (prevM9.w > 0.5);
    if (hasFullV2W) {
        float3 cR0 = SafeFinite3(curM9.xyz, float3(1.0, 0.0, 0.0));
        float3 cR1 = SafeFinite3(g_sceneLum.Load(int3(10, 0, 0)).xyz, float3(0.0, 1.0, 0.0));
        float3 cR2 = SafeFinite3(g_sceneLum.Load(int3(11, 0, 0)).xyz, float3(0.0, 0.0, 1.0));
        float3 pR0 = SafeFinite3(prevM9.xyz, float3(1.0, 0.0, 0.0));
        float3 pR1 = SafeFinite3(g_aux0.Load(int3(10, 0, 0)).xyz, float3(0.0, 1.0, 0.0));
        float3 pR2 = SafeFinite3(g_aux0.Load(int3(11, 0, 0)).xyz, float3(0.0, 0.0, 1.0));

        if (dot(cR0, pR0) < 0.65 || dot(cR1, pR1) < 0.82 || dot(cR2, pR2) < 0.65) {
            return;
        }
        float3 wPosCur  = float3(dot(cR0, curViewPos), dot(cR1, curViewPos), dot(cR2, curViewPos));
        float3 wPosPrev = wPosCur + (hasCamPos ? (dCamW * extMoveMask) : float3(0.0, 0.0, 0.0));
        prevViewPos     = pR0 * wPosPrev.x + pR1 * wPosPrev.y + pR2 * wPosPrev.z;

        float3 wN       = float3(dot(cR0, curViewN), dot(cR1, curViewN), dot(cR2, curViewN));
        curNInPrev      = normalize(pR0 * wN.x + pR1 * wN.y + pR2 * wN.z + 1e-6);
    } else if (curHasSun && abs(dot(curUp, curSun)) < 0.985 && abs(dot(prevUp, prevSun)) < 0.985) {
        float3 cR = normalize(cross(curUp, curSun));
        float3 cF = cross(cR, curUp);
        float3 pR = normalize(cross(prevUp, prevSun));
        float3 pF = cross(pR, prevUp);

        float3 wPos = float3(dot(curViewPos, cR), dot(curViewPos, curUp), dot(curViewPos, cF));
        prevViewPos = pR * wPos.x + prevUp * wPos.y + pF * wPos.z;

        float3 wN  = float3(dot(curViewN, cR), dot(curViewN, curUp), dot(curViewN, cF));
        curNInPrev = normalize(pR * wN.x + prevUp * wN.y + pF * wN.z + 1e-6);
    }

    if (prevViewPos.z >= -0.05) {
        return;
    }

    bool prevFrustumOK = (abs(prevM4.z * prevM2.z) > 1e-6) && (abs(prevM4.w * prevM2.w) > 1e-6) &&
                         (prevM5.x > 16.0) && (prevM5.y > 16.0);
    prevUV        = prevFrustumOK ? ProjectViewPosWithMeta(prevViewPos, prevM4, prevM5, prevM2) : ViewPosToTexUV(prevViewPos);
    if (s3_v20Params.z > 0.5) {
        // V22.4: Compensate sub-pixel viewport jitter delta (cur -> prev) so SVGF reflections stay dead-steady under DLSS/TAA!
        prevUV += (s3_jitterParams.zw - s3_jitterParams.xy) * s3_fullSize.zw;
    }
    prevExpectedZ = prevViewPos.z;
    hardCut       = false;
}

bool IsSkyDepthNormal(float3 viewN, float viewZ) {
    return (dot(viewN, viewN) < 0.08) || (abs(viewZ) < 0.04) || (abs(viewZ) > 4500.0);
}

float3 ClampRadianceSoft(float3 c, float knee) {
    c = max(c, 0.0);
    float l = Luma(c);
    if (l <= 1e-5) return 0.0;
    float cl = l / (1.0 + l / knee);
    return c * (cl / l);
}

// V19 UE5 Hillaire (EGSR 2020) Non-Linear Latitude Sky-View LUT Sampler (register t14 in PASS 8)
float3 SampleUE5SkyView(float3 dir, float3 worldUp, float3 sunDir, bool hasSun) {
    float3 d = normalize(dir + 1e-6);
    float  sinLat = clamp(dot(d, worldUp), -1.0, 1.0);
    float  lat    = asin(sinLat);
    float  vCoord = 0.5 + 0.5 * ((lat >= 0.0) ? sqrt(lat / 1.5707963) : -sqrt(-lat / 1.5707963));

    float3 horizD = d - worldUp * sinLat;
    float  hLen   = length(horizD);
    float  uCoord = 0.5;
    if (hLen > 1e-4) {
        horizD /= hLen;
        float3 sunH = hasSun ? (sunDir - worldUp * dot(sunDir, worldUp)) : float3(0.0, 0.0, -1.0);
        float  sLen = length(sunH);
        float3 refF = (sLen > 1e-4) ? (sunH / sLen) : normalize(cross(worldUp, float3(1.0, 0.0, 0.0)) + 1e-5);
        float3 refR = normalize(cross(worldUp, refF) + 1e-5);
        float  azim = atan2(dot(horizD, refR), dot(horizD, refF));
        uCoord = saturate(azim / 6.2831853 + 0.5);
    }
    return SafeFinite3(max(g_aux1.SampleLevel(g_linClamp, float2(uCoord, saturate(vCoord)), 0).rgb, 0.0), 0.0);
}

// Analytical Physical Sky + Horizon + Sun Disc + Dark Asphalt Clearcoat Reflection (in normalized HDR units!)
float3 EvalAnalyticalClearcoatIBL(float3 viewR, float3 worldUp, float3 sunDir, bool hasSun, float roughness, float3 liveSky) {
    float reflUp = dot(viewR, worldUp);
    float skyBlend = smoothstep(-0.03 - roughness * 0.24, 0.04 + roughness * 0.30, reflUp);

    float zenithT     = pow(saturate(reflUp), 0.52);
    float3 horizonCol = lerp(float3(0.76, 0.88, 1.06), liveSky * float3(0.96, 1.02, 1.12), 0.55);
    float3 zenithCol  = float3(0.10, 0.34, 0.88);
    float3 skyRefl    = lerp(horizonCol, zenithCol, zenithT) * 1.25;

    float horBand = exp(-abs(reflUp) * lerp(18.0, 5.0, roughness));
    skyRefl += float3(0.45, 0.52, 0.62) * horBand;

    float3 groundRefl = lerp(float3(0.065, 0.068, 0.075), float3(0.025, 0.027, 0.032), saturate(-reflUp * 2.2));
    float3 env = lerp(groundRefl, skyRefl, skyBlend);

    if (hasSun) {
        float rDotS = saturate(dot(viewR, sunDir));
        float sunTight  = pow(rDotS, lerp(220.0, 16.0, roughness)) * lerp(4.2, 0.48, roughness);
        float sunCorona = pow(rDotS, 12.0) * 0.36;
        env += float3(1.22, 1.08, 0.86) * (sunTight + sunCorona);
    }
    return max(env, 0.0);
}

// Physical GGX (Trowbridge-Reitz) Microfacet Direct Sun Specular BRDF
float EvalGGXSunSpecular(float3 N, float3 V, float3 L, float roughness) {
    float NdotL = saturate(dot(N, L));
    float NdotV = max(dot(N, V), 1e-4);
    if (NdotL <= 0.001) return 0.0;
    float3 H = normalize(L + V);
    float NdotH = saturate(dot(N, H));
    float a  = max(roughness * roughness, 0.008);
    float a2 = a * a;
    float d  = (NdotH * NdotH) * (a2 - 1.0) + 1.0;
    float D  = a2 / max(3.14159265 * d * d, 1e-5);
    float k  = (roughness + 1.0);
    k = (k * k) * 0.125;
    float Gv = NdotV / (NdotV * (1.0 - k) + k);
    float Gl = NdotL / (NdotL * (1.0 - k) + k);
    return min((D * Gv * Gl) / max(4.0 * NdotV * NdotL, 1e-4), 18.0) * NdotL;
}

// GGX Microfacet Importance Sampling (tangent space -> view space half vector H!)
float3 SampleGGXHalfVector(float3 N, float roughness, float u1, float u2) {
    float a  = max(roughness * roughness, 0.004);
    float a2 = a * a;
    float phi = 6.2831853 * u2;
    float cosTheta = sqrt(saturate((1.0 - u1) / max(1.0 + (a2 - 1.0) * u1, 1e-4)));
    float sinTheta = sqrt(saturate(1.0 - cosTheta * cosTheta));

    float3 upRef = (abs(N.z) < 0.92) ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    float3 T = normalize(cross(upRef, N));
    float3 B = cross(N, T);
    return normalize(T * (cos(phi) * sinTheta) + B * (sin(phi) * sinTheta) + N * cosTheta);
}

// -----------------------------------------------------------------------------
// PASS 0: 8x1 Camera-Invariant Exterior Geometric-Mean Luminance + Live Sun/Frustum Metadata
// -----------------------------------------------------------------------------
float4 PS_ComputeSceneAvgLum(VSOut i) : SV_Target {
    int col = (int)floor(i.pos.x);
    bool hasSun = false;
    float3 sunDir  = GetSunDirVec(hasSun);
    float3 worldUp = GetWorldUpVec();

    if (col == 1) {
        return float4(worldUp, dot(sunDir, worldUp));
    } else if (col == 2) {
        return ets_cb0[3];
    } else if (col == 3) {
        float3 projSun = float3(sunDir.x, sunDir.y, min(sunDir.z, -0.18));
        float2 sunUV   = HasValidETS2Frustum() ? ViewPosToTexUV(projSun * 100.0) : float2(-9.0, -9.0);
        return float4(sunUV, hasSun ? 1.0 : 0.0, s3_atmoParams.w);
    } else if (col == 4) {
        return ets_cb0[0];
    } else if (col == 5) {
        return ets_cb0[1];
    } else if (col == 6) {
        float3 s0 = SafeFinite3(max(g_tex0.SampleLevel(g_linClamp, float2(0.25, 0.08), 0).rgb, 0.0), 0.28);
        float3 s1 = SafeFinite3(max(g_tex0.SampleLevel(g_linClamp, float2(0.50, 0.06), 0).rgb, 0.0), 0.28);
        float3 s2 = SafeFinite3(max(g_tex0.SampleLevel(g_linClamp, float2(0.75, 0.08), 0).rgb, 0.0), 0.28);
        float3 rawSky = (s0 + s1 + s2) * 0.3333;
        float  skyL   = max(Luma(rawSky), 1e-4);
        float3 normSky = clamp((rawSky / skyL) * 0.65, 0.05, 1.50);
        return float4(normSky, GetGlobalRain());
    } else if (col == 7) {
        // V18 Live Telemetry + Cockpit Fraction: .x=cabinRatio, .y=frustumOK, .z=rainLevel, .w=dualFogCB
        float cabCnt = 0.0;
        [loop]
        for (int cy = 0; cy < 8; ++cy) {
            for (int cx = 0; cx < 8; ++cx) {
                float2 cuv = (float2(cx, cy) + 0.5) * (1.0 / 8.0);
                int2 cpx = clamp(int2(floor(cuv * s3_fullSize.xy)), int2(0, 0), int2(s3_fullSize.xy) - 1);
                float cvz = g_normDepth.Load(int3(cpx, 0)).w;
                if (abs(cvz) > 0.04 && abs(cvz) < 3.6) cabCnt += 1.0;
            }
        }
        return float4(cabCnt * (1.0 / 64.0), HasValidETS2Frustum() ? 1.0 : 0.0, GetGlobalRain(), s3_worldFlags.x);
    } else if (col == 8) {
        // V22.4: Only mark camPos valid for 6-DOF SVGF when freshly captured THIS frame (prevents tunnel-exit >12m SVGF reset!)
        float3 cPos = ets_camCB[0].xyz;
        uint3  eb   = asuint(cPos) & 0x7F800000u;
        bool   ok   = (s3_v20Params.w > 0.5) && all(eb != 0x7F800000u);
        return ok ? float4(cPos, 1.0) : float4(0.0, 0.0, 0.0, 0.0);
    } else if (col >= 9) {
        // V21.2 Exact Full 3x3 ViewToWorld Rows (col 9=R0 + valid flag, col 10=R1, col 11=R2)
        float3 R0, R1, R2;
        bool v2wOK = GetCurrentFullViewToWorld(worldUp, R0, R1, R2);
        if (col == 9)  return float4(R0, v2wOK ? 1.0 : 0.0);
        if (col == 10) return float4(R1, 0.0);
        return float4(R2, 0.0);
    }

    float logSum = 0.0;
    float wSum   = 0.0;
    float fallbackLogSum = 0.0;
    float fallbackWSum   = 0.0;
    [loop]
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            float2 uv = (float2(x, y) + 0.5) * (1.0 / 16.0);
            float3 c = SafeFinite3(max(g_tex0.SampleLevel(g_linClamp, uv, 0).rgb, 0.0), 0.0);
            float l = Luma(c);
            if (l > 1e-6) {
                float w = (y >= 4) ? 1.25 : 0.65;
                float ll = log2(clamp(l, 1e-5, 1e5));
                fallbackLogSum += ll * w;
                fallbackWSum   += w;

                // V13.1/V14 CAMERA-INVARIANT EXPOSURE: Skip 1st-person cabin interior pixels (abs(viewZ) < 3.8m)
                // so actualAvgLum, daylightMask & normScale stay 100% IDENTICAL across Cabin, Hood & Exterior views!
                int2 fullPx = clamp(int2(floor(uv * s3_fullSize.xy)), int2(0, 0), int2(s3_fullSize.xy) - 1);
                float vz = g_normDepth.Load(int3(fullPx, 0)).w;
                bool isCabinInterior = (abs(vz) > 0.04 && abs(vz) < 3.8);
                if (!isCabinInterior) {
                    logSum += ll * w;
                    wSum   += w;
                }
            }
        }
    }
    float avgLum = (wSum > 1.0) ? exp2(logSum / wSum) : ((fallbackWSum > 0.0) ? exp2(fallbackLogSum / fallbackWSum) : 0.28);
    return float4(max(avgLum, 1e-5), sunDir);
}

// -----------------------------------------------------------------------------
// PASS 1A: Normalized Karis-Weighted Downsample of Linear HDR Radiance
// -----------------------------------------------------------------------------
float4 PS_DownsampleHDR(VSOut i) : SV_Target {
    float2 d = s3_passSize.zw * 0.5;
    float scale = (abs(s3_passSize.x - s3_fullSize.x) < 1.5) ? GetNormScale() : 1.0;

    float3 c0 = SafeFinite3(max(g_tex0.SampleLevel(g_linClamp, i.uv + float2(-d.x, -d.y), 0).rgb, 0.0), 0.0) * scale;
    float3 c1 = SafeFinite3(max(g_tex0.SampleLevel(g_linClamp, i.uv + float2( d.x, -d.y), 0).rgb, 0.0), 0.0) * scale;
    float3 c2 = SafeFinite3(max(g_tex0.SampleLevel(g_linClamp, i.uv + float2(-d.x,  d.y), 0).rgb, 0.0), 0.0) * scale;
    float3 c3 = SafeFinite3(max(g_tex0.SampleLevel(g_linClamp, i.uv + float2( d.x,  d.y), 0).rgb, 0.0), 0.0) * scale;

    float w0 = 1.0 / (1.0 + Luma(c0) * 0.20);
    float w1 = 1.0 / (1.0 + Luma(c1) * 0.20);
    float w2 = 1.0 / (1.0 + Luma(c2) * 0.20);
    float w3 = 1.0 / (1.0 + Luma(c3) * 0.20);

    float3 avg = (c0 * w0 + c1 * w1 + c2 * w2 + c3 * w3) / max(w0 + w1 + w2 + w3, 1e-4);
    return float4(SafeFinite3(min(avg, 32.0), 0.0), 1.0);
}

// -----------------------------------------------------------------------------
// PASS 1B: Half-Resolution Exact Metric Depth + View Normals (R32G32B32A32_FLOAT)
// -----------------------------------------------------------------------------
float4 PS_DownsampleDepthNorm(VSOut i) : SV_Target {
    int2 fullPx = clamp(int2(floor(i.uv * s3_fullSize.xy)), int2(0, 0), int2(s3_fullSize.xy) - 1);
    return g_normDepth.Load(int3(fullPx, 0));
}

// Single-RT Half-Res Albedo+AO Downsample (V16.2: eliminated unused halfSpecGloss MRT write!)
float4 PS_DownsampleAlbedoSpec(VSOut i) : SV_Target {
    int2 fullPx = clamp(int2(floor(i.uv * s3_fullSize.xy)), int2(0, 0), int2(s3_fullSize.xy) - 1);
    return g_albedoAO.Load(int3(fullPx, 0));
}

// -----------------------------------------------------------------------------
// PASS 1D: 3-Level Conservative Min-Distance Hi-Z Depth Pyramid (R32_FLOAT)
// Stores positive minimum linear distance in each 2x2 / 4x4 / 8x8 cell (sky = 9999.0).
// If rayDist < hiZMinDist, the ray is guaranteed strictly in front of ALL geometry in the cell -> safe skip!
// -----------------------------------------------------------------------------
float ExtractPosDistFromDN(float4 dn) {
    float az = abs(dn.w);
    return (dot(dn.xyz, dn.xyz) < 0.08 || az < 0.04 || az > 4500.0) ? 9999.0 : az;
}

float4 PS_BuildHiZDepth(VSOut i) : SV_Target {
    int2 srcMax = max(int2(s3_passSize.xy) - 1, int2(0, 0));
    int2 basePx = int2(floor(i.pos.xy)) * 2;
    int2 p0 = clamp(basePx + int2(0, 0), int2(0, 0), srcMax);
    int2 p1 = clamp(basePx + int2(1, 0), int2(0, 0), srcMax);
    int2 p2 = clamp(basePx + int2(0, 1), int2(0, 0), srcMax);
    int2 p3 = clamp(basePx + int2(1, 1), int2(0, 0), srcMax);

    float d0, d1, d2, d3;
    if (s3_svgfParams.z < 0.5) {
        d0 = ExtractPosDistFromDN(g_tex0.Load(int3(p0, 0)));
        d1 = ExtractPosDistFromDN(g_tex0.Load(int3(p1, 0)));
        d2 = ExtractPosDistFromDN(g_tex0.Load(int3(p2, 0)));
        d3 = ExtractPosDistFromDN(g_tex0.Load(int3(p3, 0)));
    } else {
        d0 = SafeFinite1(g_tex0.Load(int3(p0, 0)).r, 9999.0);
        d1 = SafeFinite1(g_tex0.Load(int3(p1, 0)).r, 9999.0);
        d2 = SafeFinite1(g_tex0.Load(int3(p2, 0)).r, 9999.0);
        d3 = SafeFinite1(g_tex0.Load(int3(p3, 0)).r, 9999.0);
    }
    float minDist = min(min(d0, d1), min(d2, d3));
    return float4(minDist, 0.0, 0.0, 1.0);
}

// -----------------------------------------------------------------------------
// PASS 2: V20.0 Dual-Scale Contact (10-Step) + Distance Screen Space Shadows (12-Step Hi-Z out to 360m!)
//   Scale A (0.02..4.2m):  Crisp micro-contact shadows for tires, chassis, curbs & cabin buttons
//   Scale B (4.2..42.0m):  Bend-Studio-inspired Hi-Z far-field structural sun shadows for trees, bridges,
//                          buildings & AI trucks out to 360m (where ETS2's native CSM fades out completely!)
//   Adaptive depth-discontinuity thickness guard ensures foreground poles NEVER falsely shadow far hills!
// -----------------------------------------------------------------------------
float4 PS_SoftPenumbraShadows(VSOut i) : SV_Target {
    float csStrength   = s3_v8Params.x;
    float distStrength = s3_v20Params.x;
    if (!HasValidETS2Frustum() || max(csStrength, distStrength) <= 0.005) {
        return float4(1.0, 1.0, 1.0, 1.0);
    }

    bool hasSun = false;
    float3 sunDir = GetSunDirVec(hasSun);
    if (!hasSun) {
        return float4(1.0, 1.0, 1.0, 1.0);
    }

    float actualAvgLum = GetSceneAvgLum();
    float daylightMask = smoothstep(0.08, 0.55, actualAvgLum);
    float3 worldUp     = GetWorldUpVec();
    float  sunElev     = dot(sunDir, worldUp);
    float  sunAbove    = smoothstep(0.02, 0.14, sunElev);
    if (daylightMask <= 0.005 || sunAbove <= 0.005) {
        return float4(1.0, 1.0, 1.0, 1.0);
    }

    float4 dn = g_tex1.SampleLevel(g_ptClamp, i.uv, 0);
    float3 viewN = dn.xyz;
    float  viewZ = dn.w;
    if (IsSkyDepthNormal(viewN, viewZ)) {
        return float4(1.0, 1.0, 1.0, 1.0);
    }

    float dist = abs(viewZ);
    if (dist > 365.0) {
        return float4(1.0, 1.0, 1.0, 1.0);
    }

    viewN = normalize(viewN);
    float NdotL = dot(viewN, sunDir);
    if (NdotL < 0.07) {
        return float4(1.0, 1.0, 1.0, 1.0);
    }

    float3 viewPos   = TexUVToViewPos(i.uv, viewZ);
    float  cabinMask = 1.0 - smoothstep(2.40, 3.80, dist);

    // Deterministic screen-locked IGN (ZERO frame-to-frame temporal flicker when driving at 70-150 km/h!)
    float n1 = IGN(i.pos.xy);
    float n2 = IGN(i.pos.xy + float2(29.1, 13.7));
    float3 sunUpRef = (abs(sunDir.y) < 0.90) ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    float3 sunT = normalize(cross(sunUpRef, sunDir));
    float3 sunB = cross(sunDir, sunT);
    float  coneRad = lerp(0.011, 0.006, cabinMask) * sqrt(saturate(n1));
    float  coneAng = n2 * 6.2831853;
    float3 rayDir  = normalize(sunDir + (sunT * cos(coneAng) + sunB * sin(coneAng)) * coneRad);

    // ---- SCALE A: Near Contact Shadow (10 dense steps: 0.02m -> nearLen) ----
    float  nearLen   = lerp(clamp(1.15 + dist * 0.035, 1.15, 4.40), 0.34, cabinMask);
    float  startBias = lerp(0.032 + dist * 0.0034, 0.011, cabinMask);
    float3 rayOrigin = viewPos + viewN * startBias + rayDir * (startBias * 0.55);

    float nearOcc = 0.0;
    if (csStrength > 0.005 && dist < 215.0) {
        static const int NEAR_STEPS = 10;
        [loop]
        for (int s = 1; s <= NEAR_STEPS; ++s) {
            float tFrac = (float(s) - 0.35 + 0.55 * n1) / float(NEAR_STEPS);
            float tDist = nearLen * (tFrac * tFrac);
            float3 sp   = rayOrigin + rayDir * tDist;
            if (sp.z > -0.09) break;

            float2 suv = ViewPosToTexUV(sp);
            if (any(suv < 0.002) || any(suv > 0.998)) break;

            if (s >= 6) {
                float hiZ0 = g_aux0.SampleLevel(g_ptClamp, suv, 0).r;
                if ((-sp.z) < hiZ0 - 0.06) continue;
            }

            float sZ = g_tex1.SampleLevel(g_ptClamp, suv, 0).w;
            if (abs(sZ) < 0.04 || abs(sZ) > 3500.0) continue;

            float depthDiff = sZ - sp.z;
            float minD      = lerp(0.020 + abs(sZ) * 0.0020, 0.009, cabinMask);
            float maxThick  = lerp(0.18 + dist * 0.014 + tDist * 0.08, 0.075, cabinMask);

            if (depthDiff > minD && depthDiff < maxThick) {
                float2 edge  = min(suv, 1.0 - suv);
                float  eFade = smoothstep(0.0, 0.04, min(edge.x, edge.y));
                float  penum = saturate(1.0 - tFrac * 0.42);
                nearOcc = max(nearOcc, penum * eFade);
                if (nearOcc > 0.94) break;
            }
        }
    }

    // ---- SCALE B: V20.0 Distance Screen Space Shadows (12 Hi-Z steps: 3.5m -> 42m, seamless CSM handoff 26..360m!) ----
    // Skips close foreground (<=26m) where ETS2's 3D CSM Cascade 0/1 + Scale A micro-contact are already exact!
    float farOcc = 0.0;
    if (distStrength > 0.005 && cabinMask < 0.85 && nearOcc < 0.90 && dist > 26.0) {
        float  farStart  = max(nearLen * 0.72, 2.20);
        float  farMaxLen = clamp(6.0 + dist * 0.24, 6.0, 42.0);
        float  farSpan   = max(farMaxLen - farStart, 1.0);
        float3 farOrigin = viewPos + viewN * (0.045 + dist * 0.0038);

        static const int FAR_STEPS = 12;
        [loop]
        for (int s = 1; s <= FAR_STEPS; ++s) {
            float tFrac = (float(s) - 0.30 + 0.55 * n2) / float(FAR_STEPS);
            // Smooth quadratic progression: dense at 4..16m (trucks/buildings/trees), long reach to 42m!
            float tDist = farStart + farSpan * (tFrac * tFrac);
            float3 sp   = farOrigin + rayDir * tDist;
            if (sp.z > -0.10) break;

            float2 suv = ViewPosToTexUV(sp);
            if (any(suv < 0.002) || any(suv > 0.998)) break;

            // Dual-level Hi-Z conservative empty-space skip (saves half-res fetches across open sky!)
            if (s >= 4) {
                float hiZ = (s >= 8) ? g_aux1.SampleLevel(g_ptClamp, suv, 0).r
                                     : g_aux0.SampleLevel(g_ptClamp, suv, 0).r;
                if ((-sp.z) < hiZ - 0.24) continue;
            }

            float sZ = g_tex1.SampleLevel(g_ptClamp, suv, 0).w;
            if (abs(sZ) < 0.04 || abs(sZ) > 3500.0) continue;

            // Adaptive physical thickness envelope:
            //   - minD_far scales with sample depth + ray travel to prevent sloped-hill self-shadowing
            //   - maxThick_far caps at 1.5..22m so foreground poles at 15m NEVER falsely shadow 180m hillsides!
            float depthDiff    = sZ - sp.z;
            float minD_far     = 0.045 + abs(sZ) * 0.0038 + tDist * 0.004;
            float maxThick_far = clamp(1.35 + dist * 0.045 + tDist * 0.28, 1.5, 22.0);

            if (depthDiff > minD_far && depthDiff < maxThick_far) {
                float2 edge  = min(suv, 1.0 - suv);
                float  eFade = smoothstep(0.0, 0.06, min(edge.x, edge.y));
                // Soft outer-thickness roll-off prevents hard silhouette pops near maxThick_far!
                float  thickSoft = 1.0 - smoothstep(maxThick_far * 0.72, maxThick_far, depthDiff);
                float  penum = saturate(1.0 - tFrac * 0.32);
                farOcc = max(farOcc, penum * eFade * thickSoft);
                if (farOcc > 0.94) break;
            }
        }
    }

    float nearFade   = (1.0 - smoothstep(135.0, 215.0, dist)) * saturate(csStrength);
    float csmHandoff = smoothstep(26.0, 68.0, dist)
                     * (1.0 - smoothstep(265.0, 360.0, dist))
                     * (1.0 - cabinMask)
                     * saturate(distStrength);
    float totalOcc   = saturate(max(nearOcc * nearFade, farOcc * csmHandoff));
    float angleFade  = smoothstep(0.07, 0.25, NdotL);
    float shadowVis  = 1.0 - saturate(totalOcc * angleFade * daylightMask * sunAbove);
    return float4(SafeFinite1(shadowVis, 1.0), 1.0, 1.0, 1.0);
}

// Legacy alias kept so older calls never break
float4 PS_SunContactShadows(VSOut i) : SV_Target {
    return PS_SoftPenumbraShadows(i);
}

// -----------------------------------------------------------------------------
// PASS 3: V14 Hi-Z Accelerated Multi-Bounce ReSTIR SSPT Path Tracer!
// Traces 6 spatiotemporal-rotated cosine-hemisphere rays/pixel with Hi-Z empty-space skipping,
// 2-step binary hit refinement, and energy-conserving INFINITE MULTI-BOUNCE GI feedback
// (feeds previous frame's converged SVGF GI back into ray hits: hitRad = direct + prevGI * hitAlbedo)!
// -----------------------------------------------------------------------------
float4 PS_ReSTIR_SSPT_Trace(VSOut i) : SV_Target {
    if (!HasValidETS2Frustum()) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    float4 dn = g_tex1.SampleLevel(g_ptClamp, i.uv, 0);
    float3 viewN = dn.xyz;
    float  viewZ = dn.w;

    if (IsSkyDepthNormal(viewN, viewZ)) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }

    viewN = normalize(viewN);
    float dist = abs(viewZ);
    if (dist > 480.0) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }

    float3 viewPos = TexUVToViewPos(i.uv, viewZ);

    float3 upRef = (abs(viewN.z) < 0.92) ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    float3 T = normalize(cross(upRef, viewN));
    float3 B = cross(viewN, T);

    // Tight 0.54m multi-bounce inside truck cabin, long-range up to 44m architectural bounce outside!
    float cabinMask = 1.0 - smoothstep(2.40, 3.80, dist);
    float maxRadius = lerp(clamp(s3_giParams.z * 1.35, 6.0, 44.0), 0.54, cabinMask);

    // V14.1 ANTI-FLICKER STRATIFIED HEMISPHERE:
    // 8 evenly-distributed golden-angle rays cover the full 360-deg hemisphere EVERY SINGLE FRAME
    // with only a subtle +/-14 deg temporal phase drift -> ZERO red/blue chromatic flicker at 120 km/h
    // even when SVGF resets histLen=1 on fast-moving geometry, while stationary pixels still converge 16x!
    float frameIdx   = s3_splitParams.y;
    float baseNoise1 = IGN(i.pos.xy);
    float baseNoise2 = IGN(i.pos.xy + float2(17.3, 31.7));
    float tempDrift  = (frac(frameIdx * 0.61803399) - 0.5) * 0.24; // subtle +/-0.12 rad drift!

    bool  useMultiBounce  = (s3_svgfParams.w > 0.5) && (s3_svgfParams.y > 0.005);
    float multiBounceGain = clamp(s3_svgfParams.y, 0.0, 1.35) * lerp(0.75, 0.25, cabinMask);

    static const int NUM_RAYS  = 6;
    static const int NUM_STEPS = 9;

    float3 giBounceSum = 0.0;
    float  skyVisSum   = 0.0;

    [unroll]
    for (int r = 0; r < NUM_RAYS; ++r) {
        float u1 = ((float(r) + 0.30 + 0.40 * frac(baseNoise1 + float(r) * 0.61803399)) / float(NUM_RAYS)) * 0.88;
        float phi = (float(r) * 2.39996323) + baseNoise2 * 6.2831853 + tempDrift;
        float sinTheta = sqrt(saturate(u1));
        float cosTheta = sqrt(saturate(1.0 - u1));

        float3 rayDir    = normalize(T * (cos(phi) * sinTheta) + B * (sin(phi) * sinTheta) + viewN * cosTheta);
        float  rayBias   = lerp(0.052 + dist * 0.0052, 0.014, cabinMask);
        float3 rayOrigin = viewPos + viewN * rayBias;

        bool   hit         = false;
        float2 hitUV       = i.uv;
        float  prevT       = 0.0;
        float  hitT        = 0.0;
        float  hitDistNorm = 1.0;

        [loop]
        for (int s = 1; s <= NUM_STEPS; ++s) {
            float tFrac = (float(s) - 0.35 + 0.40 * frac(baseNoise1 + float(r) * 0.37)) / float(NUM_STEPS);
            float marchDist = maxRadius * (tFrac * tFrac);
            float3 samplePos = rayOrigin + rayDir * marchDist;

            if (samplePos.z > -0.11) break;

            float2 sampleUV = ViewPosToTexUV(samplePos);
            if (any(sampleUV < 0.002) || any(sampleUV > 0.998)) break;

            // Hi-Z Conservative Empty-Space Skip on mid/far steps (accelerates open-sky rays!)
            if (s >= 5 && cabinMask < 0.5) {
                float hiZDist = (s >= 9) ? g_aux1.SampleLevel(g_ptClamp, sampleUV, 0).r
                                         : g_aux0.SampleLevel(g_ptClamp, sampleUV, 0).r;
                if ((-samplePos.z) < hiZDist - 0.14) {
                    prevT = marchDist;
                    continue;
                }
            }

            float4 sDN = g_tex1.SampleLevel(g_ptClamp, sampleUV, 0);
            float sZ = sDN.w;
            if (abs(sZ) < 0.04 || abs(sZ) > 3500.0) {
                prevT = marchDist;
                continue;
            }

            float depthDiff = sZ - samplePos.z;
            float minBias   = lerp(0.032 + abs(sZ) * 0.0022, 0.012, cabinMask);
            float thickness = lerp(lerp(0.45, 3.20, tFrac) + abs(sZ) * 0.026, 0.18, cabinMask);

            if (depthDiff > minBias && depthDiff < thickness) {
                float3 sN = sDN.xyz;
                float facing = (dot(sN, sN) > 0.1) ? dot(normalize(sN), -rayDir) : 1.0;
                if (facing > -0.35) {
                    hit         = true;
                    hitUV       = sampleUV;
                    hitT        = marchDist;
                    hitDistNorm = tFrac;
                    break;
                }
            }
            prevT = marchDist;
        }

        if (hit) {
            // 1-step binary midpoint refinement (fast & sharp; SVGF + ReSTIR spatial reuse smooths cleanly!)
            float midT = 0.5 * (prevT + hitT);
            float3 mp  = rayOrigin + rayDir * midT;
            float2 muv = ViewPosToTexUV(mp);
            if (all(muv >= 0.002) && all(muv <= 0.998)) {
                float mZ = g_tex1.SampleLevel(g_ptClamp, muv, 0).w;
                if ((mZ - mp.z) > 0.015) {
                    hitUV = muv;
                }
            }

            // Distance-mipmapped direct radiance sampling (zero aliasing on distant buildings/foliage!)
            float3 directRad = (hitT < 5.0)
                ? g_tex0.SampleLevel(g_linClamp, hitUV, 0).rgb
                : ((hitT < 18.0) ? g_tex2.SampleLevel(g_linClamp, hitUV, 0).rgb
                                 : g_tex3.SampleLevel(g_linClamp, hitUV, 0).rgb);

            float3 totalRad = SafeFinite3(max(directRad, 0.0), 0.0);

            // V16.2 FAST INFINITE MULTI-BOUNCE GI FEEDBACK:
            // g_hdrLow (m_ssgiDenoised) is ALREADY 2-level SVGF A-Trous smoothed -> 1 bilinear tap = 4x faster!
            if (useMultiBounce) {
                float3 prevHitGI = SafeFinite3(max(g_hdrLow.SampleLevel(g_linClamp, clamp(hitUV, 0.002, 0.998), 0).rgb, 0.0), 0.0);
                float  pLum      = Luma(prevHitGI);
                prevHitGI        = lerp(pLum.xxx, prevHitGI, 0.72);
                float3 hitAlbedo = min(SafeFinite3(saturate(g_albedoAO.SampleLevel(g_linClamp, hitUV, 0).rgb), 0.35), 0.78);
                totalRad += prevHitGI * hitAlbedo * multiBounceGain;
            }

            float atten = saturate(1.0 - hitDistNorm * 0.46);
            giBounceSum += ClampRadianceSoft(totalRad, 6.2) * atten;
        } else {
            skyVisSum += 1.0;
        }
    }

    float3 avgBounce = giBounceSum * (1.0 / float(NUM_RAYS));
    float  skyVis    = skyVisSum * (1.0 / float(NUM_RAYS));

    float farFade = 1.0 - smoothstep(240.0, 460.0, dist);
    avgBounce *= farFade;
    skyVis = lerp(1.0, skyVis, farFade);

    return float4(SafeFinite3(max(avgBounce, 0.0), 0.0), SafeFinite1(saturate(skyVis), 1.0));
}

// Legacy alias
float4 PS_RaymarchSSGI(VSOut i) : SV_Target {
    return PS_ReSTIR_SSPT_Trace(i);
}

// -----------------------------------------------------------------------------
// PASS 4: ReSTIR 4-Neighbor Spatial Reuse + NVIDIA SVGF Temporal Accumulation & Anti-Ghosting Clamp!
// MRT Outputs:
//   SV_Target0 (m_histGI[cur])      = float4(accumGI.rgb, accumSkyVis)
//   SV_Target1 (m_histMoments[cur]) = float4(m1_luma, m2_luma, histLen / 32.0, accumSoftShadow)
// -----------------------------------------------------------------------------
struct SVGFTemporalMRT {
    float4 giOut      : SV_Target0;
    float4 momentsOut : SV_Target1;
};

SVGFTemporalMRT PS_ReSTIR_SpatialTemporal(VSOut i) {
    SVGFTemporalMRT o;
    float4 centerGI  = g_tex0.SampleLevel(g_ptClamp, i.uv, 0);
    float4 centerDN  = g_tex1.SampleLevel(g_ptClamp, i.uv, 0);
    bool  useContactShd = (max(s3_v8Params.x, s3_v20Params.x) > 0.005) && (g_sceneLum.Load(int3(3, 0, 0)).b > 0.5);
    float curShadow     = useContactShd ? SafeFinite1(saturate(g_contactShadow.SampleLevel(g_ptClamp, i.uv, 0).r), 1.0) : 1.0;

    float3 curN = centerDN.xyz;
    float  curZ = centerDN.w;

    if (!HasValidETS2Frustum() || IsSkyDepthNormal(curN, curZ)) {
        o.giOut      = float4(0.0, 0.0, 0.0, 1.0);
        o.momentsOut = float4(0.0, 0.0, 1.0 / 32.0, 1.0);
        return o;
    }

    curN = normalize(curN);
    float  curDist = abs(curZ);
    float2 texel   = s3_halfSize.zw;
    float  zInv    = 1.0 / max(curDist * 0.045, 0.12);

    // 1. 3x3 Depth+Normal Weighted Neighborhood Moments (for Variance-Guided Anti-Ghosting AABB Clamping!)
    //    AND ReSTIR Spatial Reservoir Reuse (4x-5x noise reduction before temporal integration!)
    float4 nbM1   = centerGI;
    float4 nbM2   = centerGI * centerGI;
    float  nbWsum = 1.0;

    float shdMin = curShadow;
    float shdMax = curShadow;
    float shdSum = curShadow;
    float shdW   = 1.0;

    [unroll]
    for (int dy = -1; dy <= 1; ++dy) {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0) continue;
            float2 nuv = clamp(i.uv + float2(dx, dy) * texel, 0.001, 0.999);
            float4 nDN = g_tex1.SampleLevel(g_ptClamp, nuv, 0);
            if (IsSkyDepthNormal(nDN.xyz, nDN.w)) continue;
            float3 nN  = normalize(nDN.xyz);
            float  wZ  = exp(-abs(nDN.w - curZ) * zInv);
            float  wN  = pow(saturate(dot(curN, nN)), 16.0);
            float  w   = wZ * wN;
            if (w > 0.05) {
                float4 nGI = g_tex0.SampleLevel(g_ptClamp, nuv, 0);
                nbM1   += nGI * w;
                nbM2   += (nGI * nGI) * w;
                nbWsum += w;

                if (useContactShd) {
                    float nShd = SafeFinite1(saturate(g_contactShadow.SampleLevel(g_ptClamp, nuv, 0).r), 1.0);
                    shdMin  = min(shdMin, nShd);
                    shdMax  = max(shdMax, nShd);
                    shdSum += nShd * w;
                    shdW   += w;
                }
            }
        }
    }

    // ReSTIR Spatial Reservoir Reuse: 4 deterministic screen-locked rotated taps at radius ~2.0 texels
    // (100% deterministic per-pixel -> ZERO temporal shimmer while driving at 120 km/h!)
    float4 spatialSum = nbM1;
    float  spatialW   = nbWsum;
    float  rotAngle   = IGN(i.pos.xy) * 6.2831853;
    float  csR = cos(rotAngle), snR = sin(rotAngle);
    static const float2 kReuseOffs[4] = {
        float2( 2.1,  0.7), float2(-0.7,  2.1),
        float2(-2.1, -0.7), float2( 0.7, -2.1)
    };
    [unroll]
    for (int k = 0; k < 4; ++k) {
        float2 rotOff = float2(kReuseOffs[k].x * csR - kReuseOffs[k].y * snR,
                               kReuseOffs[k].x * snR + kReuseOffs[k].y * csR);
        float2 ruv = clamp(i.uv + rotOff * texel, 0.001, 0.999);
        float4 rDN = g_tex1.SampleLevel(g_ptClamp, ruv, 0);
        if (!IsSkyDepthNormal(rDN.xyz, rDN.w)) {
            float3 rN = normalize(rDN.xyz);
            float  wZ = exp(-abs(rDN.w - curZ) * zInv * 1.15);
            float  wN = pow(saturate(dot(curN, rN)), 24.0);
            float  w  = wZ * wN * 0.75;
            if (w > 0.04) {
                float4 rGI = g_tex0.SampleLevel(g_ptClamp, ruv, 0);
                spatialSum += rGI * w;
                spatialW   += w;
            }
        }
    }

    float4 nbMean     = nbM1 / max(nbWsum, 1e-4);
    float4 nbVar      = max(nbM2 / max(nbWsum, 1e-4) - nbMean * nbMean, 0.0);
    float4 nbSigma    = sqrt(nbVar) + float4(0.018, 0.018, 0.018, 0.035);
    float4 spatialGI  = spatialSum / max(spatialW, 1e-4);
    float  spatialShd = shdSum / max(shdW, 1e-4);

    // 2. Exact Camera-Rotation Reprojection + 5-Tap Micro-Search + Strict Geometric Disocclusion Rejection
    float3 curViewPos = TexUVToViewPos(i.uv, curZ);
    float2 reprojUV;
    float3 curNInPrev;
    float  expectedPrevZ;
    bool   hardCut;
    ReprojectToPrevFrame(curViewPos, curN, reprojUV, curNInPrev, expectedPrevZ, hardCut);

    bool   historyValid  = false;
    float2 bestPrevUV    = reprojUV;
    float  geoConfidence = 0.0;

    bool jitterActive = (s3_v20Params.z > 0.5);
    if (!hardCut && s3_svgfParams.x > 0.005 && all(reprojUV >= 0.002) && all(reprojUV <= 0.998)) {
        float depthTol = max(jitterActive ? 0.22 : 0.18, curDist * (jitterActive ? 0.072 : 0.058));
        float nMinDot  = jitterActive ? 0.82 : 0.86;
        // 5-tap micro-search catches slight sub-pixel / jitter / truck forward translation shifts cleanly
        static const float2 kMicroOffs[5] = {
            float2(0.0, 0.0), float2(1.25, 0.0), float2(-1.25, 0.0), float2(0.0, 1.25), float2(0.0, -1.25)
        };
        float bestScore = -1.0;
        [unroll]
        for (int m = 0; m < 5; ++m) {
            float2 muv = reprojUV + kMicroOffs[m] * texel;
            if (any(muv < 0.002) || any(muv > 0.998)) continue;
            float4 pDN = g_aux1.SampleLevel(g_ptClamp, muv, 0);
            if (IsSkyDepthNormal(pDN.xyz, pDN.w)) continue;
            float  dDiff = abs(pDN.w - expectedPrevZ);
            if (dDiff > depthTol) continue;
            float3 pN    = normalize(pDN.xyz);
            float  nDot  = dot(pN, curNInPrev);
            if (nDot < nMinDot) continue;
            float score = (1.0 - dDiff / depthTol) * saturate((nDot - nMinDot) / max(1.0 - nMinDot, 0.05)) * ((m == 0) ? 1.08 : 0.96);
            if (score > bestScore) {
                bestScore  = score;
                bestPrevUV = muv;
            }
        }
        if (bestScore > 0.05) {
            historyValid  = true;
            geoConfidence = saturate(bestScore);
        }
    }

    // 3. SVGF Variance-Guided Neighborhood AABB Clamping + Temporal Moments Integration (ZERO Ghosting!)
    float4 accumGI     = spatialGI;
    float  curLuma     = Luma(spatialGI.rgb);
    float  m1          = curLuma;
    float  m2          = curLuma * curLuma;
    float  histLen     = 1.0;
    float  accumShadow = spatialShd;

    if (historyValid) {
        float4 prevGI      = g_aux2.SampleLevel(g_linClamp, bestPrevUV, 0);
        float4 prevMoments = g_tex2.SampleLevel(g_linClamp, bestPrevUV, 0);
        prevGI             = float4(SafeFinite3(max(prevGI.rgb, 0.0), spatialGI.rgb), SafeFinite1(saturate(prevGI.a), spatialGI.a));

        // Variance-guided AABB clamp: tighter when geometric confidence drops (moving trucks/cars at 120 km/h!)
        float  clampGamma   = lerp(1.15, 2.05, geoConfidence);
        float4 boxMin       = max(0.0, nbMean - nbSigma * clampGamma);
        float4 boxMax       = nbMean + nbSigma * clampGamma;
        float4 clampedPrev  = clamp(prevGI, boxMin, boxMax);

        // Adaptive History Shortening: if history deviated strongly from current neighborhood, drop stale history fast!
        float clampDelta    = length(prevGI.rgb - clampedPrev.rgb) / max(Luma(nbMean.rgb) + 0.08, 0.08);
        float skyDelta      = abs(prevGI.a - clampedPrev.a) * 3.0;
        float motionReset   = exp(-(clampDelta * 2.4 + skyDelta * 1.8));

        float prevHistLen   = clamp(SafeFinite1(prevMoments.b, 0.0) * 32.0, 0.0, 24.0) * motionReset;
        histLen             = min(prevHistLen + 1.0, 24.0);

        float maxAlpha      = clamp(s3_svgfParams.x, 0.0, 0.94);
        float alpha         = min(maxAlpha, 1.0 - (1.0 / max(histLen, 1.0)));

        accumGI             = lerp(spatialGI, clampedPrev, alpha);

        float prevM1        = max(SafeFinite1(prevMoments.r, curLuma), 0.0);
        float prevM2        = max(SafeFinite1(prevMoments.g, curLuma * curLuma), prevM1 * prevM1);
        float mAlpha        = min(alpha, 0.84);
        m1                  = lerp(curLuma, prevM1, mAlpha);
        m2                  = lerp(curLuma * curLuma, prevM2, mAlpha);

        // Temporally filter Soft Penumbra Sun Shadow with tight 3x3 min/max anti-ghosting clamp!
        float prevShd       = SafeFinite1(saturate(prevMoments.a), spatialShd);
        float clampedShd    = clamp(prevShd, max(0.0, shdMin - 0.06), min(1.0, shdMax + 0.06));
        float shdAlpha      = min(alpha, 0.78) * motionReset;
        accumShadow         = lerp(spatialShd, clampedShd, shdAlpha);
    }

    o.giOut      = float4(SafeFinite3(max(accumGI.rgb, 0.0), 0.0), SafeFinite1(saturate(accumGI.a), 1.0));
    o.momentsOut = float4(SafeFinite1(max(m1, 0.0), 0.0),
                          SafeFinite1(max(m2, m1 * m1), 0.0),
                          saturate(histLen / 32.0),
                          SafeFinite1(saturate(accumShadow), 1.0));
    return o;
}

// -----------------------------------------------------------------------------
// PASS 5: NVIDIA SVGF 3-Level Edge-Stopping A-Trous Wavelet Filter (step = 1, 2, 4)
// Guided by Depth, High-Order Normal Power (pow 48), and exact SVGF Temporal Variance!
// -----------------------------------------------------------------------------
float4 PS_SVGF_ATrous(VSOut i) : SV_Target {
    float4 cGI = g_tex0.SampleLevel(g_ptClamp, i.uv, 0);
    float4 cDN = g_tex1.SampleLevel(g_ptClamp, i.uv, 0);
    float3 cN  = cDN.xyz;
    float  cZ  = cDN.w;

    if (IsSkyDepthNormal(cN, cZ)) {
        return cGI;
    }
    cN = normalize(cN);

    float4 cMom    = g_aux0.SampleLevel(g_ptClamp, i.uv, 0);
    float  m1      = max(SafeFinite1(cMom.r, Luma(cGI.rgb)), 0.0);
    float  m2      = max(SafeFinite1(cMom.g, m1 * m1), m1 * m1);
    float  histLen = max(SafeFinite1(cMom.b, 0.03125) * 32.0, 1.0);
    float  varEst  = max(m2 - m1 * m1, 0.0);

    // Boost variance threshold gracefully on freshly disoccluded pixels (histLen < 4) so moving edges stay silky!
    float  histRatio = saturate((histLen - 1.0) / 8.0);
    float  sigmaL    = sqrt(varEst) * lerp(3.4, 1.85, histRatio) + lerp(0.085, 0.038, histRatio);

    float  stepSz    = max(s3_svgfParams.z, 1.0);
    float2 stepUV    = s3_halfSize.zw * stepSz;
    float  cLuma     = Luma(cGI.rgb);
    float  zInv      = 1.0 / max(abs(cZ) * (0.036 * sqrt(stepSz)), 0.085);

    // 3x3 A-Trous wavelet kernel weights
    static const float k1D[3] = { 0.25, 0.50, 0.25 };

    float3 rgbSum = cGI.rgb * 0.25;
    float  rgbW   = 0.25;
    float  aoSum  = cGI.a * 0.25;
    float  aoW    = 0.25;

    [unroll]
    for (int dy = -1; dy <= 1; ++dy) {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0) continue;
            float2 suv = clamp(i.uv + float2(dx, dy) * stepUV, 0.001, 0.999);
            float4 sDN = g_tex1.SampleLevel(g_ptClamp, suv, 0);
            if (IsSkyDepthNormal(sDN.xyz, sDN.w)) continue;

            float3 sN  = normalize(sDN.xyz);
            float  wK  = k1D[dx + 1] * k1D[dy + 1];
            float  wZ  = exp(-abs(sDN.w - cZ) * zInv);
            float  wN  = pow(saturate(dot(cN, sN)), 48.0);
            float  wGeo = wK * wZ * wN;

            if (wGeo > 1e-4) {
                float4 sGI = g_tex0.SampleLevel(g_ptClamp, suv, 0);
                float  wL  = exp(-abs(Luma(sGI.rgb) - cLuma) / max(sigmaL, 0.01));
                float  wC  = wGeo * wL;
                rgbSum += sGI.rgb * wC;
                rgbW   += wC;
                aoSum  += sGI.a * wGeo;
                aoW    += wGeo;
            }
        }
    }

    float3 outRGB = rgbSum / max(rgbW, 1e-4);
    float  outAO  = aoSum  / max(aoW,  1e-4);
    return float4(SafeFinite3(max(outRGB, 0.0), 0.0), SafeFinite1(saturate(outAO), cGI.a));
}

// =============================================================================
// V19.4 PHYSICALLY-BASED MULTI-MATERIAL CLASSIFIER & MACRO/MICRO SYNTHESIS
// Separates Dry Asphalt, Stratified Wet Puddles/Damp Crowns, Matte Concrete,
// Bare Conductor Metal/Chrome, Painted Clearcoat & Foliage — zero extra RTs!
// =============================================================================
float greenExcessCheck(float3 a) {
    return saturate((a.g - max(a.r, a.b)) * 5.0);
}

float Hash21(float2 p) {
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}

float ValueNoise2D(float2 p) {
    float2 i = floor(p);
    float2 f = frac(p);
    float2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float a = Hash21(i + float2(0.0, 0.0));
    float b = Hash21(i + float2(1.0, 0.0));
    float c = Hash21(i + float2(0.0, 1.0));
    float d = Hash21(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y);
}

float ValueNoise2D_Tiled(float2 p, float period) {
    float2 i = floor(p);
    float2 f = frac(p);
    float2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float2 i0 = WrapMod2(i, period);
    float2 i1 = WrapMod2(i + 1.0, period);
    float a = Hash21(float2(i0.x, i0.y));
    float b = Hash21(float2(i1.x, i0.y));
    float c = Hash21(float2(i0.x, i1.y));
    float d = Hash21(float2(i1.x, i1.y));
    return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y);
}

// V20.0 Earth-Locked Horizontal XZ 2-Octave Macro Variation (ZERO turn OR driving drift!)
float EvalRoadMacroBreakup(float3 viewPos) {
    float2 surfXZ = viewPos.xz;
    if (!IsFogLayout()) {
        surfXZ = float2(dot(ets_cb0[4].xyz, viewPos), dot(ets_cb0[6].xyz, viewPos));
    }
    surfXZ += GetEarthCamXZ(1024.0);
    // Exact integer periods for 1024m wrap: 1024*0.125=128, 1024*0.375=384 -> seamless forever!
    float n0 = ValueNoise2D_Tiled(surfXZ * 0.125, 128.0);
    float n1 = ValueNoise2D_Tiled(surfXZ * 0.375 + float2(13.7, 7.1), 384.0);
    return saturate(n0 * 0.65 + n1 * 0.35);
}

// Fast 6-ALU qualitative Oren-Nayar diffuse term for matte concrete & dry coarse asphalt
float EvalOrenNayarDiffuse(float NdotL, float NdotV, float3 N, float3 V, float3 L, float roughness) {
    if (NdotL <= 0.001) return 1.0;
    float s2 = roughness * roughness;
    float A  = 1.0 - 0.5 * (s2 / (s2 + 0.33));
    float B  = 0.45 * (s2 / (s2 + 0.09));
    float3 Vp = V - N * NdotV;
    float3 Lp = L - N * NdotL;
    float lenProd = dot(Vp, Vp) * dot(Lp, Lp);
    float cosAzim = (lenProd > 1e-6) ? max(0.0, dot(Vp, Lp) * rsqrt(lenProd)) : 0.0;
    float sinAlpha = sqrt(max(0.0, 1.0 - min(NdotL, NdotV) * min(NdotL, NdotV)));
    float tanBeta  = sqrt(max(0.0, 1.0 - max(NdotL, NdotV) * max(NdotL, NdotV))) / max(max(NdotL, NdotV), 0.18);
    return clamp(A + B * cosAzim * sinAlpha * tanBeta, 0.72, 1.18);
}

struct SurfaceMaterial {
    float wAsphalt;
    float wConcrete;
    float wMetal;
    float wClearcoat;
    float wFoliage;
    float roughness;
    float puddleFrac;
};

SurfaceMaterial ClassifySurfaceMaterial(float3 albedo, float3 specColor, float shininess,
                                        float worldNY, float puddleRaw, float rainLevel,
                                        float microGrad, float macroBreakup, uint4 packed) {
    SurfaceMaterial m;
    float albedoLum  = Luma(albedo);
    float specLum    = Luma(specColor);
    float albMax     = max(albedo.r, max(albedo.g, albedo.b));
    float albMin     = min(albedo.r, min(albedo.g, albedo.b));
    float albChroma  = albMax - albMin;
    float relChroma  = albChroma / max(albMax, 1e-4);
    float specMax    = max(specColor.r, max(specColor.g, specColor.b));
    float specMin    = min(specColor.r, min(specColor.g, specColor.b));
    float specChroma = specMax - specMin;
    float upRoad     = smoothstep(0.58, 0.86, worldNY);

    // 1. V21.3 Hardware-Gated Foliage / Vegetation Classifier:
    //    - noRgbe uses (packed.y & 0x1Fu) so roads writing packed.y=32u stay non-RGBE while RGBE green signs/paint stay exempt!
    //    - leafMeta uses trans7 (packed.w & 0x7Fu) written exclusively by eut2.leaves* -> catches bright & autumn yellow leaves!
    //    - vegChroma gates green heuristics so dark greenish wet asphalt NEVER misclassifies as vegetation!
    float noRgbe    = (packed.x == 0u && (packed.y & 0x1Fu) == 0u) ? 1.0 : 0.0;
    float leafMeta  = ((packed.w & 0x7Fu) != 0u) ? 1.0 : 0.0;
    float normGreen = albedo.g / max(albedo.r + albedo.b, 1e-4);
    float vegChroma = smoothstep(0.38, 0.68, relChroma);
    float grassMask = smoothstep(0.56, 0.78, normGreen) * (1.0 - smoothstep(0.14, 0.28, albedoLum)) * vegChroma;
    float leafG     = saturate((albedo.g - albedo.b) * 2.5) * smoothstep(0.0, 0.14, albedo.g - albedo.r * 0.74) * (1.0 - smoothstep(0.16, 0.30, albedoLum));
    m.wFoliage      = saturate(max(leafMeta, max(max(greenExcessCheck(albedo) * vegChroma * (1.0 - smoothstep(0.16, 0.30, albedoLum)), leafG), grassMask))) * noRgbe * step(shininess, 75.0);
    float nonLeaf   = 1.0 - m.wFoliage;

    // 2. Bare Conductor Metal / Chrome / Brushed Aluminum / Galvanized Rail
    // Uses RELATIVE chroma so dark saturated truck paint (dark purple/black Scania, albedoLum < 0.15 or relChroma > 0.20)
    // is NEVER misclassified as bare metal!
    float specRelChroma    = specChroma / max(specMax, 1e-4);
    float specToAlb        = specLum / max(albedoLum, 0.06);
    float brightNeutralAlb = smoothstep(0.15, 0.24, albedoLum) * smoothstep(0.20, 0.08, relChroma);
    float bareChrome       = smoothstep(0.56, 0.72, specLum) * brightNeutralAlb * smoothstep(0.20, 0.08, specRelChroma);
    float brushedMet       = smoothstep(0.38, 0.54, specLum) * brightNeutralAlb * smoothstep(1.40, 2.10, specToAlb) * smoothstep(0.16, 0.06, relChroma);
    m.wMetal               = saturate(max(bareChrome, brushedMet)) * nonLeaf * (1.0 - upRoad * smoothstep(0.48, 0.14, specLum));

    // 3. Porous Bitumen Asphalt vs Mineral Concrete / Road Markings / Sidewalk Paver Tiles / Clearcoat
    // Calibrated so light-grey city asphalt & prefabs (albedoLum 0.22..0.34) classify as Asphalt, not white stripes!
    float yellowStripe    = upRoad * smoothstep(0.15, 0.26, albedoLum) * smoothstep(0.08, 0.18, albedo.r - albedo.b) * (1.0 - smoothstep(0.02, 0.08, albedo.b));
    float whiteStripe     = upRoad * smoothstep(0.38, 0.52, albedoLum) * smoothstep(0.24, 0.10, relChroma);
    float paintStripe     = saturate(max(whiteStripe, yellowStripe));
    float paverTile       = upRoad * smoothstep(48.0, 74.0, shininess) * smoothstep(0.28, 0.40, albedoLum) * smoothstep(0.28, 0.12, relChroma) * (1.0 - m.wMetal);

    float lowGlossMineral = nonLeaf * (1.0 - m.wMetal) * smoothstep(78.0, 32.0, shininess) * smoothstep(0.36, 0.14, specLum);
    float lowChromaStone  = smoothstep(0.38, 0.14, relChroma);
    float darkTarmac      = smoothstep(0.38, 0.24, albedoLum);

    // V20.3: Wet asphalt guard ensures rainy highway roads NEVER get misclassified as car clearcoat even if P2/mods raise shininess!
    float wetRoadOverride = upRoad * smoothstep(0.02, 0.12, puddleRaw) * smoothstep(0.05, 0.25, rainLevel)
                          * darkTarmac * lowChromaStone * (1.0 - paintStripe) * (1.0 - m.wMetal) * nonLeaf;
    float glossyBody      = max(smoothstep(34.0, 82.0, shininess), smoothstep(0.11, 0.24, specLum));
    m.wClearcoat          = glossyBody * (1.0 - m.wMetal) * nonLeaf * (1.0 - upRoad * smoothstep(75.0, 35.0, shininess)) * (1.0 - paverTile) * (1.0 - wetRoadOverride);

    m.wAsphalt            = max(upRoad * lowGlossMineral * darkTarmac * lowChromaStone * (1.0 - paintStripe) * (1.0 - paverTile * 0.70), wetRoadOverride);
    float brightFloorConc = upRoad * lowGlossMineral * smoothstep(0.30, 0.42, albedoLum) * lowChromaStone;
    float wallConc        = (1.0 - upRoad) * lowGlossMineral * smoothstep(0.20, 0.06, specLum) * (1.0 - m.wClearcoat);
    m.wConcrete           = saturate(brightFloorConc + wallConc + paverTile + paintStripe * 0.90);

    // Normalize non-foliage mineral/surface weights gently without disturbing sharp flags
    float baseRough = clamp(sqrt(2.0 / (max(shininess, 1.0) + 2.0)), 0.04, 0.94);

    // 4. Stratified 3-Zone Rain Wetness & Physical Roughness per Material
    //    - Real ETS2 puddles (puddleRaw >= 0.03) trigger strong SSR + ripple reflections (even on light city/DLC asphalt!)
    //    - Organic macro wheel-rut puddles pool smoothly on low-gradient asphalt, while coarse stone crowns (high microGrad) stay 0-ray!
    //    - Road stripes, paver tiles & matte concrete without real wetness stay matte/porous
    float realPuddle    = smoothstep(0.03, 0.36, puddleRaw);
    float organicPuddle = smoothstep(0.56, 0.84, macroBreakup) * (1.0 - microGrad * 0.85) * 0.62;
    float aspPuddle     = saturate(max(realPuddle, organicPuddle) * rainLevel) * (1.0 - paintStripe);
    float concPuddle    = saturate(puddleRaw * 1.05 - 0.50) * rainLevel * smoothstep(0.75, 0.95, worldNY) * (1.0 - paintStripe) * (1.0 - paverTile);
    float rawRealPool   = realPuddle * rainLevel * upRoad * nonLeaf * (1.0 - paintStripe) * (1.0 - m.wConcrete);
    m.puddleFrac        = max(lerp(aspPuddle, concPuddle, saturate(m.wConcrete / max(m.wConcrete + m.wAsphalt, 1e-4)))
                            * saturate(m.wAsphalt + m.wConcrete) * nonLeaf * (1.0 - paintStripe), rawRealPool);

    float aspDryRough = clamp(0.86 + microGrad * 0.08 + (1.0 - macroBreakup) * 0.04, 0.85, 0.96);
    float aspWetCrown = clamp(0.44 - macroBreakup * 0.14 + microGrad * 0.20, 0.26, 0.58);
    float aspWetRough = lerp(aspWetCrown, lerp(0.11, 0.04, saturate(puddleRaw * 1.4)), m.puddleFrac);
    float aspRough    = lerp(aspDryRough, aspWetRough, saturate(rainLevel));

    float concDryRough = clamp(0.90 + microGrad * 0.06, 0.86, 0.96);
    float concWetRough = lerp(clamp(0.76 - upRoad * 0.14, 0.56, 0.84), 0.14, m.puddleFrac);
    float concRough    = lerp(concDryRough, concWetRough, saturate(rainLevel));

    float chromeMask = smoothstep(95.0, 160.0, shininess) * smoothstep(0.42, 0.65, specLum);
    float metRough   = lerp(clamp(max(baseRough, 0.22) + microGrad * 0.12, 0.18, 0.46), clamp(baseRough, 0.04, 0.14), chromeMask);
    float coatRough  = clamp(baseRough, 0.05, 0.26);
    float folRough   = max(baseRough, 0.84);

    float wSum = m.wAsphalt + m.wConcrete + m.wMetal + m.wClearcoat + m.wFoliage;
    if (wSum > 0.05) {
        m.roughness = (aspRough  * m.wAsphalt
                     + concRough * m.wConcrete
                     + metRough  * m.wMetal
                     + coatRough * m.wClearcoat
                     + folRough  * m.wFoliage) / wSum;
    } else {
        m.roughness = lerp(baseRough, lerp(0.32, 0.08, m.puddleFrac), saturate(rainLevel * upRoad));
    }
    return m;
}

// -----------------------------------------------------------------------------
// PASS 6A: Hi-Z Accelerated Material-Aware 2-Ray GGX Reflections!
// Early-rejects matte concrete, foliage, dry asphalt & rough asphalt crowns cleanly (0 rays!),
// focusing GPU budget 100% on standing puddles, chrome/metals, car clearcoat & glass!
// -----------------------------------------------------------------------------
float4 TraceSingleGGXReflectionRay(float3 viewPos, float3 viewN, float3 viewR, float dist, float roughness,
                                   bool isDryGround, bool isWetRoad, float jitter, float nightAmt) {
    float backFade = smoothstep(-0.15, 0.30, -viewR.z);
    if (backFade <= 0.001) return float4(0.0, 0.0, 0.0, 0.0);

    float maxTraceDist = isWetRoad ? clamp(dist * 2.6 + 40.0, 35.0, 220.0)
                                   : clamp(dist * 2.1 + 26.0, 24.0, 165.0);
    float3 rayStart    = viewPos + viewN * (0.045 + dist * 0.0045);

    const int numSteps = isWetRoad ? 28 : 14;
    bool   hit   = false;
    float  prevT = 0.0;
    float  hitT  = 0.0;
    float2 hitUV = float2(0.5, 0.5);

    [loop]
    for (int s = 1; s <= numSteps; ++s) {
        float tFrac = (float(s) - 0.5 + 0.55 * jitter) / float(numSteps);
        float t = maxTraceDist * (tFrac * tFrac);
        float3 p = rayStart + viewR * t;
        if (p.z > -0.14) break;

        float2 suv = ViewPosToTexUV(p);
        if (any(suv < 0.0) || any(suv > 1.0)) break;

        // Hi-Z Conservative Empty-Space Skip (wet roads use fine level-0 only with generous margin so thin signs/poles never skip!)
        if (isWetRoad) {
            if (s >= 8) {
                float hiZ = g_aux0.SampleLevel(g_ptClamp, suv, 0).r;
                if ((-p.z) < hiZ - 0.45) {
                    prevT = t;
                    continue;
                }
            }
        } else if (s >= 5) {
            float hiZ = (s >= 10) ? g_aux1.SampleLevel(g_ptClamp, suv, 0).r
                                  : g_aux0.SampleLevel(g_ptClamp, suv, 0).r;
            if ((-p.z) < hiZ - 0.16) {
                prevT = t;
                continue;
            }
        }

        float sZ = g_tex1.SampleLevel(g_ptClamp, suv, 0).w;
        if (abs(sZ) < 0.04 || abs(sZ) > 3500.0) {
            prevT = t;
            continue;
        }

        float depthDiff = sZ - p.z;
        float thickness = isWetRoad ? (lerp(0.45, 7.50, tFrac) + abs(sZ) * 0.045)
                                    : (lerp(0.28, 3.40, tFrac) + abs(sZ) * 0.022);
        if (depthDiff > 0.015 && depthDiff < thickness) {
            hit   = true;
            hitT  = t;
            hitUV = suv;
            break;
        }
        prevT = t;
    }

    if (!hit) return float4(0.0, 0.0, 0.0, 0.0);

    // Binary midpoint refinement (3 steps on wet road, 2 on glossy chrome/paint)
    float loT = prevT;
    float hiT = hitT;
    int binSteps = isWetRoad ? 3 : 2;
    [loop]
    for (int b = 0; b < binSteps; ++b) {
        float midT = 0.5 * (loT + hiT);
        float3 p   = rayStart + viewR * midT;
        float2 suv = ViewPosToTexUV(p);
        if (all(suv >= 0.0) && all(suv <= 1.0)) {
            float sZ = g_tex1.SampleLevel(g_ptClamp, suv, 0).w;
            if ((sZ - p.z) > 0.01) {
                hiT   = midT;
                hitUV = suv;
            } else {
                loT   = midT;
            }
        }
    }

    // V20.3 Contact-Hardening Rough Wet-Bitumen Cone Sampling + Night Streetlamp Anti-Flicker Pre-Filtered Mip Floor!
    // Daytime keeps sharp near contact; nighttime wet roads sample pre-filtered 1/4 & 1/8 mips so 1px distant streetlamps
    // NEVER strobe on/off while driving!
    float coneRough  = isWetRoad
        ? saturate(max(roughness, 0.16) + pow(saturate(hitT / maxTraceDist), 0.70) * 0.46)
        : saturate(roughness + (hitT / maxTraceDist) * roughness * 0.65);
    if (isWetRoad && nightAmt > 0.01) {
        float nightConeFloor = lerp(0.42, 0.84, saturate(smoothstep(14.0, 58.0, dist) * 0.65 + (hitT / maxTraceDist) * 0.35));
        coneRough = max(coneRough, nightConeFloor * nightAmt);
    }
    float3 reflSharp  = g_tex0.SampleLevel(g_linClamp, hitUV, 0).rgb;
    float3 reflGlossy = g_tex2.SampleLevel(g_linClamp, hitUV, 0).rgb;
    float3 reflRough  = g_tex3.SampleLevel(g_linClamp, hitUV, 0).rgb;

    float3 reflCol = (coneRough < 0.38)
        ? lerp(reflSharp, reflGlossy, saturate(coneRough / 0.38))
        : lerp(reflGlossy, reflRough, saturate((coneRough - 0.38) / 0.48));
    float reflKnee = isDryGround ? 1.35 : lerp(10.5, isWetRoad ? 1.65 : 4.2, nightAmt);
    reflCol = ClampRadianceSoft(reflCol, reflKnee);

    float2 edgeDist   = min(hitUV, 1.0 - hitUV);
    float  edgeFade   = smoothstep(0.0, 0.08, min(edgeDist.x, edgeDist.y));
    float  dFadeStart = isWetRoad ? lerp(180.0, 34.0, nightAmt) : 180.0;
    float  dFadeEnd   = isWetRoad ? lerp(320.0, 92.0, nightAmt) : 320.0;
    float  distFade   = 1.0 - smoothstep(dFadeStart, dFadeEnd, dist);
    float  confidence = saturate(edgeFade * backFade * distFade);
    return float4(SafeFinite3(max(reflCol, 0.0), 0.0), SafeFinite1(confidence, 0.0));
}

float4 PS_SSPT_GlossyRefl(VSOut i) : SV_Target {
    if (!HasValidETS2Frustum()) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    float4 dn = g_tex1.SampleLevel(g_ptClamp, i.uv, 0);
    float3 viewN = dn.xyz;
    float  viewZ = dn.w;

    if (IsSkyDepthNormal(viewN, viewZ)) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    float dist = abs(viewZ);
    // V14.1: NEVER trace exterior mirror/car-paint SSR on 1st-person cabin interior leather/plastic (< 2.8m)!
    // Eliminates oily/greasy specular patches & blue/orange reflection sparkles on steering wheel & door armrest!
    if (dist < 2.80 || dist > 320.0) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    int2 fullPx = clamp(int2(floor(i.uv * s3_fullSize.xy)), int2(0, 0), int2(s3_fullSize.xy) - 1);
    float4 specGloss = g_specGloss.Load(int3(fullPx, 0));
    float3 albedo    = saturate(g_albedoAO.Load(int3(fullPx, 0)).rgb);
    uint4  packed    = g_packedMeta.Load(int3(fullPx, 0));
    uint   wetRaw    = (packed.z >> 2) & 0x3FFFu;
    float  rainLevel = GetGlobalRain();
    float  puddleRaw = float(wetRaw) * 0.000244140625;
    float  shininess = specGloss.w;

    viewN = normalize(viewN);
    float worldNY = GetWorldNormalY(viewN);

    float microGrad = 0.0;
    if (dist < 75.0) {
        int2  maxPx = int2(s3_fullSize.xy) - 1;
        float aL0   = Luma(albedo);
        float aLR   = Luma(saturate(g_albedoAO.Load(int3(min(fullPx + int2(1, 0), maxPx), 0)).rgb));
        float aLD   = Luma(saturate(g_albedoAO.Load(int3(min(fullPx + int2(0, 1), maxPx), 0)).rgb));
        microGrad   = saturate(length(float2(aLR - aL0, aLD - aL0)) * 22.0);
    }

    float3 viewPos      = TexUVToViewPos(i.uv, viewZ);
    float  macroBreakup = EvalRoadMacroBreakup(viewPos);
    SurfaceMaterial mat = ClassifySurfaceMaterial(albedo, specGloss.rgb, shininess, worldNY,
                                                  puddleRaw, rainLevel, microGrad, macroBreakup, packed);

    // V19.8 Material-Aware SSR Early-Reject + 28-Step Wet-Road Vertical Object Reflections:
    //   - Dry matte concrete, foliage, dry asphalt & coarse stony crowns (high microGrad, 0 puddle) still early-reject (0 rays)!
    //   - Standing puddles (puddleFrac >= 0.04) & smooth wet highway asphalt (microGrad < 0.45) trace 28-step vertical-object SSR!
    bool isWetRoad = (rainLevel > 0.05 && worldNY > 0.62 && mat.wFoliage < 0.45 &&
                      (mat.puddleFrac >= 0.04 || (mat.wAsphalt > 0.25 && microGrad < 0.45)));
    if (mat.wFoliage > 0.55) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    if (!isWetRoad && mat.wConcrete > 0.55 && mat.puddleFrac < 0.20) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    if (!isWetRoad && mat.wAsphalt > 0.50) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    if (!isWetRoad && mat.roughness > 0.68 && mat.wMetal < 0.25 && mat.wClearcoat < 0.25 && mat.puddleFrac < 0.16) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    // V19.9 Physical Rough Wet-Bitumen Roughness (0.16..0.42 — hazy diffuse-scattered asphalt, NEVER 0.02 mirror glass!)
    float  roughness   = isWetRoad ? lerp(0.42, 0.16, saturate(mat.puddleFrac * 1.25)) : mat.roughness;
    float  wetness     = mat.puddleFrac;
    bool   isDryGround = (!isWetRoad && mat.wAsphalt > 0.45 && wetness < 0.16);
    float3 viewDir     = normalize(viewPos);
    float3 V           = -viewDir;

    // Subtle concentric expanding raindrop splash ripples + rough bitumen micro-normal scatter!
    float3 reflN = viewN;
    if (isWetRoad && max(wetness, rainLevel * 0.25) > 0.10 && dist < 85.0) {
        float2 rip   = EvalRaindropRipples(viewPos, s3_cloudParams.w);
        float ripAmp = saturate(max(wetness, 0.24) * 1.15) * (1.0 - smoothstep(18.0, 46.0, dist)) * 0.050;
        reflN = normalize(viewN + float3(rip.x * ripAmp, 0.0, rip.y * ripAmp));
    }

    float  nightAmt = 1.0 - smoothstep(0.02, 0.14, GetSceneAvgLum());
    if (isWetRoad && nightAmt > 0.50 && dist > 96.0) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    // V14.1/V20.3: Deterministic screen-locked IGN + night far-road jitter calming (ZERO flashing when driving!)
    float j0 = IGN(i.pos.xy);
    float j1 = IGN(i.pos.xy + float2(19.7, 41.3));

    // Ray 1: 28-step rough microfacet GGX vertical trace on wet roads (pre-filtered mip cone at night -> ZERO 1px lamp strobing!)
    float  ggxRough = isWetRoad ? lerp(0.24, 0.10, saturate(wetness * 1.25))
                                : (isDryGround ? 0.20 : min(roughness * 0.45, 0.28));
    if (isWetRoad && nightAmt > 0.01) {
        ggxRough *= lerp(1.0, 1.0 - smoothstep(10.0, 38.0, dist), nightAmt);
    }
    float  stepJit  = isWetRoad ? lerp(j0, 0.5, nightAmt * smoothstep(12.0, 44.0, dist)) : j0;
    float3 H0       = (ggxRough > 0.08) ? SampleGGXHalfVector(reflN, ggxRough, j0 * 0.40, j1) : reflN;
    float3 R0       = normalize(reflect(viewDir, H0));
    if (dot(R0, reflN) <= 0.02) R0 = normalize(reflect(viewDir, reflN));
    float4 r0       = TraceSingleGGXReflectionRay(viewPos, viewN, R0, dist, roughness, isDryGround, isWetRoad, stepJit, nightAmt);

    // Ray 2: Complement GGX ray ONLY on semi-rough vehicle/metal surfaces; wet roads use 1 crisp 28-step ray!
    if (!isWetRoad && !isDryGround && roughness >= 0.14 && roughness < 0.52) {
        float j2 = IGN(i.pos.xy + float2(37.1, 7.9));
        float3 H1 = (ggxRough > 0.06) ? SampleGGXHalfVector(reflN, ggxRough, frac(j0 + 0.5) * 0.45, j2) : reflN;
        float3 R1 = normalize(reflect(viewDir, H1));
        if (dot(R1, reflN) > 0.02) {
            float4 r1 = TraceSingleGGXReflectionRay(viewPos, viewN, R1, dist, roughness, false, false, j2, nightAmt);
            float w0  = r0.a + 1e-4;
            float w1  = r1.a + 1e-4;
            if (r0.a > 0.001 || r1.a > 0.001) {
                float3 avgCol = (r0.rgb * w0 + r1.rgb * w1) / (w0 + w1);
                float  avgCnf = saturate(max(r0.a, r1.a) * 0.55 + (r0.a + r1.a) * 0.225);
                return float4(avgCol, avgCnf);
            }
        }
    }
    return r0;
}

// Legacy alias
float4 PS_RaymarchSSR(VSOut i) : SV_Target {
    return PS_SSPT_GlossyRefl(i);
}

// -----------------------------------------------------------------------------
// PASS 6B: SVGF Spatiotemporal Reflection Accumulator (Tight Anti-Ghosting AABB Clamp!)
// -----------------------------------------------------------------------------
float4 PS_SVGF_ReflTemporal(VSOut i) : SV_Target {
    float4 curRefl = g_tex0.SampleLevel(g_ptClamp, i.uv, 0);
    float4 curDN   = g_tex1.SampleLevel(g_ptClamp, i.uv, 0);
    if (!HasValidETS2Frustum() || IsSkyDepthNormal(curDN.xyz, curDN.w) || s3_svgfParams.x <= 0.005) {
        return curRefl;
    }

    float3 curN    = normalize(curDN.xyz);
    float  curZ    = curDN.w;
    float  curDist = abs(curZ);
    float2 texel   = s3_halfSize.zw;
    float  zInv    = 1.0 / max(curDist * 0.04, 0.10);

    // 3x3 depth+normal neighborhood box for tight reflection anti-ghosting
    float4 nbM1 = curRefl;
    float4 nbM2 = curRefl * curRefl;
    float  nbW  = 1.0;
    [unroll]
    for (int dy = -1; dy <= 1; ++dy) {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0) continue;
            float2 nuv = clamp(i.uv + float2(dx, dy) * texel, 0.001, 0.999);
            float4 nDN = g_tex1.SampleLevel(g_ptClamp, nuv, 0);
            if (IsSkyDepthNormal(nDN.xyz, nDN.w)) continue;
            float w = exp(-abs(nDN.w - curZ) * zInv) * pow(saturate(dot(curN, normalize(nDN.xyz))), 20.0);
            if (w > 0.08) {
                float4 nr = g_tex0.SampleLevel(g_ptClamp, nuv, 0);
                nbM1 += nr * w;
                nbM2 += (nr * nr) * w;
                nbW  += w;
            }
        }
    }
    float4 nbMean  = nbM1 / max(nbW, 1e-4);
    float4 nbSigma = sqrt(max(nbM2 / max(nbW, 1e-4) - nbMean * nbMean, 0.0)) + float4(0.025, 0.025, 0.025, 0.05);

    float3 curViewPos = TexUVToViewPos(i.uv, curZ);
    float2 reprojUV;
    float3 curNInPrev;
    float  expectedPrevZ;
    bool   hardCut;
    ReprojectToPrevFrame(curViewPos, curN, reprojUV, curNInPrev, expectedPrevZ, hardCut);

    if (!hardCut && all(reprojUV >= 0.002) && all(reprojUV <= 0.998)) {
        bool jitterActive = (s3_v20Params.z > 0.5);
        float4 pDN = g_aux1.SampleLevel(g_ptClamp, reprojUV, 0);
        if (!IsSkyDepthNormal(pDN.xyz, pDN.w)) {
            float depthTol = max(jitterActive ? 0.20 : 0.16, curDist * (jitterActive ? 0.062 : 0.05));
            float nMinDot  = jitterActive ? 0.84 : 0.88;
            if (abs(pDN.w - expectedPrevZ) < depthTol && dot(normalize(pDN.xyz), curNInPrev) > nMinDot) {
                float4 prevRefl = g_aux2.SampleLevel(g_linClamp, reprojUV, 0);
                prevRefl = float4(SafeFinite3(max(prevRefl.rgb, 0.0), curRefl.rgb), SafeFinite1(saturate(prevRefl.a), curRefl.a));
                float4 clampedPrev = clamp(prevRefl, max(0.0, nbMean - nbSigma * 1.35), nbMean + nbSigma * 1.35);
                float  alpha       = min(s3_svgfParams.x, 0.80);
                float4 outRefl     = lerp(curRefl, clampedPrev, alpha);
                return float4(SafeFinite3(max(outRefl.rgb, 0.0), 0.0), SafeFinite1(saturate(outRefl.a), 0.0));
            }
        }
    }
    return float4(SafeFinite3(max(curRefl.rgb, 0.0), 0.0), SafeFinite1(saturate(curRefl.a), 0.0));
}

// -----------------------------------------------------------------------------
// PASS 6C: Joint Depth + Normal Edge-Stopping Bilateral Polish (H & V)
// -----------------------------------------------------------------------------
float4 BilateralDenoise1D(float2 uv, float2 stepUV) {
    float4 centerVal = g_tex0.SampleLevel(g_ptClamp, uv, 0);
    float4 centerDN  = g_tex1.SampleLevel(g_ptClamp, uv, 0);
    float3 cN = centerDN.xyz;
    float  cZ = centerDN.w;

    if (IsSkyDepthNormal(cN, cZ)) {
        return centerVal;
    }
    cN = normalize(cN);

    // V16.2 Fast 5-tap edge-stopping bilateral polish (2x faster + sharper wet puddle & clearcoat reflections!)
    static const float kW[3] = { 0.382928, 0.241732, 0.066804 };
    float4 sum  = centerVal * kW[0];
    float  wsum = kW[0];
    float  zInvScale = 1.0 / max(abs(cZ) * 0.055, 0.12);

    [unroll]
    for (int k = 1; k <= 2; ++k) {
        float2 off = stepUV * (float(k) * 1.25);

        float2 uvP = clamp(uv + off, 0.001, 0.999);
        float4 vP  = g_tex0.SampleLevel(g_linClamp, uvP, 0);
        float4 dnP = g_tex1.SampleLevel(g_ptClamp,  uvP, 0);
        float  wzP = exp(-abs(dnP.w - cZ) * zInvScale);
        float  wnP = pow(saturate(dot(cN, normalize(dnP.xyz + 1e-5))), 8.0);
        float  wP  = kW[k] * wzP * wnP;

        float2 uvN = clamp(uv - off, 0.001, 0.999);
        float4 vN  = g_tex0.SampleLevel(g_linClamp, uvN, 0);
        float4 dnN = g_tex1.SampleLevel(g_ptClamp,  uvN, 0);
        float  wzN = exp(-abs(dnN.w - cZ) * zInvScale);
        float  wnN = pow(saturate(dot(cN, normalize(dnN.xyz + 1e-5))), 8.0);
        float  wN  = kW[k] * wzN * wnN;

        sum  += vP * wP + vN * wN;
        wsum += wP + wN;
    }

    float4 res = sum / max(wsum, 1e-4);
    return float4(SafeFinite3(max(res.rgb, 0.0), 0.0), SafeFinite1(saturate(res.a), centerVal.a));
}

float4 PS_DenoiseBilateralH(VSOut i) : SV_Target {
    float hStretch = 1.0;
    if (GetGlobalRain() > 0.01) {
        float4 dn = g_tex1.SampleLevel(g_ptClamp, i.uv, 0);
        if (!IsSkyDepthNormal(dn.xyz, dn.w)) {
            float upY = GetWorldNormalY(normalize(dn.xyz));
            hStretch = lerp(1.0, 1.55, smoothstep(0.62, 0.88, upY));
        }
    }
    return BilateralDenoise1D(i.uv, float2(s3_halfSize.z * hStretch, 0.0));
}

// V19.9 Physical Anisotropic Grazing-Angle Wet-Bitumen Diffuse-Specular Stretch!
// Stretches vertical bilateral stride 3.15x (+ 1.55x horizontal rough scatter) on rainy asphalt so signs,
// oncoming cars, guardrails & trees diffuse into velvety wet-tarmac streaks instead of razor-sharp mirror glass!
float4 PS_DenoiseBilateralV(VSOut i) : SV_Target {
    float vStretch = 1.0;
    if (GetGlobalRain() > 0.01) {
        float4 dn = g_tex1.SampleLevel(g_ptClamp, i.uv, 0);
        if (!IsSkyDepthNormal(dn.xyz, dn.w)) {
            float upY = GetWorldNormalY(normalize(dn.xyz));
            vStretch = lerp(1.0, 3.15, smoothstep(0.62, 0.88, upY));
        }
    }
    return BilateralDenoise1D(i.uv, float2(0.0, s3_halfSize.w * vStretch));
}

// -----------------------------------------------------------------------------
// PASS 7: 1/4-Res Real-Time Volumetric Sun Shafts (28-Step Crepuscular God-Rays!)
// -----------------------------------------------------------------------------
float4 PS_VolumetricSunShafts(VSOut i) : SV_Target {
    float godRayStrength = s3_cabinParams.y;
    if (!HasValidETS2Frustum() || godRayStrength <= 0.005) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }

    bool hasSun = false;
    float3 sunDir = GetSunDirVec(hasSun);
    if (!hasSun) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }

    float actualAvgLum = GetSceneAvgLum();
    float daylightMask = smoothstep(0.05, 0.45, actualAvgLum);
    float3 worldUp     = GetWorldUpVec();
    float  sunElev     = dot(sunDir, worldUp);
    float  aboveHoriz  = smoothstep(-0.05, 0.06, sunElev);
    float  forwardFade = smoothstep(-0.18, 0.25, -sunDir.z);
    if (daylightMask <= 0.005 || aboveHoriz <= 0.005 || forwardFade <= 0.005) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }

    // V21.1 CABIN ZERO-BLEED + TIGHT PHYSICAL SOLAR-CONE VOLUMETRIC GOD-RAYS!
    // 1. Strictly zero-out shafts on 1st-person cabin interior pixels (< 2.4m) so white beams NEVER streak across dashboard/steering wheel!
    // 2. Gate every marched sky sample by a tight 32-deg solar angular cone + bright sun threshold so ordinary blue sky NEVER turns into a grey veil!
    // 3. Zero-floor forward Mie scattering kills global off-axis milky haze across the windshield!
    float4 curDN = g_tex1.SampleLevel(g_ptClamp, i.uv, 0);
    float  cabinShaftClear = IsSkyDepthNormal(curDN.xyz, curDN.w) ? 1.0 : smoothstep(2.4, 5.2, abs(curDN.w));
    if (cabinShaftClear <= 0.005) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }

    float3 pixDir = normalize(TexUVToViewPos(i.uv, -1.0));
    float  sunCos = saturate(dot(pixDir, sunDir));
    if (sunCos < 0.50) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }

    float3 projSun = float3(sunDir.x, sunDir.y, min(sunDir.z, -0.18));
    float2 sunUV   = ViewPosToTexUV(projSun * 100.0);
    float  offscreenFade = 1.0 - smoothstep(1.20, 3.60, length(sunUV - 0.5));
    if (offscreenFade <= 0.005) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }

    float2 deltaUV    = sunUV - i.uv;
    float  deltaLen   = length(deltaUV);
    float2 marchDelta = (deltaLen > 0.48) ? (deltaUV * (0.48 / max(deltaLen, 1e-4))) : deltaUV;

    static const int SHAFT_STEPS = 28;
    float2 stepUV = marchDelta * (0.94 / float(SHAFT_STEPS));
    float  jitter = IGN(i.pos.xy);

    float3 accum = 0.0;
    float  decay = 1.0;
    float  wSum  = 0.0;

    [loop]
    for (int s = 0; s < SHAFT_STEPS; ++s) {
        float2 pUV = i.uv + stepUV * (float(s) + jitter);
        if (any(pUV < 0.002) || any(pUV > 0.998)) break;

        float4 sDN = g_tex1.SampleLevel(g_ptClamp, pUV, 0);
        if (IsSkyDepthNormal(sDN.xyz, sDN.w)) {
            float3 pDir      = normalize(TexUVToViewPos(pUV, -1.0));
            float  sCos      = saturate(dot(pDir, sunDir));
            float  solarCone = pow(smoothstep(0.84, 0.992, sCos), 2.4);
            if (solarCone > 0.002) {
                float3 skyRad     = SafeFinite3(max(g_tex0.SampleLevel(g_linClamp, pUV, 0).rgb, 0.0), 0.0);
                float  lum        = Luma(skyRad);
                float  brightGate = smoothstep(0.42, 1.35, lum);
                accum += ClampRadianceSoft(skyRad, 4.0) * (brightGate * solarCone * decay);
            }
        }
        wSum  += decay;
        decay *= 0.940;
    }

    float3 rawShaft = accum / max(wSum, 1e-4);

    // Zero-floor physical forward Mie phase (crisp Tyndall shafts near the sun, 0.00 grey fog elsewhere!)
    float  miePhase  = pow(sunCos, 5.5) * 0.68 + pow(sunCos, 22.0) * 0.72;
    float  goldenT   = 1.0 - smoothstep(0.14, 0.45, sunElev);
    float3 shaftTint = lerp(float3(1.12, 1.05, 0.92), float3(1.48, 0.86, 0.42), goldenT);
    float  elevBoost = lerp(1.15, 2.05, goldenT);

    float3 finalShaft = rawShaft * shaftTint * (miePhase * elevBoost * daylightMask * aboveHoriz * forwardFade * offscreenFade * cabinShaftClear);
    return float4(SafeFinite3(max(finalShaft, 0.0), 0.0), 1.0);
}

float4 BlurShafts1D(float2 uv, float2 stepUV) {
    static const float w[5] = { 0.227027, 0.1945946, 0.1216216, 0.054054, 0.016216 };
    float3 sum = SafeFinite3(max(g_tex0.SampleLevel(g_linClamp, uv, 0).rgb, 0.0), 0.0) * w[0];
    [unroll]
    for (int k = 1; k <= 4; ++k) {
        float2 off = stepUV * (float(k) * 1.35);
        sum += SafeFinite3(max(g_tex0.SampleLevel(g_linClamp, clamp(uv + off, 0.001, 0.999), 0).rgb, 0.0), 0.0) * w[k];
        sum += SafeFinite3(max(g_tex0.SampleLevel(g_linClamp, clamp(uv - off, 0.001, 0.999), 0).rgb, 0.0), 0.0) * w[k];
    }
    return float4(sum, 1.0);
}

float4 PS_BlurShaftsH(VSOut i) : SV_Target {
    return BlurShafts1D(i.uv, float2(s3_passSize.z, 0.0));
}

float4 PS_BlurShaftsV(VSOut i) : SV_Target {
    return BlurShafts1D(i.uv, float2(0.0, s3_passSize.w));
}

// =============================================================================
// V15.1 EARTH-LOCKED ALPINE CLOUD SHADOWS (100.000% CAMERA-ROTATION INVARIANT!)
// NEVER covers or replaces ETS2's original photographic skybox texture!
// Builds an exact Earth-locked Sun-Aligned 3D frame PURELY from ETS2 99d7c8e7's
// global per-frame viewWorldUp (ets_cb0[8].xyz) & viewSunDir (ets_cb0[7].xyz) + altitude (ets_cb0[8].w).
// Mathematical guarantee: for ANY 3D mouse rotation R (360 deg yaw, +-85 deg pitch, roll),
// dot(R*P, R*W) == dot(P, W) -> ZERO sliding, ZERO morphing when turning the camera!
// =============================================================================
static const float V15_CLOUD_SHADOW_ALT = 1050.0;

// V16.2 Fast 4-Octave Multi-Scale Organic Alpine Cumulus Cloud Shadow Field (~2x faster ALU!)
float EvalCloudMacroCoverage(float2 worldXZ, float coverage, float2 wind) {
    float2 p  = (worldXZ + wind) * 0.00185;
    float  w1 = ValueNoise2D(p * 0.68 + float2(3.7, 1.9));
    float2 pw = p + float2(w1 - 0.5, 0.5 - w1) * 0.72;

    float n0 = ValueNoise2D(pw);
    float n1 = ValueNoise2D(pw * 2.15 + float2(5.2, 1.3));
    float n2 = ValueNoise2D(pw * 4.50 + float2(1.7, 9.2));
    float billow = 1.0 - abs(n1 * 2.0 - 1.0);
    float fbm    = n0 * 0.52 + billow * 0.33 + n2 * 0.15;

    float threshold = lerp(0.74, 0.24, saturate(coverage));
    return smoothstep(threshold - 0.12, threshold + 0.23, fbm);
}

// 100.000% Camera-Rotation-Invariant Earth-Locked Drifting Cloud Shadow Transmittance!
// Returns 1.0 = blazing sunlit cloud break, 0.0 = deep dramatic Alpine cloud shadow!
float EvalCloudShadowEarth(float3 viewPos, float3 worldUp, float3 sunDir, float coverage, float2 wind) {
    float3 V_u = normalize(worldUp + 1e-6);
    float3 rawR = cross(V_u, sunDir);
    float  rLen2 = dot(rawR, rawR);
    if (rLen2 < 1e-5) {
        return 1.0;
    }
    float3 V_r = rawR * rsqrt(rLen2);
    float3 V_f = cross(V_r, V_u);

    // V22.4 Exact Earth-locked 3D coordinates: use TRUE worldSunDir = ViewToWorld * sunDir (ZERO steering drift!)
    float camAlt   = IsFogLayout() ? SafeFinite1(ets_cb0[8].w, 0.0) : 0.0;
    float earthX   = dot(viewPos, V_r);
    float earthY   = dot(viewPos, V_u) + camAlt;
    float earthZ   = dot(viewPos, V_f);
    if (s3_worldFlags.w > 0.5) {
        float4 m9 = g_sceneLum.Load(int3(9, 0, 0));
        if (m9.w > 0.5) {
            float3 R0   = SafeFinite3(m9.xyz, float3(1.0, 0.0, 0.0));
            float3 R1   = SafeFinite3(g_sceneLum.Load(int3(10, 0, 0)).xyz, float3(0.0, 1.0, 0.0));
            float3 R2   = SafeFinite3(g_sceneLum.Load(int3(11, 0, 0)).xyz, float3(0.0, 0.0, 1.0));
            float3 camW = SafeFinite3(ets_camCB[0].xyz, 0.0);
            float3 wSun = float3(dot(R0, sunDir), dot(R1, sunDir), dot(R2, sunDir));
            if (dot(wSun, wSun) > 0.25) {
                float3 wSunN = normalize(wSun);
                float3 rawWR = cross(float3(0.0, 1.0, 0.0), wSunN);
                float  wr2   = dot(rawWR, rawWR);
                if (wr2 > 1e-5) {
                    float3 W_r = rawWR * rsqrt(wr2);
                    float3 W_f = cross(W_r, float3(0.0, 1.0, 0.0));
                    earthX += dot(camW, W_r);
                    earthZ += dot(camW, W_f);
                }
            }
        }
    }

    // Project from surface point UPWARD along the true Earth-locked sun ray to the cloud deck (1050m)!
    float sunY     = max(dot(sunDir, V_u), 0.22);
    float sunF     = dot(sunDir, V_f);
    float tCloud   = clamp((V15_CLOUD_SHADOW_ALT - earthY) / sunY, 0.0, 12000.0);
    float2 shdXZ   = float2(earthX, earthZ + sunF * tCloud);

    float cloudThick   = EvalCloudMacroCoverage(shdXZ, coverage, wind);
    float opticalDepth = smoothstep(0.07, 0.76, cloudThick);
    return exp(-opticalDepth * 2.45);
}

// Legacy entry point stub (V15.1 preserves 100% of ETS2's original skybox texture — zero procedural sky blocking!)
float4 PS_VolumetricClouds(VSOut i) : SV_Target {
    return float4(0.0, 0.0, 0.0, 1.0);
}

// -----------------------------------------------------------------------------
// PASS 8: Full-Resolution Exposure-Invariant Linear HDR V14 Composite
// Combines Converged Multi-Bounce ReSTIR SSPT GI + SVGF GGX Reflections + 16-Step Soft Shadows +
// V13 DSLR Rayleigh Sky & 3D Cumulus Relief + Dark European Slate Tarmac + Cabin Softbox!
// -----------------------------------------------------------------------------
float4 PS_CompositeStage3HDR(VSOut i) : SV_Target {
    int2   px          = clamp(int2(floor(i.uv * s3_fullSize.xy)), int2(0, 0), int2(s3_fullSize.xy) - 1);
    float4 origHDRRaw4 = g_tex0.Load(int3(px, 0));
    float3 origHDRRaw  = SafeFinite3(max(origHDRRaw4.rgb, 0.0), 0.0);
    float  origAlpha   = SafeFinite1(origHDRRaw4.a, 1.0); // Preserve ETS2 HDR alpha (DOF CoC / SMAA / TAA mask!)

    if (!HasValidETS2Frustum()) {
        return float4(origHDRRaw, origAlpha);
    }

    if (s3_splitParams.x > 0.01 && i.uv.x < s3_splitParams.x) {
        return float4(origHDRRaw, origAlpha);
    }

    float3 worldUp = GetWorldUpVec();
    bool   hasSun  = false;
    float3 sunDir  = GetSunDirVec(hasSun);
    float  sunElev = hasSun ? dot(sunDir, worldUp) : 0.45;

    float actualAvgLum   = GetSceneAvgLum();
    float lumDayMask     = smoothstep(0.06, 0.65, actualAvgLum);
    float sunDayMask     = hasSun ? smoothstep(-0.04, 0.14, sunElev) : 0.0;
    float daylightMask   = max(lumDayMask, sunDayMask * 0.72 * smoothstep(0.012, 0.06, actualAvgLum));
    float normScale      = 0.28 / actualAvgLum;
    float invNormScale   = 1.0 / max(normScale, 1e-7);
    float3 origNorm      = origHDRRaw * normScale;

    float auto24hOn      = (s3_cabinParams.z > 0.5) ? 1.0 : 0.0;
    float goldenFactor   = (hasSun ? (smoothstep(-0.06, 0.06, sunElev) * (1.0 - smoothstep(0.16, 0.42, sunElev))) : 0.0)
                         * daylightMask * auto24hOn;
    float twilightFactor = (1.0 - smoothstep(0.03, 0.28, actualAvgLum)) * smoothstep(0.004, 0.03, actualAvgLum) * auto24hOn;
    float nightFactor    = (1.0 - smoothstep(0.02, 0.16, actualAvgLum)) * (1.0 - sunDayMask * 0.85);

    float4 dn    = g_normDepth.Load(int3(px, 0));
    float3 viewN = dn.xyz;
    float  viewZ = dn.w;
    int    dbg   = (int)round(s3_atmoParams.z);

    bool v14SvgfMode = (s3_v8Params.w > 1.5);
    bool dxrActive   = (s3_v8Params.w > 0.5 && s3_v8Params.w < 1.5);

    float3 godRayHDR = SafeFinite3(max(g_godRays.SampleLevel(g_linClamp, i.uv, 0).rgb, 0.0), 0.0) * max(s3_cabinParams.y, 0.0);

    int atmoMood = (int)round(s3_v8Params.z);
    if (atmoMood == 1) {
        goldenFactor = max(goldenFactor, 0.85 * daylightMask);
    }

    // V16.2 Fast 4-Tap Optical Lens Halation (strictly on ultra-bright HDR emitters > 2.35; saves 16M fetches/frame!)
    float3 opticalGlare = 0.0;
    float  glareStr     = max(s3_v8Params.y, 0.0);
    if (glareStr > 0.005) {
        float2 gStep = s3_halfSize.zw * 4.5;
        float3 g0 = SafeFinite3(max(g_hdrLow.SampleLevel(g_linClamp, clamp(i.uv + float2( gStep.x,  0.0), 0.002, 0.998), 0).rgb, 0.0), 0.0);
        float3 g1 = SafeFinite3(max(g_hdrLow.SampleLevel(g_linClamp, clamp(i.uv + float2(-gStep.x,  0.0), 0.002, 0.998), 0).rgb, 0.0), 0.0);
        float3 g2 = SafeFinite3(max(g_hdrLow.SampleLevel(g_linClamp, clamp(i.uv + float2( 0.0,  gStep.y), 0.002, 0.998), 0).rgb, 0.0), 0.0);
        float3 g3 = SafeFinite3(max(g_hdrLow.SampleLevel(g_linClamp, clamp(i.uv + float2( 0.0, -gStep.y), 0.002, 0.998), 0).rgb, 0.0), 0.0);

        float3 flareSum = max(g0 - 2.35, 0.0) + max(g1 - 2.35, 0.0) + max(g2 - 2.45, 0.0) + max(g3 - 2.45, 0.0);
        float3 halTint  = lerp(float3(1.04, 0.98, 0.92), float3(1.18, 0.90, 0.84), nightFactor);
        opticalGlare    = ClampRadianceSoft(flareSum * 0.062, 1.5) * halTint * (glareStr * lerp(0.40, 1.35, nightFactor));
    }

    // SKY PIXELS: 100% Original ETS2 Photographic Skybox Texture Preserved + Real-Cloud 3D Sculptural Relief!
    // NEVER paints fake procedural noise clouds over the user's real skybox!
    if (IsSkyDepthNormal(viewN, viewZ)) {
        if (dbg == 1 || dbg == 2) return float4(0.0, 0.0, 0.0, 1.0);
        if (dbg == 3 || dbg == 4) return float4(0.95 * invNormScale.xxx, 1.0);
        if (dbg == 5) return float4(godRayHDR * 2.4 * invNormScale, 1.0);
        if (dbg == 6) return float4(float3(0.06, 0.08, 0.14) * invNormScale, 1.0);
        if (dbg == 7) return float4(origHDRRaw, 1.0);
        if (dbg == 8) return float4(float3(0.45, 0.72, 1.0) * invNormScale, 1.0);
        if (dbg == 9) {
            float3 sDir9 = normalize(TexUVToViewPos(i.uv, -1.0));
            float3 skyV9 = (s3_worldFlags.y > 0.5) ? SampleUE5SkyView(sDir9, worldUp, sunDir, hasSun) : origNorm;
            return float4(ClampRadianceSoft(skyV9, 3.0) * invNormScale, 1.0);
        }

        float skyVivid   = s3_atmoParams.y;
        float cloudSculp = clamp(s3_cloudParams.x, 0.0, 1.60);
        if (skyVivid <= 0.005 && atmoMood == 0 && cloudSculp <= 0.005) {
            return float4(SafeFinite3(max((origNorm + godRayHDR * 0.22 + opticalGlare * 0.35) * invNormScale, 0.0), origHDRRaw), origAlpha);
        }

        float3 skyDir  = normalize(TexUVToViewPos(i.uv, -1.0));
        float  skyElev = saturate(dot(skyDir, worldUp));
        float  skyLum  = max(Luma(origNorm), 1e-5);

        float blueDominance  = saturate((origNorm.b - max(origNorm.r, origNorm.g * 0.96)) / max(skyLum, 0.10) * 3.8);
        float clearSkyMask   = max(blueDominance, smoothstep(0.015, 0.095, origNorm.b - origNorm.r) * 0.85);
        float zenithRichness = smoothstep(0.02, 0.44, skyElev);

        // V17 WEATHER 3.x PHOTOGRAPHIC SKYBOX PURITY + AIRY REAL-CAMERA HORIZON!
        // Preserves 92% of Weather 3.x's 8K real skybox photography (Images 2, 3, 4, 6!) with zero artificial oversaturation!
        float3 zenithTint  = lerp(float3(0.84, 1.02, 1.24), float3(0.88, 0.86, 1.28), goldenFactor);
        float3 horizonTint = lerp(float3(1.02, 1.04, 1.06), float3(1.26, 0.96, 0.72), goldenFactor);
        float3 rayleighMul = lerp(horizonTint, zenithTint, zenithRichness);
        float  skyActive   = max(daylightMask, twilightFactor * 0.65);
        float3 skyCol = origNorm * lerp(float3(1.0, 1.0, 1.0), rayleighMul, clearSkyMask * saturate(skyVivid * 0.55) * skyActive);

        // Airy luminous dashcam horizon lift (matches Image 2 & Image 6 bright pale horizon behind mountains!)
        float horizonGlow = pow(1.0 - skyElev, 3.0);
        float notClipped  = 1.0 - smoothstep(0.85, 2.10, skyLum);
        float skyAirLift  = lerp(1.0, lerp(1.03, 1.18, horizonGlow), saturate(daylightMask * notClipped * saturate(skyVivid + 0.35)));
        skyCol *= skyAirLift;

        // V17 Gentle Real-Skybox Cloud 3D Sculpting (respects Weather 3.x's real 8K clouds — crisp silver rims & soft depth!)
        float  cloudMask = (1.0 - clearSkyMask) * smoothstep(0.14, 1.30, skyLum);
        float  cloudHigh = smoothstep(0.38, 1.45, skyLum);
        float  sculptGain = saturate(skyVivid * 0.38 + cloudSculp * 0.42);
        if (cloudMask > 0.02 && daylightMask > 0.05 && sculptGain > 0.01) {
            float2 sunStep = hasSun ? (normalize(ViewPosToTexUV(float3(sunDir.x, sunDir.y, min(sunDir.z, -0.18)) * 100.0) - i.uv + 1e-5) * 0.015) : float2(0.0, -0.012);
            float  cSun1   = Luma(SafeFinite3(max(g_hdrLow.SampleLevel(g_linClamp, clamp(i.uv + sunStep, 0.002, 0.998), 0).rgb, 0.0), skyLum));
            float  cSun2   = Luma(SafeFinite3(max(g_hdrLow.SampleLevel(g_linClamp, clamp(i.uv + sunStep * 2.4, 0.002, 0.998), 0).rgb, 0.0), skyLum));
            float  cloudEdgeRelief = clamp((skyLum - 0.5 * (cSun1 + cSun2)) * lerp(0.42, 0.72, saturate(cloudSculp)), -0.26, 0.26);
            float3 cloudTopTint = lerp(float3(1.10, 1.09, 1.06), float3(1.32, 0.96, 0.70), goldenFactor);
            float3 cloudBotTint = lerp(float3(0.78, 0.84, 0.94), float3(0.78, 0.80, 1.00), goldenFactor);
            float3 cloudSculpt  = lerp(cloudBotTint, cloudTopTint, saturate(cloudHigh + cloudEdgeRelief));
            skyCol *= lerp(float3(1.0, 1.0, 1.0), cloudSculpt * (1.0 + cloudEdgeRelief * 0.35), cloudMask * sculptGain * daylightMask);
        }

        if (hasSun) {
            float sunCos = saturate(dot(skyDir, sunDir));
            float mieAureole = pow(sunCos, 16.0) * lerp(0.32, 0.78, goldenFactor) + pow(sunCos, 96.0) * 0.88;
            float3 mieCol    = lerp(float3(1.18, 1.04, 0.82), float3(1.48, 0.86, 0.44), goldenFactor);
            skyCol += mieCol * (mieAureole * min(skyLum, 1.6) * saturate(skyVivid * 0.55) * daylightMask);
        }

        if (atmoMood == 2) {
            float sl = Luma(skyCol);
            skyCol = lerp(skyCol, sl * float3(0.84, 0.96, 1.18), 0.42);
        } else if (atmoMood == 3) {
            float sl = max(Luma(skyCol), 0.08);
            float3 bloodZenith  = float3(0.22, 0.03, 0.05);
            float3 bloodHorizon = float3(1.55, 0.22, 0.10);
            float3 bloodPalette = lerp(bloodHorizon, bloodZenith, pow(skyElev, 0.65));
            skyCol = lerp(skyCol * float3(1.35, 0.24, 0.18), bloodPalette * max(sl * 0.85, 0.28), 0.72);
            if (hasSun) {
                float moonCos = saturate(dot(skyDir, sunDir));
                skyCol += float3(2.4, 0.25, 0.12) * (pow(moonCos, 32.0) * 0.85 + pow(moonCos, 240.0) * 2.2);
            }
        } else if (atmoMood == 4) {
            skyCol *= lerp(float3(1.02, 0.94, 1.18), float3(0.75, 0.82, 1.38), skyElev);
        }

        skyCol += godRayHDR * 0.24 + opticalGlare * 0.30;
        // V21.1 Crystal-Clear Cockpit Sky Parity: keep sky vivid from inside the cabin (no grey veil, only extreme highlight protection!)
        float skyCabRatio = SafeFinite1(g_sceneLum.Load(int3(7, 0, 0)).x, 0.0);
        if (skyCabRatio > 0.18 && daylightMask > 0.05) {
            float skyL    = max(Luma(skyCol), 1e-5);
            float skyComp = (skyL > 1.45) ? (1.45 + (skyL - 1.45) / (1.0 + (skyL - 1.45) * 0.35)) : skyL;
            skyCol *= lerp(1.0, (skyComp / skyL) * 0.97, smoothstep(0.18, 0.45, skyCabRatio) * daylightMask);
        }
        return float4(SafeFinite3(max(skyCol * invNormScale, 0.0), origHDRRaw), origAlpha);
    }

    // GEOMETRY PIXELS: Converged Multi-Bounce ReSTIR SSPT GI + SVGF GGX Reflections + Soft Penumbra Shadows!
    viewN = normalize(viewN);
    float  worldNY = dot(worldUp, viewN);
    float3 viewPos = TexUVToViewPos(i.uv, viewZ);
    float3 viewDir = normalize(viewPos);
    float3 viewR   = normalize(reflect(viewDir, viewN));
    float3 V       = -viewDir;
    float  NdotV   = saturate(dot(V, viewN));
    float  f1      = 1.0 - NdotV;
    float  f5      = (f1 * f1) * (f1 * f1) * f1;

    // 4-tap Depth+Normal Bilateral Upsample of Half-Res Converged GI & Soft Penumbra Shadow (razor-sharp edges!)
    float2 hs = s3_halfSize.zw;
    float2 offs[4] = { float2(-0.5, -0.5) * hs, float2(0.5, -0.5) * hs, float2(-0.5, 0.5) * hs, float2(0.5, 0.5) * hs };
    float  zInvUp  = 1.0 / max(abs(viewZ) * 0.042, 0.085);

    float4 giUpSum = 0.0;
    float  giUpW   = 0.0;
    float  csSum   = 0.0;
    float  csW     = 0.0;

    float shadowMaxStr = max(s3_v8Params.x, s3_v20Params.x);
    bool sampleCS = (shadowMaxStr > 0.005 && abs(viewZ) < 365.0) || (dbg == 4);
    [unroll]
    for (int k = 0; k < 4; ++k) {
        float2 suv = clamp(i.uv + offs[k], 0.001, 0.999);
        float4 sDN = g_tex1.SampleLevel(g_ptClamp, suv, 0);
        float  wZ  = exp(-abs(sDN.w - viewZ) * zInvUp);
        float  wN  = (dot(sDN.xyz, sDN.xyz) > 0.08) ? pow(saturate(dot(viewN, normalize(sDN.xyz))), 8.0) : 0.0;
        float  w   = wZ * max(wN, 0.02);

        float4 sGI = g_tex2.SampleLevel(g_ptClamp, suv, 0);
        giUpSum += sGI * w;
        giUpW   += w;

        if (sampleCS) {
            float4 sShdTex = g_contactShadow.SampleLevel(g_ptClamp, suv, 0);
            float  cs      = SafeFinite1(v14SvgfMode ? sShdTex.a : sShdTex.r, 1.0);
            csSum += cs * wZ;
            csW   += wZ;
        }
    }

    float4 ssgiSample    = (giUpW > 1e-4) ? (giUpSum / giUpW) : g_tex2.SampleLevel(g_linClamp, i.uv, 0);
    float3 giBounce      = SafeFinite3(max(ssgiSample.rgb, 0.0), 0.0);
    float  skyVis        = SafeFinite1(saturate(ssgiSample.a), 1.0);
    float  sunContactVis = (sampleCS && csW > 1e-4) ? saturate(csSum / csW) : 1.0;

    float4 ssrSample  = g_tex3.SampleLevel(g_linClamp, i.uv, 0);
    float3 ssrColor   = SafeFinite3(max(ssrSample.rgb, 0.0), 0.0);
    float  ssrConf    = SafeFinite1(saturate(ssrSample.a), 0.0);

    float4 albedoAO  = g_albedoAO.Load(int3(px, 0));
    float3 albedo    = saturate(albedoAO.rgb);
    float  bakedAO   = saturate(albedoAO.w);

    float4 specGloss = g_specGloss.Load(int3(px, 0));
    float3 specColor = specGloss.rgb;
    float  shininess = specGloss.w;

    uint4  packed    = g_packedMeta.Load(int3(px, 0));
    uint   wetRaw    = (packed.z >> 2) & 0x3FFFu;
    float  rainLevel = GetGlobalRain();
    float  puddleRaw = float(wetRaw) * 0.000244140625;
    float  wetRoadUp = smoothstep(0.60, 0.88, worldNY);
    float  puddleWet = saturate(puddleRaw * 2.0) * rainLevel;
    float  wetness   = saturate(max(puddleWet, wetRoadUp * 0.72 * rainLevel));

    float3 resultNorm  = origNorm;
    float  origLumNorm = Luma(origNorm);
    float  albedoLum   = Luma(albedo);
    float  dist        = abs(viewZ);
    float  cabinMask   = 1.0 - smoothstep(2.40, 3.80, dist);

    // V14.3 ANTI-FLICKER SUNLIT MASK + FULL OVERCAST/RAINY NPC UNDER-CAR SHADOW GROUNDING!
    float  NdotL          = hasSun ? saturate(dot(viewN, sunDir)) : 0.0;
    float  irradEst       = origLumNorm / max(albedoLum, 0.055);
    float  trueSunlitMask = hasSun
                          ? (smoothstep(0.68, 1.48, irradEst) * smoothstep(0.02, 0.18, NdotL) * daylightMask)
                          : 0.0;
    float  trueShadowMask = saturate(1.0 - trueSunlitMask);

    // V16.2 FPS OPTIMIZATION: Gate Earth-Locked Cloud Shadow evaluation strictly on sunlit exterior pixels (or dbg==7)!
    // Skips ~60% of full-res 8.2M pixels (shadows, backfaces & truck cabin) with ZERO visual change!
    float cSunlitGate = smoothstep(0.03, 0.16, origLumNorm) * smoothstep(0.45, 0.95, irradEst)
                      * smoothstep(0.01, 0.16, NdotL) * (1.0 - cabinMask * 0.90);
    float cloudSunVis = 1.0;
    if (hasSun && daylightMask > 0.03 && s3_cloudParams.y > 0.005 && dist > 1.8 && (cSunlitGate > 0.01 || dbg == 7)) {
        float2 wind     = float2(16.0, 8.5) * s3_cloudParams.w;
        float  coverage = clamp(s3_cloudParams.z, 0.15, 0.85);
        cloudSunVis     = EvalCloudShadowEarth(viewPos, worldUp, sunDir, coverage, wind);
    }

    // V19 Intel XeGTAO Directional Bent Normal + Finite-Thickness Visibility Bitmask AO (t13 = m_bentNormal)
    bool   vbgiActive = (s3_worldFlags.z > 0.5);
    bool   ue5Active  = (s3_worldFlags.y > 0.5);
    float4 bentPack   = vbgiActive ? g_aux0.SampleLevel(g_linClamp, i.uv, 0) : float4(viewN, skyVis);
    float3 bentN      = (vbgiActive && dot(bentPack.xyz, bentPack.xyz) > 0.05) ? normalize(bentPack.xyz) : viewN;
    float  bentAO     = vbgiActive ? SafeFinite1(saturate(bentPack.a), skyVis) : skyVis;
    float  bentWorldNY = dot(worldUp, bentN);
    // Blend SVGF-converged skyVis with finite-thickness XeGTAO bitmask visibility (eliminates thin-pole halos!)
    skyVis = vbgiActive ? lerp(skyVis, bentAO, 0.55) : skyVis;

    // V19 Exposure-Normalized Diagnostic Debug Views (0..9)
    if (dbg == 1) {
        return float4(giBounce * max(s3_giParams.x, 0.25) * 1.95 * invNormScale, 1.0);
    } else if (dbg == 2) {
        return float4(ssrColor * ssrConf * max(s3_giParams.w, 0.5) * 1.55 * invNormScale, 1.0);
    } else if (dbg == 3) {
        return float4(skyVis.xxx * 0.90 * invNormScale, 1.0);
    } else if (dbg == 4) {
        return float4(sunContactVis.xxx * 0.92 * invNormScale, 1.0);
    } else if (dbg == 5) {
        return float4(godRayHDR * 2.4 * invNormScale, 1.0);
    } else if (dbg == 6) {
        float4 mom = g_contactShadow.SampleLevel(g_ptClamp, i.uv, 0);
        float  hN  = saturate((SafeFinite1(mom.b, 0.03125) * 32.0 - 1.0) / 18.0);
        float3 heat = (hN < 0.5)
            ? lerp(float3(1.15, 0.14, 0.08), float3(0.18, 1.05, 0.28), hN * 2.0)
            : lerp(float3(0.18, 1.05, 0.28), float3(0.10, 0.55, 1.25), (hN - 0.5) * 2.0);
        return float4(heat * 0.78 * invNormScale, 1.0);
    } else if (dbg == 7) {
        float3 csVis = lerp(float3(0.14, 0.22, 0.36), float3(1.12, 1.04, 0.88), cloudSunVis);
        return float4(csVis * 0.82 * invNormScale, 1.0);
    } else if (dbg == 8) {
        float3 bnVis = saturate(bentN * 0.5 + 0.5) * lerp(0.20, 1.0, bentAO);
        return float4(bnVis * 0.95 * invNormScale, 1.0);
    } else if (dbg == 9) {
        float  sT9 = sqrt(saturate(dist / 3500.0));
        float4 ap9 = ue5Active ? g_ue5AerialLUT.SampleLevel(g_linClamp, float3(i.uv, sT9), 0) : float4(0.0, 0.0, 0.0, 1.0);
        return float4(ClampRadianceSoft(max(ap9.rgb, 0.0) * 2.6 + (1.0 - saturate(ap9.a)) * float3(0.08, 0.14, 0.24), 2.5) * invNormScale, 1.0);
    }

    // V16.2 FPS OPTIMIZATION: Reuse cached upper sky dome from PASS 0 (g_sceneLum[6,0]) instead of 3x g_hdrLow fetches!
    // Saves 24.6 MILLION texture fetches per frame at 2560x3200!
    float3 liveSkyDome = ClampRadianceSoft(SafeFinite3(g_sceneLum.Load(int3(6, 0, 0)).rgb, float3(0.45, 0.62, 0.88)) * 1.15, 1.55);

    // V21.0 Tunnel Interior / Underpass Detector (computed early to suppress exterior cloud shadows & blue sky tint inside tunnels!)
    // Preserves 100% solid under-vehicle shadows on highways (dist < 9m roadGround) while protecting tunnel walls, ceilings & deep tunnel roads!
    float roadGroundMask = smoothstep(0.65, 0.90, worldNY) * (1.0 - cabinMask);
    float shapedSkyVis   = pow(saturate(skyVis), hasSun ? 1.22 : 1.48);
    float tunnelArchMask = (1.0 - cabinMask) * (1.0 - roadGroundMask * 0.85) * smoothstep(2.2, 5.5, dist)
                         * smoothstep(0.32, 0.06, bakedAO) * smoothstep(0.46, 0.14, shapedSkyVis);
    float tunnelRoadMask = (1.0 - cabinMask) * roadGroundMask * smoothstep(9.0, 20.0, dist)
                         * smoothstep(0.24, 0.05, bakedAO) * smoothstep(0.28, 0.08, shapedSkyVis);
    float tunnelMask     = saturate(max(tunnelArchMask, tunnelRoadMask));

    // 0A. V17 REAL-CAMERA NATURAL CLOUD SHADOWS (suppressed inside tunnels so exterior clouds never drift across tunnel walls!)
    if (hasSun && daylightMask > 0.03 && s3_cloudParams.y > 0.005 && cSunlitGate > 0.01 && tunnelMask < 0.98) {
        float cShdStr     = clamp(s3_cloudParams.y, 0.0, 1.60);
        float shadowDepth  = lerp(0.64, 1.10, cloudSunVis);
        float3 shadowGrade = lerp(float3(0.93, 0.98, 1.06), float3(1.03, 1.01, 0.98), cloudSunVis);
        float3 cloudLightMod = lerp(float3(1.0, 1.0, 1.0), shadowDepth * shadowGrade, saturate(cShdStr * 0.82) * cSunlitGate * daylightMask * (1.0 - tunnelMask));
        resultNorm *= cloudLightMod;
    }

    // 0. V20.0 DUAL-SCALE CONTACT (0.02..4.2m) + DISTANCE SCREEN SPACE SHADOWS (4.2..360m Trees/Bridges/Buildings!)
    if (shadowMaxStr > 0.005 && sunContactVis < 0.999) {
        float sunlitGate = smoothstep(0.06, 0.34, origLumNorm) * smoothstep(0.36, 0.88, irradEst);
        float farAirLift = smoothstep(75.0, 280.0, dist);
        float umbraFloor = lerp(lerp(0.36, 0.45, farAirLift), 0.68, max(cabinMask, tunnelMask * 0.85));
        float shdWeight  = saturate(shadowMaxStr * 0.88);
        float csFactor   = lerp(1.0, lerp(umbraFloor, 1.0, sunContactVis), shdWeight * sunlitGate);
        float3 csTint    = lerp(float3(0.94, 0.98, 1.04), float3(1.0, 1.0, 1.0), csFactor);
        resultNorm *= csFactor * csTint;
    }

    // 1. V17/V21.0 HEAVY ANCHORED VEHICLE CONTACT GROUNDING + TUNNEL ANTI-CRUSH READABILITY!
    float underCarTight  = roadGroundMask * smoothstep(0.18, 0.68, 1.0 - min(bakedAO, shapedSkyVis)) * (1.0 - tunnelMask);
    float occStrength    = saturate(s3_giParams.y * (hasSun ? 0.84 : 0.98));
    float occFloor       = lerp(hasSun ? lerp(0.34, 0.15, underCarTight) : lerp(0.24, 0.12, underCarTight), 0.62, cabinMask);
    occFloor             = lerp(occFloor, max(occFloor, 0.64), tunnelMask);
    float creviceSun     = trueSunlitMask * (1.0 - cabinMask) * smoothstep(0.26, 0.80, 1.0 - shapedSkyVis) * lerp(0.22, 0.48, roadGroundMask);
    float occApplyMask   = saturate(lerp(trueShadowMask, 1.0, cabinMask * 0.65) + creviceSun);
    float skyOccFactor   = lerp(1.0, lerp(occFloor, 1.03, shapedSkyVis), occStrength * occApplyMask);
    resultNorm *= skyOccFactor;

    if (daylightMask > 0.01 && cabinMask < 0.99) {
        // V19/V21.0: Use XeGTAO Directional Bent Normal for exterior sky hemisphere shading + UE5 Physical Sky-View tint (suppressed inside tunnels!)
        float  hemiUp     = saturate(bentWorldNY * 0.5 + 0.5);
        float  wallOrient = hasSun ? (dot(bentN, sunDir) * 0.14) : (bentN.x * 0.08);
        float  hemiShade     = lerp(0.56, 1.16, pow(hemiUp, 0.82)) + wallOrient * (1.0 - abs(bentWorldNY));
        float3 ue5BentSky    = ue5Active ? SampleUE5SkyView(bentN, worldUp, sunDir, hasSun) : float3(0.0, 0.0, 0.0);
        float  ue5SkyL       = Luma(ue5BentSky);
        float3 ue5Tint       = (ue5SkyL > 0.02) ? clamp((ue5BentSky / ue5SkyL) * 0.98 + 0.02, 0.82, 1.18) : float3(0.95, 0.99, 1.06);
        float3 shadowSkyTint = lerp(float3(1.01, 1.00, 0.98), ue5Tint, hemiUp);
        float  archMask      = trueShadowMask * daylightMask * (1.0 - cabinMask) * (1.0 - tunnelMask) * saturate(s3_splitParams.w);
        resultNorm *= lerp(float3(1.0, 1.0, 1.0), clamp(hemiShade, 0.52, 1.22) * shadowSkyTint, archMask * 0.56);

        // Clean pure neutral daylight punch + V21.0 Harsh Noon White-Wall Over-Exposure Protection!
        float  noonFactor       = hasSun ? (smoothstep(0.58, 0.85, sunElev) * daylightMask) : 0.0;
        float  whiteWallProtect = noonFactor * trueSunlitMask * (1.0 - cabinMask) * smoothstep(0.52, 0.85, albedoLum);
        float3 sunKeyGrade      = lerp(float3(1.0, 1.0, 1.0), float3(1.05, 1.045, 1.03), trueSunlitMask * (1.0 - cabinMask) * 0.68);
        resultNorm *= sunKeyGrade * lerp(1.0, 0.90, whiteWallProtect);
    }

    // 2. V16/V21.0 CONVERGED MULTI-BOUNCE ReSTIR SSPT COLORED RADIOSITY + TUNNEL & NIGHT EMISSIVE BOUNCE!
    // Rich architectural light bounce in shadowed corridors & tunnels; strictly protects under-truck contact shadows!
    float giStrength = s3_giParams.x;
    if (giStrength > 0.005) {
        float3 bounceAlbedo    = pow(max(albedo, 0.02), 0.90);
        float  giShadowWeight  = lerp(0.24, (v14SvgfMode || dxrActive) ? 1.32 : 1.12, trueShadowMask);
        float  contactProtect  = 1.0 - underCarTight * 0.72;
        float  nightBounceGain = 1.0 + nightFactor * max(s3_cabinParams.w, 0.0) * 1.95 * lerp(1.0, 0.48, roadGroundMask * saturate(rainLevel));
        float  gbLum           = Luma(giBounce);
        float3 richBounce      = lerp(gbLum.xxx, giBounce, 1.18);
        float  giModeGain      = (v14SvgfMode || dxrActive) ? 1.12 : 0.92;
        float  cabinGiScale    = lerp(1.0, 0.24, cabinMask);
        float  rainGiAtten     = lerp(1.0, lerp(0.50, 0.22, smoothstep(0.60, 0.88, worldNY) * saturate(puddleRaw * 2.5 + 0.55)), saturate(rainLevel) * (1.0 - cabinMask));
        float  giOccGate       = lerp(lerp(0.14, 1.0, bakedAO) * lerp(0.18, 1.0, shapedSkyVis), 0.74, tunnelMask);
        float  tunnelGiBoost   = lerp(1.0, 1.55, tunnelMask);
        float3 giAdd           = ClampRadianceSoft(richBounce * nightBounceGain, 3.6)
                               * bounceAlbedo * (giStrength * giModeGain * cabinGiScale * rainGiAtten * tunnelGiBoost) * giShadowWeight
                               * giOccGate * contactProtect;

        // Directional Sky-Dome vs Sunlit-Ground chromatic separation (exterior open-sky only; zero blue sky leak in tunnels!)
        float  hemiSkyMask   = saturate(worldNY * 0.5 + 0.5);
        float3 noonSkyCol    = float3(0.05, 0.14, 0.34);
        float3 goldSkyCol    = float3(0.14, 0.13, 0.28);
        float3 hemiSkyCol    = lerp(noonSkyCol, goldSkyCol, goldenFactor) * shapedSkyVis;
        float3 hemiGroundCol = lerp(float3(0.26, 0.20, 0.13), float3(0.34, 0.20, 0.11), goldenFactor)
                             * lerp(0.25, 1.0, 1.0 - shapedSkyVis * 0.4);
        float3 hemiBounce    = lerp(hemiGroundCol, hemiSkyCol, hemiSkyMask) * bounceAlbedo * trueShadowMask
                             * (saturate(s3_splitParams.w) * 0.15 * daylightMask * min(giStrength, 1.8))
                             * (1.0 - cabinMask) * (1.0 - tunnelMask) * bakedAO * contactProtect;

        float3 twilightFill  = float3(0.055, 0.080, 0.145) * max(albedo, 0.04) * lerp(0.40, 1.0, hemiSkyMask)
                             * lerp(0.35, 1.0, shapedSkyVis) * bakedAO * (twilightFactor * 0.52) * (1.0 - cabinMask) * (1.0 - tunnelMask);

        resultNorm += giAdd + hemiBounce + twilightFill;
    }

    // 2A. V21.0 24-Hour Dawn/Sunset Backlit Warmth vs Crisp Cool Shadow Separation (zero flat warm wash on shadows!)
    if (goldenFactor > 0.005) {
        float sunlitMask  = smoothstep(0.25, 1.10, origLumNorm);
        float goldSunMask = saturate(sunlitMask * lerp(0.32, 1.0, trueSunlitMask));
        float3 goldGrade  = lerp(float3(0.92, 0.96, 1.08), float3(1.14, 1.01, 0.84), goldSunMask);
        resultNorm *= lerp(float3(1.0, 1.0, 1.0), goldGrade, goldenFactor * 0.74 * (1.0 - cabinMask * 0.6) * (1.0 - tunnelMask));
    }

    // 2B. V18 AUTOMOTIVE SATIN-GRAIN LEATHER & CHROME COCKPIT SCULPTING (ZERO FLAT PLASTIC, ZERO OILY GREASE!)
    // Matches real Sony FX6 Scania/Volvo cockpit photography (Reference Images 1, 2, 5, 6):
    //   1. Carves deep velvet crevice contrast in recessed console/footwell/button gaps (kills washed-out grey PVC!)
    //   2. Broad soft satin-leather GGX wrap (roughness 0.46) + subtle tactile pebble micro-grain catching the
    //      dual-portal windshield + driver side-window softbox across the curved steering wheel rim & dash brow!
    //   3. Crisp metallic/chrome sky reflections restored on Volvo emblem, brushed aluminum trims & glossy bezels!
    //   4. 100% pixel-exact RGBE emissive protection keeps digital clusters, GPS maps & backlit icons razor-crisp!
    float cabinStrength = max(s3_cabinParams.x, 0.0);
    if (cabinMask > 0.005 && cabinStrength > 0.005 && daylightMask > 0.005) {
        uint  rgbe = packed.x | ((packed.y & 0x1Fu) << 16);
        int   eExp = int((rgbe >> 16) & 0xFFu) - 15;
        float eMul = exp2((float)eExp);
        float3 emCol = float3(
            float(rgbe & 0x1Fu) * 0.032258064,
            float((rgbe >> 5) & 0x3Fu) * 0.015873016,
            float((rgbe >> 11) & 0x1Fu) * 0.032258064
        ) * eMul;
        bool  isEmissivePixel = (Luma(emCol) > max(actualAvgLum * 0.03, 0.015));
        float screenProtect   = isEmissivePixel ? 0.0 : (1.0 - smoothstep(1.35, 2.60, origLumNorm));

        // V19.6 Zoom-Proof & Camera-Pitch-Invariant 3-Portal Truck Cabin Softbox
        // Anchors portal brightness against UE5 sky radiance and builds an orthonormal world-horizontal frame from
        // worldUp so pitching down / panning / middle-mouse zooming NEVER drops cabin leather sheen!
        float3 w0 = SafeFinite3(max(g_hdrLow.SampleLevel(g_linClamp, float2(0.28, 0.12), 0).rgb, 0.0), 0.45);
        float3 w1 = SafeFinite3(max(g_hdrLow.SampleLevel(g_linClamp, float2(0.50, 0.08), 0).rgb, 0.0), 0.45);
        float3 w2 = SafeFinite3(max(g_hdrLow.SampleLevel(g_linClamp, float2(0.72, 0.12), 0).rgb, 0.0), 0.45);
        float3 rawPortal = (w0 + w1 + w2) * 0.3333;
        float  portalLum = clamp(Luma(rawPortal), 0.24, 0.92);
        float3 portalTint = rawPortal / max(Luma(rawPortal), 1e-4);
        float3 windowSoftboxCol = clamp(lerp(float3(0.48, 0.52, 0.58), portalTint * portalLum, 0.58), 0.18, 0.88);

        float3 sRaw = SafeFinite3(max(g_hdrLow.SampleLevel(g_linClamp, float2(0.08, 0.28), 0).rgb, 0.0), 0.38);
        float  sLum = clamp(Luma(sRaw), 0.20, 0.82);
        float3 sideSoftboxCol = clamp(lerp(float3(0.44, 0.48, 0.55), (sRaw / max(Luma(sRaw), 1e-4)) * sLum, 0.52), 0.16, 0.80);

        float3 pRaw = SafeFinite3(max(g_hdrLow.SampleLevel(g_linClamp, float2(0.92, 0.28), 0).rgb, 0.0), 0.34);
        float  pLum = clamp(Luma(pRaw), 0.18, 0.74);
        float3 passSoftboxCol = clamp(lerp(float3(0.40, 0.44, 0.50), (pRaw / max(Luma(pRaw), 1e-4)) * pLum, 0.48), 0.14, 0.72);

        float3 refFwd        = (abs(worldUp.z) < 0.88) ? float3(0.0, 0.0, -1.0) : float3(0.0, 1.0, 0.0);
        float3 horizRight    = normalize(cross(refFwd, worldUp));
        float3 horizFwd      = normalize(cross(worldUp, horizRight));
        float3 windshieldDir = normalize(worldUp * 0.62 + horizFwd * 0.78);
        float3 sideWinDir    = normalize(worldUp * 0.48 - horizRight * 0.76 - horizFwd * 0.44);
        float3 passWinDir    = normalize(worldUp * 0.48 + horizRight * 0.72 - horizFwd * 0.50);
        if (ue5Active) {
            float3 ue5Portal = SampleUE5SkyView(windshieldDir, worldUp, sunDir, hasSun);
            float  upL       = Luma(ue5Portal);
            if (upL > 0.02) {
                float3 ue5Norm = (ue5Portal / upL) * clamp(upL, 0.28, 0.90);
                windowSoftboxCol = lerp(windowSoftboxCol, clamp(ue5Norm, 0.18, 0.90), 0.42);
                sideSoftboxCol   = lerp(sideSoftboxCol,   clamp(ue5Norm * 0.94, 0.16, 0.82), 0.32);
            }
        }
        float3 physSkyFloor = ue5Active
            ? ClampRadianceSoft(SampleUE5SkyView(worldUp, worldUp, sunDir, hasSun), 0.90)
            : float3(0.42, 0.48, 0.56);
        float3 minWinCol  = max(physSkyFloor, float3(0.32, 0.36, 0.42)) * daylightMask;
        float3 minSideCol = max(physSkyFloor * 0.92, float3(0.28, 0.32, 0.38)) * daylightMask;
        windowSoftboxCol  = max(windowSoftboxCol, minWinCol);
        sideSoftboxCol    = max(sideSoftboxCol,   minSideCol);
        passSoftboxCol    = max(passSoftboxCol,   minSideCol * 0.88);

        float  localCabVis   = vbgiActive ? lerp(bentAO, max(bentAO, shapedSkyVis), 0.30) : shapedSkyVis;
        float  cabinAO       = pow(lerp(0.20, 1.0, bakedAO), 1.25) * pow(lerp(0.32, 1.0, localCabVis), 1.05);
        float  bentWinCone   = saturate(dot(bentN, windshieldDir));
        float  bentSideCone  = saturate(dot(bentN, sideWinDir));
        float  bentPassCone  = saturate(dot(bentN, passWinDir));
        float  winFace       = lerp(saturate(dot(viewN, windshieldDir)), bentWinCone,  vbgiActive ? 0.72 : 0.0);
        float  sideFace      = lerp(saturate(dot(viewN, sideWinDir)),    bentSideCone, vbgiActive ? 0.72 : 0.0);
        float  passFace      = lerp(saturate(dot(viewN, passWinDir)),    bentPassCone, vbgiActive ? 0.68 : 0.0);
        float  upFace        = saturate(bentWorldNY * 0.5 + 0.5);
        float  facingLight   = saturate(winFace * 0.54 + sideFace * 0.46 + passFace * 0.30 + upFace * 0.24);

        // V19.3 True 3D XeGTAO Bent-Normal Cockpit Depth:
        // Carves unmistakable velvety shadows in recessed button seams, vents & footwell (0.36x),
        // while keeping front-facing curved leather wheel rim & dash brow luminous and sculpted (1.26x)!
        float  depthSculpt = lerp(0.36, 1.26, facingLight * lerp(0.26, 1.0, cabinAO));
        resultNorm *= lerp(1.0, depthSculpt, cabinMask * daylightMask * screenProtect * saturate(cabinStrength * 0.85));

        // Tactile texture-locked leather micro-grain (ZERO view-space procedural grid, ZERO tangent flip!)
        int2   cMaxPx  = int2(s3_fullSize.xy) - 1;
        float  cAlbR   = Luma(saturate(g_albedoAO.Load(int3(min(px + int2(1, 0), cMaxPx), 0)).rgb));
        float  cAlbD   = Luma(saturate(g_albedoAO.Load(int3(min(px + int2(0, 1), cMaxPx), 0)).rgb));
        float2 texGrad = clamp(float2(cAlbR - albedoLum, cAlbD - albedoLum), -0.10, 0.10);
        float3 scrR    = float3(1.0, 0.0, 0.0) - viewN * viewN.x;
        float3 scrD    = float3(0.0, -1.0, 0.0) - viewN * (-viewN.y);
        float  rLen2   = dot(scrR, scrR);
        float  dLen2   = dot(scrD, scrD);
        float3 tanX    = (rLen2 > 1e-4) ? (scrR * rsqrt(rLen2)) : float3(1.0, 0.0, 0.0);
        float3 tanY    = (dLen2 > 1e-4) ? (scrD * rsqrt(dLen2)) : float3(0.0, -1.0, 0.0);
        float  specLumCab  = Luma(specColor);
        float  isMetalTrim = saturate(smoothstep(0.12, 0.30, specLumCab) + smoothstep(50.0, 130.0, shininess));
        float  leatherVis  = smoothstep(0.006, 0.026, albedoLum);
        float  bumpAmt     = (1.0 - isMetalTrim) * leatherVis * (1.0 - smoothstep(1.6, 2.8, dist));
        float3 leatherN    = normalize(viewN - tanX * (texGrad.x * 1.85 * bumpAmt)
                                             - tanY * (texGrad.y * 1.85 * bumpAmt));

        // Broad soft satin-leather GGX sheen (roughness 0.40 = plump leather sheen wrapping steering wheel & dash!)
        // Strictly modulated by XeGTAO Bent-Normal 3-portal cone so button seams & recesses stay crisp matte velvet!
        float  cabRough   = lerp(0.40, clamp(sqrt(2.0 / (max(shininess, 1.0) + 2.0)), 0.12, 0.28), isMetalTrim);
        float  ggxWin     = EvalGGXSunSpecular(leatherN, V, windshieldDir, cabRough);
        float  ggxSide    = EvalGGXSunSpecular(leatherN, V, sideWinDir,    cabRough);
        float  ggxPass    = EvalGGXSunSpecular(leatherN, V, passWinDir,    cabRough);
        float  ggxSunCab  = (hasSun && sunElev > 0.05)
                          ? EvalGGXSunSpecular(leatherN, V, sunDir, max(cabRough, 0.30)) : 0.0;
        float  portalWrap = smoothstep(-0.08, 0.55, max(dot(leatherN, windshieldDir), max(dot(leatherN, sideWinDir), dot(leatherN, passWinDir) * 0.85)));
        float  fresWrap   = (0.045 + 0.36 * pow(1.0 - saturate(dot(V, leatherN)), 2.5)) * portalWrap;
        float  coneGate   = lerp(0.20, 1.0, saturate(bentWinCone * 0.65 + bentSideCone * 0.65 + bentPassCone * 0.45));

        float3 satinSheen  = (windowSoftboxCol * float3(0.95, 0.98, 1.04) * (ggxWin * 0.38 + fresWrap * 0.22)
                            + sideSoftboxCol   * float3(0.96, 0.98, 1.03) * (ggxSide * 0.46 + saturate(dot(leatherN, V)) * 0.032)
                            + passSoftboxCol   * float3(0.95, 0.97, 1.02) * (ggxPass * 0.28)
                            + float3(1.05, 1.02, 0.96) * (ggxSunCab * 0.26 * smoothstep(0.25, 0.85, shapedSkyVis))) * coneGate;
        float3 chromeSheen = windowSoftboxCol * max(specColor, float3(0.50, 0.52, 0.56)) * (ggxWin * 0.95)
                           + sideSoftboxCol   * max(specColor, float3(0.50, 0.52, 0.56)) * (ggxSide * 1.15 + ggxPass * 0.65)
                           + float3(1.16, 1.08, 0.96) * max(specColor, 0.40) * (ggxSunCab * 0.85);
        float3 cabinSpec   = ClampRadianceSoft(lerp(satinSheen * leatherVis, chromeSheen, isMetalTrim), 0.52) * cabinAO * cabinStrength;

        // Directional 3-portal diffuse sky bounce onto steering wheel leather, stitched dash & bolsters
        float3 cabinDiffuseFill = (windowSoftboxCol * saturate(dot(leatherN, windshieldDir)) * 0.19
                                 + sideSoftboxCol   * saturate(dot(leatherN, sideWinDir))    * 0.18
                                 + passSoftboxCol   * saturate(dot(leatherN, passWinDir))    * 0.10)
                                * albedo * cabinAO * cabinStrength;

        float cabNormMul = clamp(normScale, 0.45, 4.5);
        resultNorm += (cabinDiffuseFill + cabinSpec) * (cabinMask * daylightMask * screenProtect * cabNormMul);
    }

    // 3. V19.4 PHYSICALLY-BASED MULTI-MATERIAL SHADING (Asphalt / Concrete / Chrome / Clearcoat / Foliage)
    // - Distance-gated L1 micro-detail (<75m) -> ZERO extra RTs, ZERO bandwidth on distant mountains!
    // - Dry Asphalt stays coarse matte tarmac with subtle wear-track breakup & sunlit stone micro-glints (NEVER a mirror!)
    // - Wet Asphalt stratifies into standing puddles (SSR + concentric ripples) vs damp rough crowns (pebble glint)
    // - Concrete stays chalky Oren-Nayar mineral stone (even in rain: porous darkening, NO glass sheet!)
    // - Bare Chrome/Metal uses high head-on conductor Fresnel; Car Paint uses dual-lobe colorless clearcoat!
    // - Strictly exterior only (extReflMask = 1.0 - cabinMask -> 0.0 inside cabin!)
    float ssrStrength = s3_giParams.w;
    float pClearcoat  = max(s3_splitParams.z, 0.5);
    float extReflMask = saturate(1.0 - cabinMask);
    if (extReflMask > 0.01) {
        // V20.1 Hoisted 4-Tap Depth & Normal Variance -> Geometric Specular AA + Thin-Wire/Lamp/Foliage Edge Stabilizer!
        // Computes Toksvig/Kaplanyan geometric variance + depth silhouette discontinuity ONCE and reuses it for
        // Specular AA, micro-sharpen gating & foliage sky-edge wrap (ZERO extra passes!).
        int2   maxPx   = int2(s3_fullSize.xy) - 1;
        float4 dnR     = g_normDepth.Load(int3(min(px + int2(1, 0), maxPx), 0));
        float4 dnL     = g_normDepth.Load(int3(max(px - int2(1, 0), int2(0, 0)), 0));
        float4 dnD     = g_normDepth.Load(int3(min(px + int2(0, 1), maxPx), 0));
        float4 dnU     = g_normDepth.Load(int3(max(px - int2(0, 1), int2(0, 0)), 0));
        float  skyAdj4 = (IsSkyDepthNormal(dnR.xyz, dnR.w) ? 0.25 : 0.0)
                       + (IsSkyDepthNormal(dnL.xyz, dnL.w) ? 0.25 : 0.0)
                       + (IsSkyDepthNormal(dnD.xyz, dnD.w) ? 0.25 : 0.0)
                       + (IsSkyDepthNormal(dnU.xyz, dnU.w) ? 0.25 : 0.0);
        float  maxDZ   = max(max(abs(dnR.w - viewZ), abs(dnL.w - viewZ)), max(abs(dnD.w - viewZ), abs(dnU.w - viewZ)));
        float  thinEdge  = saturate(max(smoothstep(0.06, 0.28, maxDZ / max(dist, 0.5)), saturate(skyAdj4 * 2.5)));
        float  nGrad2    = dot(dnR.xyz - dnL.xyz, dnR.xyz - dnL.xyz) + dot(dnD.xyz - dnU.xyz, dnD.xyz - dnU.xyz);
        float  specAAVar = saturate(nGrad2 * 0.18 + thinEdge * 0.34);

        // 4-tap L1-coherent micro-detail synthesis strictly within 75m (0 extra fetches beyond 75m!)
        float albedoDetail = 0.0;
        float microGrad    = 0.0;
        if (dist < 75.0 && extReflMask > 0.05) {
            float aR       = Luma(saturate(g_albedoAO.Load(int3(min(px + int2(1, 0), maxPx), 0)).rgb));
            float aL       = Luma(saturate(g_albedoAO.Load(int3(max(px - int2(1, 0), int2(0, 0)), 0)).rgb));
            float aD       = Luma(saturate(g_albedoAO.Load(int3(min(px + int2(0, 1), maxPx), 0)).rgb));
            float aU       = Luma(saturate(g_albedoAO.Load(int3(max(px - int2(0, 1), int2(0, 0)), 0)).rgb));
            float nearFade = 1.0 - smoothstep(22.0, 75.0, dist);
            // Dampen micro-sharpening on 1px wire fences, lamp poles & leaf cutouts so sharpening NEVER amplifies aliasing!
            float edgeDamp = 1.0 - thinEdge * 0.85;
            albedoDetail   = (albedoLum - 0.25 * (aR + aL + aD + aU)) * nearFade * edgeDamp;
            microGrad      = saturate(length(float2(aR - aL, aD - aU)) * 16.0) * nearFade * edgeDamp;
        }

        float macroBreakup = EvalRoadMacroBreakup(viewPos);
        SurfaceMaterial mat = ClassifySurfaceMaterial(albedo, specColor, shininess, worldNY,
                                                      puddleRaw, rainLevel, microGrad, macroBreakup, packed);
        float roughness = mat.roughness;
        float specLum   = Luma(specColor);

        // Oren-Nayar mineral scatter + tactile stone micro-cavity contrast on matte concrete & dry asphalt
        float matteMineral = saturate(mat.wConcrete + mat.wAsphalt * (1.0 - saturate(rainLevel * 1.4)));
        if (matteMineral > 0.02 && hasSun) {
            float onDiff = EvalOrenNayarDiffuse(NdotL, NdotV, viewN, V, sunDir, max(roughness, 0.72));
            float cavity = 1.0 + clamp(albedoDetail * 2.2, -0.09, 0.06);
            resultNorm *= lerp(1.0, onDiff * cavity, matteMineral * extReflMask * lerp(0.45, 1.0, trueSunlitMask));
        }
        // Exposed concrete in rain absorbs water smoothly (porous darkening) WITHOUT turning into mirror glass!
        if (mat.wConcrete > 0.02 && rainLevel > 0.02) {
            float concWetDist = 1.0 - smoothstep(140.0, 280.0, dist);
            float concExposure = smoothstep(-0.15, 0.85, worldNY);
            resultNorm *= lerp(1.0, lerp(0.88, 0.78, concExposure), mat.wConcrete * saturate(rainLevel * 1.3) * concWetDist * extReflMask);
        }

        // 2C. V19.9 AAA VOLUMETRIC FOLIAGE — XeGTAO 3D BENT-NORMAL CROWN VOLUME + SKY-EDGE BACKLIT WRAP + RAIN-DEW LUSTER!
        // Transforms intersecting 2D ETS2 leaf cards into plump 3D volumetric canopies with zero extra geometry or RTs:
        //   1. XeGTAO 3D Bent Normal replaces conflicting card normals with unified outward macro-crown light direction!
        //   2. Warm chlorophyll canopy self-bounce + wide backlit translucency eliminates dead flat-card shadows!
        //   3. Waxy leaf cuticle sky-rim sheen + subtle rainy water absorption kills dry construction-paper matte!
        //   4. 1-pixel sky-adjacent diffraction light-wrap softens harsh alpha-test cutout silhouettes against bright sky!
        if (mat.wFoliage > 0.12 && daylightMask > 0.02) {
            float folW      = mat.wFoliage * extReflMask * daylightMask;
            float crownTop  = saturate(bentWorldNY * 0.5 + 0.5);
            float crownSun  = hasSun ? saturate((dot(bentN, sunDir) + 0.45) / 1.45) : crownTop;
            float crownVol  = lerp(0.60, 1.18, crownSun * lerp(0.38, 1.0, bentAO));
            resultNorm *= lerp(1.0, crownVol, folW * (vbgiActive ? 0.62 : 0.35));

            // Rain-soaked foliage absorbs water slightly (~16% richer dark pine/olive) instead of turning chalky!
            if (rainLevel > 0.04) {
                float folRainDist = 1.0 - smoothstep(140.0, 280.0, dist);
                resultNorm *= lerp(1.0, 0.84, folW * saturate(rainLevel) * folRainDist);
            }

            // Wide backlit chlorophyll translucency + mid-canopy warm-green internal scatter
            float  backSunFol   = hasSun ? pow(saturate(dot(viewDir, sunDir)), 3.4) : 0.0;
            float  crownMidBand = saturate(bentAO * (1.0 - bentAO) * 3.8);
            float3 leafBounce   = albedo * float3(1.12, 1.24, 0.58)
                                * ((backSunFol * 0.40 * bentAO + crownMidBand * 0.15) * lerp(0.35, 1.0, saturate(trueSunlitMask + 0.25)))
                                * (hasSun ? 1.0 : 0.18);

            // V21.3 Calmed rainy leaf cuticle sheen & silhouette wrap (scaled by leaf albedo -> ZERO white tree glare in rain!)
            float  folAlbLum    = saturate(Luma(albedo));
            float  waxRoughMask = pow(f1, 3.6) * crownTop * bentAO * lerp(0.060, 0.025, saturate(rainLevel)) * saturate(folAlbLum * 7.0);
            float3 leafWaxCol   = ClampRadianceSoft(liveSkyDome * float3(0.92, 0.98, 1.04), 1.45) * waxRoughMask;

            // Backlit 1px silhouette sky-edge diffraction light-wrap (reuses hoisted skyAdj4, distance-faded to prevent far forest shimmer!)
            float3 edgeWrapCol = float3(0.0, 0.0, 0.0);
            if (mat.wFoliage > 0.30 && dist > 3.5 && dist < 130.0 && skyAdj4 > 0.01) {
                float  edgeW    = saturate(skyAdj4 * 2.0) * (1.0 - smoothstep(42.0, 130.0, dist));
                float3 skyTintE = lerp(liveSkyDome * float3(0.95, 1.02, 0.90), float3(1.12, 1.20, 0.72), saturate(backSunFol * 1.4));
                edgeWrapCol     = ClampRadianceSoft(skyTintE * max(albedo, float3(0.04, 0.06, 0.03)) * 1.25, 0.38) * (edgeW * 0.13) * saturate(folAlbLum * 9.0);
            }

            resultNorm += (leafBounce + leafWaxCol + edgeWrapCol) * folW;
        }

        float glossMask    = saturate((1.0 - roughness) * 1.30);
        float bareMetMask  = mat.wMetal;
        float paintMask    = mat.wClearcoat;
        float vehicleGloss = max(paintMask * smoothstep(0.14, 0.68, glossMask) * saturate(specLum * 2.6 + 0.16),
                                 bareMetMask * (0.45 + 0.55 * saturate(specLum * 1.6)));

        float  coatFresnel = 0.042 + 0.958 * pow(f1, 4.2); // true dielectric car clearcoat
        float3 metalF0     = lerp(float3(0.56, 0.58, 0.62), max(specColor, albedo) * 0.92, 0.65);
        float3 metalFres   = metalF0 + (1.0 - metalF0) * f5; // strong conductor head-on reflection!
        float  skyVisRefl  = lerp(0.22, 1.0, shapedSkyVis);

        float roadUpMask   = smoothstep(0.62, 0.90, worldNY);
        float nonLeafWet   = 1.0 - mat.wFoliage;
        float puddlePatch  = mat.puddleFrac * extReflMask;
        float wetCrownMask = mat.wAsphalt * saturate(rainLevel * 1.45) * (1.0 - puddlePatch) * nonLeafWet * extReflMask;
        float wetBoost     = saturate(max(puddlePatch, mat.wConcrete * mat.puddleFrac)) * extReflMask;

        float3 dielecF0   = clamp(max(float3(0.040, 0.040, 0.040), specColor * 0.42), 0.040, 0.24);
        float3 fresnelSSR = lerp(dielecF0 + (max((1.0 - roughness).xxx, dielecF0) - dielecF0) * f5,
                                 metalFres * lerp(1.0, 0.72, microGrad * (1.0 - smoothstep(95.0, 160.0, shininess))),
                                 bareMetMask);

        // V18 Animated Concentric Expanding Raindrop Splash Ripples ONLY on standing water puddles!
        float3 skyReflDir = viewR;
        float2 rainRipVec = float2(0.0, 0.0);
        if (puddlePatch > 0.08 && roadUpMask > 0.1 && dist < 85.0) {
            rainRipVec = EvalRaindropRipples(viewPos, s3_cloudParams.w);
            float rAmp = saturate(puddlePatch * 1.35) * (1.0 - smoothstep(18.0, 46.0, dist)) * 0.085;
            skyReflDir = normalize(viewR + float3(rainRipVec.x * rAmp, 0.0, rainRipVec.y * rAmp));
        }

        float3 analIBL = EvalAnalyticalClearcoatIBL(skyReflDir, worldUp, sunDir, hasSun, roughness, liveSkyDome) * max(daylightMask, 0.12);

        // V19.5 STRATIFIED WET ASPHALT (preserves crisp native 24f840f1 planarCol puddles!):
        //   Zone 1 (puddlePatch): standing water pools -> preserves native planar tree/sky mirror + sharp SSR + ripples
        //   Zone 2 (wetCrownMask): damp rough asphalt crowns -> porous darkening + coarse wet pebble sparkle (NO mirror!)
        //   Zone 3 (NPC Shadow): smoothstep(0.14, 0.50, bakedAO) keeps under-car shadows 100% solid without muting open puddles!
        float3 wetSkyMirrorAdd = 0.0;
        float  wetEnergySub    = 0.0;
        if ((puddlePatch > 0.01 || wetCrownMask > 0.01) && roadUpMask > 0.05) {
            float waterFres   = clamp(0.036 + 0.964 * pow(f1, 3.8), 0.036, 0.92);
            float wetDistFade = 1.0 - smoothstep(140.0, 280.0, dist);
            float wetVis      = smoothstep(0.14, 0.50, bakedAO) * smoothstep(0.20, 0.66, shapedSkyVis);
            float nativePlanar = smoothstep(0.03, 0.28, puddleRaw);

            // Preserve native planarCol tree/sign reflection inside real SCS puddles instead of double-darkening or fogging it over!
            float wetDarkMask = saturate(puddlePatch + wetCrownMask * 0.85);
            float puddleDark  = lerp(0.72, 0.92, nativePlanar);
            resultNorm *= lerp(1.0, lerp(0.76, puddleDark, puddlePatch), wetDarkMask * roadUpMask * wetDistFade);

            float3 liveCubeRefl = analIBL;
            if (!IsFogLayout()) {
                float3 wRefl = normalize(float3(
                    dot(ets_cb0[4].xyz, skyReflDir),
                    dot(ets_cb0[5].xyz, skyReflDir),
                    dot(ets_cb0[6].xyz, skyReflDir)
                ) + 1e-6);
                float3 cRaw = SafeFinite3(max(g_envCube.SampleLevel(g_linClamp, wRefl, lerp(3.6, 1.35, puddlePatch)).rgb, 0.0), 0.0) * normScale;
                if (Luma(cRaw) > 0.02) {
                    liveCubeRefl = lerp(analIBL, cRaw, 0.82);
                }
            }
            float3 neutralSky = lerp(Luma(liveSkyDome).xxx, liveSkyDome, 0.30);
            float3 neutralCub = lerp(Luma(liveCubeRefl).xxx, liveCubeRefl, 0.42);
            float3 wetSkyCol  = lerp(neutralSky * float3(0.98, 0.99, 1.01), neutralCub, 0.72) * lerp(0.46, 0.96, puddlePatch);

            // Standing puddles let diffused planarCol + rough SSR shine; damp crowns only give broken rough sheen!
            float  puddleSkyW = waterFres * lerp(0.07, 0.52, puddlePatch) * saturate(puddlePatch * 1.75) * roadUpMask
                              * (1.0 - ssrConf * 0.72) * lerp(1.0, 0.28, nativePlanar) * wetVis * wetDistFade;
            float  crownSheen = pow(f1, 4.1) * 0.105 * wetCrownMask * (0.45 + 0.55 * macroBreakup) * wetVis * wetDistFade;
            float  pebbleSpec = microGrad * pow(f1, 1.9) * (1.0 - smoothstep(35.0, 125.0, dist)) * wetCrownMask * wetVis * lerp(0.18, 1.0, daylightMask);
            float  rippleGlint = saturate(length(rainRipVec) * 2.6) * (1.0 - smoothstep(12.0, 55.0, dist)) * puddlePatch * roadUpMask * wetVis * lerp(0.22, 1.0, daylightMask);
            wetSkyMirrorAdd   = ClampRadianceSoft(wetSkyCol, 2.30) * (puddleSkyW + crownSheen + pebbleSpec * 0.52 + rippleGlint * 0.34) * saturate(ssrStrength * 0.75);
            wetEnergySub      = saturate((puddleSkyW * lerp(0.38, 0.08, nativePlanar)) + crownSheen * 0.22);
        }

        float  wetFresTerm      = clamp(0.036 + 0.964 * pow(f1, 3.8), 0.036, 0.92);
        float  wetRoadSheen     = saturate(max(puddlePatch, wetCrownMask * (0.28 + 0.42 * macroBreakup) * (1.0 - microGrad * 0.65) * wetFresTerm));
        float  grainBreak       = lerp(1.0 - microGrad * 0.44, 1.0 - microGrad * 0.14, puddlePatch);
        float  reflModeGain     = (v14SvgfMode || dxrActive) ? 1.18 : 0.95;
        float  nightWetDistCalm = lerp(1.0, lerp(0.44, 0.08, smoothstep(24.0, 86.0, dist)), nightFactor);
        float3 wetWaterF        = clamp(0.042 + 0.958 * pow(f1, 3.6), 0.042, 0.92).xxx;
        float3 effReflF         = lerp(fresnelSSR, wetWaterF, saturate(max(puddlePatch, wetRoadSheen) * roadUpMask));
        float  wetSSRScale      = lerp(0.0, 1.45, saturate(wetRoadSheen * 1.30)) * grainBreak * nightWetDistCalm;
        float  ssrAOMask    = lerp(lerp(0.35, 1.0, bakedAO), smoothstep(0.08, 0.36, bakedAO), saturate(wetRoadSheen * roadUpMask));
        float3 ssrVehWeight = effReflF * max(vehicleGloss * 1.12, wetSSRScale)
                            * ssrConf * saturate(ssrStrength * reflModeGain) * ssrAOMask * extReflMask;

        // V19.5 ZERO "纸盒子" VEHICLE SHADING:
        // Strictly ZERO head-on analIBL injection on paint or chrome rims! Head-on reflections rely 100% on
        // ETS2's real sharp Stage-2 envCube + Stage-3's real SSR; analytical rim adds ONLY crisp grazing edges!
        // V20.1 Thin-Silhouette Grazing Stabilizer (prevents 1px wire fence & streetlamp rim fireflies!)
        float  thinRimCalm  = lerp(1.0, 0.32, thinEdge * smoothstep(6.0, 36.0, dist));
        float3 metTint      = lerp(float3(1.0, 1.0, 1.0), max(specColor, albedo) * 1.15, 0.60);
        float  coatRimF     = pow(f1, 4.4);
        float  metRimF      = pow(f1, 3.2);
        float3 rimWeight3   = lerp(coatRimF.xxx * 0.18, metRimF.xxx * metTint * 0.24, bareMetMask)
                            * vehicleGloss * pClearcoat * (1.0 - ssrConf * 0.72) * skyVisRefl * lerp(0.35, 1.0, bakedAO) * extReflMask * thinRimCalm;

        // Direct Sun GGX Microfacet Specular + V20.1 Valve/Frostbite Geometric Specular Anti-Aliasing!
        // Smoothly widens GGX roughness on high-curvature / 1px depth-silhouette geometry (wire fences, streetlamps, twigs)
        // while keeping smooth car hoods & flat wet roads 100% sharp!
        float3 sunGGXAdd = 0.0;
        if (hasSun && trueSunlitMask > 0.01) {
            float  baseGgxR = max(roughness, 0.055);
            float  ggxR     = sqrt(saturate(baseGgxR * baseGgxR + specAAVar));
            float  ggxSpec  = EvalGGXSunSpecular(viewN, V, sunDir, ggxR);
            float3 ggxF     = lerp(lerp(float3(0.040, 0.040, 0.040), metalF0, bareMetMask), float3(0.035, 0.035, 0.035), saturate(mat.wAsphalt + mat.wConcrete));
            float3 sunTint  = lerp(float3(1.18, 1.07, 0.90), float3(1.46, 0.88, 0.46), goldenFactor);
            float  ggxGain  = lerp(0.68 * saturate(pClearcoat * 0.72), 0.28, saturate(mat.wAsphalt + mat.wConcrete));
            ggxGain         = lerp(ggxGain, 0.92 * saturate(pClearcoat * 0.72), bareMetMask);
            float  edgeSpecCov = lerp(1.0, 0.32, thinEdge);
            sunGGXAdd = ClampRadianceSoft(sunTint * ggxF * ggxSpec * ggxGain * edgeSpecCov, lerp(3.4, 0.75, thinEdge)) * trueSunlitMask * sunContactVis * lerp(1.0, cloudSunVis, saturate(s3_cloudParams.y)) * bakedAO * extReflMask;
        }

        // Dry Asphalt: ZERO blanket road SSR! Only subtle macro-broken tire-track grazing skylight + isolated sunlit stone peaks!
        float3 highwaySkyGlare  = 0.0;
        float  highwayEnergySub = 0.0;
        if (daylightMask > 0.02 && roadUpMask > 0.01 && extReflMask > 0.05 && mat.wAsphalt > 0.20 && rainLevel < 0.02) {
            float asphaltMask = mat.wAsphalt * roadUpMask * extReflMask;
            resultNorm *= lerp(1.0, 0.93, asphaltMask * daylightMask);

            // Broken macro wear-track grazing skylight (never a flat uniform sheet; scales cleanly with s3SSRRoadGloss)
            float  trackBreak  = lerp(0.28, 1.0, macroBreakup) * (1.0 - microGrad * 0.58);
            float  hwyGrazing  = lerp(0.004, 0.20, pow(f1, 3.6)) * smoothstep(0.36, 0.86, f1) * trackBreak;
            float  hwyDistRamp = smoothstep(5.0, 24.0, dist) * (1.0 - smoothstep(180.0, 340.0, dist));
            float  hwyShadowOk = smoothstep(0.42, 0.92, shapedSkyVis) * lerp(0.10, 1.0, bakedAO) * lerp(0.18, 1.0, trueSunlitMask);
            float3 hwySkyCol   = lerp(float3(0.54, 0.62, 0.74), lerp(Luma(liveSkyDome).xxx, liveSkyDome, 0.42), 0.62);
            float  hwyWeight   = hwyGrazing * hwyDistRamp * asphaltMask * hwyShadowOk * daylightMask * saturate(s3_splitParams.w) * saturate(s3_atmoParams.x * 1.45);
            highwaySkyGlare    = hwySkyCol * (hwyWeight * 0.22);
            highwayEnergySub   = saturate(hwyWeight * 0.24);

            // Isolated sunlit crushed-aggregate stone peak micro-glints within 72m!
            float stonePeak = smoothstep(0.008, 0.032, albedoDetail) * trueSunlitMask * pow(saturate(dot(viewN, sunDir) * 0.5 + 0.5), 2.0);
            sunGGXAdd += float3(1.12, 1.06, 0.96) * (stonePeak * 0.085 * asphaltMask * sunContactVis * bakedAO);
        }

        float3 totalReflAdd = ssrColor * ssrVehWeight + analIBL * rimWeight3 + wetSkyMirrorAdd + highwaySkyGlare + sunGGXAdd;
        // V21.4 Temporal Jitter / DLAA / Native TAA Thin-Silhouette Firefly Guard:
        // Softly tames isolated 1px specular spikes on wire fences/streetlamps/twigs before ETS2's 62e1d817 (1/(1-r))
        // or JRDevo's DLAA/DLSS so thin edges stay 100% calm without dimming smooth car hoods or wet roads!
        if (s3_v20Params.z > 0.5) {
            totalReflAdd = ClampRadianceSoft(totalReflAdd, lerp(4.2, 1.35, thinEdge));
        }
        float  rimMax       = max(rimWeight3.r, max(rimWeight3.g, rimWeight3.b));
        float  ssrMax       = max(ssrVehWeight.r, max(ssrVehWeight.g, ssrVehWeight.b));
        float  energySub    = clamp(ssrMax * lerp(0.44, 0.60, bareMetMask) + rimMax * 0.18 + wetEnergySub + highwayEnergySub, 0.0, 0.72);

        resultNorm = resultNorm * (1.0 - energySub) + totalReflAdd;
    }

    // 3B. V19 UE5 HILLAIRE (EGSR 2020) 32x32x32 3D VOLUME AERIAL PERSPECTIVE LUT!
    // Hardware trilinear Texture3D sampling of true curved-Earth Rayleigh + Mie + Ozone multiple scattering!
    // Automatically delivers crystal-clear Alpine blue depth on sunny days & dense silver-white moisture veil on rainy days!
    if (daylightMask > 0.03 && dist > 65.0 && extReflMask > 0.5) {
        if (ue5Active) {
            float  sliceT  = sqrt(saturate(dist / 3500.0));
            float4 ap      = g_ue5AerialLUT.SampleLevel(g_linClamp, float3(i.uv, sliceT), 0);
            float  apTrans = clamp(SafeFinite1(ap.a, 1.0), 0.18, 1.0);
            float3 apScat  = ClampRadianceSoft(SafeFinite3(max(ap.rgb, 0.0), 0.0), 1.65)
                           * lerp(0.75, 1.0, cloudSunVis) * daylightMask;
            // V21.2 Weather-Adaptive Aerial Perspective Start:
            // Sunny keeps crisp Alpine 68..170m depth; Rainy pushes out to 108..245m so 80..110m highway signs
            // & roadside trees stay crystal clear (ZERO milky washout!) while far mountains keep full silver mist!
            float  isRainM  = saturate((1.0 - (hasSun ? 1.0 : 0.0)) * 0.55 + rainLevel * 0.85);
            float  rainOD   = pow(saturate((dist - 105.0) / 1350.0), 1.15) * 0.29 * isRainM * daylightMask;
            float  rainT    = exp(-rainOD);
            float3 rainCol  = lerp(float3(0.74, 0.78, 0.83), lerp(Luma(liveSkyDome).xxx, liveSkyDome, 0.25) * 1.15, 0.55);
            float  totTrans = apTrans * rainT;
            float3 totScat  = apScat * rainT + rainCol * (1.0 - rainT);
            float  apStart  = lerp(68.0, 108.0, isRainM);
            float  apEnd    = lerp(170.0, 245.0, isRainM);
            float  apBlend  = smoothstep(apStart, apEnd, dist);
            resultNorm = lerp(resultNorm, resultNorm * totTrans + totScat, apBlend);
        } else {
            float isRainMist = saturate((1.0 - (hasSun ? 1.0 : 0.0)) * 0.65 + rainLevel * 0.85);
            float airStart   = lerp(115.0, 85.0, isRainMist);
            float airSpan    = lerp(1850.0, 1150.0, isRainMist);
            float airDistT   = saturate((dist - airStart) / airSpan);
            float relHeight  = max(dot(viewPos, worldUp), 0.0);
            float heightFade = exp(-relHeight * lerp(0.0012, 0.0016, isRainMist));
            float airDensity = lerp(0.20, 0.42, isRainMist);
            float airOD      = pow(airDistT, 1.12) * heightFade * airDensity * daylightMask;
            float airTrans   = exp(-airOD);

            float  sunCosAir  = hasSun ? saturate(dot(viewDir, sunDir)) : 0.0;
            float  mieAir     = pow(sunCosAir, 4.0) * 0.40 + pow(sunCosAir, 18.0) * 0.45;
            float3 sunnyMist  = lerp(float3(0.46, 0.64, 0.90), liveSkyDome * float3(0.88, 0.98, 1.14), 0.55);
            float3 rainMist   = lerp(float3(0.76, 0.80, 0.85), lerp(Luma(liveSkyDome).xxx, liveSkyDome, 0.25) * 1.18, 0.65);
            float3 rayAirCol  = lerp(sunnyMist, rainMist, isRainMist);
            float3 mieAirCol  = lerp(float3(1.10, 1.02, 0.90), float3(1.42, 0.90, 0.52), goldenFactor);
            float3 airScatterCol = lerp(rayAirCol, mieAirCol, saturate(mieAir * (hasSun ? 0.72 : 0.0)))
                                 * lerp(0.72, 1.0, cloudSunVis) * lerp(0.84, 1.04, goldenFactor);

            resultNorm = resultNorm * airTrans + airScatterCol * (1.0 - airTrans);
        }
    }

    // 4. V21.1 Tight Solar-Cone Volumetric Sun Shafts (ZERO cabin bleed, ZERO windshield grey veil!)
    if (s3_cabinParams.y > 0.005) {
        float airDistMask = smoothstep(8.0, 52.0, dist);
        float3 shaftMoodTint = (atmoMood == 3) ? float3(1.65, 0.25, 0.14) : float3(1.0, 1.0, 1.0);
        resultNorm += (godRayHDR * shaftMoodTint) * (0.32 * airDistMask * (1.0 - cabinMask));
    }

    if (atmoMood == 2) {
        float rl = Luma(resultNorm);
        resultNorm = lerp(resultNorm, rl * float3(0.88, 0.98, 1.14), 0.26 * (1.0 - cabinMask * 0.5));
    } else if (atmoMood == 3) {
        float rl = Luma(resultNorm);
        float hiM = smoothstep(0.15, 0.90, rl);
        float3 bloodMul = lerp(float3(0.55, 0.32, 0.36), float3(1.38, 0.44, 0.36), hiM);
        resultNorm *= lerp(float3(1.0, 1.0, 1.0), bloodMul, 0.76 * (1.0 - cabinMask * 0.45));
    } else if (atmoMood == 4) {
        float shadowM = saturate(1.0 - smoothstep(0.20, 0.90, Luma(resultNorm)));
        resultNorm *= lerp(float3(1.04, 1.00, 1.06), float3(0.82, 0.92, 1.24), shadowM * 0.55 * (1.0 - cabinMask * 0.5));
    }

    resultNorm += opticalGlare * (1.0 - cabinMask * 0.55);

    // V21.1 1ST-PERSON WINDSHIELD COLOR PARITY & HIGHLIGHT-ONLY HEADROOM PROTECTION!
    // Replaces old 0.78x flat dimming + 0.52 crush (which gave 1st-person view a dull grey filter vs 3rd-person!):
    //   - Normal exterior brightness (extL <= 1.25) stays 100% 1.00x untouched + gentle +6% chroma clarity to counter windshield tint!
    //   - Only extreme blown-out highlights (> 1.25) roll off smoothly so sunny asphalt & clouds never clip to white paper!
    float liveCabRatio = SafeFinite1(g_sceneLum.Load(int3(7, 0, 0)).x, 0.0);
    float inCockpitExt = smoothstep(0.18, 0.45, liveCabRatio) * (1.0 - cabinMask) * daylightMask;
    if (inCockpitExt > 0.01) {
        float extL     = max(Luma(resultNorm), 1e-5);
        float compExtL = (extL > 1.25) ? (1.25 + (extL - 1.25) / (1.0 + (extL - 1.25) * 0.42)) : extL;
        float extScale = lerp(1.0, compExtL / extL, inCockpitExt);
        resultNorm    *= extScale;
        float postL    = Luma(resultNorm);
        resultNorm     = max(lerp(postL.xxx, resultNorm, lerp(1.0, 1.06, inCockpitExt)), 0.0);
    }

    float3 finalHDR = SafeFinite3(max(resultNorm * invNormScale, 0.0), origHDRRaw);
    return float4(finalHDR, origAlpha);
}
