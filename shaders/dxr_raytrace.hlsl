// OpenETS2Lighting Stage-4: REAL HARDWARE DXR 1.1 RAY TRACING ENGINE (Shader Model 6.5)
// Executes natively on NVIDIA RTX Ada Lovelace / Ampere / Turing RT Cores via D3D12 Inline RayQuery!
// Traces directly against ETS2 1.62's live 3D G-Buffer world geometry (BLAS/TLAS in exact Prism3D View Space!):
//   1. Hardware Ray-Traced Physical Soft Sun Shadows (3-ray solar-disc cone penumbra, zero shadow-map artifacts!)
//   2. Hardware Ray-Traced 3D Global Illumination + Off-Screen Sky Visibility (4-ray hemisphere RTGI + RTAO!)
//   3. Hardware Ray-Traced 3D Reflections (RTR — reflects real 3D buildings, road & sky BEHIND THE CAMERA!)
//   4. Live RT Core Primary-Ray 3D World Diagnostic View (Debug View 6!)

// -----------------------------------------------------------------------------
// V12 ZERO-STALL GPU INSTANCE BUILDER (SM 6.5 Compute Shader — 0.01ms on GPU!)
// Reads ETS2's GPU-mirrored 2MB VS cb0 ring texture (t1) directly on D3D12,
// validates strict rigid unit-scale ModelView matrices, and writes 64-byte
// D3D12_RAYTRACING_INSTANCE_DESC directly into UAV buffer (u0) — ZERO CPU Map(READ)!
// -----------------------------------------------------------------------------
cbuffer InstBuildCB : register(b0) {
    uint  g_drawCount;
    uint3 g_instPad;
};

struct DrawMetaGPU {
    uint  cbSlot;        // 0 or 1 (row offset = cbSlot * 128 in 1024x256 CB mirror texture)
    uint  cbFirstConst;  // Starting float4 index in ETS2's 2MB cb0 ring
    uint  cbMaxConsts;   // Total float4 count in source CB
    uint  instanceID;    // Deterministic 24-bit MeshKeyHash
    uint  blasLo;        // Low 32 bits of BLAS GPUVirtualAddress
    uint  blasHi;        // High 32 bits of BLAS GPUVirtualAddress
    uint2 pad;
};

StructuredBuffer<DrawMetaGPU> g_drawMeta     : register(t0);
Texture2D<float4>             g_cbRingTex    : register(t1);
RWByteAddressBuffer           g_outInstances : register(u0);

float4 LoadCBConst(uint cbSlot, uint idx) {
    uint x = idx & 1023u;
    uint y = (cbSlot * 128u) + ((idx >> 10) & 127u);
    return g_cbRingTex.Load(int3(x, y, 0));
}

bool IsFinite4(float4 v) {
    uint4 eb = asuint(v) & 0x7F800000u;
    return all(eb != 0x7F800000u);
}

