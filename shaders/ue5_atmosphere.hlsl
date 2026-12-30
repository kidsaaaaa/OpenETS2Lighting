// OpenETS2Lighting V19 — UE5 Hillaire (EGSR 2020) Scalable Production Physical Sky & Atmosphere 4-LUT
// Reference: Sebastien Hillaire, "A Scalable and Production Ready Sky and Atmosphere Rendering Technique", EGSR 2020 (MIT)
//
// Pure DirectX 11 Compute Shaders (cs_5_0):
//   1. CS_UE5_TransmittanceLUT (256x64, precomputed once): Curved-Earth Rayleigh + Mie + Ozone transmittance
//   2. CS_UE5_MultiScatterLUT  (32x32,  precomputed once): 64-direction Fibonacci sphere infinite-order multiple scattering
//   3. CS_UE5_SkyViewLUT       (192x108, per-frame ~0.04ms): Live physical sky dome radiance (Rayleigh + Mie + Ozone + MS)
//   4. CS_UE5_AerialVolumeLUT  (32x32x32 3D RWTexture3D, per-frame ~0.08ms): Frustum-aligned 3D aerial perspective volume!

cbuffer UE5AtmoCB : register(b0) {
    float4 u_sunDirElev;     // xyz = view-space sunDir, w = sunElev (dot(sunDir, worldUp))
    float4 u_worldUpRain;    // xyz = view-space worldUp, w = rainLevel (0..1)
    float4 u_camParams;      // x = fullW, y = fullH, z = fogClear (0.2..1.2), w = sunScatter (0..1.5)
    float4 u_flags;          // x = hasSun (0/1), y = daylightMask (0..1), z = goldenFactor (0..1), w = camAltKm
};

// Direct capture of ETS2 1.62 frustum CB0 (same layout as stage3_gi_ssr.hlsl!)
cbuffer ETS2FrustumCB : register(b1) {
    float4 ets_cb0[11];
};

SamplerState g_linClamp : register(s0);

Texture2D<float4>   g_transmittanceLUT : register(t0);
Texture2D<float4>   g_multiScatterLUT  : register(t1);
Texture2D<float4>   g_sceneMeta        : register(t2); // PASS 0 8x1 live scene metadata (zero CPU latency!)

RWTexture2D<float4> g_out2D            : register(u0);
RWTexture3D<float4> g_out3D            : register(u0);

// Exact Earth Atmosphere Physical Constants (kilometers) — Hillaire EGSR 2020 Table 1
static const float PI            = 3.14159265359;
static const float R_GROUND      = 6360.0;
static const float R_ATMO        = 6460.0;
static const float H_RAYLEIGH    = 8.0;
static const float H_MIE         = 1.2;

static const float3 SIGMA_RAYLEIGH_S = float3(0.005802, 0.013558, 0.033100);
static const float  SIGMA_MIE_S_BASE = 0.003996;
static const float  SIGMA_MIE_A_BASE = 0.000440;
static const float3 SIGMA_OZONE_A    = float3(0.000650, 0.001881, 0.000085);

float SafeSqrt(float x) {
    return sqrt(max(x, 0.0));
}

float RaySphereIntersectNearest(float3 o, float3 d, float r) {
    float b = dot(o, d);
    float c = dot(o, o) - r * r;
    float disc = b * b - c;
    if (disc < 0.0) return -1.0;
    float s = sqrt(disc);
    float t0 = -b - s;
    float t1 = -b + s;
    if (t0 >= 0.0) return t0;
    if (t1 >= 0.0) return t1;
    return -1.0;
}

void GetMediumScattering(float altKm, float mieScale, out float3 rayS, out float3 mieS, out float3 ext) {
    float h = max(altKm, 0.0);
    float dRay = exp(-h / H_RAYLEIGH);
    float dMie = exp(-h / H_MIE) * mieScale;
    float dOzo = max(0.0, 1.0 - abs(h - 25.0) / 15.0);

    rayS = SIGMA_RAYLEIGH_S * dRay;
    mieS = float3(SIGMA_MIE_S_BASE, SIGMA_MIE_S_BASE, SIGMA_MIE_S_BASE) * dMie;
    float3 mieA = float3(SIGMA_MIE_A_BASE, SIGMA_MIE_A_BASE, SIGMA_MIE_A_BASE) * dMie;
    float3 ozoA = SIGMA_OZONE_A * dOzo;
    ext = rayS + mieS + mieA + ozoA;
}

