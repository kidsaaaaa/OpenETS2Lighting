// OpenETS2Lighting V21.0 P2.5 European Blended Stream Water (defpost) Override for ETS2 1.62
// Target: eut2.water.stream.tostream (7c426dbc-c722318c-924578b7-c5550775)
// Upgrades blended river/stream transitions across Europe/DLCs:
//   - Preserves exact dual-preset stream blending via color0.w (7c426dbc.asm lines 66..88)
//   - True physical Schlick Water Fresnel (IOR 1.333, F0 = 0.02) + energy-conserving absorption + Curvature Specular AA

cbuffer CB0 : register(b0) {
    float4 cb0[43];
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
TextureCube<float4> t0  : register(t0);  // Live sky/environment cubemap
Texture2D<float4>   t10 : register(t10); // Deferred light diffuse buffer
Texture2D<float4>   t11 : register(t11); // Deferred light specular buffer
Texture2D<float4>   t12 : register(t12); // G-Buffer animated water normal

struct PSIn {
    float4 color0   : COLOR0;    // v0: xyz=tint, w=stream A/B blend weight
    float4 svPos    : SV_Position;
    float4 normFoam : TEXCOORD0; // v2: xyz=flat water normal (view), w=shallow/foam factor
    float3 viewP    : TEXCOORD1; // v3: view-space position
    float3 worldUp  : TEXCOORD2; // v4: world-space normal/up reference
    float3 projS    : TEXCOORD6; // v5: projected screen coords
};

float4 main(PSIn i) : SV_Target0 {
    float3 wUp       = normalize(i.worldUp);
    float  distScale = cb0[0].z / max(-i.viewP.z, 1e-4);

    float2 scrUV = (i.projS.yz / max(abs(i.projS.x), 1e-6)) * (i.projS.x >= 0.0 ? 1.0 : -1.0) * cb0[41].xy;
    float2 pxF   = ((1.0 / cb0[42].zw) * cb0[42].xy) * scrUV;
    int3   px    = int3((int2)pxF, 0);

    float3 gbNorm   = t12.Load(px).xyz;
    float3 waveN    = i.normFoam.xyz + distScale * (gbNorm - i.normFoam.xyz);
    float3 waveUnit = normalize(waveN + 1e-6);

    float3 dNdx    = ddx(waveUnit);
    float3 dNdy    = ddy(waveUnit);
    float  curvVar = saturate(sqrt(max(dot(dNdx, dNdx) + dot(dNdy, dNdy), 0.0)) * 2.4 - 0.04);

    float3 viewR = i.viewP - 2.0 * dot(waveN, i.viewP) * waveN;
    float3 worldR;
    worldR.x = dot(cb0[35].xyz, viewR);
    worldR.y = dot(cb0[36].xyz, viewR);
    worldR.z = dot(cb0[37].xyz, viewR);
    float3 worldRUnit = normalize(worldR + 1e-6);

    bool  hasOL  = (ol_p0.x > 0.01);
    float waterW = hasOL ? saturate(ol_p7.w) : 0.0;
    float waterG = hasOL ? clamp(ol_p7.w, 0.0, 2.0) : 0.0;

    float  sW        = i.color0.w;
    float2 fresParam = lerp(cb0[40].zw, cb0[34].xy, sW);
    float3 envTint   = lerp(cb0[39].xyz, cb0[32].xyz, sW) * cb0[30].x;

    float3 envVanilla = t0.Sample(s0, worldR).rgb * envTint;
    float  aaMip      = lerp(0.10, 2.45, curvVar);
    float3 envAA      = t0.SampleLevel(s0, worldR, aaMip).rgb * envTint;

    float  cosR    = dot(wUp, worldRUnit);
    float  f1Raw   = 1.0 - cosR;
    float  vanFres = saturate(f1Raw * fresParam.y + fresParam.x);

    float  f1Phys   = saturate(1.0 - saturate(cosR));
    float  f5Phys   = (f1Phys * f1Phys) * (f1Phys * f1Phys) * f1Phys;
    float  physFres = saturate(0.02 + 0.98 * f5Phys);
    float  edgeAtt  = lerp(1.0, 0.72, curvVar * 0.65);

    float3 vanEnv = envVanilla * vanFres;
    float3 p2Env  = envAA * (physFres * edgeAtt * (0.94 + 0.18 * waterG));
    float3 envOut = lerp(vanEnv, p2Env, waterW);

    float3 lightDiff = t10.Load(px).rgb;
    float3 lightSpec = t11.Load(px).rgb;
    float3 vcol2     = i.color0.xyz * 2.0;
    float3 diffBase  = (lightDiff * cb0[30].yzw) * vcol2;

    float3 deepTint  = lerp(cb0[1].xyz, cb0[16].xyz, sW);
    float3 shalTint  = lerp(cb0[2].xyz, cb0[17].xyz, sW);
    float3 specTint  = lerp(cb0[31].xyz, cb0[33].xyz, sW);

    float  kDeep     = lerp(1.0, saturate(1.0 - physFres * 0.72) * 0.88, waterW);
    float3 deepCol   = (deepTint * diffBase) * kDeep + envOut;
    float3 shalCol   = (shalTint * diffBase);
    float3 waterBody = lerp(deepCol, shalCol, saturate(i.normFoam.w));

    float  specAA    = lerp(1.0, lerp(1.16, 0.56, curvVar * 0.65), waterW);
    float3 outRGB    = waterBody + (lightSpec * specTint) * specAA;
    return float4(outRGB, 1.0);
}