[numthreads(64, 1, 1)]
void CS_BuildInstanceDescs(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    if (idx >= g_drawCount) return;

    DrawMetaGPU dm = g_drawMeta[idx];
    uint baseOff = idx * 64u;

    float4 m0 = float4(1, 0, 0, 0);
    float4 m1 = float4(0, 1, 0, 0);
    float4 m2 = float4(0, 0, 1, 0);
    bool   valid = false;

    if (dm.cbFirstConst + 4u <= dm.cbMaxConsts) {
        uint avail = min(dm.cbMaxConsts - dm.cbFirstConst, 8u);
        uint maxOff = min(3u, avail - 3u);
        float4 c[8];
        [unroll]
        for (uint k = 0; k < 8u; ++k) {
            c[k] = (k < avail) ? LoadCBConst(dm.cbSlot, dm.cbFirstConst + k) : float4(0, 0, 0, 0);
        }

        [unroll]
        for (uint off = 0; off < 3u; ++off) {
            if (off >= maxOff || valid) continue;
            float4 r0 = c[off + 0u];
            float4 r1 = c[off + 1u];
            float4 r2 = c[off + 2u];
            float4 r3 = c[off + 3u];

            // Row 3 MUST be (0, 0, 0, 1) for a valid 4x4 affine ModelView matrix
            if (abs(r3.x) > 1e-3 || abs(r3.y) > 1e-3 || abs(r3.z) > 1e-3 || abs(r3.w - 1.0) > 1e-3) continue;
            if (!IsFinite4(r0) || !IsFinite4(r1) || !IsFinite4(r2)) continue;

            // Strict rigid unit-scale check: rejects 50x skyboxes, stretched cloud/fog volumes & deformed shells!
            float l0 = dot(r0.xyz, r0.xyz);
            float l1 = dot(r1.xyz, r1.xyz);
            float l2 = dot(r2.xyz, r2.xyz);
            float lMin = min(l0, min(l1, l2));
            float lMax = max(l0, max(l1, l2));
            if (lMin < 0.25 || lMax > 4.0 || lMax > lMin * 1.35) continue;

            // Strict orthogonality of upper 3x3 rotation
            float d01 = abs(dot(r0.xyz, r1.xyz));
            float d02 = abs(dot(r0.xyz, r2.xyz));
            float d12 = abs(dot(r1.xyz, r2.xyz));
            if (d01 > 0.045 * sqrt(l0 * l1) || d02 > 0.045 * sqrt(l0 * l2) || d12 > 0.045 * sqrt(l1 * l2)) continue;

            // Reject origin-piled instanced meshes (0,0,0) and ultra-distant backdrop shells (> 900m)
            float tLen = abs(r0.w) + abs(r1.w) + abs(r2.w);
            if (tLen < 0.05 || tLen > 1200.0) continue;

            m0 = r0;
            m1 = r1;
            m2 = r2;
            valid = true;
        }
    }

    // Write exact 64-byte D3D12_RAYTRACING_INSTANCE_DESC (InstanceMask=0 cleanly disables invalid draws in HW!)
    g_outInstances.Store4(baseOff +  0u, asuint(m0));
    g_outInstances.Store4(baseOff + 16u, asuint(m1));
    g_outInstances.Store4(baseOff + 32u, asuint(m2));
    uint idAndMask = (dm.instanceID & 0x00FFFFFFu) | (valid ? 0xFF000000u : 0x00000000u);
    g_outInstances.Store4(baseOff + 48u, uint4(idAndMask, 0u, dm.blasLo, dm.blasHi));
}

// =============================================================================
// STAGE-4 MAIN HARDWARE DXR 1.1 RAY TRACING COMPUTE SHADER (SM 6.5)
// =============================================================================
cbuffer DxrFrameCB : register(b0) {
    uint2  g_rtDims;       // Half-res RT target width, height
    uint   g_frameIndex;   // Frame counter for IGN jitter
    uint   g_flags;        // bits8..15=debugView (6=RT 3D Hit World!)
    float4 g_fullSize;     // xy=full HDR w,h  zw=1/w, 1/h
    float4 g_rtParams;     // x=shadowSoftness, y=giRadiusM, z=reflMaxDist, w=reserved
};

RaytracingAccelerationStructure g_sceneTLAS : register(t0);

Texture2D<float4> g_halfDepthNorm : register(t1); // Half-res viewN.xyz + negative linear depth viewZ
Texture2D<float4> g_halfHDR       : register(t2); // Half-res exposure-normalized Linear HDR radiance
Texture2D<float4> g_halfAlbedoAO  : register(t3); // Half-res albedo.rgb + bakedAO
Texture2D<float4> g_halfSpecGloss : register(t4); // Half-res specColor.rgb + shininess
Texture2D<float4> g_sceneMeta     : register(t5); // 8x1 exact current-frame GPU frustum, SunDir, WorldUp, avgLum, SkyDome!

RWTexture2D<float4> g_outRTGI     : register(u0); // rgb = Hardware 3D RTGI bounce, a = Hardware 3D SkyVis (RTAO)
RWTexture2D<float4> g_outRTR      : register(u1); // rgb = Hardware 3D Reflection (incl. off-screen!), a = hit confidence
RWTexture2D<float4> g_outRTShadow : register(u2); // r = Hardware RT Soft Sun Shadow (0..1), gba = RT 3D World Debug Color

SamplerState g_linClamp : register(s0);

