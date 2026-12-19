// OpenETS2Lighting - GPU PBR Image-Based Lighting (IBL) Precomputation
// Procedural Physical Sky -> Equirect2Cube -> Diffuse Irradiance -> Prefiltered Specular -> BRDF LUT

cbuffer IBLPrecomputeCB : register(b0) {
    float4 g_sunDirTurb;   // xyz = normalized sun dir, w = turbidity
    float4 g_params;       // x = cubeFaceIndex, y = roughness, z = intensity, w = unused
};

Texture2D g_srcEquirect : register(t0);
TextureCube g_srcEnvCube : register(t0);
SamplerState g_linearClamp : register(s0);
SamplerState g_linearWrap  : register(s1);

static const float PI = 3.14159265359;

struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut VS_Fullscreen(uint vid : SV_VertexID) {
    VSOut o;
    float2 uv = float2((vid << 1) & 2, vid & 2);
    o.uv = uv;
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}

float3 CubeFaceDir(int face, float2 uv) {
    float2 p = uv * 2.0 - 1.0;
    p.y = -p.y;
    float3 d;
    if (face == 0)      d = float3( 1.0,  p.y, -p.x); // +X
    else if (face == 1) d = float3(-1.0,  p.y,  p.x); // -X
    else if (face == 2) d = float3( p.x,  1.0, -p.y); // +Y
    else if (face == 3) d = float3( p.x, -1.0,  p.y); // -Y
    else if (face == 4) d = float3( p.x,  p.y,  1.0); // +Z
    else                d = float3(-p.x,  p.y, -1.0); // -Z
    return normalize(d);
}

// Physical Rayleigh + Mie Sky Approximation (HDR)
float4 PS_ProceduralSky(VSOut i) : SV_Target {
    float phi = (i.uv.x - 0.5) * 2.0 * PI;
    float theta = (0.5 - i.uv.y) * PI;
    float3 dir = normalize(float3(cos(theta) * sin(phi), sin(theta), cos(theta) * cos(phi)));

    float3 sunDir = normalize(g_sunDirTurb.xyz);
    float turbidity = max(1.2, g_sunDirTurb.w);
    float sunHeight = sunDir.y;

    float up = saturate(dir.y);
    float cosTheta = dot(dir, sunDir);

    // Day / Golden-hour / Night atmospheric palette
    float dayFactor = saturate(sunHeight * 3.0 + 0.25);
    float sunsetFactor = saturate(1.0 - abs(sunHeight - 0.08) * 4.5);

    float3 zenithDay = lerp(float3(0.11, 0.29, 0.72), float3(0.28, 0.34, 0.44), saturate((turbidity - 2.0) / 7.0));
    float3 horizonDay = lerp(float3(0.58, 0.72, 0.88), float3(0.62, 0.64, 0.68), saturate((turbidity - 2.0) / 6.0));
    float3 horizonSunset = float3(1.45, 0.55, 0.22);
    float3 zenithNight = float3(0.012, 0.022, 0.055);
    float3 horizonNight = float3(0.035, 0.050, 0.085);

    float3 zenith = lerp(zenithNight, zenithDay, dayFactor);
    float3 horizon = lerp(horizonNight, lerp(horizonDay, horizonSunset, sunsetFactor * 0.75), dayFactor);

    // Rayleigh vertical gradient
    float horizonBlend = pow(1.0 - up, 3.2);
    float3 sky = lerp(zenith, horizon, horizonBlend);

    // Mie forward scattering halo around sun
    float g = 0.78;
    float miePhase = (1.0 - g * g) / (4.0 * PI * pow(max(1.0 + g * g - 2.0 * g * cosTheta, 0.02), 1.5));
    float3 sunColor = lerp(float3(1.0, 0.42, 0.16), float3(1.0, 0.96, 0.88), saturate(sunHeight * 3.5));
    float sunVis = saturate(sunHeight * 5.0 + 0.15);
    sky += sunColor * miePhase * 0.18 * turbidity * sunVis * smoothstep(-0.1, 0.15, dir.y);

    // Solar disk
    float sunDisk = smoothstep(0.9992, 0.9997, cosTheta) * sunVis;
    sky += sunColor * sunDisk * 18.0;

    // Ground bounce hemisphere (warm asphalt/earth)
    if (dir.y < 0.0) {
        float3 groundCol = lerp(float3(0.015, 0.018, 0.024), float3(0.14, 0.13, 0.12), dayFactor);
        sky = lerp(horizon * 0.55, groundCol, saturate(-dir.y * 4.0));
    }

    return float4(max(sky, 0.0), 1.0);
}

