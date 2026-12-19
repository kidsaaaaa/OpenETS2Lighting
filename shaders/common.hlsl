// OpenETS2Lighting - Shared HLSL Utilities & Frame Constant Buffer

cbuffer FrameConstants : register(b0) {
    float4 g_resolution;      // xy = w, h; zw = 1/w, 1/h
    float4 g_cameraParams;    // x = near, y = far, z = tanHalfFovY, w = aspect
    float4 g_flags0;          // x = reversedZ, y = hasDepth, z = inputIsSRGB, w = frameIndex
    float4 g_flags1;          // x = deltaTime, y = splitCompare, z = splitPos, w = debugView
    float4 g_sunDir;          // xyz = sun direction, w = sunLightBoost
    float4 g_iblParams;       // x = enableIBL, y = diffuseStr, z = specStr, w = shadowLift
    float4 g_fogWetParams;    // x = wetnessBoost, y = aerialFogStr, z = fogStart, w = fogDensity
    float4 g_aoParams0;       // x = enableGTAO, y = extRadius, z = extIntensity, w = cabinDist
    float4 g_aoParams1;       // x = cabinRadius, y = cabinIntensity, z = temporalBlend, w = samples
    float4 g_hdrParams0;      // x = enableHDR, y = enableAutoExp, z = expBias, w = adaptSpeed
    float4 g_hdrParams1;      // x = autoExpMin, y = autoExpMax, z = enableBloom, w = bloomIntensity
    float4 g_bloomParams;     // x = threshold, y = knee, z = radius, w = mipTexelScale
    float4 g_gradeParams;     // x = tonemapMode, y = contrast, z = saturation, w = temperature
    float4 g_aaParams;        // x = tint, y = enableTAA, z = taaFeedback, w = taaVarClamp
    float4 g_sharpenParams;   // x = enableFXAA, y = fxaaQuality, z = enableCAS, w = casSharpness
    float4 g_passParams;      // x = passW, y = passH, z = 1/passW, w = 1/passH
};

SamplerState g_linearClamp : register(s0);
SamplerState g_pointClamp  : register(s1);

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

static const float PI = 3.14159265359;

float3 SRGBToLinear(float3 c) {
    c = max(c, 0.0);
    float3 lo = c / 12.92;
    float3 hi = pow((c + 0.055) / 1.055, 2.4);
    return lerp(lo, hi, step(0.04045, c));
}

float3 LinearToSRGB(float3 c) {
    c = saturate(c);
    float3 lo = c * 12.92;
    float3 hi = 1.055 * pow(max(c, 1e-6), 1.0 / 2.4) - 0.055;
    return lerp(lo, hi, step(0.0031308, c));
}

float Luminance(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

float LinearizeDepth(float rawDepth) {
    float n = g_cameraParams.x;
    float f = g_cameraParams.y;
    if (g_flags0.x > 0.5) {
        // Reversed-Z (near = 1.0, far = 0.0)
        float d = max(rawDepth, 1e-6);
        return (n * f) / (n + d * (f - n));
    } else {
        // Standard-Z (near = 0.0, far = 1.0)
        float d = clamp(rawDepth, 0.0, 0.999999);
        return (n * f) / (f - d * (f - n));
    }
}

float3 ReconstructViewPos(float2 uv, float linearZ) {
    float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    float tanHalfY = g_cameraParams.z;
    float aspect = g_cameraParams.w;
    return float3(ndc.x * aspect * tanHalfY * linearZ,
                  ndc.y * tanHalfY * linearZ,
                  linearZ);
}

float InterleavedGradientNoise(float2 pixelPos, float frameIdx) {
    float2 p = pixelPos + float2(frameIdx * 5.588238, frameIdx * 3.171573);
    return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}

float3 RGBToYCoCg(float3 c) {
    float y  =  0.25 * c.r + 0.5 * c.g + 0.25 * c.b;
    float co =  0.5  * c.r             - 0.5  * c.b;
    float cg = -0.25 * c.r + 0.5 * c.g - 0.25 * c.b;
    return float3(y, co, cg);
}

float3 YCoCgToRGB(float3 ycc) {
    float tmp = ycc.x - ycc.z;
    return float3(tmp + ycc.y, ycc.x + ycc.z, tmp - ycc.y);
}