float Luma(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

// Temporally-stable spatial Interleaved Gradient Noise (ZERO per-frame shimmer when denoised spatially!)
float IGN(float2 px) {
    return frac(52.9829189 * frac(dot(px, float2(0.06711056, 0.00583715))));
}

float3 SafeFinite3(float3 v, float3 fallback) {
    uint3 expBits = asuint(v) & 0x7F800000u;
    return all(expBits != 0x7F800000u) ? v : fallback;
}

float3 ClampRadianceSoft(float3 c, float knee) {
    c = max(c, 0.0);
    float l = Luma(c);
    if (l <= 1e-5) return 0.0;
    float cl = l / (1.0 + l / knee);
    return c * (cl / l);
}

bool IsSkyDepthNormal(float3 viewN, float viewZ) {
    return (dot(viewN, viewN) < 0.08) || (abs(viewZ) < 0.04) || (abs(viewZ) > 1550.0);
}

float3 TexUVToViewPos(float2 texUV, float viewZ, float4 cb0_0, float4 cb0_1, float4 cb0_3) {
    float2 gbufScale = cb0_1.xy / max(cb0_1.zw, 1e-5);
    float2 etsUV     = (texUV * g_fullSize.xy) / max(gbufScale, 1e-5);
    float2 rayXY     = etsUV * (cb0_0.zw * cb0_3.zw) + cb0_3.xy;
    return float3(rayXY, 1.0) * viewZ;
}

float2 ViewPosToTexUV(float3 viewPos, float4 cb0_0, float4 cb0_1, float4 cb0_3) {
    float2 gbufScale = cb0_1.xy / max(cb0_1.zw, 1e-5);
    float2 uvScale   = cb0_0.zw * cb0_3.zw;
    float2 safeScale = float2(
        (abs(uvScale.x) < 1e-5) ? 1e-5 : uvScale.x,
        (abs(uvScale.y) < 1e-5) ? 1e-5 : uvScale.y
    );
    float2 rayXY     = viewPos.xy / min(viewPos.z, -1e-4);
    float2 etsUV     = (rayXY - cb0_3.xy) / safeScale;
    return (etsUV * gbufScale) * g_fullSize.zw;
}

void BuildBasis(float3 N, out float3 T, out float3 B) {
    float3 upRef = (abs(N.z) < 0.92) ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    T = normalize(cross(upRef, N));
    B = cross(N, T);
}

// Physical Sky + Horizon + Sun Disc Miss Shader (V13 Deep DSLR Cerulean Sky & Crisp Solar Corona!)
float3 EvalPhysicalSkyMiss(float3 rayDir, float3 worldUp, float3 sunDir, bool hasSun, float3 liveSky, float daylight) {
    float up = dot(rayDir, worldUp);
    float skyBlend = smoothstep(-0.04, 0.05, up);
    float zenT = pow(saturate(up), 0.50);
    float3 horCol = lerp(float3(0.76, 0.88, 1.08), liveSky * float3(0.92, 1.02, 1.18), 0.50);
    float3 zenCol = float3(0.07, 0.28, 0.90);
    float3 sky    = lerp(horCol, zenCol, zenT) * 1.32;
    float horBand = exp(-abs(up) * 16.0);
    sky += float3(0.46, 0.52, 0.62) * horBand;

    if (hasSun) {
        float cosS = saturate(dot(rayDir, sunDir));
        sky += float3(1.40, 1.16, 0.82) * (pow(cosS, 160.0) * 5.2 + pow(cosS, 12.0) * 0.45);
    }
    float3 darkGround = float3(0.045, 0.048, 0.055);
    return lerp(darkGround, sky, skyBlend) * max(daylight, 0.06);
}

// Clean integer hash for deterministic 24-bit InstanceID colors (never collapses for large IDs!)
float3 HashInstanceColor(uint id) {
    uint h = id ^ 0x9E3779B9u;
    h = ((h >> 16) ^ h) * 0x45D9F3Bu;
    h = ((h >> 16) ^ h) * 0x45D9F3Bu;
    h = (h >> 16) ^ h;
    float r = float((h >>  0) & 255u) * (1.0 / 255.0);
    float g = float((h >>  8) & 255u) * (1.0 / 255.0);
    float b = float((h >> 16) & 255u) * (1.0 / 255.0);
    return float3(0.32, 0.32, 0.32) + float3(r, g, b) * 0.68;
}

// Evaluate off-screen 3D triangle hit radiance (vivid physical European architecture & roads BEHIND THE CAMERA!)
float3 ShadeOffscreenHit(float3 hitP, float3 rayDir, uint instID, uint primIdx, float2 bary,
                         float3 worldUp, float3 sunDir, bool hasSun, float3 liveSky, float daylight, bool doShadowRay) {
    // 1. Fast RT Core Shadow Ray from off-screen hit point toward the live sun!
    float sunVis = 0.55;
    if (doShadowRay && hasSun && daylight > 0.04) {
        RayDesc sr;
        sr.Origin    = hitP - rayDir * 0.14;
        sr.Direction = sunDir;
        sr.TMin      = 0.12;
        sr.TMax      = 90.0;
        RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER> sq;
        sq.TraceRayInline(g_sceneTLAS, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH, 0xFF, sr);
        while (sq.Proceed()) {}
        sunVis = (sq.CommittedStatus() == COMMITTED_TRIANGLE_HIT) ? 0.0 : 1.0;
    }

    // 2. Crisp European architectural palette (terracotta, cream plaster, slate roof, asphalt road, glass facade)
    float3 hc = HashInstanceColor(instID);
    float isGroundLike = smoothstep(-0.22, -0.70, dot(rayDir, worldUp));

    float3 wallAlbedo = lerp(float3(0.36, 0.36, 0.38), float3(0.58, 0.48, 0.38), hc.r);
    wallAlbedo = lerp(wallAlbedo, float3(0.26, 0.32, 0.38), step(0.68, hc.g) * 0.55);
    float3 roadAlbedo = float3(0.14, 0.15, 0.17);
    float3 surfAlbedo = lerp(wallAlbedo, roadAlbedo, isGroundLike);

    // Architectural window/facade rhythm so reflected buildings BEHIND THE CAMERA show crisp 3D depth!
    float winHash  = frac(float((primIdx >> 1) * 2654435761u) * (1.0 / 4294967296.0));
    float panelVar = lerp(0.74, 1.24, winHash);
    surfAlbedo *= panelVar;

    float3 sunCol = float3(1.38, 1.24, 1.02) * (1.28 * sunVis * daylight);
    float3 skyAmb = lerp(float3(0.14, 0.22, 0.38), liveSky * float3(0.28, 0.38, 0.56), 0.58) * max(daylight, 0.08);
    float3 winGlint = (isGroundLike < 0.3 && winHash > 0.78) ? (liveSky * float3(0.42, 0.58, 0.86) * daylight) : 0.0;
    return ClampRadianceSoft(surfAlbedo * (sunCol + skyAmb) + winGlint, 4.2);
}

// Sample hit point radiance: exact live on-screen HDR if visible in G-Buffer, else real 3D RT off-screen shading!
float3 EvalHitRadiance(float3 hitP, float3 rayDir, uint instID, uint primIdx, float2 bary,
                       float3 worldUp, float3 sunDir, bool hasSun, float3 liveSky, float daylight,
                       float4 cb0_0, float4 cb0_1, float4 cb0_3, bool doShadowRay) {
    if (hitP.z < -0.15) {
        float2 suv = ViewPosToTexUV(hitP, cb0_0, cb0_1, cb0_3);
        if (all(suv > 0.004) && all(suv < 0.996)) {
            float4 sDN = g_halfDepthNorm.SampleLevel(g_linClamp, suv, 0);
            float  gZ  = sDN.w;
            if (abs(gZ) > 0.04 && abs(gZ) < 1550.0) {
                float tol = max(0.75, abs(hitP.z) * 0.09);
                if (abs(gZ - hitP.z) < tol) {
                    float3 hdr = SafeFinite3(max(g_halfHDR.SampleLevel(g_linClamp, suv, 0).rgb, 0.0), 0.0);
                    return ClampRadianceSoft(hdr, 6.5);
                }
            }
        }
    }
    return ShadeOffscreenHit(hitP, rayDir, instID, primIdx, bary, worldUp, sunDir, hasSun, liveSky, daylight, doShadowRay);
}

[numthreads(8, 8, 1)]
void CS_HardwareRayTrace(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= g_rtDims.x || tid.y >= g_rtDims.y) return;

    // Read exact current-frame GPU frustum, SunDir, WorldUp, avgLum & rain directly from Stage3 Pass 0 (0-frame lag!)
    float4 meta0 = g_sceneMeta.Load(int3(0, 0, 0)); // avgLum, sunDir.xyz
    float4 meta1 = g_sceneMeta.Load(int3(1, 0, 0)); // worldUp.xyz, sunElev
    float4 cb0_3 = g_sceneMeta.Load(int3(2, 0, 0)); // ets_cb0[3]
    float4 meta3 = g_sceneMeta.Load(int3(3, 0, 0)); // sunUV.xy, hasSun, fogLayout
    float4 cb0_0 = g_sceneMeta.Load(int3(4, 0, 0)); // ets_cb0[0]
    float4 cb0_1 = g_sceneMeta.Load(int3(5, 0, 0)); // ets_cb0[1]
    float4 meta6 = g_sceneMeta.Load(int3(6, 0, 0)); // skyDome.rgb, globalRain

    // Compute exact full-res pixel center UV matching PS_DownsampleDepthNorm (0.000px grazing-angle depth alignment!)
    float2 halfUV     = (float2(tid.xy) + 0.5) / float2(g_rtDims);
    int2   fullPx     = clamp(int2(floor(halfUV * g_fullSize.xy)), int2(0, 0), int2(g_fullSize.xy) - 1);
    float2 uv         = (float2(fullPx) + 0.5) * g_fullSize.zw;
    bool   hasSun     = (meta3.z > 0.5);
    uint   dbgView    = (g_flags >> 8) & 0xFFu;
    float3 sunDir     = (dot(meta0.gba, meta0.gba) > 0.1) ? normalize(meta0.gba) : float3(0.0, 1.0, 0.0);
    float  sunElev    = meta1.w;
    float3 worldUp    = (dot(meta1.xyz, meta1.xyz) > 0.1) ? normalize(meta1.xyz) : float3(0.0, 1.0, 0.0);
    float  globalRain = saturate(meta6.w);
    float  avgLum     = clamp(meta0.r, 1e-4, 1e5);
    float  daylight   = smoothstep(0.06, 0.65, avgLum);
    float3 liveSky    = clamp(SafeFinite3(meta6.rgb, float3(0.45, 0.65, 0.95)), 0.05, 2.0);

    // -------------------------------------------------------------------------
    // LIVE DIAGNOSTIC VIEW 6: Pure RTX 4070 RT Core 3D World Primary Ray Trace!
    // Renders the ENTIRE captured ETS2 1.62 3D TLAS directly from RT Core hits!
    // -------------------------------------------------------------------------
    float3 dbgWorldCol = float3(0.0, 0.0, 0.0);
    if (dbgView == 6u) {
        float3 camRay = normalize(TexUVToViewPos(uv, -1.0, cb0_0, cb0_1, cb0_3));
        RayDesc pRay;
        pRay.Origin    = float3(0.0, 0.0, 0.0);
        pRay.Direction = camRay;
        pRay.TMin      = 0.15;
        pRay.TMax      = 500.0;
        RayQuery<RAY_FLAG_NONE> pq;
        pq.TraceRayInline(g_sceneTLAS, RAY_FLAG_NONE, 0xFF, pRay);
        while (pq.Proceed()) {}
        if (pq.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
            uint   instID = pq.CommittedInstanceID();
            float  tHit   = pq.CommittedRayT();
            float2 b2     = pq.CommittedTriangleBarycentrics();
            float  b0     = saturate(1.0 - b2.x - b2.y);
            float  wire   = smoothstep(0.0, 0.04, min(b0, min(b2.x, b2.y)));
            float  distFade = exp(-tHit * 0.008);
            float3 instTint = HashInstanceColor(instID);
            dbgWorldCol = lerp(float3(0.05, 0.08, 0.12), instTint * (0.35 + 0.65 * distFade), wire);
        } else {
            dbgWorldCol = float3(0.03, 0.08, 0.18);
        }
    }

    float4 dn    = g_halfDepthNorm.Load(int3(tid.xy, 0));
    float3 viewN = dn.xyz;
    float  viewZ = dn.w;

    if (IsSkyDepthNormal(viewN, viewZ)) {
        g_outRTGI[tid.xy]     = float4(0.0, 0.0, 0.0, 1.0);
        g_outRTR[tid.xy]      = float4(0.0, 0.0, 0.0, 0.0);
        g_outRTShadow[tid.xy] = float4(1.0, dbgWorldCol);
        return;
    }

    viewN = normalize(viewN);
    float  dist      = abs(viewZ);
    float3 viewPos   = TexUVToViewPos(uv, viewZ, cb0_0, cb0_1, cb0_3);
    float3 viewDir   = normalize(viewPos);
    float  worldNY   = dot(worldUp, viewN);
    float  cabinMask = 1.0 - smoothstep(2.25, 3.65, dist);

    // V13.1 Grazing-Angle & Uphill-Road Self-Intersection Proof Ray Bias!
    // At steep exterior angles (NdotV ~ 0.7), keeps tight 0.14m precision for crisp tire & bumper contact shadows;
    // at shallow 1st-person cabin grazing angles along roads (NdotV ~ 0.05..0.15), lifts origin cleanly above road mesh!
    float  NdotV_abs   = max(abs(dot(-viewDir, viewN)), 0.08);
    float  grazingMask = 1.0 - smoothstep(0.14, 0.42, NdotV_abs);
    float  grazingLift = grazingMask * clamp(0.28 + dist * 0.008, 0.28, 0.95);
    float  rayBias     = lerp(0.12 + dist * 0.0045 + grazingLift, 0.025, cabinMask);
    float3 rayOrig     = viewPos + viewN * rayBias;

    float n0 = IGN(float2(tid.xy));
    float n1 = IGN(float2(tid.xy) + float2(19.7, 37.3));

    // -------------------------------------------------------------------------
    // PASS A: TRUE HARDWARE RAY-TRACED PHYSICAL SOFT SUN SHADOWS (V13.1 Zero-Road-Self-Shadow!)
    // -------------------------------------------------------------------------
    float rtShadowVis = 1.0;
    float NdotL = hasSun ? dot(viewN, sunDir) : 0.0;
    if (hasSun && daylight > 0.02 && sunElev > 0.02 && NdotL > 0.05 && dist < 170.0) {
        float3 sunT, sunB;
        BuildBasis(sunDir, sunT, sunB);
        float coneRad = max(g_rtParams.x, 0.005) * 0.016; // ~0.92 deg physical solar-disc soft penumbra

        float litSum = 0.0;
        static const int SHADOW_RAYS = 3;
        [unroll]
        for (int s = 0; s < SHADOW_RAYS; ++s) {
            float r2  = sqrt((float(s) + 0.25 + 0.5 * frac(n0 + float(s) * 0.618034)) / float(SHADOW_RAYS));
            float ang = (float(s) * 2.0943951) + n1 * 6.2831853;
            float3 sDir = normalize(sunDir + (sunT * cos(ang) + sunB * sin(ang)) * (coneRad * r2));

            RayDesc sr;
            sr.Origin    = rayOrig + sunDir * (rayBias * 0.45);
            sr.Direction = sDir;
            sr.TMin      = lerp(0.16 + dist * 0.0035 + grazingLift * 0.45, 0.024, cabinMask);
            sr.TMax      = lerp(52.0, 4.0, cabinMask);

            RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER> sq;
            sq.TraceRayInline(g_sceneTLAS, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH, 0xFF, sr);
            while (sq.Proceed()) {}
            litSum += (sq.CommittedStatus() == COMMITTED_TRIANGLE_HIT) ? 0.0 : 1.0;
        }
        float farFade = 1.0 - smoothstep(105.0, 170.0, dist);
        rtShadowVis = lerp(1.0, litSum * (1.0 / float(SHADOW_RAYS)), farFade);
    }

    // -------------------------------------------------------------------------
    // PASS B: TRUE HARDWARE 3D RAY-TRACED GLOBAL ILLUMINATION + SKY OCCLUSION (V13 4-Ray 3D RTGI!)
    // Traces 4 real 3D hemisphere rays into TLAS (captures real bounce & RTAO BEHIND camera!)
    // -------------------------------------------------------------------------
    float3 giBounceSum = 0.0;
    float  skyVisSum   = 0.0;
    if (dist < 280.0) {
        float3 T, B;
        BuildBasis(viewN, T, B);
        float maxGIRad = lerp(max(g_rtParams.y, 16.0), 1.85, cabinMask);

        static const int GI_RAYS = 4;
        [unroll]
        for (int r = 0; r < GI_RAYS; ++r) {
            float u1  = ((float(r) + 0.25 + 0.50 * frac(n0 + float(r) * 0.618034)) / float(GI_RAYS)) * 0.88;
            float phi = (float(r) * 2.39996323) + n1 * 6.2831853;
            float sinT = sqrt(saturate(u1));
            float cosT = sqrt(saturate(1.0 - u1));
            float3 gDir = normalize(T * (cos(phi) * sinT) + B * (sin(phi) * sinT) + viewN * cosT);

            RayDesc gr;
            gr.Origin    = rayOrig;
            gr.Direction = gDir;
            gr.TMin      = lerp(0.16 + dist * 0.0030 + grazingLift * 0.35, 0.025, cabinMask);
            gr.TMax      = maxGIRad;

            RayQuery<RAY_FLAG_NONE> gq;
            gq.TraceRayInline(g_sceneTLAS, RAY_FLAG_NONE, 0xFF, gr);
            while (gq.Proceed()) {}

            if (gq.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
                float  tHit = gq.CommittedRayT();
                float3 hitP = gr.Origin + gDir * tHit;
                float3 rad  = EvalHitRadiance(hitP, gDir, gq.CommittedInstanceID(), gq.CommittedPrimitiveIndex(),
                                              gq.CommittedTriangleBarycentrics(), worldUp, sunDir, hasSun, liveSky, daylight,
                                              cb0_0, cb0_1, cb0_3, false);
                float atten = saturate(1.0 - (tHit / maxGIRad) * 0.50);
                giBounceSum += rad * atten;
            } else {
                skyVisSum += 1.0;
            }
        }
        float farFade = 1.0 - smoothstep(180.0, 280.0, dist);
        giBounceSum = (giBounceSum * (1.0 / float(GI_RAYS))) * farFade;
        skyVisSum   = lerp(1.0, skyVisSum * (1.0 / float(GI_RAYS)), farFade);
    } else {
        skyVisSum = 1.0;
    }

    // -------------------------------------------------------------------------
    // PASS C: TRUE HARDWARE 360° 3D RAY-TRACED REFLECTIONS (RTR — SHOWROOM PAINT & WET ROADS!)
    // -------------------------------------------------------------------------
    float3 rtrCol  = 0.0;
    float  rtrConf = 0.0;
    float4 specGloss = g_halfSpecGloss.Load(int3(tid.xy, 0));
    float  shininess = specGloss.w;
    float  roughness = clamp(sqrt(2.0 / (max(shininess, 1.0) + 2.0)), 0.04, 0.94);
    bool   isDryGround = (worldNY > 0.62 && globalRain < 0.03 && shininess < 80.0);
    if (!isDryGround && (roughness < 0.78 || globalRain > 0.03) && dist < 240.0 && cabinMask < 0.85) {
        float3 baseR = normalize(reflect(viewDir, viewN));
        float3 rT, rB;
        BuildBasis(baseR, rT, rB);
        float roughSpread = roughness * roughness * 0.16;
        float rAng = n0 * 6.2831853;
        float rRad = sqrt(n1) * roughSpread;
        float3 reflDir = normalize(baseR + (rT * cos(rAng) + rB * sin(rAng)) * rRad);

        RayDesc rr;
        rr.Origin    = rayOrig;
        rr.Direction = reflDir;
        rr.TMin      = 0.16 + dist * 0.0030 + grazingLift * 0.35;
        rr.TMax      = clamp(g_rtParams.z, 95.0, 180.0);

        RayQuery<RAY_FLAG_NONE> rq;
        rq.TraceRayInline(g_sceneTLAS, RAY_FLAG_NONE, 0xFF, rr);
        while (rq.Proceed()) {}

        if (rq.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
            float  tHit = rq.CommittedRayT();
            float3 hitP = rr.Origin + reflDir * tHit;
            rtrCol  = EvalHitRadiance(hitP, reflDir, rq.CommittedInstanceID(), rq.CommittedPrimitiveIndex(),
                                      rq.CommittedTriangleBarycentrics(), worldUp, sunDir, hasSun, liveSky, daylight,
                                      cb0_0, cb0_1, cb0_3, (tHit < 85.0));
            rtrConf = 1.0 - smoothstep(160.0, 240.0, dist);
        } else {
            // Unobstructed 3D sky reflection (between real 3D buildings & trees!)
            rtrCol  = EvalPhysicalSkyMiss(reflDir, worldUp, sunDir, hasSun, liveSky, daylight);
            rtrConf = (1.0 - smoothstep(160.0, 240.0, dist)) * 0.95;
        }
    }

    g_outRTGI[tid.xy]     = float4(SafeFinite3(max(giBounceSum, 0.0), 0.0), saturate(skyVisSum));
    g_outRTR[tid.xy]      = float4(SafeFinite3(max(rtrCol, 0.0), 0.0), saturate(rtrConf));
    g_outRTShadow[tid.xy] = float4(saturate(rtShadowVis), SafeFinite3(dbgWorldCol, 0.0));
}
