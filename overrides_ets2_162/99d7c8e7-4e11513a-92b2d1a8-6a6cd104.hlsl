// OpenETS2Lighting Stage-3 Native Engine Override for ETS2 1.62
// Target: Fullscreen Distance Fog (99d7c8e7-4e11513a-92b2d1a8-6a6cd104)
// Replaces ETS2's milky flat cyan-grey cardboard haze with Physical Rayleigh + Mie Atmospheric Scattering!
// Controlled live via Home menu (s3FogClear & s3SunScatter in register(b13)).

cbuffer CB0 : register(b0) {
    float4 cb0[10];
};

cbuffer OLStage2 : register(b13) {
    float4 ol_p0;
    float4 ol_p1;
    float4 ol_p2;
    float4 ol_p3;
    float4 ol_p4; // x=fogClear, y=sunScatter, z=stage3Active
    float4 ol_p5;
    float4 ol_p6;
    float4 ol_p7;
    float4 ol_p8;
    float4 ol_p9;
    float4 ol_p10;
    float4 ol_p11;
    float4 ol_p12; // V27.3: x=dlssJitterPxX, y=dlssJitterPxY, z=dlssJitterActive(0/1)
};

Texture2D<float4> g_normDepth  : register(t12);
Texture2D<uint4>  g_packedMeta : register(t15);

struct PSIn {
    float4 svPos : SV_Position;
    float4 uv0   : TEXCOORD0;
};

float4 main(PSIn i) : SV_Target {
    bool  hasOL       = (ol_p4.x > 0.01);
    float pFogClear   = hasOL ? ol_p4.x : 0.58;
    float pSunScatter = hasOL ? ol_p4.y : 0.65;
    float pSplitPos   = hasOL ? ol_p4.w : 0.0;

    // Live Split-Screen Left Side = 100% Exact Vanilla ETS2 Fog (skip <=1024x1024 mirrors!)
    float normX = i.uv0.x / max(cb0[1].z, 1e-5);
    bool isVanillaSplit = (pSplitPos > 0.01 && (cb0[1].x > 1024.0 || cb0[1].y > 1024.0) && normX < pSplitPos);

    // Exact Prism3D checkerboard/depth reconstruction matching ps_99d7c8e7.asm + V27.3 DLAA unjitter compensation
    float2 gbufScale = (1.0 / cb0[1].zw) * cb0[1].xy;
    bool   isMirror  = (cb0[1].x <= 1024.0 && cb0[1].y <= 1024.0);
    float2 jitUVOff  = (!isMirror && ol_p12.z > 0.5) ? (ol_p12.xy / max(gbufScale, float2(1.0, 1.0))) : float2(0.0, 0.0);
    float2 pxF = gbufScale * i.uv0.xy;
    uint2  pxU = (uint2)pxF;
    int2   pxI = (int2)pxF;

    uint checker = (pxU.x + pxU.y + (uint)cb0[9].x) & 1u;
    float2 altUV = i.uv0.xy + float2((checker != 0u) ? 0.0 : cb0[9].y, 0.0);
    int2   altPx = (int2)(gbufScale * altUV);

    float altZ   = g_normDepth.Load(int3(altPx, 0)).w;
    float3 altPos = float3((altUV - jitUVOff) * cb0[0].zw * cb0[3].zw + cb0[3].xy, 1.0) * altZ;

    float curZ   = g_normDepth.Load(int3(pxI, 0)).w;
    float3 curPos = float3((i.uv0.xy - jitUVOff) * cb0[0].zw * cb0[3].zw + cb0[3].xy, 1.0) * curZ;

    uint4 packed = g_packedMeta.Load(int3(pxI, 0));
    uint flags   = ((packed.z & 0x03u) << 3) + ((packed.w >> 13) & 0x07u);
    float3 viewPos = ((flags & 16u) != 0u) ? altPos : curPos;

    // Exact Prism3D exponential height + distance fog extinction
    float heightDot = dot(viewPos, cb0[8].xyz) + cb0[8].w;
    float heightFactor = min(exp2(-heightDot * cb0[7].w), 1.0);

    float dist = length(viewPos);
    float3 viewDir = viewPos / max(dist, 1e-5);

    // V25.2 True Heavy-Fog Fidelity:
    // Clear/sunny mild haze stays crisp (~0.65x), while genuine heavy fog weather (cb0[4].x >= 0.00035..0.00120)
    // smoothly restores 1.00x authentic thick mist AND pure neutral fog color (zero cold-blue/bright-boost fog washout!).
    float heavyFog = smoothstep(0.00035, 0.00120, cb0[4].x);
    float clearMul = clamp(pFogClear, 0.35, 1.25);
    float fogMul   = isVanillaSplit ? 1.0 : lerp(clearMul, 1.0, heavyFog);
    float opticalDepth = max(dist - cb0[4].w, 0.0) * cb0[4].x * heightFactor * fogMul;
    float transmittance = min(exp2(-opticalDepth), 1.0);

    float sunCos = saturate(dot(viewDir, cb0[7].xyz));
    float mieBroad = sunCos * sunCos;
    float3 vanillaFogCol = lerp(cb0[5].xyz, cb0[6].xyz, mieBroad);
    if (isVanillaSplit) {
        return float4(vanillaFogCol, transmittance);
    }
    float mieCore  = mieBroad * mieBroad * mieBroad;

    float3 rayleighFog = cb0[5].xyz * float3(0.96, 1.00, 1.05);
    float3 mieSunFog   = cb0[6].xyz * lerp(float3(1.01, 1.01, 1.00), float3(1.08, 1.03, 0.96), saturate(pSunScatter));
    float3 clearFogCol = lerp(rayleighFog, mieSunFog, saturate(mieBroad * 0.58 + mieCore * 0.65 * pSunScatter));
    float3 fogColor    = lerp(clearFogCol, vanillaFogCol, heavyFog);

    return float4(max(fogColor, 0.0), transmittance);
}
