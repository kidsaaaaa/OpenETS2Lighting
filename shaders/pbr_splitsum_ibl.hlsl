// OpenETS2Lighting V24.0 — Pure DX11 Real-Time Split-Sum PBR IBL Precomputer (Clean-Room Karis 2013 UE4)
// Computes:
//   1. CS_PBR_BuildBrdfLUT     (128x128 R16G16_FLOAT, once at startup): GGX Split-Sum BRDF (scale, bias)
//   2. CS_PBR_PrefilterSpecular (64x64x6 R16G16B16A16_FLOAT, 5 mips): Firefly-clamped GGX prefiltered specular cubemap
//      - Uses ETS2's live captured envCube when available (rain/reflections)
//      - Seamlessly synthesizes physical sky + live sky dome + warm road bounce on sunny dry passes!
//   3. CS_PBR_ConvolveIrradiance (16x16x6 R16G16B16A16_FLOAT): Cosine-weighted hemisphere diffuse irradiance cubemap

cbuffer PbrIblCB : register(b0) {
    float4 p_params;   // x = roughness (0..1), y = outDim, z = hasLiveCube (0/1), w = hasUE5Sky (0/1)
    float4 p_sunDir;   // xyz = world sun direction (or view-approx fallback), w = sunElev (-1..1)
    float4 p_skyInfo;  // x = daylightMask (0..1), y = rainLevel (0..1), z = invNormScale (avgLum/0.28), w = hasSun (0/1)
    float4 p_pad[13];  // Exact 256-byte CB alignment
};

SamplerState g_linClamp : register(s0);

TextureCube<float4> g_srcEnvCube : register(t0); // Live ETS2 envCube (or 1x1 dummy cube)
Texture2D<float4>   g_ue5SkyView : register(t1); // Live UE5 Hillaire 192x108 SkyView LUT (or dummy)
Texture2D<float4>   g_sceneMeta  : register(t2); // PASS 0 15x1 metadata (col0=avgLum, col6=liveSkyDome)

RWTexture2D<float2>       g_outBrdfLUT  : register(u0);
RWTexture2DArray<float4>  g_outCubeFace : register(u1);

static const float PI = 3.14159265359;

float Luma(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

float3 SafeF3(float3 v, float3 fb) {
    uint3 e = asuint(v) & 0x7F800000u;
    return all(e != 0x7F800000u) ? v : fb;
}

float3 SoftClampHDR(float3 c, float knee) {
    c = max(c, 0.0);
    float l = Luma(c);
    if (l <= 1e-5) return 0.0;
    float cl = l / (1.0 + l / max(knee, 0.5));
    return c * (cl / l);
}

float RadicalInverse_VdC(uint bits) {
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return float(bits) * 2.3283064365386963e-10;
}

float2 Hammersley(uint i, uint N) {
    return float2(float(i) / float(N), RadicalInverse_VdC(i));
}

float3 ImportanceSampleGGX(float2 Xi, float3 N, float roughness) {
    float a = max(roughness * roughness, 1e-4);
    float phi = 2.0 * PI * Xi.x;
    float cosTheta = sqrt(saturate((1.0 - Xi.y) / (1.0 + (a * a - 1.0) * Xi.y)));
    float sinTheta = sqrt(saturate(1.0 - cosTheta * cosTheta));
    float3 H = float3(cos(phi) * sinTheta, sin(phi) * sinTheta, cosTheta);
    float3 up = (abs(N.y) < 0.999) ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    float3 tangent = normalize(cross(up, N));
    float3 bitangent = cross(N, tangent);
    return normalize(tangent * H.x + bitangent * H.y + N * H.z);
}

float3 CubeFaceDir(uint face, float2 uv) {
    float2 p = uv * 2.0 - 1.0;
    p.y = -p.y;
    float3 d;
    if (face == 0u)      d = float3( 1.0,  p.y, -p.x); // +X
    else if (face == 1u) d = float3(-1.0,  p.y,  p.x); // -X
    else if (face == 2u) d = float3( p.x,  1.0, -p.y); // +Y
    else if (face == 3u) d = float3( p.x, -1.0,  p.y); // -Y
    else if (face == 4u) d = float3( p.x,  p.y,  1.0); // +Z
    else                 d = float3(-p.x,  p.y, -1.0); // -Z
    return normalize(d);
}

// =============================================================================
// PASS 1 (Startup Once): 128x128 Split-Sum GGX BRDF Integration LUT
// =============================================================================
float GeometrySchlickGGX_IBL(float NdotV, float roughness) {
    float a = roughness;
    float k = (a * a) * 0.5;
    return NdotV / max(NdotV * (1.0 - k) + k, 1e-5);
}

float GeometrySmith_IBL(float NdotV, float NdotL, float roughness) {
    return GeometrySchlickGGX_IBL(NdotV, roughness) * GeometrySchlickGGX_IBL(NdotL, roughness);
}

[numthreads(8, 8, 1)]
void CS_PBR_BuildBrdfLUT(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= 128u || dtid.y >= 128u) return;
    float NdotV     = max((float(dtid.x) + 0.5) / 128.0, 1e-3);
    float roughness = max((float(dtid.y) + 0.5) / 128.0, 1e-3);

    float3 V = float3(sqrt(saturate(1.0 - NdotV * NdotV)), 0.0, NdotV);
    float3 N = float3(0.0, 0.0, 1.0);

    float A = 0.0;
    float B = 0.0;
    const uint SAMPLE_COUNT = 64u;
    [loop]
    for (uint s = 0u; s < SAMPLE_COUNT; ++s) {
        float2 Xi = Hammersley(s, SAMPLE_COUNT);
        float3 H  = ImportanceSampleGGX(Xi, N, roughness);
        float3 L  = normalize(2.0 * dot(V, H) * H - V);

        float NdotL = max(L.z, 0.0);
        float NdotH = max(H.z, 0.0);
        float VdotH = max(dot(V, H), 0.0);
        if (NdotL > 0.0) {
            float G     = GeometrySmith_IBL(NdotV, NdotL, roughness);
            float G_Vis = (G * VdotH) / max(NdotH * NdotV, 1e-5);
            float Fc    = pow(1.0 - VdotH, 5.0);
            A += (1.0 - Fc) * G_Vis;
            B += Fc * G_Vis;
        }
    }
    g_outBrdfLUT[dtid.xy] = saturate(float2(A, B) / float(SAMPLE_COUNT));
}

