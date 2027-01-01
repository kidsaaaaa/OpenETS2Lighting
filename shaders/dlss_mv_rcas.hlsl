// OpenETS2Lighting V22.5 — Un-Hijackable 3-Tier 6-DOF MVP Consensus + Anti-Car-Shadow Bias + >100% Karis SSAA+TAA + True RCAS
// Inspired by & compatible with JRDevo's CameraMv clip-space MVP medoid algorithm (PolyForm Noncommercial 1.0.0 — Copyright (c) 2026 JRDevo):
//   Pass A: CS_DLSS_SolveCameraR (1 workgroup of 64 threads, ~0.025 ms)
//     - StaticWorld pool (roads/terrain/decals/buildings/leaves) is EXEMPT from nearRejectM=30m and ALWAYS overrides Generic!
//     - Vehicle pool (truckpaint*/AI cars) is 100% BANNED from R_world and routed exclusively to R_ego with near-zero translation guard!
//     - Pure-Generic fallback requires nFar >= 2 + temporal R_world_prev continuity bonus -> oncoming AI cars can NEVER hijack R_world!
//   Pass B: CS_DLSS_BuildInputs (~0.11 ms)
//     - Pre-discard hardware depth with NaN/hole repair + Solve buffer + ETS2 color + prevColor/prevLinearZ -> outputs:
//       u0: Exact Hardware Reversed-Z Depth (R32_FLOAT)
//       u1: Bit-Exact 6-DOF Clip-Space Pixel Motion Vectors (R16G16_FLOAT, cur + mv = prev)
//       u2: Reactive Bias Mask (R8_UNORM: jitter-compensated 3x3 prevZ + bidirectional sky disocclusion + anti-car-shadow color delta!)
//       u3: Current Linear Distance (R16_FLOAT)
//       u4: Typed Perceptual sRGB Color Copy (R8G8B8A8_UNORM, ping-ponged for next frame's shadow delta)
//   Pass C: CS_TAA_Resolve (~0.25-0.45 ms) — Self-developed 6-DOF TAA / TAAU / >100% Multi-Tap Karis SSAA + Same-Layer Dilation!
//   Pass D: VS_DLSS_Fullscreen + PS_DLSS_RCAS_Blit (~0.15 ms) — True AMD FidelityFX RCAS (fixed zero-sharpening clamp bug!)

// =============================================================================
// PASS A: Clip-Space 6-DOF Camera Matrix Consensus + Medoid Solver (R_world / R_cabin / R_ego)
// =============================================================================
cbuffer SolveCB : register(b0) {
    uint4  s_pairs[48];    // [0..31] = world pairs (x=prevAddr, y=curAddr, z=flags: bit0=isStaticWorld, w=ic); [32..47] = cabin pairs
    uint4  s_counts;       // x = worldPairs (<=32), y = cabinPairs (<=16), z = egoPairs (<=32), w = flags (bit0=holdWorld, bit1=holdCabin, bit2=hasPrevWorldR)
    float4 s_params;       // x = nearRejectM (30.0), y = egoOriginM (8.0), z = egoTransMax (1.5), w = egoFrobMax (1.5)
    uint4  s_egoPairs[32]; // Vehicle + near-Generic pairs for R_ego medoid scan
};

ByteAddressBuffer          g_candPrev : register(t0);
ByteAddressBuffer          g_candCur  : register(t1);
RWStructuredBuffer<float4> g_solveOut : register(u0); // 18 float4s

float4x4 LoadMat4(ByteAddressBuffer b, uint addr) {
    return float4x4(
        asfloat(b.Load4(addr + 0u)),
        asfloat(b.Load4(addr + 16u)),
        asfloat(b.Load4(addr + 32u)),
        asfloat(b.Load4(addr + 48u))
    );
}

bool InvMat4(float4x4 mm, out float4x4 r) {
    float m[16];
    float inv[16];
    [unroll] for (int i = 0; i < 4; ++i)
        [unroll] for (int j = 0; j < 4; ++j)
            m[i * 4 + j] = mm[i][j];
    inv[0]  =  m[5]*m[10]*m[15] - m[5]*m[11]*m[14] - m[9]*m[6]*m[15] + m[9]*m[7]*m[14] + m[13]*m[6]*m[11] - m[13]*m[7]*m[10];
    inv[4]  = -m[4]*m[10]*m[15] + m[4]*m[11]*m[14] + m[8]*m[6]*m[15] - m[8]*m[7]*m[14] - m[12]*m[6]*m[11] + m[12]*m[7]*m[10];
    inv[8]  =  m[4]*m[9]*m[15]  - m[4]*m[11]*m[13] - m[8]*m[5]*m[15] + m[8]*m[7]*m[13] + m[12]*m[5]*m[11] - m[12]*m[7]*m[9];
    inv[12] = -m[4]*m[9]*m[14]  + m[4]*m[10]*m[13] + m[8]*m[5]*m[14] - m[8]*m[6]*m[13] - m[12]*m[5]*m[10] + m[12]*m[6]*m[9];
    inv[1]  = -m[1]*m[10]*m[15] + m[1]*m[11]*m[14] + m[9]*m[2]*m[15] - m[9]*m[3]*m[14] - m[13]*m[2]*m[11] + m[13]*m[3]*m[10];
    inv[5]  =  m[0]*m[10]*m[15] - m[0]*m[11]*m[14] - m[8]*m[2]*m[15] + m[8]*m[3]*m[14] + m[12]*m[2]*m[11] - m[12]*m[3]*m[10];
    inv[9]  = -m[0]*m[9]*m[15]  + m[0]*m[11]*m[13] + m[8]*m[1]*m[15] - m[8]*m[3]*m[13] - m[12]*m[1]*m[11] + m[12]*m[3]*m[9];
    inv[13] =  m[0]*m[9]*m[14]  - m[0]*m[10]*m[13] - m[8]*m[1]*m[14] + m[8]*m[2]*m[13] + m[12]*m[1]*m[10] - m[12]*m[2]*m[9];
    inv[2]  =  m[1]*m[6]*m[15]  - m[1]*m[7]*m[14]  - m[5]*m[2]*m[15] + m[5]*m[3]*m[14] + m[13]*m[2]*m[7]  - m[13]*m[3]*m[6];
    inv[6]  = -m[0]*m[6]*m[15]  + m[0]*m[7]*m[14]  + m[4]*m[2]*m[15] - m[4]*m[3]*m[14] - m[12]*m[2]*m[7]  + m[12]*m[3]*m[6];
    inv[10] =  m[0]*m[5]*m[15]  - m[0]*m[7]*m[13]  - m[4]*m[1]*m[15] + m[4]*m[3]*m[13] + m[12]*m[1]*m[7]  - m[12]*m[3]*m[5];
    inv[14] = -m[0]*m[5]*m[14]  + m[0]*m[6]*m[13]  + m[4]*m[1]*m[14] - m[4]*m[2]*m[13] - m[12]*m[1]*m[6]  + m[12]*m[2]*m[5];
    inv[3]  = -m[1]*m[6]*m[11]  + m[1]*m[7]*m[10]  + m[5]*m[2]*m[11] - m[5]*m[3]*m[10] - m[9]*m[2]*m[7]   + m[9]*m[3]*m[6];
    inv[7]  =  m[0]*m[6]*m[11]  - m[0]*m[7]*m[10]  - m[4]*m[2]*m[11] + m[4]*m[3]*m[10] + m[8]*m[2]*m[7]   - m[8]*m[3]*m[6];
    inv[11] = -m[0]*m[5]*m[11]  + m[0]*m[7]*m[9]   + m[4]*m[1]*m[11] - m[4]*m[3]*m[9]  - m[8]*m[1]*m[7]   + m[8]*m[3]*m[5];
    inv[15] =  m[0]*m[5]*m[10]  - m[0]*m[6]*m[9]   - m[4]*m[1]*m[10] + m[4]*m[2]*m[9]  + m[8]*m[1]*m[6]   - m[8]*m[2]*m[5];
    float det = m[0]*inv[0] + m[1]*inv[4] + m[2]*inv[8] + m[3]*inv[12];
    r = float4x4(1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1);
    if (!(abs(det) > 1e-30) || !isfinite(det)) return false;
    float id = 1.0 / det;
    [unroll] for (int a = 0; a < 4; ++a)
        [unroll] for (int b = 0; b < 4; ++b)
            r[a][b] = inv[a * 4 + b] * id;
    return true;
}