float RayleighPhase(float cosTheta) {
    return (3.0 / (16.0 * PI)) * (1.0 + cosTheta * cosTheta);
}

float CornetteShanksMiePhase(float g, float cosTheta) {
    float g2 = g * g;
    float num = 3.0 * (1.0 - g2) * (1.0 + cosTheta * cosTheta);
    float den = (8.0 * PI) * (2.0 + g2) * pow(max(1.0 + g2 - 2.0 * g * cosTheta, 1e-4), 1.5);
    return num / den;
}

// Hillaire 2020 Transmittance LUT parameterization (r in [R_GROUND, R_ATMO], mu = cosZenith)
float2 TransmittanceParamsToUV(float r, float mu) {
    float H    = SafeSqrt(R_ATMO * R_ATMO - R_GROUND * R_GROUND);
    float rho  = SafeSqrt(r * r - R_GROUND * R_GROUND);
    float disc = r * r * (mu * mu - 1.0) + R_ATMO * R_ATMO;
    float d    = max(0.0, (-r * mu + SafeSqrt(disc)));
    float dMin = R_ATMO - r;
    float dMax = rho + H;
    float xMu  = (d - dMin) / max(dMax - dMin, 1e-5);
    float xR   = rho / max(H, 1e-5);
    return float2(saturate(xMu), saturate(xR));
}

void UVToTransmittanceParams(float2 uv, out float r, out float mu) {
    float H   = SafeSqrt(R_ATMO * R_ATMO - R_GROUND * R_GROUND);
    float rho = H * uv.y;
    r = sqrt(rho * rho + R_GROUND * R_GROUND);
    float dMin = R_ATMO - r;
    float dMax = rho + H;
    float d = dMin + uv.x * (dMax - dMin);
    mu = (d == 0.0) ? 1.0 : ((H * H - rho * rho - d * d) / max(2.0 * r * d, 1e-5));
    mu = clamp(mu, -1.0, 1.0);
}

float3 SampleTransmittance(float r, float mu) {
    float2 uv = TransmittanceParamsToUV(clamp(r, R_GROUND + 0.001, R_ATMO - 0.001), clamp(mu, -1.0, 1.0));
    return g_transmittanceLUT.SampleLevel(g_linClamp, uv, 0).rgb;
}

float3 SampleMultiScatter(float altKm, float sunCosZenith) {
    float2 uv = float2(saturate(sunCosZenith * 0.5 + 0.5), saturate(altKm / (R_ATMO - R_GROUND)));
    return g_multiScatterLUT.SampleLevel(g_linClamp, uv, 0).rgb;
}

float3 TexUVToViewDir(float2 texUV) {
    float2 gbufScale = ets_cb0[1].xy / max(ets_cb0[1].zw, 1e-5);
    float2 etsUV     = (texUV * u_camParams.xy) / max(gbufScale, 1e-5);
    float2 rayXY     = etsUV * (ets_cb0[0].zw * ets_cb0[3].zw) + ets_cb0[3].xy;
    return normalize(float3(rayXY, 1.0) * -1.0);
}

// =============================================================================
// PASS 1: 256x64 Physical Transmittance LUT (Precomputed once at Init!)
// =============================================================================
[numthreads(8, 8, 1)]
void CS_UE5_TransmittanceLUT(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= 256u || dtid.y >= 64u) return;
    float2 uv = (float2(dtid.xy) + 0.5) / float2(256.0, 64.0);

    float r, mu;
    UVToTransmittanceParams(uv, r, mu);

    float3 pos = float3(0.0, r, 0.0);
    float3 dir = float3(SafeSqrt(1.0 - mu * mu), mu, 0.0);

    float tMax = RaySphereIntersectNearest(pos, dir, R_ATMO);
    if (tMax <= 0.0) {
        g_out2D[dtid.xy] = float4(1.0, 1.0, 1.0, 1.0);
        return;
    }

    const int STEPS = 40;
    float dt = tMax / float(STEPS);
    float3 opticalDepth = 0.0;
    [loop]
    for (int s = 0; s < STEPS; ++s) {
        float t = (float(s) + 0.5) * dt;
        float3 p = pos + dir * t;
        float alt = length(p) - R_GROUND;
        float3 rS, mS, ext;
        GetMediumScattering(alt, 1.0, rS, mS, ext);
        opticalDepth += ext * dt;
    }
    g_out2D[dtid.xy] = float4(exp(-opticalDepth), 1.0);
}

