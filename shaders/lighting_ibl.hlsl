// OpenETS2Lighting - Energy-Conserving PBR + Sky-Matched IBL Relighting (Anti-Glow Tuned for ETS2/ATS)
#include "common.hlsl"

Texture2D   g_sceneTex     : register(t0);
Texture2D   g_depthNormTex : register(t1);
Texture2D   g_aoTex        : register(t2);
TextureCube g_irradiance   : register(t3);
TextureCube g_prefilter    : register(t4);
Texture2D   g_brdfLut      : register(t5);

float3 FresnelSchlickRoughness(float cosTheta, float3 F0, float roughness) {
    return F0 + (max(float3(1.0 - roughness, 1.0 - roughness, 1.0 - roughness), F0) - F0) *
           pow(saturate(1.0 - cosTheta), 5.0);
}

// Multi-bounce colored ambient occlusion (preserves natural surface chroma inside shadows)
float3 MultiBounceAO(float ao, float3 albedo) {
    float3 a =  2.0404 * albedo - 0.3324;
    float3 b = -4.7951 * albedo + 0.6417;
    float3 c =  2.7552 * albedo + 0.6903;
    return max(ao, ((ao * a + b) * ao + c) * ao);
}

float4 PS_LightingIBL(VSOut i) : SV_Target {
    float3 rawColor = g_sceneTex.SampleLevel(g_pointClamp, i.uv, 0).rgb;
    float3 linColor = (g_flags0.z > 0.5) ? SRGBToLinear(rawColor) : max(rawColor, 0.0);

    bool hasDepth = (g_flags0.y > 0.5);
    float4 dn = g_depthNormTex.SampleLevel(g_pointClamp, i.uv, 0);
    float linearZ = dn.w;
    float farPlane = g_cameraParams.y;
    bool isSky = (!hasDepth) || (linearZ >= farPlane * 0.96);

    float lum = Luminance(linColor);

    // Subtle highlight expansion ONLY when Stage-1 HDR tonemapping is active (prevents clipping bright clouds when off!)
    float emissivePeak = smoothstep(0.86, 0.99, max(linColor.r, max(linColor.g, linColor.b)));
    float3 expandedColor = (g_hdrParams0.x > 0.5) ? (linColor * (1.0 + emissivePeak * 0.95)) : linColor;

    // Distance fade for screen-space depth-reconstructed normal effects:
    // Reconstructed normals are crisp on near/mid trucks, cabins, and roads (0..80m),
    // but noisy on tiny distant building edges (>120m), so fade out cleanly with distance!
    float nearMidFade = 1.0 - smoothstep(45.0, 140.0, linearZ);

    // 1. Apply Dual-Zone Multi-Bounce GTAO (also gently fades at extreme distance to prevent distant flicker)
    float aoFade = 1.0 - smoothstep(120.0, 320.0, linearZ);
    float rawAO = (g_aoParams0.x > 0.5 && !isSky) ? g_aoTex.SampleLevel(g_linearClamp, i.uv, 0).r : 1.0;
    float ao = lerp(1.0, rawAO, aoFade);
    float3 albedoApprox = saturate(linColor / max(lum + 0.18, 0.18)) * 0.65;
    float3 coloredAO = MultiBounceAO(ao, albedoApprox);

    float3 lit = expandedColor * lerp(coloredAO, float3(1.0, 1.0, 1.0), emissivePeak * 0.90);

    // 2. Energy-Conserving PBR + Sky-Matched IBL Enhancement
    if (g_iblParams.x > 0.5 && !isSky) {
        float3 N = normalize(dn.xyz);
        float3 iblN = normalize(float3(N.x, N.y, -N.z));
        float3 viewPos = ReconstructViewPos(i.uv, linearZ);
        float3 V = normalize(-viewPos);
        float3 iblV = normalize(float3(V.x, V.y, -V.z));
        float NdotV = saturate(dot(iblN, iblV));
        float3 R = reflect(-iblV, iblN);

        // Measure real game sky color & brightness from upper screen sky pixels
        float3 gameSkySum = 0.0;
        float gameSkyW = 0.0;
        [unroll]
        for (int sx = 0; sx < 4; ++sx) {
            float2 suv = float2(0.15 + sx * 0.23, 0.06);
            float sz = g_depthNormTex.SampleLevel(g_pointClamp, suv, 0).w;
            if (sz >= farPlane * 0.90) {
                float3 sc = g_sceneTex.SampleLevel(g_linearClamp, suv, 0).rgb;
                gameSkySum += (g_flags0.z > 0.5) ? SRGBToLinear(sc) : max(sc, 0.0);
                gameSkyW += 1.0;
            }
        }
        float3 avgGameSky = float3(0.25, 0.34, 0.48);
        float envAutoScale = 0.65;
        float3 envTint = float3(1.0, 1.0, 1.0);
        if (gameSkyW > 0.5) {
            avgGameSky = gameSkySum / gameSkyW;
            float skyLum = Luminance(avgGameSky);
            // Automatically dim IBL on rainy/overcast/night skies so overcast scenes stay grounded & moody
            envAutoScale = clamp(skyLum * 1.35, 0.05, 0.85);
            envTint = lerp(float3(1.0, 1.0, 1.0), avgGameSky / max(skyLum, 0.05), 0.65);
        }

        // Clamp cubemap irradiance & specular so HDR sun disk never turns matte walls into glowing lamps!
        float3 irradiance = min(g_irradiance.SampleLevel(g_linearClamp, iblN, 0).rgb, 0.85) * envTint * envAutoScale;

        // 2a. Subtle Shadow-Focused Diffuse Sky Bounce (energy-conserving: fades out on already-bright walls!)
        float darkSurfaceMask = saturate(1.0 - lum * 2.2) * (1.0 - emissivePeak);
        float3 diffuseBounce = irradiance * albedoApprox * coloredAO;
        lit += diffuseBounce * (g_iblParams.y * 0.35) * darkSurfaceMask * (0.25 + 0.75 * nearMidFade);

        // 2b. Near/Mid-Field Specular IBL Sheen (trucks, cabins, wet roads — faded off distant buildings!)
        float upFacing = saturate(iblN.y);
        float wetness = saturate(g_fogWetParams.x);
        float baseRoughness = lerp(0.70, 0.32, saturate(lum * 0.45 + upFacing * 0.25));
        float roughness = clamp(lerp(baseRoughness, 0.12, wetness * smoothstep(0.35, 0.85, upFacing)), 0.10, 0.92);

        float3 F0 = lerp(float3(0.03, 0.03, 0.03), float3(0.055, 0.055, 0.055), wetness);
        // Cap grazing Fresnel to prevent edge-glow halos on reconstructed normals!
        float3 F = min(FresnelSchlickRoughness(max(NdotV, 0.18), F0, roughness), 0.22 + wetness * 0.28);
        float mipLevel = roughness * 4.0;
        float3 prefilteredSpec = min(g_prefilter.SampleLevel(g_linearClamp, R, mipLevel).rgb, 1.0) * envTint * envAutoScale;
        float2 brdf = g_brdfLut.SampleLevel(g_linearClamp, float2(max(NdotV, 0.18), roughness), 0).rg;
        float specOcclusion = saturate(pow(NdotV + ao, exp2(-16.0 * roughness - 1.0)) - 1.0 + ao);

        float3 specularIBL = prefilteredSpec * (F * brdf.x + brdf.y) * specOcclusion;
        float specStrength = g_iblParams.z * (0.45 + wetness * 1.15 * upFacing) * nearMidFade * (1.0 - emissivePeak);
        lit += specularIBL * specStrength;

        // 2c. Gentle Directional Sun Volume Accent (multiplicative, capped so it never blows out highlights)
        float3 sunDir = normalize(g_sunDir.xyz);
        float sunHeightVis = saturate(sunDir.y * 4.0);
        float NdotL = saturate(dot(iblN, sunDir));
        float3 sunTint = lerp(float3(1.0, 0.68, 0.42), float3(1.0, 0.98, 0.94), saturate(sunDir.y * 3.0));
        float midtoneMask = saturate(1.0 - lum * 1.4) * nearMidFade;
        lit += linColor * sunTint * NdotL * (g_sunDir.w * 0.45) * sunHeightVis * envAutoScale * midtoneMask * coloredAO;

        // 2d. Very Gentle Anti-Crush Shadow Lift (only deep blacks lum < 0.08)
        float liftMask = exp(-lum * 16.0);
        lit += irradiance * (g_iblParams.w * 0.5) * liftMask * coloredAO;

        // 2e. Optional Aerial Perspective Fog (strictly matches REAL game sky color, NEVER glows!)
        float fogStr = g_fogWetParams.y;
        if (fogStr > 0.001) {
            float fogDist = max(0.0, linearZ - g_fogWetParams.z);
            float fogFactor = (1.0 - exp(-fogDist * g_fogWetParams.w)) * fogStr;
            // Use the game's actual measured sky color (clamped <= 0.65 linear) so distant buildings blend into haze, never glow!
            float3 safeFogColor = min(avgGameSky * 0.85, 0.65);
            lit = lerp(lit, safeFogColor, saturate(fogFactor));
        }
    }

    return float4(max(lit, 0.0), 1.0);
}
