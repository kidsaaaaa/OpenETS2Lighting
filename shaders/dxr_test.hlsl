// OpenETS2Lighting DXR 1.1 Hardware Ray Tracing Proof-of-Concept (Shader Model 6.5)
// Dispatched on RTX 4070 RT Cores via D3D12 Compute Shader + Inline RayQuery!
// Writes hardware-ray-traced shading directly into a zero-copy D3D11-shared R16G16B16A16_FLOAT texture!

RaytracingAccelerationStructure g_sceneTLAS : register(t0);
RWTexture2D<float4>             g_sharedOut : register(u0);

cbuffer DXRTestCB : register(b0) {
    uint2 g_dims;
    uint2 g_pad;
};

[numthreads(8, 8, 1)]
void CS_DXRTest(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= g_dims.x || tid.y >= g_dims.y) return;

    float2 uv  = (float2(tid.xy) + 0.5) / float2(g_dims);
    float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);

    // Camera at (0, 1.5, -4.0) looking toward +Z
    float3 rayOrigin = float3(0.0, 1.5, -4.0);
    float3 rayDir    = normalize(float3(ndc.x * 1.2, ndc.y * 0.75 - 0.15, 1.5));

    RayDesc ray;
    ray.Origin    = rayOrigin;
    ray.Direction = rayDir;
    ray.TMin      = 0.001;
    ray.TMax      = 100.0;

    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(g_sceneTLAS, RAY_FLAG_NONE, 0xFF, ray);
    while (q.Proceed()) {}

    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
        uint instID = q.CommittedInstanceID();
        float tHit  = q.CommittedRayT();
        float3 hitP = rayOrigin + rayDir * tHit;

        // Cast a REAL hardware RT Shadow Ray toward the sun (0.4, 0.85, -0.35)!
        RayDesc shadowRay;
        shadowRay.Origin    = hitP + float3(0.0, 0.01, 0.0);
        shadowRay.Direction = normalize(float3(0.4, 0.85, -0.35));
        shadowRay.TMin      = 0.01;
        shadowRay.TMax      = 50.0;

        RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER> sq;
        sq.TraceRayInline(g_sceneTLAS, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH, 0xFF, shadowRay);
        while (sq.Proceed()) {}
        float shadowVis = (sq.CommittedStatus() == COMMITTED_TRIANGLE_HIT) ? 0.15 : 1.0;

        // Instance 0 = ground plane (warm tarmac), Instance 1 = floating red truck occluder!
        float3 baseCol = (instID == 0) ? float3(0.35, 0.36, 0.40) : float3(0.85, 0.18, 0.14);
        g_sharedOut[tid.xy] = float4(baseCol * shadowVis, tHit);
    } else {
        // Sky miss
        float t = saturate(rayDir.y * 1.5 + 0.2);
        float3 sky = lerp(float3(0.65, 0.78, 0.95), float3(0.12, 0.34, 0.82), t);
        g_sharedOut[tid.xy] = float4(sky, 0.0);
    }
}