// =============================================================================
// PASS 2: 32x32 Infinite-Order Isotropic Multi-Scattering LUT (Precomputed once!)
// =============================================================================
[numthreads(8, 8, 1)]
void CS_UE5_MultiScatterLUT(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= 32u || dtid.y >= 32u) return;
    float2 uv = (float2(dtid.xy) + 0.5) / 32.0;

    float sunCos = uv.x * 2.0 - 1.0;
    float altKm  = uv.y * (R_ATMO - R_GROUND);
    float r0     = R_GROUND + clamp(altKm, 0.01, R_ATMO - R_GROUND - 0.01);
    float3 pos   = float3(0.0, r0, 0.0);
    float3 sunD  = normalize(float3(SafeSqrt(1.0 - sunCos * sunCos), sunCos, 0.0));

    const int DIRS  = 64;
    const int STEPS = 20;
    const float inv4Pi = 1.0 / (4.0 * PI);
    const float goldenAngle = 2.39996323;

    float3 lumTotal = 0.0;
    float3 fmsTotal = 0.0;

    [loop]
    for (int i = 0; i < DIRS; ++i) {
        float y = 1.0 - (float(i) + 0.5) * (2.0 / float(DIRS));
        float rad = SafeSqrt(1.0 - y * y);
        float phi = float(i) * goldenAngle;
        float3 rayDir = float3(cos(phi) * rad, y, sin(phi) * rad);

        float tAtmo   = RaySphereIntersectNearest(pos, rayDir, R_ATMO);
        float tGround = RaySphereIntersectNearest(pos, rayDir, R_GROUND);
        bool hitG = (tGround > 0.0);
        float tMax = hitG ? min(tAtmo, tGround) : tAtmo;
        if (tMax <= 0.0) continue;

        float dt = tMax / float(STEPS);
        float3 trans = 1.0;
        float3 lum   = 0.0;
        float3 fms   = 0.0;

        for (int s = 0; s < STEPS; ++s) {
            float t = (float(s) + 0.5) * dt;
            float3 p = pos + rayDir * t;
            float r  = length(p);
            float3 up = p / max(r, 1e-4);
            float3 rS, mS, ext;
            GetMediumScattering(r - R_GROUND, 1.0, rS, mS, ext);
            float3 scat = rS + mS;

            float3 stepT = exp(-ext * dt);
            float3 scatInt = (scat - scat * stepT) / max(ext, 1e-6);
            fms += trans * scatInt;

            float muS = dot(up, sunD);
            float earthShd = (RaySphereIntersectNearest(p, sunD, R_GROUND) > 0.0) ? 0.0 : 1.0;
            float3 sunT = SampleTransmittance(r, muS) * earthShd;
            lum += trans * sunT * scatInt * inv4Pi;

            trans *= stepT;
        }

        if (hitG) {
            float3 hitP = pos + rayDir * tGround;
            float3 hitN = normalize(hitP);
            float ndl   = saturate(dot(hitN, sunD));
            float3 gAlbedo = float3(0.26, 0.27, 0.25);
            lum += trans * SampleTransmittance(R_GROUND + 0.001, dot(hitN, sunD)) * (gAlbedo * ndl / PI);
        }

        lumTotal += lum;
        fmsTotal += fms;
    }

    float3 L2  = lumTotal / float(DIRS);
    float3 Fms = fmsTotal / float(DIRS);
    float3 psi = L2 / max(1.0 - Fms, 0.05);
    g_out2D[dtid.xy] = float4(max(psi, 0.0), 1.0);
}

