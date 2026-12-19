// OpenETS2Lighting - Depth Linearization, Edge-Preserving Normal Reconstruction,
// and Dual-Zone (Cabin Near-Field + Exterior Far-Field) Horizon-Based GTAO + Temporal Denoiser
#include "common.hlsl"

Texture2D g_tex0 : register(t0);
Texture2D g_tex1 : register(t1);
Texture2D g_tex2 : register(t2);

// PASS 1: Linearize Depth + Reconstruct View-Space Normals (minimal depth-edge derivative)
float4 PS_DepthNormals(VSOut i) : SV_Target {
    if (g_flags0.y < 0.5) {
        return float4(0.0, 0.0, -1.0, g_cameraParams.y);
    }

    float2 texel = g_resolution.zw;
    float rawC = g_tex1.SampleLevel(g_pointClamp, i.uv, 0).r;
    // Detect exact clear-plane sky in both Standard-Z (1.0) and Reversed-Z (0.0)
    if (rawC <= 1e-6 || rawC >= 1.0 - 1e-6) {
        return float4(0.0, 0.0, -1.0, g_cameraParams.y);
    }

    float zC = LinearizeDepth(rawC);
    float zL = LinearizeDepth(g_tex1.SampleLevel(g_pointClamp, i.uv - float2(texel.x, 0.0), 0).r);
    float zR = LinearizeDepth(g_tex1.SampleLevel(g_pointClamp, i.uv + float2(texel.x, 0.0), 0).r);
    float zU = LinearizeDepth(g_tex1.SampleLevel(g_pointClamp, i.uv - float2(0.0, texel.y), 0).r);
    float zD = LinearizeDepth(g_tex1.SampleLevel(g_pointClamp, i.uv + float2(0.0, texel.y), 0).r);

    // Use 2-pixel span on smooth interior planes to eliminate 24-bit depth quantization stripes on grazing roads
    float zL2 = LinearizeDepth(g_tex1.SampleLevel(g_pointClamp, i.uv - float2(texel.x * 2.0, 0.0), 0).r);
    float zR2 = LinearizeDepth(g_tex1.SampleLevel(g_pointClamp, i.uv + float2(texel.x * 2.0, 0.0), 0).r);
    float zU2 = LinearizeDepth(g_tex1.SampleLevel(g_pointClamp, i.uv - float2(0.0, texel.y * 2.0), 0).r);
    float zD2 = LinearizeDepth(g_tex1.SampleLevel(g_pointClamp, i.uv + float2(0.0, texel.y * 2.0), 0).r);

    float3 pC = ReconstructViewPos(i.uv, zC);
    float3 pL = ReconstructViewPos(i.uv - float2(texel.x, 0.0), zL);
    float3 pR = ReconstructViewPos(i.uv + float2(texel.x, 0.0), zR);
    float3 pU = ReconstructViewPos(i.uv - float2(0.0, texel.y), zU);
    float3 pD = ReconstructViewPos(i.uv + float2(0.0, texel.y), zD);

    float smoothThresh = zC * 0.05 + 0.05;
    float3 dX = (abs(zR2 - zC) < smoothThresh && abs(zC - zL2) < smoothThresh)
        ? (ReconstructViewPos(i.uv + float2(texel.x * 2.0, 0.0), zR2) - ReconstructViewPos(i.uv - float2(texel.x * 2.0, 0.0), zL2))
        : ((abs(zR - zC) < abs(zC - zL)) ? (pR - pC) : (pC - pL));
    float3 dY = (abs(zD2 - zC) < smoothThresh && abs(zC - zU2) < smoothThresh)
        ? (ReconstructViewPos(i.uv + float2(0.0, texel.y * 2.0), zD2) - ReconstructViewPos(i.uv - float2(0.0, texel.y * 2.0), zU2))
        : ((abs(zD - zC) < abs(zC - zU)) ? (pD - pC) : (pC - pU));

    float3 normalV = normalize(cross(dX, dY));
    // Ensure normal faces the camera ray (-pC), NOT just -Z (horizontal roads have normalV.z == 0!)
    if (dot(normalV, -pC) < 0.0) normalV = -normalV;

    return float4(normalV, zC);
}