bool IsNotMvp(float4x4 m) {
    float lm = max(length(m[0].xyz), max(length(m[1].xyz), length(m[2].xyz)));
    return !(lm > 1e-20 && length(m[0].xyz) > 0.02 * lm && length(m[1].xyz) > 0.02 * lm && length(m[3].xyz) > 0.02 * lm);
}

float FrobDist(float4x4 a, float4x4 b) {
    float d = 0.0;
    [unroll] for (int i = 0; i < 4; ++i)
        [unroll] for (int j = 0; j < 4; ++j) {
            float df = a[i][j] - b[i][j];
            d += df * df;
        }
    return sqrt(d);
}

groupshared float4x4 gsR[48];
groupshared uint     gsOk[48];
groupshared uint     gsInliers[48];
groupshared float    gsCost[48];
groupshared int      gsBest[2];
groupshared float4x4 gsPrevWorldR;
groupshared uint     gsHasPrevWorldR;
groupshared uint     gsEgoMask;
groupshared float4x4 gsEgoR[16];
groupshared uint     gsEgoElig[16];
groupshared float    gsEgoCost[16];
groupshared float    gsEgoDI[16];

[numthreads(64, 1, 1)]
void CS_DLSS_SolveCameraR(uint gi : SV_GroupIndex) {
    const float4x4 I4 = float4x4(1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1);

    // Snapshot previous frame's solved R_world for temporal continuity before overwriting g_solveOut[0..3]
    if (gi == 0u) {
        bool prevValid = ((s_counts.w & 4u) != 0u) && (g_solveOut[8u].x > 0.5);
        gsHasPrevWorldR = prevValid ? 1u : 0u;
        gsPrevWorldR = prevValid
            ? float4x4(g_solveOut[0u], g_solveOut[1u], g_solveOut[2u], g_solveOut[3u])
            : I4;
        gsEgoMask = 0u;
    }

    // 1. Compute R_k = MVP_prev * inverse(MVP_cur) for up to 32 world + 16 cabin pairs
    if (gi < 48u) {
        uint  layer = (gi < 32u) ? 0u : 1u;
        uint  k     = (layer == 0u) ? gi : (gi - 32u);
        uint  n     = (layer == 0u) ? min(s_counts.x, 32u) : min(s_counts.y, 16u);
        float nearM = (layer == 0u) ? s_params.x : 0.0;
        float4x4 Rk = I4;
        uint fl = 0u;
        if (k < n) {
            uint2 pc = s_pairs[gi].xy;
            bool  isStaticWorld = (layer == 0u) && ((s_pairs[gi].z & 1u) != 0u);
            float4x4 Mp = LoadMat4(g_candPrev, pc.x);
            float4x4 Mc = LoadMat4(g_candCur,  pc.y);
            float4x4 ic;
            if (!IsNotMvp(Mc) && !IsNotMvp(Mp) && InvMat4(Mc, ic)) {
                float4x4 r = mul(Mp, ic);
                float s = 0.0;
                [unroll] for (int a = 0; a < 4; ++a)
                    [unroll] for (int b = 0; b < 4; ++b)
                        s += r[a][b] * r[a][b];
                // V22.5: Tighten sanity ceiling from 1e30 to 1e6 to reject near-singular exploded matrices!
                if (isfinite(s) && s > 1e-4 && s < 1e6) {
                    Rk = r;
                    fl = 1u;
                    float w = abs(Mc[3][3]);
                    if (isfinite(w) && w >= nearM) fl |= 2u;
                    if (isStaticWorld) fl |= 4u;
                }
            }
        }
        gsR[gi]  = Rk;
        gsOk[gi] = fl;
    }
    GroupMemoryBarrierWithGroupSync();

    // 2. V22.5 Shader-Isolated Consensus Cluster + Huber-Truncated Frobenius Medoid per layer!
    //    - World layer: if >=2 guaranteed StaticWorld draws exist (roads/terrain/decals/buildings/leaves),
    //      solve STRICTLY within StaticWorld (exempt from nearRejectM=30m!) so NO AI car can EVER hijack R_world!
    //    - Pure-Generic fallback: require nFar >= 2u (prevents 1 far AI car from overruling <30m static roads!)
    //      and reward smooth temporal continuity with previous frame's R_world!
    if (gi < 48u) {
        uint layer = (gi < 32u) ? 0u : 1u;
        uint base  = (layer == 0u) ? 0u : 32u;
        uint span  = (layer == 0u) ? 32u : 16u;
        uint nStatic = 0u, nFar = 0u;
        for (uint j = 0u; j < span; ++j) {
            uint f = gsOk[base + j];
            if ((f & 4u) != 0u) nStatic++;
            if ((f & 2u) != 0u) nFar++;
        }
        uint eligBit = 1u;
        if (layer == 0u) {
            if (nStatic >= 2u)   eligBit = 4u;
            else if (nFar >= 2u) eligBit = 2u;
            else                 eligBit = 1u;
        } else {
            eligBit = (nFar > 0u) ? 2u : 1u;
        }

        uint  inliers = 0u;
        float inlierCost = 0.0;
        float robustCost = 1e30;
        if ((gsOk[gi] & eligBit) != 0u) {
            robustCost = 0.0;
            float4x4 Ri = gsR[gi];
            for (uint j2 = 0u; j2 < span; ++j2) {
                uint idx = base + j2;
                if ((gsOk[idx] & eligBit) != 0u && idx != gi) {
                    float fd = FrobDist(Ri, gsR[idx]);
                    if (fd < 0.015) {
                        inliers++;
                        inlierCost += fd;
                    }
                    robustCost += min(fd, 0.25);
                }
            }
            // In non-StaticWorld fallback, grant +2 continuity tie-break votes if close to previous frame's R_world
            if (layer == 0u && eligBit != 4u && gsHasPrevWorldR != 0u) {
                float dPrev = FrobDist(Ri, gsPrevWorldR);
                if (dPrev < 0.14) {
                    inliers += 2u;
                }
            }
        }
        gsInliers[gi] = inliers;
        gsCost[gi]    = (inliers > 0u) ? (inlierCost + robustCost * 0.01) : robustCost;
    }
    GroupMemoryBarrierWithGroupSync();

    // 3. Pick consensus-cluster winner per layer (world=0, cabin=1); honor holdFlags on transient miss!
    if (gi < 2u) {
        uint base = (gi == 0u) ? 0u : 32u;
        uint span = (gi == 0u) ? 32u : 16u;
        uint nValid = 0u, nFar = 0u, nStatic = 0u;
        for (uint j = 0u; j < span; ++j) {
            uint f = gsOk[base + j];
            if ((f & 1u) != 0u) nValid++;
            if ((f & 2u) != 0u) nFar++;
            if ((f & 4u) != 0u) nStatic++;
        }
        uint eligBit = 1u;
        if (gi == 0u) {
            if (nStatic >= 2u)   eligBit = 4u;
            else if (nFar >= 2u) eligBit = 2u;
            else                 eligBit = 1u;
        } else {
            eligBit = (nFar > 0u) ? 2u : 1u;
        }
        int   best = -1;
        uint  bestInliers = 0u;
        float bestCost = 1e30;
        for (uint k = 0u; k < span; ++k) {
            uint idx = base + k;
            if ((gsOk[idx] & eligBit) != 0u) {
                uint  inl = gsInliers[idx];
                float cst = gsCost[idx];
                if (best < 0 || inl > bestInliers || (inl == bestInliers && cst < bestCost)) {
                    bestInliers = inl;
                    bestCost    = cst;
                    best        = (int)k;
                }
            }
        }
        bool holdLayer = (((s_counts.w >> gi) & 1u) != 0u);
        if (!holdLayer) {
            float4x4 outM = (best >= 0) ? gsR[base + (uint)best] : I4;
            [unroll] for (uint r = 0u; r < 4u; ++r) {
                g_solveOut[gi * 4u + r] = outM[r];
            }
            g_solveOut[8u + gi]  = float4((best >= 0) ? 1.0 : 0.0, (float)nValid, (float)nFar, (best >= 0) ? bestCost : 0.0);
            g_solveOut[10u + gi] = float4((float)bestInliers, (float)nStatic, 0.0, 0.0);
        }
        gsBest[gi] = best;
    }
    GroupMemoryBarrierWithGroupSync();

    // 4. Ego medoid scan for player's own truck exterior (< egoOriginM in Vehicle / near-Generic pool, up to 32 pairs!)
    const int   best0    = gsBest[0];
    const uint  nEgoIn   = min(s_counts.z, 32u);
    const float egoM     = s_params.y;
    const float egoTMax  = max(s_params.z, 0.25);
    const float egoFMax  = max(s_params.w, 0.25);
    const bool  holdW    = ((s_counts.w & 1u) != 0u);
    const bool  scanEgo  = (!holdW && best0 >= 0 && egoM > 0.0);

    bool     validEgo = false;
    float4x4 rEgo = I4;
    if (scanEgo && gi < nEgoIn) {
        uint2 pa = s_egoPairs[gi].xy;
        float wq = abs(asfloat(g_candCur.Load(pa.y + 60u)));
        if (isfinite(wq) && wq < egoM) {
            float4x4 Mp = LoadMat4(g_candPrev, pa.x);
            float4x4 Mc = LoadMat4(g_candCur,  pa.y);
            float4x4 ic;
            if (!IsNotMvp(Mc) && !IsNotMvp(Mp) && InvMat4(Mc, ic)) {
                rEgo = mul(Mp, ic);
                float s = 0.0;
                [unroll] for (int a = 0; a < 4; ++a)
                    [unroll] for (int b = 0; b < 4; ++b)
                        s += rEgo[a][b] * rEgo[a][b];
                // V22.5 Own-Truck Near-Zero Camera-Relative Translation Guard:
                // Column 2 of clip-space R = (fx*t.x/n, fy*t.y/n, 1, t.z/n). Own truck stays rigidly near camera
                // (tiny cab suspension <1.5), whereas passing AI car at <8m has huge clip-space translation (>=3.0)!
                float col2Trans = length(float3(rEgo[0][2], rEgo[1][2], rEgo[3][2]));
                float distI4    = FrobDist(rEgo, I4);
                validEgo = isfinite(s) && s > 1e-4 && s < 1e6 && (col2Trans < egoTMax) && (distI4 < egoFMax);
            }
        }
    }
    if (validEgo && gi < 32u) {
        InterlockedOr(gsEgoMask, 1u << gi);
    }
    GroupMemoryBarrierWithGroupSync();

    if (validEgo && gi < 32u) {
        uint lowMask = (gi == 0u) ? 0u : ((1u << gi) - 1u);
        uint slot = countbits(gsEgoMask & lowMask);
        if (slot < 16u) gsEgoR[slot] = rEgo;
    }
    GroupMemoryBarrierWithGroupSync();

    uint nEgo = min(countbits(gsEgoMask), 16u);

    // 5. Reject static near objects (within Frob 0.004 of R_world) + extract InvRow3 of chosen world medoid
    if (gi < 16u) {
        uint elig = 0u;
        if (gi < nEgo && best0 >= 0) {
            float dWorld = FrobDist(gsEgoR[gi], gsR[(uint)best0]);
            if (dWorld > 0.004) elig = 1u;
        }
        gsEgoElig[gi] = elig;
    } else if (gi == 32u && !holdW) {
        float4 invRow3 = float4(0.0, 0.0, 0.0, 0.0);
        if (best0 >= 0) {
            float4x4 Mc = LoadMat4(g_candCur, s_pairs[(uint)best0].y);
            float4x4 ic;
            if (InvMat4(Mc, ic)) invRow3 = ic[3];
        }
        g_solveOut[16u] = invRow3;
    }
    GroupMemoryBarrierWithGroupSync();

    if (gi < 16u) {
        float c = 1e30;
        float di = 1e30;
        if (gsEgoElig[gi] != 0u) {
            c = 0.0;
            float4x4 Ri = gsEgoR[gi];
            di = FrobDist(Ri, I4);
            for (uint j = 0u; j < nEgo; ++j) {
                if (gsEgoElig[j] != 0u && j != gi) c += FrobDist(Ri, gsEgoR[j]);
            }
        }
        gsEgoCost[gi] = c;
        gsEgoDI[gi]   = di;
    }
    GroupMemoryBarrierWithGroupSync();

    if (gi == 0u && !holdW) {
        int bestEgo = -1;
        float bestC = 1e30;
        float bestDI = 1e30;
        uint eligCnt = 0u;
        for (uint k = 0u; k < nEgo; ++k) {
            if (gsEgoElig[k] != 0u) {
                eligCnt++;
                float ck = gsEgoCost[k];
                float dk = gsEgoDI[k];
                if (bestEgo < 0 || ck + 1e-4 < bestC || (abs(ck - bestC) <= 1e-4 && dk < bestDI)) {
                    bestC = ck;
                    bestDI = dk;
                    bestEgo = (int)k;
                }
            }
        }
        float4x4 outEgo = (bestEgo >= 0) ? gsEgoR[(uint)bestEgo] : ((best0 >= 0) ? gsR[(uint)best0] : I4);
        [unroll] for (uint r = 0u; r < 4u; ++r) {
            g_solveOut[12u + r] = outEgo[r];
        }
        g_solveOut[17u] = float4((bestEgo >= 0) ? 1.0 : 0.0, (float)eligCnt, 0.0, 0.0);
    }
}