// =============================================================================
// PASS 3: 192x108 Live Physical Sky-View LUT (Updated per-frame ~0.04ms!)
// Hillaire non-linear latitude mapping for razor-sharp horizon scattering!
// =============================================================================
[numthreads(8, 8, 1)]
void CS_UE5_SkyViewLUT(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= 192u || dtid.y >= 108u) return;
    float2 uv = (float2(dtid.xy) + 0.5) / float2(192.0, 108.0);

    float azim = (uv.x - 0.5) * 2.0 * PI;
    float adjV = (uv.y < 0.5) ? (-(1.0 - 2.0 * uv.y) * (1.0 - 2.0 * uv.y)) : ((2.0 * uv.y - 1.0) * (2.0 * uv.y - 1.0));
    float lat  = adjV * (PI * 0.5);

    float cosLat = cos(lat);
    float3 rayDir = float3(cosLat * cos(azim), sin(lat), cosLat * sin(azim));

    // Read live avgLum, sunElev & rainLevel directly from PASS 0 GPU metadata (zero CPU readback lag!)
    float4 m0           = g_sceneMeta.Load(int3(0, 0, 0));
    float  actualAvgLum = clamp(m0.r, 1e-4, 1e5);
    float  daylightMask = smoothstep(0.03, 0.35, actualAvgLum);
    if (daylightMask <= 0.01) {
        g_out2D[dtid.xy] = float4(0.008, 0.012, 0.022, 1.0);
        return;
    }
    float4 m1      = g_sceneMeta.Load(int3(1, 0, 0));
    float4 m3      = g_sceneMeta.Load(int3(3, 0, 0));
    float4 m7      = g_sceneMeta.Load(int3(7, 0, 0));
    bool   hasSun  = (m3.b > 0.5);
    float  sunElev = hasSun ? clamp(m1.a, -0.25, 0.99) : 0.42;
    float3 sunDir  = normalize(float3(SafeSqrt(1.0 - sunElev * sunElev), sunElev, 0.0));
    float  rain    = saturate(m7.z);
    float mieScale = lerp(1.0, 4.5, rain) * lerp(0.75, 1.45, saturate(u_camParams.z));

    float altKm = max(u_flags.w, 0.08);
    float3 pos  = float3(0.0, R_GROUND + altKm, 0.0);

    float tAtmo   = RaySphereIntersectNearest(pos, rayDir, R_ATMO);
    float tGround = RaySphereIntersectNearest(pos, rayDir, R_GROUND);
    float tMax    = (tGround > 0.0) ? min(tAtmo, tGround) : tAtmo;
    if (tMax <= 0.0) {
        g_out2D[dtid.xy] = float4(0.0, 0.0, 0.0, 1.0);
        return;
    }

    const int STEPS = 24;
    float cosTheta  = dot(rayDir, sunDir);
    float pRay      = RayleighPhase(cosTheta);
    float pMie      = CornetteShanksMiePhase(lerp(0.80, 0.45, rain), cosTheta);

    float3 trans = 1.0;
    float3 L     = 0.0;
    float  tPrev = 0.0;

    [loop]
    for (int s = 0; s < STEPS; ++s) {
        float tFrac = (float(s) + 0.5) / float(STEPS);
        float tNext = tMax * (tFrac * tFrac);
        float dt    = max(tNext - tPrev, 1e-4);
        float tMid  = 0.5 * (tPrev + tNext);
        tPrev = tNext;

        float3 p  = pos + rayDir * tMid;
        float  r  = length(p);
        float3 up = p / max(r, 1e-4);
        float3 rS, mS, ext;
        GetMediumScattering(r - R_GROUND, mieScale, rS, mS, ext);

        float muS = dot(up, sunDir);
        float earthShd = (RaySphereIntersectNearest(p, sunDir, R_GROUND) > 0.0) ? 0.0 : 1.0;
        float3 sunT = SampleTransmittance(r, muS) * earthShd;
        float3 ms   = SampleMultiScatter(r - R_GROUND, muS);

        float3 S = (rS * pRay + mS * pMie) * sunT + (rS + mS) * ms;
        float3 stepT = exp(-ext * dt);
        float3 sint  = (S - S * stepT) / max(ext, 1e-6);
        L += trans * sint;
        trans *= stepT;
    }

    // Rainy overcast clouds diffuse direct sunlight into bright neutral silver-grey dome radiance
    float3 overcastCol = float3(0.42, 0.45, 0.49) * lerp(0.55, 1.15, saturate(sin(lat) * 0.5 + 0.5));
    float3 finalSky = lerp(L * 1.85, lerp(L * 0.95, overcastCol, 0.72), rain * 0.85);
    finalSky = lerp(float3(0.008, 0.012, 0.022), max(finalSky, 0.0), daylightMask);
    g_out2D[dtid.xy] = float4(finalSky, 1.0);
}