// PASS 2a: Dual-Zone Ground-Truth Ambient Occlusion (GTAO)
float4 PS_GTAO(VSOut i) : SV_Target {
    float4 dn = g_tex0.SampleLevel(g_pointClamp, i.uv, 0);
    float linearZ = dn.w;
    float farPlane = g_cameraParams.y;

    // Skybox / infinite depth -> no occlusion
    if (linearZ >= farPlane * 0.96 || linearZ <= 0.01) {
        return float4(1.0, 1.0, 1.0, 1.0);
    }

    float3 viewPos = ReconstructViewPos(i.uv, linearZ);
    float3 viewNormal = normalize(dn.xyz);
    float3 viewDir = normalize(-viewPos);

    // Smoothly blend between Truck Cabin (near-field) and Exterior World (far-field) parameters!
    float cabinThresh = g_aoParams0.w;
    float cabinMask = 1.0 - smoothstep(cabinThresh * 0.72, cabinThresh * 1.25, linearZ);
    float worldRadius = lerp(g_aoParams0.y, g_aoParams1.x, cabinMask);
    float intensity   = lerp(g_aoParams0.z, g_aoParams1.y, cabinMask);

    // Project world radius to screen-space UV radius
    float projScale = 0.5 / (g_cameraParams.z * max(linearZ, 0.1));
    float screenRadius = clamp(worldRadius * projScale, g_resolution.w * 2.0, 0.12);

    int steps = clamp((int)g_aoParams1.w, 2, 10);
    // Use static spatial noise when temporal blend is off (zero ghosting + zero temporal flicker!)
    float jitterFrame = (g_aoParams1.z > 0.05) ? g_flags0.w : 0.0;
    float noise = InterleavedGradientNoise(i.pos.xy, jitterFrame);
    float baseAngle = noise * PI;

    const int SLICES = 3;
    float visibility = 0.0;

    [unroll]
    for (int s = 0; s < SLICES; ++s) {
        float angle = baseAngle + (float(s) / float(SLICES)) * PI;
        float2 dir2D = float2(cos(angle) / g_cameraParams.w, sin(angle));

        float maxCos1 = -1.0;
        float maxCos2 = -1.0;

        for (int k = 1; k <= steps; ++k) {
            float fracStep = (float(k) - 0.5 + frac(noise * 7.31 + float(s) * 0.37) * 0.5) / float(steps);
            float2 offset = dir2D * (screenRadius * fracStep * fracStep);

            // Positive slice direction (+orthoDir -> h2)
            float2 uv1 = i.uv + offset;
            if (all(uv1 >= 0.0) && all(uv1 <= 1.0)) {
                float z1 = g_tex0.SampleLevel(g_pointClamp, uv1, 0).w;
                float3 p1 = ReconstructViewPos(uv1, z1);
                float3 diff = p1 - viewPos;
                // Bias slightly along normal to eliminate depth-quantization self-occlusion on flat roads
                diff -= viewNormal * (0.012 * linearZ);
                float dist2 = dot(diff, diff);
                float falloff = saturate(1.0 - dist2 / max(worldRadius * worldRadius * 1.8, 1e-4));
                if (falloff > 0.0) {
                    float cosH = dot(diff, viewDir) * rsqrt(max(dist2, 1e-6));
                    maxCos2 = max(maxCos2, lerp(-1.0, cosH, falloff));
                }
            }

            // Negative slice direction (-orthoDir -> h1)
            float2 uv2 = i.uv - offset;
            if (all(uv2 >= 0.0) && all(uv2 <= 1.0)) {
                float z2 = g_tex0.SampleLevel(g_pointClamp, uv2, 0).w;
                float3 p2 = ReconstructViewPos(uv2, z2);
                float3 diff = p2 - viewPos;
                diff -= viewNormal * (0.012 * linearZ);
                float dist2 = dot(diff, diff);
                float falloff = saturate(1.0 - dist2 / max(worldRadius * worldRadius * 1.8, 1e-4));
                if (falloff > 0.0) {
                    float cosH = dot(diff, viewDir) * rsqrt(max(dist2, 1e-6));
                    maxCos1 = max(maxCos1, lerp(-1.0, cosH, falloff));
                }
            }
        }

        // Project normal onto slice plane spanned by (viewDir, orthoDir)
        float3 sliceDir = normalize(float3(cos(angle), -sin(angle), 0.0));
        float3 orthoDir = normalize(sliceDir - dot(sliceDir, viewDir) * viewDir);
        float3 axis = normalize(cross(orthoDir, viewDir));
        float3 projNormal = viewNormal - axis * dot(viewNormal, axis);
        float projLen = length(projNormal);
        float cosN = clamp(dot(projNormal, viewDir) / max(projLen, 1e-5), -1.0, 1.0);
        float nAngle = acos(cosN) * ((dot(projNormal, orthoDir) >= 0.0) ? 1.0 : -1.0);

        // Horizon angles: h1 <= 0 (-orthoDir), h2 >= 0 (+orthoDir), clamped to normal hemisphere
        float h1 = -acos(clamp(maxCos1, -1.0, 1.0));
        float h2 =  acos(clamp(maxCos2, -1.0, 1.0));
        h1 = max(h1, nAngle - PI * 0.5);
        h2 = min(h2, nAngle + PI * 0.5);

        float arc1 = -cos(2.0 * h1 - nAngle) + cos(nAngle) + 2.0 * h1 * sin(nAngle);
        float arc2 = -cos(2.0 * h2 - nAngle) + cos(nAngle) + 2.0 * h2 * sin(nAngle);
        float sliceMax = max(cos(nAngle) + nAngle * sin(nAngle), 0.25);
        visibility += saturate(0.25 * (arc1 + arc2) / sliceMax);
    }

    float ao = saturate(visibility / float(SLICES));
    ao = lerp(0.18, 1.0, pow(saturate(ao), max(intensity, 0.05)));
    return float4(ao, ao, ao, 1.0);
}