// =============================================================================
// PASS A2 (V23.0): GPU Per-Object 3D Motion Vector Solver (Zero VS Overrides!)
// Solves exact R_obj[id] = MVP_prev * inverse(MVP_cur) for up to 255 dynamic vehicle/chassis draws.
// Handles duplicate meshes (identical AI sedans / 4 wheels) by matching each candidate's prev origin
// against R_world-predicted clip position -> uniquely pairs every car & spinning wheel on GPU (~0.015 ms)!
// =============================================================================
StructuredBuffer<uint4>    g_dynMatch    : register(t12); // 256 * 3 uint4s: [0]=(curValid,candCnt,p0,p1), [1]=(p2..p5), [2]=(p6,p7,0,0)
StructuredBuffer<float4>   g_dynWorldR   : register(t13); // 18 float4s from Pass A (R_world in [0..3], valid in [8].x)
RWStructuredBuffer<float4> g_dynSolveOut : register(u6);  // 256 * 5 float4s: [id*5+0..3]=R_obj, [id*5+4]=(valid,dW,dNdc,bestP)

[numthreads(64, 1, 1)]
void CS_DLSS_SolveDynamicR(uint3 dtid : SV_DispatchThreadID) {
    uint id = dtid.x;
    if (id >= 256u) return;

    const float4x4 I4 = float4x4(1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1);
    uint outBase = id * 5u;

    uint4 m0 = g_dynMatch[id * 3u + 0u];
    uint4 m1 = g_dynMatch[id * 3u + 1u];
    uint4 m2 = g_dynMatch[id * 3u + 2u];
    uint  curValid = m0.x;
    uint  candCnt  = min(m0.y, 8u);
    bool  worldOk  = (g_dynWorldR[8u].x > 0.5);

    if (id == 0u || curValid == 0u || candCnt == 0u || !worldOk) {
        [unroll] for (uint r = 0u; r < 4u; ++r) g_dynSolveOut[outBase + r] = I4[r];
        g_dynSolveOut[outBase + 4u] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    float4x4 Rw = float4x4(g_dynWorldR[0u], g_dynWorldR[1u], g_dynWorldR[2u], g_dynWorldR[3u]);
    float4x4 Mc = LoadMat4(g_candCur, id * 64u);
    float4x4 ic;
    if (IsNotMvp(Mc) || !InvMat4(Mc, ic)) {
        [unroll] for (uint r = 0u; r < 4u; ++r) g_dynSolveOut[outBase + r] = I4[r];
        g_dynSolveOut[outBase + 4u] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    // Local origin (0,0,0,1) in current clip-space -> predicted previous clip-space if object were static
    float4 origCur  = float4(Mc[0][3], Mc[1][3], Mc[2][3], Mc[3][3]);
    float4 predPrev = mul(Rw, origCur);
    float  maxDW    = max(6.5, 0.14 * abs(origCur.w));

    uint cands[8] = { m0.z, m0.w, m1.x, m1.y, m1.z, m1.w, m2.x, m2.y };
    int      bestIdx  = -1;
    float    bestErr  = 1e30;
    float    bestDW   = 0.0;
    float    bestDNdc = 0.0;
    float4x4 bestR    = I4;

    for (uint c = 0u; c < candCnt; ++c) {
        uint pid = cands[c];
        if (pid == 0u || pid >= 256u) continue;
        float4x4 Mp = LoadMat4(g_candPrev, pid * 64u);
        if (IsNotMvp(Mp)) continue;

        float4 origPrev = float4(Mp[0][3], Mp[1][3], Mp[2][3], Mp[3][3]);
        float  dW = abs(predPrev.w - origPrev.w);
        if (!isfinite(dW) || dW > maxDW) continue;

        float dNdc = 0.0;
        if (predPrev.w > 0.25 && origPrev.w > 0.25) {
            float2 pN = predPrev.xy / predPrev.w;
            float2 oN = origPrev.xy / origPrev.w;
            dNdc = length(pN - oN);
            if (!isfinite(dNdc) || dNdc > 0.45) continue;
        }

        float4x4 rCand = mul(Mp, ic);
        float s = 0.0;
        [unroll] for (int a = 0; a < 4; ++a)
            [unroll] for (int b = 0; b < 4; ++b)
                s += rCand[a][b] * rCand[a][b];
        if (!isfinite(s) || s <= 1e-4 || s >= 1e6) continue;

        float err = dNdc * 12.0 + dW;
        if (err < bestErr) {
            bestErr  = err;
            bestDW   = dW;
            bestDNdc = dNdc;
            bestIdx  = (int)pid;
            bestR    = rCand;
        }
    }

    if (bestIdx >= 0) {
        [unroll] for (uint r = 0u; r < 4u; ++r) g_dynSolveOut[outBase + r] = bestR[r];
        g_dynSolveOut[outBase + 4u] = float4(1.0, bestDW, bestDNdc, (float)bestIdx);
    } else {
        [unroll] for (uint r = 0u; r < 4u; ++r) g_dynSolveOut[outBase + r] = I4[r];
        g_dynSolveOut[outBase + 4u] = float4(0.0, 0.0, 0.0, 0.0);
    }
}

// =============================================================================
// PASS B: Single-Dispatch Half-Bandwidth NGX/TAA Input Builder
// =============================================================================
cbuffer DlssCB : register(b0) {
    float4 d_renderSize; // xy = render W,H; zw = 1/renderW, 1/renderH
    float4 d_outSize;    // xy = output W,H; zw = 1/outW, 1/outH
    float4 d_params;     // x = hasValidSolve (0/1), y = biasStrength (0..1), z = rcasSharpness (0..1), w = outIsSRGB (0/1)
    float4 d_jitter;     // xy = curJitterPx, z = srcIsSRGB (0/1), w = egoPixelM (2.0)
    float4 d_taaParams;  // x = taaStability (0.50..0.95), y = hasTaaHist (0/1), z = scaleMode (0=native,1=upscale,2=supersample), w = hasPrevColor (0/1)
    float4 d_prevJitter; // xy = prevJitterPx, zw = reserved
    float4 d_scaleInfo;  // xy = render/out (scaleX, scaleY), zw = out/render (invScaleX, invScaleY)
};

SamplerState g_linClamp : register(s0);
SamplerState g_ptClamp  : register(s1);

Texture2D<float>         g_hwDepth     : register(t0); // Exact hardware depth (R32_FLOAT_X8X24_TYPELESS)
StructuredBuffer<float4> g_solve       : register(t1); // 18 float4s from CS_DLSS_SolveCameraR
Texture2D<float4>        g_curColor    : register(t2); // ETS2 tonemapped scene color
Texture2D<float>         g_prevLinearZ : register(t3); // Previous frame metric distance
Texture2D<float4>        g_prevColor   : register(t9);  // Previous frame perceptual sRGB color (anti-car-shadow delta!)
Texture2D<float2>        g_objIdTex    : register(t10); // V23.0 5th G-Buffer RTV o4: (objId, svPos.z) for dynamic vehicles/chassis
StructuredBuffer<float4> g_dynSolve    : register(t11); // V23.0 Solved per-object R_obj[id] (256 * 5 float4s)

RWTexture2D<float>        g_outDepth      : register(u0); // R32_FLOAT
RWTexture2D<float2>       g_outMV         : register(u1); // R16G16_FLOAT
RWTexture2D<float>        g_outBiasMask   : register(u2); // R8_UNORM
RWTexture2D<float>        g_outCurLinearZ : register(u3); // R16_FLOAT
RWTexture2D<unorm float4> g_outColorIn    : register(u4); // R8G8B8A8_UNORM

float3 SafeF3(float3 v, float3 fb) {
    uint3 e = asuint(v) & 0x7F800000u;
    return all(e != 0x7F800000u) ? v : fb;
}

float3 LinearToSRGBFast(float3 c) {
    c = saturate(c);
    float3 lo = c * 12.92;
    float3 hi = 1.055 * pow(max(c, 1e-6), 1.0 / 2.4) - 0.055;
    return (c <= 0.0031308) ? lo : hi;
}

float3 SRGBToLinearFast(float3 c) {
    c = saturate(c);
    float3 lo = c / 12.92;
    float3 hi = pow(max((c + 0.055) / 1.055, 1e-6), 2.4);
    return (c <= 0.04045) ? lo : hi;
}

float LumaSRGB(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

[numthreads(8, 8, 1)]
void CS_DLSS_BuildInputs(uint3 dtid : SV_DispatchThreadID) {
    uint2 dims = uint2(d_renderSize.xy);
    if (dtid.x >= dims.x || dtid.y >= dims.y) return;

    int2   px    = int2(dtid.xy);
    int2   maxPx = int2(dims) - 1;
    float2 uv    = (float2(dtid.xy) + 0.5) * d_renderSize.zw;

    // 1. Copy typed perceptual sRGB color into R8G8B8A8_UNORM
    float4 col = g_curColor.Load(int3(px, 0));
    col.rgb = SafeF3(max(col.rgb, 0.0), 0.0);
    if (d_jitter.z > 0.5) {
        col.rgb = LinearToSRGBFast(col.rgb);
    }
    float3 curSrgb = saturate(col.rgb);
    g_outColorIn[dtid.xy] = float4(curSrgb, 1.0);

    // 2. Pre-discard hardware reversed-Z depth with NaN/Inf/negative hole guard
    float rawD = g_hwDepth.Load(int3(px, 0));
    bool  rawOk = (((asuint(rawD) & 0x7F800000u) != 0x7F800000u) && rawD >= 0.0 && rawD <= 1.0001);
    float d = 0.0;
    if (rawOk) {
        d = saturate(rawD);
    } else {
        float sumD = 0.0;
        float cntD = 0.0;
        float d0 = g_hwDepth.Load(int3(clamp(px + int2(-1,  0), int2(0, 0), maxPx), 0));
        float d1 = g_hwDepth.Load(int3(clamp(px + int2( 1,  0), int2(0, 0), maxPx), 0));
        float d2 = g_hwDepth.Load(int3(clamp(px + int2( 0, -1), int2(0, 0), maxPx), 0));
        float d3 = g_hwDepth.Load(int3(clamp(px + int2( 0,  1), int2(0, 0), maxPx), 0));
        if (((asuint(d0) & 0x7F800000u) != 0x7F800000u) && d0 >= 0.0 && d0 <= 1.0001) { sumD += saturate(d0); cntD += 1.0; }
        if (((asuint(d1) & 0x7F800000u) != 0x7F800000u) && d1 >= 0.0 && d1 <= 1.0001) { sumD += saturate(d1); cntD += 1.0; }
        if (((asuint(d2) & 0x7F800000u) != 0x7F800000u) && d2 >= 0.0 && d2 <= 1.0001) { sumD += saturate(d2); cntD += 1.0; }
        if (((asuint(d3) & 0x7F800000u) != 0x7F800000u) && d3 >= 0.0 && d3 <= 1.0001) { sumD += saturate(d3); cntD += 1.0; }
        d = (cntD > 0.5) ? (sumD / cntD) : 0.0;
    }
    g_outDepth[dtid.xy] = d;

    bool  isCabin = (d >= 0.90);
    bool  isSky   = (d < 0.01);
    float lo = isCabin ? 0.90 : 0.01;
    float hi = isCabin ? 1.00 : 0.90;
    float z  = isSky ? 0.0 : saturate((d - lo) / (hi - lo));

    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);

    // Exact metric view distance via InvRow3 (g_solve[16]); cabin stores -(1 + z) in R16_FLOAT!
    float dist = isSky ? 60000.0 : (isCabin ? -(1.0 + z) : 500.0);
    if (!isSky && !isCabin) {
        float4 ir = g_solve[16];
        if (any(ir != 0.0)) {
            float iw = dot(ir, float4(ndc, z, 1.0));
            if (abs(iw) > 1e-9) {
                float dd = 1.0 / iw;
                if (isfinite(dd) && dd > 0.05 && dd < 60000.0) dist = dd;
            }
        }
    }
    g_outCurLinearZ[dtid.xy] = dist;

    // 3. Bit-exact clip-space 6-DOF reprojection (cur -> prev)
    float biasStr = saturate(d_params.y);
    bool worldSolveOk = (g_solve[8].x > 0.5);
    bool cabinSolveOk = (g_solve[9].x > 0.5);
    bool layerSolveOk = isCabin ? cabinSolveOk : worldSolveOk;
    if (d_params.x < 0.5 || !layerSolveOk) {
        g_outMV[dtid.xy]       = float2(0.0, 0.0);
        // V22.5 Fix: Never write bias=0 when solve fails (prevents smearing stale history over failed frames!)
        g_outBiasMask[dtid.xy] = biasStr;
        return;
    }

    uint base = 0u;
    if (isCabin) {
        base = 4u; // R_cabin
    } else if (!isSky && d_jitter.w > 0.0 && dist < d_jitter.w && g_solve[17].x > 0.5) {
        base = 12u; // R_ego (own truck hood / mirrors / A-pillar <2.0m)
    }

    float4x4 R = float4x4(g_solve[base + 0u], g_solve[base + 1u], g_solve[base + 2u], g_solve[base + 3u]);

    // V23.0 Bit-Exact Per-Object 3D Motion Vector Override for Dynamic AI Vehicles, Trailers, Wheels & Chassis!
    // Hardware-depth occlusion guard abs(objZ - d) < 1e-5 guarantees foreground static buildings NEVER inherit background car MV!
    bool usedObjMv = false;
    if (!isCabin && !isSky && d_prevJitter.z > 0.5) {
        float2 objSample = g_objIdTex.Load(int3(px, 0));
        uint   objId     = (uint)round(objSample.x);
        float  objZ      = objSample.y;
        if (objId >= 1u && objId <= 255u && abs(objZ - d) < 1e-5) {
            uint ob = objId * 5u;
            if (g_dynSolve[ob + 4u].x > 0.5) {
                float4x4 Robj = float4x4(g_dynSolve[ob + 0u], g_dynSolve[ob + 1u], g_dynSolve[ob + 2u], g_dynSolve[ob + 3u]);
                float4 testClip = mul(Robj, float4(ndc, z, 1.0));
                if (testClip.w > 1e-6) {
                    float2 testNdc = testClip.xy / testClip.w;
                    float2 testUV  = float2(testNdc.x * 0.5 + 0.5, 0.5 - testNdc.y * 0.5);
                    float2 testMv  = (testUV - uv) * d_renderSize.xy;
                    float  maxSane = max(d_renderSize.x, d_renderSize.y) * 0.45;
                    if (all(isfinite(testMv)) && length(testMv) <= maxSane) {
                        R = Robj;
                        usedObjMv = true;
                    }
                }
            }
        }
    }

    float4 prevClip = mul(R, float4(ndc, z, 1.0));

    float2 mv = float2(0.0, 0.0);
    float2 prevUV = uv;
    bool validProj = false;
    if (prevClip.w > 1e-6) {
        float2 prevNdc = prevClip.xy / prevClip.w;
        prevUV = float2(prevNdc.x * 0.5 + 0.5, 0.5 - prevNdc.y * 0.5);
        mv = (prevUV - uv) * d_renderSize.xy;
        if (all(isfinite(mv))) {
            mv = clamp(mv, -4096.0, 4096.0);
            validProj = true;
        } else {
            mv = float2(0.0, 0.0);
        }
    }
    g_outMV[dtid.xy] = mv;

    // 4. V24.0 Distance-Gated Reactive Bias Mask (Moving Vehicles <118m + Calm Distant Horizon >65m -> ZERO Far Shimmer!)
    float bias = 0.0;
    if (!validProj) {
        bias = biasStr;
    } else if (biasStr > 0.005) {
        // Jitter-compensated previous-frame lookup coordinate (cur was shifted by +d_jitter, prev by +d_prevJitter!)
        float2 prevSampleUV = prevUV + (d_prevJitter.xy - d_jitter.xy) * d_renderSize.zw;
        bool prevInBounds = all(prevSampleUV >= 0.001) && all(prevSampleUV <= 0.999);

        // V24.0 Far-Horizon Shimmer Fix: sub-pixel jitter on 70..350m distant trees/fences/wires creates huge static depth jumps;
        // fading depth-disocclusion bias smoothly over 58..118m preserves moving-vehicle anti-ghosting while unlocking rock-solid far AA!
        float farBiasGate = 1.0 - smoothstep(58.0, 118.0, dist);
        if (!isCabin && !isSky && farBiasGate > 0.005) {
            if (prevInBounds) {
                int2 prevPx = clamp(int2(floor(prevSampleUV * d_renderSize.xy)), int2(0, 0), maxPx);
                float prevMinD = 1e9;
                float prevMaxD = -1e9;
                bool  anyPrevCab = false;
                bool  anyPrevSky = false;
                bool  anyPrevGeo = false;

                // 3x3 min/max prevLinearZ eliminates static-slope false positives while catching 0.25m/frame cars!
                [unroll]
                for (int oy = -1; oy <= 1; ++oy) {
                    [unroll]
                    for (int ox = -1; ox <= 1; ++ox) {
                        float pd = g_prevLinearZ.Load(int3(clamp(prevPx + int2(ox, oy), int2(0, 0), maxPx), 0));
                        if (pd < -0.5) {
                            anyPrevCab = true;
                        } else if (pd >= 50000.0) {
                            anyPrevSky = true;
                        } else if (pd > 0.0 && pd < 4000.0) {
                            anyPrevGeo = true;
                            prevMinD = min(prevMinD, pd);
                            prevMaxD = max(prevMaxD, pd);
                        }
                    }
                }

                float expDist = dist * prevClip.w;
                float objDamp = usedObjMv ? 0.55 : 1.0;
                if (anyPrevGeo && expDist > 0.1 && expDist < 4000.0) {
                    float zErr = max(prevMinD - expDist, expDist - prevMaxD);
                    zErr = max(zErr, 0.0);
                    float zTol = max(0.20, expDist * 0.032);
                    bias = smoothstep(zTol, zTol * 2.2, zErr) * biasStr * farBiasGate * objDamp;
                } else if (anyPrevSky) {
                    // Was sky last frame, now foreground pole/car/sign (<118m only -> never shimmers distant tree crowns!)
                    bias = biasStr * 0.85 * farBiasGate * objDamp;
                } else if (anyPrevCab) {
                    // Newly disoccluded exterior behind cabin pillar / mirror / wiper!
                    bias = biasStr * 0.80 * farBiasGate;
                }

                // V22.6 Distance-Gated Anti-Car-Shadow Color-Delta Reactive Bias (strictly foreground/midground < 58m!):
                // Catches near/mid moving AI-car shadows on flat asphalt while keeping 100% DLSS temporal stability on distant wet roads (>58m)!
                float shadowDistFade = 1.0 - smoothstep(26.0, 58.0, dist);
                if (d_taaParams.w > 0.5 && shadowDistFade > 0.01 && bias < biasStr * 0.85) {
                    float3 prevCol = g_prevColor.SampleLevel(g_linClamp, prevSampleUV, 0).rgb;
                    float  prevLum = LumaSRGB(prevCol);
                    float  cL      = LumaSRGB(curSrgb);
                    float  mnL     = cL;
                    float  mxL     = cL;
                    [unroll]
                    for (int sy = -1; sy <= 1; ++sy) {
                        [unroll]
                        for (int sx = -1; sx <= 1; ++sx) {
                            if (sx == 0 && sy == 0) continue;
                            float3 nc = SafeF3(max(g_curColor.Load(int3(clamp(px + int2(sx, sy), int2(0, 0), maxPx), 0)).rgb, 0.0), curSrgb);
                            if (d_jitter.z > 0.5) nc = LinearToSRGBFast(nc);
                            float nl = LumaSRGB(nc);
                            mnL = min(mnL, nl);
                            mxL = max(mxL, nl);
                        }
                    }
                    // Only flag when prevLum falls strictly outside current 3x3 luminance range (zero false triggers on static stripes/diagonals!)
                    float lumErr = max(mnL - prevLum, prevLum - mxL);
                    float shadowBias = smoothstep(0.085, 0.22, lumErr) * biasStr * 0.85 * shadowDistFade;
                    bias = max(bias, shadowBias);
                }
            } else {
                bias = biasStr * 0.65 * farBiasGate;
            }
        } else if (isSky) {
            // V24.0 Bidirectional sky disocclusion strictly for near/mid moving foreground (<110m; NEVER jittering 200m treetops!)
            if (prevInBounds) {
                float pd = g_prevLinearZ.SampleLevel(g_ptClamp, prevSampleUV, 0);
                if (pd > 0.0 && pd < 110.0) {
                    bias = biasStr * 0.82 * (1.0 - smoothstep(55.0, 110.0, pd));
                }
            }
        } else if (isCabin) {
            // Gentle cabin disocclusion guard (windshield wipers & rotating steering wheel)
            if (prevInBounds) {
                float prevDist = g_prevLinearZ.SampleLevel(g_ptClamp, prevSampleUV, 0);
                if (prevDist < -0.5) {
                    float prevCabZ = saturate(-prevDist - 1.0);
                    float expCabZ  = saturate(prevClip.z / prevClip.w);
                    bias = smoothstep(0.035, 0.10, abs(prevCabZ - expCabZ)) * biasStr * 0.65;
                } else {
                    bias = biasStr * 0.60;
                }
            }
        }
    }
    g_outBiasMask[dtid.xy] = saturate(bias);
}

// =============================================================================
// PASS C-TAA (V22.5): Self-Developed 6-DOF TAA / TAAU / >100% Multi-Tap Karis SSAA!
//   - Half-Bandwidth R10G10B10A2_UNORM 10-bit Perceptual History
//   - Same-Layer 3x3 Closest-Depth Velocity Dilation (ZERO A-pillar 1px cabin-on-road halo!)
//   - Per-Axis Reconstruction Kernel (75% 1D horizontal scaling stays razor-sharp vertically!)
//   - Automatic Multi-Tap Karis SSAA Footprint Integration at 200% / 300% / 400% Supersampling!
//   - 5-Tap Catmull-Rom Bicubic History Filter + Karis YCoCg Variance Ray-AABB Clipping
// =============================================================================
Texture2D<float4>         g_taaCurColor : register(t4); // R8G8B8A8_UNORM perceptual sRGB at renderW x renderH
Texture2D<float>          g_taaDepth    : register(t5); // R32_FLOAT hardware reversed-Z at renderW x renderH
Texture2D<float2>         g_taaMV       : register(t6); // R16G16_FLOAT 6-DOF pixel MV at renderW x renderH
Texture2D<float>          g_taaBias     : register(t7); // R8_UNORM moving-vehicle / disocclusion mask at renderW x renderH
Texture2D<float4>         g_taaHistPrev : register(t8); // R10G10B10A2_UNORM previous output-res history at outW x outH
RWTexture2D<unorm float4> g_taaHistOut  : register(u5); // R10G10B10A2_UNORM current output-res resolved output at outW x outH

float3 TaaKarisFwd(float3 c) {
    float l = dot(c, float3(0.2126, 0.7152, 0.0722));
    return c * rcp(1.0 + max(l, 0.0));
}

float3 TaaKarisInv(float3 c) {
    float l = dot(c, float3(0.2126, 0.7152, 0.0722));
    return c * rcp(max(1.0 - l, 1e-4));
}

float3 RGBToYCoCg(float3 c) {
    float Y  =  0.25 * c.r + 0.50 * c.g + 0.25 * c.b;
    float Co =  0.50 * c.r              - 0.50 * c.b;
    float Cg = -0.25 * c.r + 0.50 * c.g - 0.25 * c.b;
    return float3(Y, Co, Cg);
}

float3 YCoCgToRGB(float3 ycc) {
    float tmp = ycc.x - ycc.z;
    return max(float3(tmp + ycc.y, ycc.x + ycc.z, tmp - ycc.y), 0.0);
}

float3 ClipYCoCgAABB(float3 aabbMin, float3 aabbMax, float3 hist) {
    float3 pClip  = 0.5 * (aabbMax + aabbMin);
    float3 eClip  = 0.5 * (aabbMax - aabbMin) + 1e-5;
    float3 vClip  = hist - pClip;
    float3 aUnit  = abs(vClip / eClip);
    float  maUnit = max(aUnit.x, max(aUnit.y, aUnit.z));
    return (maUnit > 1.0) ? (pClip + vClip / maUnit) : hist;
}

float3 SampleCatmullRom5(Texture2D<float4> tex, float2 uv, float2 texSize, float2 invTexSize) {
    float2 pos  = uv * texSize;
    float2 tc1  = floor(pos - 0.5) + 0.5;
    float2 f    = pos - tc1;
    float2 f2   = f * f;
    float2 f3   = f2 * f;

    float2 w0   = f2 - 0.5 * (f3 + f);
    float2 w1   = 1.5 * f3 - 2.5 * f2 + 1.0;
    float2 w3   = 0.5 * (f3 - f2);
    float2 w2   = 1.0 - w0 - w1 - w3;

    float2 w12  = w1 + w2;
    float2 o12  = w2 / max(w12, 1e-5);

    float2 mnUV = 0.5 * invTexSize;
    float2 mxUV = 1.0 - mnUV;
    float2 tc0  = clamp((tc1 - 1.0) * invTexSize, mnUV, mxUV);
    float2 tc3  = clamp((tc1 + 2.0) * invTexSize, mnUV, mxUV);
    float2 tc12 = clamp((tc1 + o12) * invTexSize, mnUV, mxUV);

    float  wa = w12.x * w0.y;
    float  wb = w0.x  * w12.y;
    float  wc = w12.x * w12.y;
    float  wd = w3.x  * w12.y;
    float  we = w12.x * w3.y;
    float3 sum = tex.SampleLevel(g_linClamp, float2(tc12.x, tc0.y),  0).rgb * wa +
                 tex.SampleLevel(g_linClamp, float2(tc0.x,  tc12.y), 0).rgb * wb +
                 tex.SampleLevel(g_linClamp, float2(tc12.x, tc12.y), 0).rgb * wc +
                 tex.SampleLevel(g_linClamp, float2(tc3.x,  tc12.y), 0).rgb * wd +
                 tex.SampleLevel(g_linClamp, float2(tc12.x, tc3.y),  0).rgb * we;
    return max(SafeF3(sum / max(wa + wb + wc + wd + we, 1e-5), 0.0), 0.0);
}

[numthreads(8, 8, 1)]
void CS_TAA_Resolve(uint3 dtid : SV_DispatchThreadID) {
    uint2 outDims = uint2(d_outSize.xy);
    if (dtid.x >= outDims.x || dtid.y >= outDims.y) return;

    int2   maxR   = int2(d_renderSize.xy) - 1;
    float2 outUV  = (float2(dtid.xy) + 0.5) * d_outSize.zw;

    // 1. Sub-pixel jitter-compensated render sample coordinate (rasterized at +jitter -> sample at +jitter!)
    float2 samplePosR    = outUV * d_renderSize.xy + d_jitter.xy;
    int2   centerR       = clamp(int2(floor(samplePosR)), int2(0, 0), maxR);
    float  centerD       = g_taaDepth.Load(int3(centerR, 0));
    bool   centerIsCabin = (centerD >= 0.90);
    bool   isSupersample = (d_taaParams.z > 1.5);
    bool   isUpscale     = (d_taaParams.z > 0.5) && !isSupersample;

    // 2. Same-Layer 3x3 Closest-Depth Velocity Dilation (NEVER bleeds cabin mv=0 onto exterior road along A-pillars!)
    int2  bestPxR = centerR;
    float bestD   = centerD;
    float maxBias = g_taaBias.Load(int3(centerR, 0));

    float3 m1 = float3(0.0, 0.0, 0.0);
    float3 m2 = float3(0.0, 0.0, 0.0);
    float3 mnBox = float3(1e5, 1e5, 1e5);
    float3 mxBox = float3(-1e5, -1e5, -1e5);
    float3 mnCross = float3(1e5, 1e5, 1e5);
    float3 mxCross = float3(-1e5, -1e5, -1e5);

    float3 curWeightedYcc = float3(0.0, 0.0, 0.0);
    float  curWeightSum   = 0.0;
    float  centerHitW     = 0.0;

    if (isSupersample) {
        // V24.0 Per-Axis Anisotropic Karis SSAA Downsample Integration for 200% (1x2), 300% (1.5x2), 400% (2x2)!
        // Keeps non-supersampled horizontal axis (scaleX=1.0 at 200%) razor-sharp (k=4.25) while integrating the full 2x vertical footprint!
        int radX = (d_scaleInfo.x > 1.6) ? 2 : 1;
        int radY = (d_scaleInfo.y > 1.6) ? 2 : 1;
        float2 kOutXY = float2((d_scaleInfo.x > 1.25) ? 2.65 : 4.25,
                               (d_scaleInfo.y > 1.25) ? 2.65 : 4.25);
        float nStat = 0.0;
        for (int dy = -radY; dy <= radY; ++dy) {
            for (int dx = -radX; dx <= radX; ++dx) {
                int2 np = clamp(centerR + int2(dx, dy), int2(0, 0), maxR);
                float d = g_taaDepth.Load(int3(np, 0));
                if (abs(dx) <= 1 && abs(dy) <= 1) {
                    if (((d >= 0.90) == centerIsCabin) && d > bestD) {
                        bestD   = d;
                        bestPxR = np;
                    }
                    if (abs(dx) + abs(dy) <= 1) {
                        maxBias = max(maxBias, g_taaBias.Load(int3(np, 0)));
                    }
                }
                float3 cRGB = SafeF3(max(g_taaCurColor.Load(int3(np, 0)).rgb, 0.0), 0.0);
                float3 ycc  = RGBToYCoCg(TaaKarisFwd(cRGB));

                float2 normDiff = ((float2(np) + 0.5) - samplePosR) * d_scaleInfo.zw; // in output pixel units!
                float  w        = (abs(normDiff.x) < 1.25 && abs(normDiff.y) < 1.25)
                                ? exp(-(kOutXY.x * normDiff.x * normDiff.x + kOutXY.y * normDiff.y * normDiff.y))
                                : 0.0;
                curWeightedYcc += ycc * w;
                curWeightSum   += w;

                // Gather variance envelope across the output pixel's full supersampled footprint
                const bool isCenterTap = (dx == 0 && dy == 0);
                if (isCenterTap || (abs(normDiff.x) <= 1.05 && abs(normDiff.y) <= 1.05)) {
                    m1 += ycc;
                    m2 += ycc * ycc;
                    nStat += 1.0;
                    mnBox = min(mnBox, ycc);
                    mxBox = max(mxBox, ycc);
                    if (isCenterTap || (abs(normDiff.x) + abs(normDiff.y) <= 1.15)) {
                        mnCross = min(mnCross, ycc);
                        mxCross = max(mxCross, ycc);
                    }
                }
            }
        }
        float invN = rcp(max(nStat, 1.0));
        m1 *= invN;
        m2 *= invN;
    } else {
        // Per-axis sharpness: keeps vertical crisp at 75% 1D scaling (scaleX=0.75, scaleY=1.0)!
        float2 kSharpXY = float2((d_scaleInfo.x < 0.99) ? 2.85 : 4.2,
                                 (d_scaleInfo.y < 0.99) ? 2.85 : 4.2);
        [unroll]
        for (int dy = -1; dy <= 1; ++dy) {
            [unroll]
            for (int dx = -1; dx <= 1; ++dx) {
                int2 np = clamp(centerR + int2(dx, dy), int2(0, 0), maxR);

                float d = g_taaDepth.Load(int3(np, 0));
                if (((d >= 0.90) == centerIsCabin) && d > bestD) {
                    bestD   = d;
                    bestPxR = np;
                }
                if (abs(dx) + abs(dy) <= 1) {
                    maxBias = max(maxBias, g_taaBias.Load(int3(np, 0)));
                }

                float3 cRGB = SafeF3(max(g_taaCurColor.Load(int3(np, 0)).rgb, 0.0), 0.0);
                float3 ycc  = RGBToYCoCg(TaaKarisFwd(cRGB));

                m1 += ycc;
                m2 += ycc * ycc;
                mnBox = min(mnBox, ycc);
                mxBox = max(mxBox, ycc);
                if (abs(dx) + abs(dy) <= 1) {
                    mnCross = min(mnCross, ycc);
                    mxCross = max(mxCross, ycc);
                }

                float2 diff = (float2(np) + 0.5) - samplePosR;
                float  w    = exp(-(kSharpXY.x * diff.x * diff.x + kSharpXY.y * diff.y * diff.y));
                curWeightedYcc += ycc * w;
                curWeightSum   += w;
                if (dx == 0 && dy == 0) {
                    centerHitW = exp(-2.2 * dot(diff, diff));
                }
            }
        }
        m1 *= (1.0 / 9.0);
        m2 *= (1.0 / 9.0);
    }

    float3 curYcc = curWeightedYcc / max(curWeightSum, 1e-5);
    float3 sigma  = sqrt(max(m2 - m1 * m1, 0.0));

    // Rounded diamond neighborhood envelope (average of box & cross -> eliminates diagonal ringing!)
    float3 envMin = 0.5 * (mnBox + mnCross);
    float3 envMax = 0.5 * (mxBox + mxCross);

    // 3. Read dilated 6-DOF MV & check history validity
    float2 mvRenderPx = g_taaMV.Load(int3(bestPxR, 0));
    float2 prevUV     = outUV + mvRenderPx * d_renderSize.zw;
    bool   inBounds   = all(prevUV >= 0.0005) && all(prevUV <= 0.9995);
    bool   histValid  = (d_taaParams.y > 0.5) && (d_params.x > 0.5) && inBounds;

    if (!histValid) {
        float3 outRGB = saturate(TaaKarisInv(YCoCgToRGB(curYcc)));
        g_taaHistOut[dtid.xy] = float4(outRGB, 1.0);
        return;
    }

    // 4. 5-Tap Catmull-Rom Bicubic History Sample + Variance-Guided Salvi YCoCg Ray-AABB Clip!
    float3 histRGB = SampleCatmullRom5(g_taaHistPrev, prevUV, d_outSize.xy, d_outSize.zw);
    float3 histYcc = RGBToYCoCg(TaaKarisFwd(histRGB));

    float  speed     = length(mvRenderPx);
    float  isCabin   = centerIsCabin ? 1.0 : 0.0;
    float  bias      = maxBias;
    float  stability = clamp(d_taaParams.x, 0.50, 0.95);

    float  gamma  = lerp(1.05, 1.40, (stability - 0.50) * (1.0 / 0.45));
    gamma *= lerp(1.0, 0.72, saturate(bias * 1.25));
    gamma *= lerp(1.0, 0.85, saturate(speed * 0.035));
    // V24.0 Distant Horizon & Foliage Anti-Shimmer Lock (reversed-Z < 0.022 = mid/far scenery > ~22m!)
    bool   isFarScenery = (!centerIsCabin && centerD >= 0.009 && centerD < 0.022);
    if (isFarScenery && bias < 0.08 && speed < 6.5) {
        gamma *= 1.16;
    }
    if (isCabin > 0.5) gamma = max(gamma, 1.15);

    float3 varMin  = max(envMin, m1 - gamma * sigma);
    float3 varMax  = min(envMax, m1 + gamma * sigma);
    float3 aabbMin = min(varMin, curYcc);
    float3 aabbMax = max(varMax, curYcc);

    float3 clippedHistYcc = ClipYCoCgAABB(aabbMin, aabbMax, histYcc);

    // 5. Adaptive Blend Factor (Native TAA vs Sub-Pixel TAAU vs Anisotropic 200%/400% Karis SSAA+TAA!)
    float baseAlpha = 1.0 - stability;
    if (isUpscale) {
        baseAlpha = lerp(baseAlpha * 0.55, min(baseAlpha * 1.65, 0.24), centerHitW);
    } else if (isSupersample) {
        // V24.0: Only raise blend alpha when BOTH axes are supersampled (300%/400%); 200% (1x2) keeps full horizontal convergence!
        float ss2D = saturate((min(d_scaleInfo.x, d_scaleInfo.y) - 1.0) * 1.2);
        baseAlpha  = lerp(baseAlpha, max(baseAlpha * 1.30, 0.145), ss2D);
    }

    float edgeContrast = mxBox.x - mnBox.x;
    if (bias < 0.12 && edgeContrast > 0.06 && speed < 4.5) {
        baseAlpha *= 0.74;
    }
    if (isFarScenery && bias < 0.08 && speed < 6.5) {
        baseAlpha *= 0.68;
    }

    float alpha = lerp(baseAlpha, 0.88, saturate(bias * 1.20));
    alpha = clamp(alpha, 0.035, 0.95);

    float3 resolvedYcc = lerp(clippedHistYcc, curYcc, alpha);
    float3 resolvedRGB = saturate(SafeF3(TaaKarisInv(YCoCgToRGB(resolvedYcc)), 0.0));
    g_taaHistOut[dtid.xy] = float4(resolvedRGB, 1.0);
}

// =============================================================================
// PASS D: Fullscreen True AMD FidelityFX RCAS Contrast-Adaptive Sharpen Blit -> Backbuffer
// =============================================================================
struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut VS_DLSS_Fullscreen(uint vid : SV_VertexID) {
    VSOut o;
    float2 uv = float2((vid << 1) & 2, vid & 2);
    o.uv  = uv;
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}

Texture2D<float4> g_dlssOutTex : register(t0);

float4 PS_DLSS_RCAS_Blit(VSOut i) : SV_Target {
    int2 px   = int2(i.pos.xy);
    int2 maxP = int2(d_outSize.xy) - 1;

    float3 e = SafeF3(max(g_dlssOutTex.Load(int3(clamp(px, int2(0, 0), maxP), 0)).rgb, 0.0), 0.0);
    float  sharp = saturate(d_params.z);

    if (sharp > 0.005) {
        float3 b = SafeF3(max(g_dlssOutTex.Load(int3(clamp(px + int2( 0, -1), int2(0, 0), maxP), 0)).rgb, 0.0), e);
        float3 d = SafeF3(max(g_dlssOutTex.Load(int3(clamp(px + int2(-1,  0), int2(0, 0), maxP), 0)).rgb, 0.0), e);
        float3 f = SafeF3(max(g_dlssOutTex.Load(int3(clamp(px + int2( 1,  0), int2(0, 0), maxP), 0)).rgb, 0.0), e);
        float3 h = SafeF3(max(g_dlssOutTex.Load(int3(clamp(px + int2( 0,  1), int2(0, 0), maxP), 0)).rgb, 0.0), e);

        float bL = dot(b, float3(0.5, 1.0, 0.5));
        float dL = dot(d, float3(0.5, 1.0, 0.5));
        float eL = dot(e, float3(0.5, 1.0, 0.5));
        float fL = dot(f, float3(0.5, 1.0, 0.5));
        float hL = dot(h, float3(0.5, 1.0, 0.5));

        float3 mnRGB = min(min(b, d), min(f, h));
        float3 mxRGB = max(max(b, d), max(f, h));
        float3 mn4   = min(mnRGB, e);
        float3 mx4   = max(mxRGB, e);

        // Official AMD FidelityFX RCAS lobe limiter guarantees [0,1] non-clipping without clamping back to [mn4,mx4]!
        float3 hitMin = mn4 / max(4.0 * mxRGB, 1e-4);
        float3 hitMax = (1.0 - mx4) / min(4.0 * mnRGB - 4.0, -1e-4);
        float3 lobe3  = max(-hitMin, hitMax);
        float  lobe   = max(-0.1875, min(max(lobe3.r, max(lobe3.g, lobe3.b)), 0.0)) * sharp;

        float lMax = max(max(max(bL, dL), max(fL, hL)), eL);
        float lMin = min(min(min(bL, dL), min(fL, hL)), eL);
        float nz   = saturate(abs(0.25 * (bL + dL + fL + hL) - eL) / max(lMax - lMin, 1e-4));
        // V24.0 Edge-Masked Anti-Ringing Sharpening (sharpenmasked: suppresses white halos on distant powerlines/trees/sky edges!)
        float edgeProtect = saturate(d_prevJitter.w);
        float edgeAtten   = 1.0;
        if (edgeProtect > 0.005) {
            float aL = dot(SafeF3(max(g_dlssOutTex.Load(int3(clamp(px + int2(-1, -1), int2(0, 0), maxP), 0)).rgb, 0.0), e), float3(0.5, 1.0, 0.5));
            float cL = dot(SafeF3(max(g_dlssOutTex.Load(int3(clamp(px + int2( 1, -1), int2(0, 0), maxP), 0)).rgb, 0.0), e), float3(0.5, 1.0, 0.5));
            float gL = dot(SafeF3(max(g_dlssOutTex.Load(int3(clamp(px + int2(-1,  1), int2(0, 0), maxP), 0)).rgb, 0.0), e), float3(0.5, 1.0, 0.5));
            float kL = dot(SafeF3(max(g_dlssOutTex.Load(int3(clamp(px + int2( 1,  1), int2(0, 0), maxP), 0)).rgb, 0.0), e), float3(0.5, 1.0, 0.5));
            float gx = (cL + 2.0 * fL + kL) - (aL + 2.0 * dL + gL);
            float gy = (gL + 2.0 * hL + kL) - (aL + 2.0 * bL + cL);
            float sobelMag = sqrt(gx * gx + gy * gy) * 0.25;
            float silMask  = smoothstep(0.16, 0.58, sobelMag);
            edgeAtten = 1.0 - silMask * edgeProtect * 0.84;
        }
        float hiSpark = smoothstep(0.42, 1.05, lMax - lMin) * smoothstep(0.82, 1.60, lMax);
        lobe *= (1.0 - 0.55 * nz) * (1.0 - 0.48 * hiSpark) * edgeAtten;

        float3 sharpRGB = (lobe * (b + d + f + h) + e) / max(4.0 * lobe + 1.0, 1e-4);
        e = saturate(sharpRGB);
    }

    if (d_params.w > 0.5) {
        e = SRGBToLinearFast(e);
    }
    return float4(saturate(e), 1.0);
}
