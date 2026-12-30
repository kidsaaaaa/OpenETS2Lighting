// OpenETS2Lighting V21.0 P2.5 Automotive & Architectural Glass (transparent MRT) Override for ETS2 1.62
// Target: eut2.glass (f8ac351d-4440200e-3e8ef573-a3ab0b2d | 18 rfx)
// Covers truck windshields, side windows, headlights glass & architectural glass facades:
//   - Preserves bit-exact dual-MRT o0 (premultiplied color + fog) and o1 (squared glass transmittance) + near-plane fade
//   - Upgrades cubemap reflection with Curvature Specular AA (kills jagged frame/bevel shimmer) & crisp laminated Fresnel clarity

cbuffer CB0 : register(b0) {
    float4 cb0[24];
};

cbuffer OLStage2 : register(b13) {
    float4 ol_p0;
    float4 ol_p1;
    float4 ol_p2;
    float4 ol_p3;
    float4 ol_p4;
    float4 ol_p5;
    float4 ol_p6; // x=hasWorldCamPos, y=liveRainLevel, z=p2TruckCoatQuality, w=p2RoadMicroNormal
    float4 ol_p7; // x=p2FoliageVolume, y=elapsedSec, z=hasRoadWorldMatrix, w=p2WaterGlassQuality
};

SamplerState s0 : register(s0);
SamplerState s1 : register(s1);

Texture2D<float4>   t6 : register(t6); // Glass mask / tint alpha
TextureCube<float4> t7 : register(t7); // Live environment cubemap

struct PSIn {
    float4 color0 : COLOR0;
    float4 svPos  : SV_Position;
    float3 normV  : TEXCOORD0; // v2: view-space normal
    float3 viewP  : TEXCOORD1; // v3: view-space position
    float2 uv0    : TEXCOORD2; // v4: UV
};

struct PSOut {
    float4 o0 : SV_Target0; // Premultiplied glass radiance + fog inscatter
    float4 o1 : SV_Target1; // Dual-source / MRT transmittance factor
};