// PASS 2b: Depth-Aware Bilateral Blur Horizontal
float4 PS_GTAOBlurH(VSOut i) : SV_Target {
    float centerAO = g_tex0.SampleLevel(g_pointClamp, i.uv, 0).r;
    float centerZ  = g_tex1.SampleLevel(g_pointClamp, i.uv, 0).w;
    float2 stepUV  = float2(g_resolution.z, 0.0);

    static const float weights[5] = { 0.227027, 0.1945946, 0.1216216, 0.054054, 0.016216 };
    float sum = centerAO * weights[0];
    float wsum = weights[0];
    float depthScale = 1.0 / max(centerZ * 0.045, 0.05);

    [unroll]
    for (int k = 1; k <= 4; ++k) {
        float2 off = stepUV * (float(k) * 1.25);
        float aoP = g_tex0.SampleLevel(g_linearClamp, i.uv + off, 0).r;
        float zP  = g_tex1.SampleLevel(g_pointClamp,  i.uv + off, 0).w;
        float wP  = weights[k] * exp(-abs(zP - centerZ) * depthScale);

        float aoN = g_tex0.SampleLevel(g_linearClamp, i.uv - off, 0).r;
        float zN  = g_tex1.SampleLevel(g_pointClamp,  i.uv - off, 0).w;
        float wN  = weights[k] * exp(-abs(zN - centerZ) * depthScale);

        sum += aoP * wP + aoN * wN;
        wsum += wP + wN;
    }

    float res = sum / max(wsum, 1e-4);
    return float4(res, res, res, 1.0);
}

// PASS 2c: Depth-Aware Bilateral Blur Vertical + Temporal Accumulation
float4 PS_GTAOBlurVTemporal(VSOut i) : SV_Target {
    float centerAO = g_tex0.SampleLevel(g_pointClamp, i.uv, 0).r;
    float centerZ  = g_tex1.SampleLevel(g_pointClamp, i.uv, 0).w;
    float2 stepUV  = float2(0.0, g_resolution.w);

    static const float weights[5] = { 0.227027, 0.1945946, 0.1216216, 0.054054, 0.016216 };
    float sum = centerAO * weights[0];
    float wsum = weights[0];
    float depthScale = 1.0 / max(centerZ * 0.045, 0.05);
    float minAO = centerAO, maxAO = centerAO;

    [unroll]
    for (int k = 1; k <= 4; ++k) {
        float2 off = stepUV * (float(k) * 1.25);
        float aoP = g_tex0.SampleLevel(g_linearClamp, i.uv + off, 0).r;
        float zP  = g_tex1.SampleLevel(g_pointClamp,  i.uv + off, 0).w;
        float wP  = weights[k] * exp(-abs(zP - centerZ) * depthScale);

        float aoN = g_tex0.SampleLevel(g_linearClamp, i.uv - off, 0).r;
        float zN  = g_tex1.SampleLevel(g_pointClamp,  i.uv - off, 0).w;
        float wN  = weights[k] * exp(-abs(zN - centerZ) * depthScale);

        minAO = min(minAO, min(aoP, aoN));
        maxAO = max(maxAO, max(aoP, aoN));
        sum += aoP * wP + aoN * wN;
        wsum += wP + wN;
    }

    float curAO = sum / max(wsum, 1e-4);
    float blend = clamp(g_aoParams1.z, 0.0, 0.85);
    if (blend < 0.02) {
        // Pure spatial bilateral AO -> ZERO ghosting trails during truck/camera movement!
        return float4(curAO, curAO, curAO, 1.0);
    }
    float histAO = g_tex2.SampleLevel(g_linearClamp, i.uv, 0).r;
    // Strict anti-ghosting rejection: drop history immediately wherever AO shifts significantly (moving truck/camera)
    float diff = abs(histAO - curAO);
    float motionReject = smoothstep(0.03, 0.14, diff);
    histAO = clamp(histAO, max(0.0, minAO - 0.02), min(1.0, maxAO + 0.02));
    float finalAO = lerp(curAO, histAO, blend * (1.0 - motionReject));
    return float4(finalAO, finalAO, finalAO, 1.0);
}