float4 PS_EquirectToCube(VSOut i) : SV_Target {
    float3 d = CubeFaceDir((int)g_params.x, i.uv);
    float u = atan2(d.x, d.z) / (2.0 * PI) + 0.5;
    float v = 0.5 - asin(clamp(d.y, -1.0, 1.0)) / PI;
    float3 col = g_srcEquirect.SampleLevel(g_linearWrap, float2(u, v), 0).rgb;
    return float4(min(col, 64.0), 1.0);
}

float4 PS_Irradiance(VSOut i) : SV_Target {
    float3 N = CubeFaceDir((int)g_params.x, i.uv);
    float3 up = abs(N.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(0.0, 0.0, 1.0);
    float3 right = normalize(cross(up, N));
    up = cross(N, right);

    float3 irradiance = 0.0;
    float samples = 0.0;
    const float deltaPhi = 0.25;
    const float deltaTheta = 0.16;

    for (float phi = 0.0; phi < 2.0 * PI; phi += deltaPhi) {
        for (float theta = 0.05; theta < 0.5 * PI; theta += deltaTheta) {
            float3 tangentSample = float3(sin(theta) * cos(phi), sin(theta) * sin(phi), cos(theta));
            float3 sampleVec = tangentSample.x * right + tangentSample.y * up + tangentSample.z * N;
            irradiance += g_srcEnvCube.SampleLevel(g_linearClamp, sampleVec, 0).rgb * cos(theta) * sin(theta);
            samples += 1.0;
        }
    }
    irradiance = PI * irradiance / max(samples, 1.0);
    return float4(irradiance, 1.0);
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
    float a = roughness * roughness;
    float phi = 2.0 * PI * Xi.x;
    float cosTheta = sqrt((1.0 - Xi.y) / (1.0 + (a * a - 1.0) * Xi.y));
    float sinTheta = sqrt(saturate(1.0 - cosTheta * cosTheta));
    float3 H = float3(cos(phi) * sinTheta, sin(phi) * sinTheta, cosTheta);
    float3 up = abs(N.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    float3 tangent = normalize(cross(up, N));
    float3 bitangent = cross(N, tangent);
    return normalize(tangent * H.x + bitangent * H.y + N * H.z);
}

float4 PS_PrefilterSpecular(VSOut i) : SV_Target {
    float3 N = CubeFaceDir((int)g_params.x, i.uv);
    float3 R = N;
    float3 V = R;
    float roughness = clamp(g_params.y, 0.02, 1.0);

    const uint SAMPLE_COUNT = 64u;
    float totalWeight = 0.0;
    float3 prefiltered = 0.0;

    for (uint s = 0u; s < SAMPLE_COUNT; ++s) {
        float2 Xi = Hammersley(s, SAMPLE_COUNT);
        float3 H = ImportanceSampleGGX(Xi, N, roughness);
        float3 L = normalize(2.0 * dot(V, H) * H - V);
        float NdotL = max(dot(N, L), 0.0);
        if (NdotL > 0.0) {
            prefiltered += g_srcEnvCube.SampleLevel(g_linearClamp, L, 0).rgb * NdotL;
            totalWeight += NdotL;
        }
    }
    prefiltered /= max(totalWeight, 1e-4);
    return float4(prefiltered, 1.0);
}

float GeometrySchlickGGX(float NdotV, float roughness) {
    float a = roughness;
    float k = (a * a) * 0.5;
    return NdotV / (NdotV * (1.0 - k) + k);
}

float GeometrySmith(float NdotV, float NdotL, float roughness) {
    return GeometrySchlickGGX(NdotV, roughness) * GeometrySchlickGGX(NdotL, roughness);
}

float4 PS_BRDF_LUT(VSOut i) : SV_Target {
    float NdotV = max(i.uv.x, 1e-3);
    float roughness = max(i.uv.y, 1e-3);
    float3 V = float3(sqrt(1.0 - NdotV * NdotV), 0.0, NdotV);
    float3 N = float3(0.0, 0.0, 1.0);

    float A = 0.0;
    float B = 0.0;
    const uint SAMPLE_COUNT = 64u;

    for (uint s = 0u; s < SAMPLE_COUNT; ++s) {
        float2 Xi = Hammersley(s, SAMPLE_COUNT);
        float3 H = ImportanceSampleGGX(Xi, N, roughness);
        float3 L = normalize(2.0 * dot(V, H) * H - V);
        float NdotL = max(L.z, 0.0);
        float NdotH = max(H.z, 0.0);
        float VdotH = max(dot(V, H), 0.0);
        if (NdotL > 0.0) {
            float G = GeometrySmith(NdotV, NdotL, roughness);
            float G_Vis = (G * VdotH) / max(NdotH * NdotV, 1e-5);
            float Fc = pow(1.0 - VdotH, 5.0);
            A += (1.0 - Fc) * G_Vis;
            B += Fc * G_Vis;
        }
    }
    A /= float(SAMPLE_COUNT);
    B /= float(SAMPLE_COUNT);
    return float4(A, B, 0.0, 1.0);
}