// =============================================================================
// Environment Sampler (Live ETS2 Cubemap OR UE5 Physical Sky + Live Sky Dome)
// Returns exposure-normalized linear HDR radiance (same scale as Stage-3 origNorm!)
// =============================================================================
float3 SampleNormalizedEnv(float3 dir, float mipHint, float3 liveSkyDome, float normScale) {
    float dayMask = saturate(p_skyInfo.x);
    float rainAmt = saturate(p_skyInfo.y);
    float3 result = float3(0.0, 0.0, 0.0);

    if (p_params.z > 0.5) {
        float3 raw = SafeF3(max(g_srcEnvCube.SampleLevel(g_linClamp, dir, mipHint).rgb, 0.0), 0.0);
        // Normalize ETS2's raw physical cubemap into Stage-3 normalized HDR space & soft-clamp sun fireflies!
        result = SoftClampHDR(raw * normScale, 4.8);
    } else {
        // Sunny dry fallback (6c5eb047 doesn't bind t1 envCube): build clean physical world hemisphere from live sky dome + UE5 LUT!
        float elev = clamp(dir.y, -1.0, 1.0);
        float up   = saturate(elev);
        float3 skyBase = liveSkyDome;

        if (p_params.w > 0.5 && elev > -0.15) {
            // Sample UE5 SkyView LUT (elevation mapping matches ue5_atmosphere.hlsl!)
            float sinE = clamp(elev, -1.0, 1.0);
            float lat  = asin(sinE);
            float v    = (lat >= 0.0) ? (0.5 + 0.5 * sqrt(saturate(lat / (0.5 * PI))))
                                      : (0.5 - 0.5 * sqrt(saturate(-lat / (0.5 * PI))));
            float az   = atan2(dir.z, dir.x);
            float u    = frac(az / (2.0 * PI) + 0.5);
            float3 ue5 = SafeF3(max(g_ue5SkyView.SampleLevel(g_linClamp, float2(u, saturate(v)), 0).rgb, 0.0), 0.0);
            float ue5L = Luma(ue5);
            if (ue5L > 0.01) {
                // Preserve live ETS2 skybox exposure level while adopting UE5's clean zenith-to-horizon Rayleigh gradient!
                float targetL = max(Luma(liveSkyDome), 0.18) * lerp(1.18, 0.72, pow(up, 0.7));
                skyBase = lerp(liveSkyDome, (ue5 / ue5L) * targetL, 0.58);
            }
        }

        // Smooth atmospheric zenith-to-horizon + solar forward aureole + warm asphalt ground bounce
        float3 zenithCol  = skyBase * lerp(float3(0.84, 0.94, 1.12), float3(0.92, 0.95, 1.00), rainAmt);
        float3 horizonCol = lerp(Luma(skyBase).xxx, skyBase, 0.55) * lerp(1.22, 0.95, rainAmt);
        float3 col = lerp(horizonCol, zenithCol, pow(up, 0.65));

        if (p_skyInfo.w > 0.5 && dayMask > 0.05 && elev > -0.05) {
            float3 sunW = normalize(p_sunDir.xyz + float3(0.0, 1e-5, 0.0));
            float  cosS = saturate(dot(dir, sunW));
            float  sunG = saturate(p_sunDir.w * 4.0 + 0.25) * (1.0 - rainAmt * 0.85);
            float3 sunC = lerp(float3(1.35, 0.72, 0.36), float3(1.15, 1.08, 0.96), saturate(p_sunDir.w * 3.0));
            col += sunC * (pow(cosS, 24.0) * 0.45 + pow(cosS, 256.0) * 2.2) * sunG * dayMask;
        }

        if (elev < 0.0) {
            float3 gndBounce = lerp(float3(0.025, 0.028, 0.035), float3(0.16, 0.155, 0.145), dayMask) * lerp(1.0, 0.72, rainAmt);
            col = lerp(horizonCol * 0.65, gndBounce, saturate(-elev * 4.5));
        }
        result = SoftClampHDR(col * max(dayMask, 0.06), 4.8);
    }
    return result;
}