PSOut main(PSIn i) {
    PSOut o;

    float3 N = normalize(i.normV + 1e-6);

    // Curvature Specular AA on curved automotive glass & beveled window frames
    float3 dNdx    = ddx(N);
    float3 dNdy    = ddy(N);
    float  curvVar = saturate(sqrt(max(dot(dNdx, dNdx) + dot(dNdy, dNdy), 0.0)) * 2.6 - 0.03);

    bool  hasOL  = (ol_p0.x > 0.01);
    float glassW = hasOL ? saturate(ol_p7.w) : 0.0;
    float glassG = hasOL ? clamp(ol_p7.w, 0.0, 2.0) : 0.0;

    float  vpLen2     = dot(i.viewP, i.viewP);
    float  invLenSafe = rsqrt(max(vpLen2, 1e-6));
    float  invLen     = rsqrt(max(vpLen2, 1e-8));
    float  dist       = 1.0 / invLen;
    // V21.1 Interior Windshield Clarity Mask (dist < 2.8m = driver viewing OUT through front/side cabin glass!)
    // Eliminates milky reflection/dust film from inside the cabin while keeping exterior truck/building glass vivid!
    float  interiorGlassMask = 1.0 - smoothstep(1.6, 2.8, dist);

    float3 H          = normalize(-i.viewP * invLenSafe - cb0[1].xyz);
    float  NdotH      = saturate(dot(N, H));
    float  NdotL      = saturate(dot(N, -cb0[1].xyz));

    float3 diffLight  = cb0[2].xyz * NdotL + cb0[0].xyz + cb0[18].xyz * cb0[4].w;
    float  specPow    = (NdotH <= 0.0) ? 0.0 : (min(NdotL * 10.0, 1.0) * exp2(log2(max(NdotH, 1e-7)) * cb0[5].w));
    float  t6Alpha    = t6.Sample(s0, i.uv0).w;
    float3 specRGB    = (specPow * cb0[3].xyz) * (t6Alpha * cb0[5].xyz);
    specRGB *= lerp(1.0, lerp(1.08, 0.54, curvVar * 0.72), glassW);

    float  glassAlpha     = i.color0.w * cb0[8].w;
    float3 glassTint      = (i.color0.xyz * cb0[8].xyz) * 2.0;
    float3 glassTransTint = glassTint * glassTint;
    float  intHazeCalm    = lerp(1.0, 0.45, interiorGlassMask * glassW);
    float3 col            = diffLight * ((glassTint * cb0[4].xyz) * glassAlpha * intHazeCalm) + specRGB;

    // Exact reflection vector & Prism3D horizon y-boost (lines 69..92)
    float  yBoost    = saturate(vpLen2 * 0.000011 - 0.000011) * 20.0 + 1.0;
    float3 viewR     = i.viewP - 2.0 * dot(N, i.viewP) * N;
    float3 worldR;
    worldR.x = dot(cb0[9].xyz, viewR);
    worldR.y = dot(cb0[10].xyz, viewR) * yBoost;
    worldR.z = dot(cb0[11].xyz, viewR);

    float3 viewRUnit  = viewR * invLen;
    float  f1         = 1.0 - saturate(dot(N, viewRUnit));
    float  f5         = (f1 * f1) * (f1 * f1) * f1;
    float  vanFres    = saturate((1.0 - cb0[14].z) * f5 + cb0[14].z) * saturate(cb0[0].w);

    float3 envVanilla = t7.Sample(s1, worldR).rgb * cb0[15].x;
    float  aaMip      = lerp(0.08, 3.00, curvVar);
    float3 envAA      = t7.SampleLevel(s1, worldR, aaMip).rgb * cb0[15].x;

    // Crisp automotive laminated glass Fresnel:
    //   - Exterior glass (>3.2m): rich laminated Fresnel (F0 >= 0.04) + Curvature Specular AA
    //   - Interior windshield (<2.8m): NEVER force F0 to 0.04; calm anti-reflective glass coating so outside colors stay vibrant!
    float  edgeAtten  = lerp(1.0, 0.48, curvVar);
    float  physF0     = lerp(max(cb0[14].z, 0.04), cb0[14].z, interiorGlassMask);
    float  physFres   = saturate(lerp(physF0, 1.0, f5)) * saturate(cb0[0].w) * edgeAtten;
    float  grazBoost  = lerp(lerp(0.92, 1.18 + 0.14 * glassG, f5), 0.42, interiorGlassMask);
    float3 finalEnv   = lerp(envVanilla * vanFres, envAA * (physFres * grazBoost), glassW);
    col += finalEnv;

    // Bit-exact Prism3D exponential height fog + dual-MRT transmittance + near-plane fade (lines 93..120)
    float3 viewDir       = i.viewP / dist;
    float  fogDist       = max(dist - cb0[19].w, 0.0) * cb0[19].x;
    float  sunAlign      = saturate(dot(viewDir, cb0[22].xyz));
    float3 fogColor      = lerp(cb0[20].xyz, cb0[21].xyz, sunAlign * sunAlign);
    float  fogH          = min(exp2(-(dot(i.viewP, cb0[23].xyz) + cb0[23].w) * cb0[22].w), 1.0);
    float  fogTrans      = min(exp2(-(fogDist * fogH)), 1.0);
    float3 fogInscatter  = fogColor * (1.0 - fogTrans);

    float  invGlassAlpha = 1.0 - glassAlpha;
    float3 oneMinusTrans = 1.0 - glassTransTint * invGlassAlpha;
    float3 rawTransDelta = glassTransTint * invGlassAlpha - 1.0;
    // Gently lift interior windshield clarity so looking through cabin glass matches 3rd-person vividness!
    float3 transDelta    = lerp(rawTransDelta, rawTransDelta * 0.62, interiorGlassMask * glassW);

    float3 premul        = col * fogTrans + fogInscatter * oneMinusTrans;
    float  nearFade      = saturate(i.viewP.z * -6.660156 - 1.332031);

    o.o0 = float4(premul * nearFade, 1.0);
    o.o1 = float4(nearFade * transDelta + 1.0, 1.0);
    return o;
}