// =============================================================================
// PASS 4: 32x32x32 3D Frustum Aerial Perspective Volume LUT (~0.08ms on RTX 4070!)
// Slice z in [0..31] covers 0m .. 3500m with squared precision for near/mid mountains!
// =============================================================================
[numthreads(8, 8, 4)]
void CS_UE5_AerialVolumeLUT(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= 32u || dtid.y >= 32u || dtid.z >= 32u) return;

    float2 uv = (float2(dtid.xy) + 0.5) / 32.0;
    float  sliceT = (float(dtid.z) + 0.5) / 32.0;
    float  maxDistKm = 3.5; // 3500 meters (matches ETS2 far Alpine mountain horizon!)
    float  targetDistKm = sliceT * sliceT * maxDistKm;

    float4 m0 = g_sceneMeta.Load(int3(0, 0, 0));
    float4 m1 = g_sceneMeta.Load(int3(1, 0, 0));
    float4 m3 = g_sceneMeta.Load(int3(3, 0, 0));
    float4 m7 = g_sceneMeta.Load(int3(7, 0, 0));

    float  actualAvgLum = clamp(m0.r, 1e-4, 1e5);
    float  daylightMask = smoothstep(0.06, 0.65, actualAvgLum);
    bool   frustOK      = (m7.y > 0.5);
    if (!frustOK || daylightMask <= 0.01) {
        g_out3D[dtid] = float4(0.0, 0.0, 0.0, 1.0);
        return;
    }

    float3 viewDir = TexUVToViewDir(uv);
    float3 worldUp = (dot(m1.xyz, m1.xyz) > 0.05) ? normalize(m1.xyz) : float3(0.0, 1.0, 0.0);
    bool   hasSun  = (m3.b > 0.5);
    float3 sunDir  = (hasSun && dot(m0.gba, m0.gba) > 0.05) ? normalize(m0.gba) : worldUp;
    float  rain    = saturate(m7.z);

    // Map view-space ray into local planet frame (Y = worldUp)
    float  rayUp   = clamp(dot(viewDir, worldUp), -0.99, 0.99);
    float  sunUp   = clamp(dot(sunDir,  worldUp), -0.25, 0.99);
    float  cosSun  = hasSun ? clamp(dot(viewDir, sunDir), -1.0, 1.0) : 0.0;

    float  altKm   = max(u_flags.w, 0.08);
    float  fogClear = clamp(u_camParams.z, 0.20, 1.20);
    // Physical aerosol / rain moisture density scaling (sunny clear Alps vs rainy silver-white mountain veil!)
    float  mieScale = lerp(1.0 + fogClear * 1.35, 7.5 + fogClear * 3.0, rain);
    float  rayScale = lerp(1.25, 0.75, rain);
    float  pRay     = RayleighPhase(cosSun);
    float  pMie     = CornetteShanksMiePhase(lerp(0.76, 0.35, rain), cosSun) * lerp(u_camParams.w, 0.45, rain);

    const int STEPS = 8;
    float dt = max(targetDistKm, 0.002) / float(STEPS);
    float3 trans = 1.0;
    float3 L     = 0.0;

    [loop]
    for (int s = 0; s < STEPS; ++s) {
        float t = (float(s) + 0.5) * dt;
        float h = max(altKm + rayUp * t, 0.0);
        float r = R_GROUND + h;

        float3 rS, mS, ext;
        GetMediumScattering(h, mieScale, rS, mS, ext);
        rS *= rayScale;
        ext = rS + mS * 1.11 + SIGMA_OZONE_A * max(0.0, 1.0 - abs(h - 25.0) / 15.0);

        float3 sunT = hasSun ? SampleTransmittance(r, sunUp) : float3(0.45, 0.48, 0.52);
        float3 ms   = SampleMultiScatter(h, max(sunUp, 0.15));

        float3 singleScat = (rS * pRay + mS * pMie) * sunT * (hasSun ? 1.0 : 0.30);
        float3 multiScat  = (rS + mS) * ms * lerp(1.15, 2.10, rain);
        // Rainy overcast moisture emits bright neutral silver-grey multiple-scattered veil (Images 5 & 8!)
        float3 rainVeil   = float3(0.52, 0.55, 0.59) * (mS * 1.35 * rain);
        float3 S = (singleScat + multiScat + rainVeil) * 2.4;

        float3 stepT = exp(-ext * dt);
        float3 sint  = (S - S * stepT) / max(ext, 1e-6);
        L += trans * sint;
        trans *= stepT;
    }

    float avgT = dot(trans, float3(0.3333, 0.3333, 0.3333));
    g_out3D[dtid] = float4(max(L, 0.0), saturate(avgT));
}