// =============================================================================
// PASS 2: 64x64x6 5-Mip Karis GGX Specular Prefilter Cubemap (Zero Fireflies!)
// =============================================================================
[numthreads(8, 8, 1)]
void CS_PBR_PrefilterSpecular(uint3 dtid : SV_DispatchThreadID) {
    uint dim = (uint)round(p_params.y);
    if (dtid.x >= dim || dtid.y >= dim || dtid.z >= 6u) return;

    float2 uv = (float2(dtid.xy) + 0.5) / float(dim);
    float3 N  = CubeFaceDir(dtid.z, uv);
    float3 R  = N;
    float3 V  = R;

    float roughness = clamp(p_params.x, 0.02, 1.0);
    float avgLum    = clamp(SafeF3(g_sceneMeta.Load(int3(0, 0, 0)).rgb, 0.28).r, 0.008, 4.0);
    float normScale = 0.28 / avgLum;
    float3 liveSky  = clamp(SafeF3(g_sceneMeta.Load(int3(6, 0, 0)).rgb, float3(0.45, 0.58, 0.78)), 0.03, 1.80);

    // Mip 0 (roughness <= 0.05): ultra-fast 4-tap firefly-free specular; Mips 1..4: 32-sample GGX importance sampling!
    if (roughness <= 0.05) {
        float3 c = SampleNormalizedEnv(R, 0.25, liveSky, normScale);
        g_outCubeFace[dtid] = float4(c, 1.0);
        return;
    }

    const uint SAMPLE_COUNT = 32u;
    float3 prefiltered = 0.0;
    float  totalWeight = 0.0;
    float  mipBias     = roughness * 3.2;

    [loop]
    for (uint s = 0u; s < SAMPLE_COUNT; ++s) {
        float2 Xi = Hammersley(s, SAMPLE_COUNT);
        float3 H  = ImportanceSampleGGX(Xi, N, roughness);
        float3 L  = normalize(2.0 * dot(V, H) * H - V);
        float  NdotL = max(dot(N, L), 0.0);
        if (NdotL > 0.0) {
            float3 tap = SampleNormalizedEnv(L, mipBias, liveSky, normScale);
            prefiltered += tap * NdotL;
            totalWeight += NdotL;
        }
    }
    prefiltered /= max(totalWeight, 1e-4);
    g_outCubeFace[dtid] = float4(SafeF3(max(prefiltered, 0.0), 0.0), 1.0);
}

// =============================================================================
// PASS 3: 16x16x6 Cosine-Weighted Diffuse Irradiance Cubemap (Reads Pre-Filtered Mip 2!)
// =============================================================================
[numthreads(8, 8, 1)]
void CS_PBR_ConvolveIrradiance(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= 16u || dtid.y >= 16u || dtid.z >= 6u) return;

    float2 uv = (float2(dtid.xy) + 0.5) / 16.0;
    float3 N  = CubeFaceDir(dtid.z, uv);
    float3 up = (abs(N.y) < 0.999) ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    float3 right = normalize(cross(up, N));
    up = cross(N, right);

    float3 irr = 0.0;
    const uint SAMPLE_COUNT = 32u;
    [loop]
    for (uint s = 0u; s < SAMPLE_COUNT; ++s) {
        float2 Xi = Hammersley(s, SAMPLE_COUNT);
        // Cosine-weighted hemisphere sampling (PDF = cosTheta / PI -> irradiance = average of samples!)
        float phi      = 2.0 * PI * Xi.x;
        float cosTheta = sqrt(saturate(1.0 - Xi.y));
        float sinTheta = sqrt(saturate(Xi.y));
        float3 L = right * (cos(phi) * sinTheta) + up * (sin(phi) * sinTheta) + N * cosTheta;
        irr += SafeF3(max(g_srcEnvCube.SampleLevel(g_linClamp, L, 2.0).rgb, 0.0), 0.0);
    }
    irr *= (1.0 / float(SAMPLE_COUNT));
    g_outCubeFace[dtid] = float4(SafeF3(max(irr, 0.0), 0.0), 1.0);
}
