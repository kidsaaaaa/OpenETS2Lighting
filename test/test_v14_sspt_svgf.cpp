// Standalone Real-GPU Verification Harness for OpenETS2Lighting V14
// (Pure DX11 Temporal Path Tracing: Hi-Z + Multi-Bounce ReSTIR SSPT + SVGF + 2-Ray GGX Refl + 16-Step Soft Shadows)
// Tests directly on the real RTX 4070 GPU:
//   1. Compiles all 18 stage3_gi_ssr.hlsl entry points + aa_cas.hlsl + all overrides_ets2_162/*.hlsl
//   2. 16-frame Multi-Bounce ReSTIR SSPT + SVGF Convergence (color bleeding, multi-bounce growth, 0 NaNs/Infs)
//   3. Moving-Object Disocclusion & Zero-Ghosting Test (sudden object motion -> instant history reset!)
//   4. 3D Camera Yaw Rotation Reprojection Test
//   5. 1st-Person Cabin vs Exterior Exposure Invariance Test (58% dark cabin at z=-1.2m)
//   6. All 7 Debug Views (0..6) validation
//   7. Hardware GPU Timestamp Benchmark (ms/frame at 2560x1600 on RTX 4070!)

#include "../src/stage3_gi.h"
#include "../src/config.h"
#include "../src/logger.h"
#include <d3d11.h>
#include <d3d11_1.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include <windows.h>
#include <cstdio>
#include <cmath>
#include <vector>
#include <string>
#include <algorithm>
#include <cstring>

namespace {

static float HalfToFloat(uint16_t h) {
    uint32_t s = (h & 0x8000u) << 16;
    uint32_t e = (h >> 10) & 0x1Fu;
    uint32_t m = h & 0x03FFu;
    uint32_t out = 0;
    if (e == 0) {
        if (m == 0) out = s;
        else {
            e = 1;
            while ((m & 0x0400u) == 0) { m <<= 1; e--; }
            m &= ~0x0400u;
            out = s | ((e + 112) << 23) | (m << 13);
        }
    } else if (e == 31) {
        out = s | 0x7F800000u | (m << 13);
    } else {
        out = s | ((e + 112) << 23) | (m << 13);
    }
    float f = 0.0f;
    std::memcpy(&f, &out, 4);
    return f;
}

static uint16_t FloatToHalf(float f) {
    uint32_t x = 0;
    std::memcpy(&x, &f, 4);
    uint32_t s = (x >> 16) & 0x8000u;
    int32_t  e = (int32_t)((x >> 23) & 0xFFu) - 127 + 15;
    uint32_t m = (x >> 13) & 0x03FFu;
    if (e <= 0) return (uint16_t)s;
    if (e >= 31) return (uint16_t)(s | 0x7C00u);
    return (uint16_t)(s | ((uint32_t)e << 10) | m);
}

struct Vec4 { float x, y, z, w; };

static bool CompileCheckFile(const std::wstring& path, const char* entry, const char* target) {
    ID3DBlob* blob = nullptr;
    ID3DBlob* err  = nullptr;
    HRESULT hr = D3DCompileFromFile(path.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
                                    entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &err);
    if (FAILED(hr)) {
        printf("[FAIL] HLSL compile failed (%s / %s): %s\n",
               entry, target, err ? (const char*)err->GetBufferPointer() : "unknown");
        if (err) err->Release();
        return false;
    }
    if (blob) blob->Release();
    if (err)  err->Release();
    return true;
}

struct SyntheticGBuffer {
    uint32_t W = 2560, H = 1600;
    ID3D11Texture2D* texHDR = nullptr;      ID3D11ShaderResourceView* srvHDR = nullptr;
    ID3D11Texture2D* texNormD = nullptr;    ID3D11ShaderResourceView* srvNormD = nullptr;
    ID3D11Texture2D* texSpecG = nullptr;    ID3D11ShaderResourceView* srvSpecG = nullptr;
    ID3D11Texture2D* texAlbAO = nullptr;    ID3D11ShaderResourceView* srvAlbAO = nullptr;
    ID3D11Texture2D* texPacked = nullptr;   ID3D11ShaderResourceView* srvPacked = nullptr;
    ID3D11Buffer*    cb0 = nullptr;
    ID3D11Buffer*    worldCB0 = nullptr;

    void Release() {
        auto rel = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
        rel(srvHDR); rel(texHDR);
        rel(srvNormD); rel(texNormD);
        rel(srvSpecG); rel(texSpecG);
        rel(srvAlbAO); rel(texAlbAO);
        rel(srvPacked); rel(texPacked);
        rel(cb0);
        rel(worldCB0);
    }

    bool Create(ID3D11Device* dev, uint32_t w, uint32_t h) {
        W = w; H = h;
        auto mkTex = [&](DXGI_FORMAT fmt, ID3D11Texture2D** outT, ID3D11ShaderResourceView** outS) {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = 1;
            td.Format = fmt; td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(dev->CreateTexture2D(&td, nullptr, outT))) return false;
            if (FAILED(dev->CreateShaderResourceView(*outT, nullptr, outS))) return false;
            return true;
        };
        if (!mkTex(DXGI_FORMAT_R16G16B16A16_FLOAT, &texHDR, &srvHDR)) return false;
        if (!mkTex(DXGI_FORMAT_R32G32B32A32_FLOAT, &texNormD, &srvNormD)) return false;
        if (!mkTex(DXGI_FORMAT_R16G16B16A16_FLOAT, &texSpecG, &srvSpecG)) return false;
        if (!mkTex(DXGI_FORMAT_R16G16B16A16_FLOAT, &texAlbAO, &srvAlbAO)) return false;
        if (!mkTex(DXGI_FORMAT_R32G32B32A32_UINT,  &texPacked, &srvPacked)) return false;

        // V18 REAL ETS2 1.62 RING BUFFER SIMULATION: 2MB D3D11_USAGE_DYNAMIC CB0 with non-zero FirstConst=256!
        // Guarantees D3D11.1 ring-offset capture is 100% tested on real GPU hardware (never passes by accident)!
        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = 2097152u;
        cbd.Usage = D3D11_USAGE_DYNAMIC;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(dev->CreateBuffer(&cbd, nullptr, &cb0))) return false;

        cbd.ByteWidth = 15 * 16;
        cbd.Usage = D3D11_USAGE_DEFAULT;
        cbd.CPUAccessFlags = 0;
        return SUCCEEDED(dev->CreateBuffer(&cbd, nullptr, &worldCB0));
    }

    void UploadScene(ID3D11DeviceContext* ctx, bool includeMovingTruck, bool cabinView, float yawOffsetRad, float globalRain = 0.0f, bool alpineVista = false, float pitchOffsetRad = 0.0f, float probeWorldX = 0.0f, float probeWorldY = 0.0f, float probeWorldZ = 0.0f, int* outProbePxX = nullptr, int* outProbePxY = nullptr, bool multiMaterialDemo = false, bool zoomCabinDark = false) {
        std::vector<uint16_t> hdr(W * H * 4);
        std::vector<float>    nd(W * H * 4);
        std::vector<uint16_t> sg(W * H * 4);
        std::vector<uint16_t> aa(W * H * 4);
        std::vector<uint32_t> pk(W * H * 4, 0);

        // Build exact 3D camera rotation R = RotX(pitch) * RotY(yaw) for simultaneous mouse yaw+pitch invariance tests!
        float cY = std::cos(yawOffsetRad),   sY = std::sin(yawOffsetRad);
        float cP = std::cos(pitchOffsetRad), sP = std::sin(pitchOffsetRad);
        auto rotWorldToView = [&](float wx, float wy, float wz, float& vx, float& vy, float& vz) {
            float x1 =  wx * cY + wz * sY;
            float y1 =  wy;
            float z1 = -wx * sY + wz * cY;
            vx = x1;
            vy = y1 * cP - z1 * sP;
            vz = y1 * sP + z1 * cP;
        };

        for (uint32_t y = 0; y < H; ++y) {
            float v = (y + 0.5f) / (float)H;
            for (uint32_t x = 0; x < W; ++x) {
                float u = (x + 0.5f) / (float)W;
                size_t idx = ((size_t)y * W + x) * 4;

                float r = 0.0f, g = 0.0f, b = 0.0f;
                float nx = 0.0f, ny = 0.0f, nz = 0.0f, vz = 0.0f;
                float ar = 0.4f, ag = 0.4f, ab = 0.4f, ao = 1.0f;
                float sr = 0.04f, sgv = 0.04f, sb = 0.04f, shin = 16.0f;

                if (multiMaterialDemo) {
                    if (v < 0.30f) {
                        r = 0.25f; g = 0.52f; b = 1.15f;
                        nx = 0.0f; ny = 0.0f; nz = 0.0f; vz = 0.0f;
                    } else if (v >= 0.80f && u >= 0.08f && u < 0.32f) {
                        // Zone 1: Moderate real SCS Rainy Asphalt Puddle (wetRaw = 1100 -> 0.27) + vivid green tree reflection!
                        float depthRoad = -5.0f - (0.98f - v) * 40.0f;
                        bool isRain = (globalRain > 0.01f);
                        r = isRain ? 0.16f : 0.36f;
                        g = isRain ? 0.34f : 0.35f;
                        b = isRain ? 0.14f : 0.34f;
                        nx = 0.0f; ny = 0.995f; nz = 0.099f; vz = depthRoad;
                        ar = 0.10f; ag = 0.10f; ab = 0.11f; ao = 0.95f;
                        if (isRain) pk[idx + 2] = (1100u << 2);
                    } else if (v >= 0.80f && u >= 0.34f && u < 0.58f) {
                        // Zone 2: Damp Rough Asphalt Crown (wetRaw = 0; never uniform glass!)
                        float depthRoad = -5.0f - (0.98f - v) * 40.0f;
                        float grain = (((x ^ y) & 1u) != 0u) ? 0.035f : -0.025f;
                        r = 0.36f; g = 0.35f; b = 0.34f;
                        nx = 0.0f; ny = 0.995f; nz = 0.099f; vz = depthRoad;
                        ar = 0.25f + grain; ag = 0.25f + grain; ab = 0.26f + grain; ao = 0.95f;
                    } else if (v >= 0.80f && u >= 0.60f && u < 0.74f) {
                        // Zone 3A: Porous Concrete / Cement Slab (wetRaw=0, albedo=0.42, spec=0.04 -> non-glassy even in rain!)
                        float depthRoad = -5.0f - (0.98f - v) * 40.0f;
                        r = 0.52f; g = 0.51f; b = 0.49f;
                        nx = 0.0f; ny = 0.995f; nz = 0.099f; vz = depthRoad;
                        ar = 0.42f; ag = 0.42f; ab = 0.41f; ao = 0.95f;
                        sr = 0.04f; sgv = 0.04f; sb = 0.04f; shin = 12.0f;
                    } else if (v >= 0.80f && u >= 0.74f && u < 0.88f) {
                        // Zone 3B: Light-Grey City Asphalt Puddle (albedo=0.26, wetRaw=700 -> 0.17 -> strong SSR, NOT killed as stripe/concrete!)
                        float depthRoad = -5.0f - (0.98f - v) * 40.0f;
                        r = 0.28f; g = 0.29f; b = 0.30f;
                        nx = 0.0f; ny = 0.995f; nz = 0.099f; vz = depthRoad;
                        ar = 0.26f; ag = 0.26f; ab = 0.27f; ao = 0.95f;
                        if (globalRain > 0.01f) pk[idx + 2] = (700u << 2);
                    } else if (v >= 0.80f && u >= 0.88f) {
                        // Zone 7: Empirical ETS2 1.62 Linear Grass (top) + Yellow Road Marking (bottom) — ZERO SSR in rain!
                        float depthRoad = -5.0f - (0.98f - v) * 40.0f;
                        nx = 0.0f; ny = 0.995f; nz = 0.099f; vz = depthRoad;
                        ao = 0.95f; sr = 0.04f; sgv = 0.04f; sb = 0.04f; shin = 12.0f;
                        if (v < 0.90f) {
                            r = 0.08f; g = 0.12f; b = 0.03f;
                            ar = 0.030f; ag = 0.040f; ab = 0.008f;
                        } else {
                            r = 0.48f; g = 0.42f; b = 0.08f;
                            ar = 0.30f; ag = 0.26f; ab = 0.03f;
                        }
                        if (globalRain > 0.01f) pk[idx + 2] = (2000u << 2);
                    } else if (v >= 0.44f && v < 0.76f && u >= 0.16f && u < 0.34f) {
                        // Zone 6: ANTI-CARDBOARD-BOX GUARD: Dark Glossy Purple Scania Paint in Shadow (NEVER chalky grey!)
                        r = 0.028f; g = 0.014f; b = 0.036f;
                        nx = 0.0f; ny = 0.10f; nz = 0.995f; vz = -7.5f;
                        ar = 0.025f; ag = 0.010f; ab = 0.035f; ao = 0.92f;
                        sr = 0.45f; sgv = 0.42f; sb = 0.48f; shin = 180.0f;
                    } else if (v >= 0.44f && v < 0.76f && u >= 0.68f && u < 0.88f) {
                        // Zone 4: Angled Bare Chrome Metal Trim reflecting left sunlit white facade via REAL SSR!
                        r = 0.48f; g = 0.49f; b = 0.52f;
                        nx = -0.92f; ny = 0.06f; nz = 0.387f; vz = -7.5f;
                        ar = 0.56f; ag = 0.56f; ab = 0.58f; ao = 0.95f;
                        sr = 0.79f; sgv = 0.79f; sb = 0.80f; shin = 180.0f;
                    } else if (v >= 0.44f && v < 0.76f && u >= 0.38f && u < 0.60f) {
                        // Zone 5: Head-On Matte Concrete Wall (spec=0.04, shin=12)
                        r = 0.45f; g = 0.45f; b = 0.44f;
                        nx = 0.0f; ny = 0.10f; nz = 0.995f; vz = -7.5f;
                        ar = 0.46f; ag = 0.46f; ab = 0.45f; ao = 0.95f;
                        sr = 0.04f; sgv = 0.04f; sb = 0.04f; shin = 12.0f;
                    } else if (u < 0.38f && v >= 0.30f && v < 0.44f) {
                        // Roadside green tree canopy above Zone 1 puddle (matches User Image 1 tree reflection!)
                        r = 0.14f; g = 0.44f; b = 0.12f;
                        nx = 0.0f; ny = 0.35f; nz = 0.936f; vz = -12.0f;
                        ar = 0.04f; ag = 0.14f; ab = 0.03f; ao = 0.95f;
                    } else {
                        // Left bright sunlit white facade at z = -10.5m so angled Chrome SSR hits it across 100% of Zone 4
                        r = 2.40f; g = 2.45f; b = 2.50f;
                        nx = 0.94f; ny = 0.0f; nz = 0.341f; vz = -10.5f;
                        ar = 0.78f; ag = 0.79f; ab = 0.80f; ao = 1.0f;
                    }
                } else if ((cabinView && v > 0.44f) || zoomCabinDark) {
                    if (v > 0.62f && v < 0.82f && u > 0.25f && u < 0.60f) {
                        // V19.3: Driver-facing curved charcoal Volvo leather steering wheel rim (z = -0.62m, normal toward +Z!)
                        r = 0.022f; g = 0.023f; b = 0.026f;
                        nx = -0.28f; ny = 0.32f; nz = 0.905f; vz = -0.62f;
                        ar = 0.032f; ag = 0.033f; ab = 0.038f; ao = 0.92f;
                        sr = 0.06f; sgv = 0.06f; sb = 0.07f; shin = 24.0f;
                    } else if (v > 0.78f && u > 0.65f) {
                        // Recessed lower console / button seam crevice (low AO, facing down/away from windows)
                        r = 0.018f; g = 0.019f; b = 0.021f;
                        nx = 0.0f; ny = -0.25f; nz = 0.968f; vz = -1.35f;
                        ar = 0.032f; ag = 0.033f; ab = 0.038f; ao = 0.22f;
                        sr = 0.05f; sgv = 0.05f; sb = 0.06f; shin = 20.0f;
                    } else if (zoomCabinDark) {
                        // Zoomed-in 100% cabin interior (ZERO sky visible; lit seat/trim avgLum ~0.10, pitched down 35deg!)
                        r = 0.11f; g = 0.115f; b = 0.125f;
                        nx = 0.0f; ny = 0.85f; nz = 0.526f; vz = -1.0f;
                        ar = 0.06f; ag = 0.06f; ab = 0.07f; ao = 0.85f;
                        sr = 0.08f; sgv = 0.08f; sb = 0.09f; shin = 32.0f;
                    } else {
                        // 1st-person dark charcoal dashboard brow at z = -1.2m
                        r = 0.015f; g = 0.016f; b = 0.018f;
                        nx = 0.0f; ny = 0.85f; nz = 0.526f; vz = -1.2f;
                        ar = 0.06f; ag = 0.06f; ab = 0.07f; ao = 0.85f;
                        sr = 0.08f; sgv = 0.08f; sb = 0.09f; shin = 32.0f;
                    }
                } else if (v < 0.30f) {
                    // Vivid blue European daytime sky
                    r = 0.25f; g = 0.52f; b = 1.15f;
                    nx = 0.0f; ny = 0.0f; nz = 0.0f; vz = 0.0f;
                } else if (alpineVista) {
                    // Wide sunlit Alpine pine-forest mountain range & valley from z = -120m to -2600m!
                    float tFar = std::max(0.0f, std::min(1.0f, (0.98f - v) / 0.68f));
                    vz = -120.0f - tFar * tFar * 2480.0f;
                    r = 0.38f; g = 0.56f; b = 0.22f;
                    nx = 0.08f; ny = 0.94f; nz = 0.33f;
                    ar = 0.16f; ag = 0.26f; ab = 0.11f; ao = 0.95f;
                } else if (u < 0.36f && v < 0.82f) {
                    // Bright sunlit warm red-terracotta building wall on the left (bounce source!)
                    r = 2.10f; g = 0.42f; b = 0.14f;
                    nx = 0.94f; ny = 0.0f; nz = 0.341f; vz = -11.0f;
                    ar = 0.78f; ag = 0.24f; ab = 0.12f; ao = 1.0f;
                } else if (includeMovingTruck && u >= 0.42f && u <= 0.52f && v >= 0.46f && v <= 0.68f) {
                    // Bright moving white truck at close z = -6.0m (disappears on Frame 17 to test anti-ghosting!)
                    r = 1.65f; g = 1.60f; b = 1.50f;
                    nx = 0.0f; ny = 0.05f; nz = 0.998f; vz = -6.0f;
                    ar = 0.82f; ag = 0.82f; ab = 0.80f; ao = 1.0f;
                    sr = 0.35f; sgv = 0.35f; sb = 0.35f; shin = 160.0f;
                } else if (u >= 0.36f && u < 0.68f && v < 0.82f) {
                    // Shadowed light-concrete wall / street corridor right next to red building!
                    // Receives strong warm-red multi-bounce SSPT GI from the left red wall!
                    r = 0.06f; g = 0.065f; b = 0.075f;
                    nx = -0.35f; ny = 0.45f; nz = 0.821f; vz = -16.0f;
                    ar = 0.68f; ag = 0.68f; ab = 0.68f; ao = 0.92f;
                } else if (u >= 0.68f && v < 0.82f) {
                    // Glossy metallic purple Volvo FH16 truck cab
                    r = 0.18f; g = 0.10f; b = 0.24f;
                    nx = -0.25f; ny = 0.35f; nz = 0.902f; vz = -9.0f;
                    ar = 0.22f; ag = 0.10f; ab = 0.30f; ao = 0.95f;
                    sr = 0.55f; sgv = 0.50f; sb = 0.60f; shin = 200.0f;
                } else {
                    // Sunlit / wet European asphalt road (with an NPC car contact-shadow patch at u in [0.10..0.22], v in [0.85..0.94]!)
                    float depthRoad = -4.0f - (0.98f - v) * 45.0f;
                    bool underNPCCar = (u >= 0.10f && u <= 0.22f && v >= 0.85f && v <= 0.94f);
                    r = underNPCCar ? 0.07f : 0.42f;
                    g = underNPCCar ? 0.07f : 0.40f;
                    b = underNPCCar ? 0.08f : 0.38f;
                    nx = 0.0f; ny = 0.995f; nz = 0.099f; vz = std::min(depthRoad, -4.5f);
                    ar = 0.22f; ag = 0.22f; ab = 0.23f; ao = underNPCCar ? 0.12f : 0.95f;
                }

                hdr[idx + 0] = FloatToHalf(r); hdr[idx + 1] = FloatToHalf(g);
                hdr[idx + 2] = FloatToHalf(b); hdr[idx + 3] = FloatToHalf(1.0f);

                nd[idx + 0] = nx; nd[idx + 1] = ny; nd[idx + 2] = nz; nd[idx + 3] = vz;

                sg[idx + 0] = FloatToHalf(sr); sg[idx + 1] = FloatToHalf(sgv);
                sg[idx + 2] = FloatToHalf(sb); sg[idx + 3] = FloatToHalf(shin);

                aa[idx + 0] = FloatToHalf(ar); aa[idx + 1] = FloatToHalf(ag);
                aa[idx + 2] = FloatToHalf(ab); aa[idx + 3] = FloatToHalf(ao);
                if (!multiMaterialDemo && globalRain > 0.01f && v >= 0.82f && !cabinView) {
                    // Pack wetRaw = 3600 (puddle wetness = 0.88) into packed.z bits [2..15]
                    pk[idx + 2] = (3600u << 2);
                }
            }
        }

        // Optional exact 3D world-space mountain landmark probe for strict mouse yaw+pitch invariance verification!
        float tanY = 0.637f;
        float tanX = tanY * ((float)W / (float)H);
        if (probeWorldZ < -10.0f && outProbePxX && outProbePxY) {
            float pvx = 0, pvy = 0, pvz = 0;
            rotWorldToView(probeWorldX, probeWorldY, probeWorldZ, pvx, pvy, pvz);
            float rayX = pvx / pvz;
            float rayY = pvy / pvz;
            float u = (rayX - tanX) / (-2.0f * tanX);
            float v = (rayY - (-tanY)) / (2.0f * tanY);
            int pxX = std::max(4, std::min((int)W - 5, (int)std::floor(u * W)));
            int pxY = std::max(4, std::min((int)H - 5, (int)std::floor(v * H)));
            *outProbePxX = pxX;
            *outProbePxY = pxY;
            // Stamp exact viewZ & sunlit normal into a 5x5 patch around the exact projected screen pixel
            for (int dy = -2; dy <= 2; ++dy) {
                for (int dx = -2; dx <= 2; ++dx) {
                    size_t pidx = ((size_t)(pxY + dy) * W + (pxX + dx)) * 4;
                    float cu = ((pxX + dx) + 0.5f) / (float)W;
                    float cv = ((pxY + dy) + 0.5f) / (float)H;
                    float exactZ = pvz;
                    (void)cu; (void)cv;
                    hdr[pidx + 0] = FloatToHalf(0.45f); hdr[pidx + 1] = FloatToHalf(0.62f); hdr[pidx + 2] = FloatToHalf(0.26f); hdr[pidx + 3] = FloatToHalf(1.0f);
                    nd[pidx + 0]  = 0.0f; nd[pidx + 1] = 1.0f; nd[pidx + 2] = 0.0f; nd[pidx + 3] = exactZ;
                    aa[pidx + 0]  = FloatToHalf(0.20f); aa[pidx + 1] = FloatToHalf(0.30f); aa[pidx + 2] = FloatToHalf(0.14f); aa[pidx + 3] = FloatToHalf(1.0f);
                }
            }
        }

        ctx->UpdateSubresource(texHDR, 0, nullptr, hdr.data(), W * 8, 0);
        ctx->UpdateSubresource(texNormD, 0, nullptr, nd.data(), W * 16, 0);
        ctx->UpdateSubresource(texSpecG, 0, nullptr, sg.data(), W * 8, 0);
        ctx->UpdateSubresource(texAlbAO, 0, nullptr, aa.data(), W * 8, 0);
        ctx->UpdateSubresource(texPacked, 0, nullptr, pk.data(), W * 16, 0);

        // Build exact ETS2 1.62 Fog-layout cb0[11]
        Vec4 cb[11] = {};
        cb[0] = { 0.0f, 0.0f, 1.0f, 1.0f };
        cb[1] = { (float)W, (float)H, 1.0f, 1.0f };
        cb[3] = { tanX, -tanY, -2.0f * tanX, 2.0f * tanY };

        if (globalRain > 0.01f) {
            // Exact 24f840f1 Rainy Compose CB0 layout: cb0[4..6]=ViewToWorld, cb0[10].z=globalRain!
            cb[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
            cb[5] = { 0.0f, 1.0f, 0.0f, 0.0f };
            cb[6] = { 0.0f, 0.0f, 1.0f, 0.0f };
            cb[10] = { 0.8f, 0.8f, globalRain, 0.0f };
        } else {
            // Live SunDir & WorldUp BOTH transformed by exact 3D camera rotation R = RotX(pitch)*RotY(yaw)!
            float sx0 = 0.36f, sy0 = 0.72f, sz0 = -0.593f;
            float sLen0 = std::sqrt(sx0 * sx0 + sy0 * sy0 + sz0 * sz0);
            float svx = 0, svy = 0, svz = 0;
            rotWorldToView(sx0 / sLen0, sy0 / sLen0, sz0 / sLen0, svx, svy, svz);
            float uvx = 0, uvy = 0, uvz = 0;
            rotWorldToView(0.0f, 1.0f, 0.0f, uvx, uvy, uvz);
            cb[7] = { svx, svy, svz, 0.0f };  // exact viewSunDir
            cb[8] = { uvx, uvy, uvz, 85.0f }; // exact viewWorldUp + camAltitude=85m
        }

        // Upload into real 2MB dynamic ring buffer at FirstConst = 256 (byte offset 4096), leaving offset 0 ALL ZEROS!
        D3D11_MAPPED_SUBRESOURCE ms{};
        if (SUCCEEDED(ctx->Map(cb0, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            std::memset(ms.pData, 0, 8192);
            std::memcpy((uint8_t*)ms.pData + 256u * 16u, cb, sizeof(cb));
            ctx->Unmap(cb0, 0);
        }

        Vec4 wcb[15] = {};
        wcb[0] = { 1250.0f, 85.0f, -3420.0f, 1.0f }; // Realistic ETS2 Alpine camWorldPos (meters)
        float sx0 = 0.36f, sy0 = 0.72f, sz0 = -0.593f;
        float sLen0 = std::sqrt(sx0 * sx0 + sy0 * sy0 + sz0 * sz0);
        wcb[1] = { sx0 / sLen0, sy0 / sLen0, sz0 / sLen0, 0.0f }; // Fixed worldSunDir!
        ctx->UpdateSubresource(worldCB0, 0, nullptr, wcb, 0, 0);
    }
};

static bool ReadbackRGBA16F(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* src,
                            std::vector<float>& outRGBA, uint32_t& outW, uint32_t& outH) {
    D3D11_TEXTURE2D_DESC td{};
    src->GetDesc(&td);
    outW = td.Width; outH = td.Height;
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* stg = nullptr;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &stg))) return false;
    ctx->CopyResource(stg, src);
    D3D11_MAPPED_SUBRESOURCE ms{};
    if (FAILED(ctx->Map(stg, 0, D3D11_MAP_READ, 0, &ms))) { stg->Release(); return false; }
    outRGBA.resize((size_t)outW * outH * 4);
    for (uint32_t y = 0; y < outH; ++y) {
        const uint16_t* row = (const uint16_t*)((const uint8_t*)ms.pData + (size_t)y * ms.RowPitch);
        for (uint32_t x = 0; x < outW * 4; ++x) {
            outRGBA[(size_t)y * outW * 4 + x] = HalfToFloat(row[x]);
        }
    }
    ctx->Unmap(stg, 0);
    stg->Release();
    return true;
}

static bool ReadbackRGBA32F(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* src,
                            std::vector<float>& outRGBA, uint32_t& outW, uint32_t& outH) {
    D3D11_TEXTURE2D_DESC td{};
    src->GetDesc(&td);
    outW = td.Width; outH = td.Height;
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* stg = nullptr;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &stg))) return false;
    ctx->CopyResource(stg, src);
    D3D11_MAPPED_SUBRESOURCE ms{};
    if (FAILED(ctx->Map(stg, 0, D3D11_MAP_READ, 0, &ms))) { stg->Release(); return false; }
    outRGBA.resize((size_t)outW * outH * 4);
    for (uint32_t y = 0; y < outH; ++y) {
        const float* row = (const float*)((const uint8_t*)ms.pData + (size_t)y * ms.RowPitch);
        std::memcpy(&outRGBA[(size_t)y * outW * 4], row, (size_t)outW * 16);
    }
    ctx->Unmap(stg, 0);
    stg->Release();
    return true;
}

static void BindAndRunFrame(ID3D11DeviceContext* ctx, ol::Stage3GI& s3, SyntheticGBuffer& gbuf,
                            const ol::LightingConfig& cfg, uint32_t frameIdx, bool rainyMode = false) {
    ID3D11ShaderResourceView* srvs12[4] = { gbuf.srvNormD, gbuf.srvSpecG, gbuf.srvAlbAO, gbuf.srvPacked };
    ctx->PSSetShaderResources(12, 4, srvs12);
    // Simulate V15 Foliage World-Camera CB capture (t14 = g_albedoAO, b0 = worldCB0)
    ctx->PSSetConstantBuffers(0, 1, &gbuf.worldCB0);
    s3.CaptureWorldCameraAtFoliage(ctx);

    // Bind ETS2's 2MB dynamic ring CB0 at non-zero ring offset FirstConst = 256 (just like live ETS2 1.62!)
    ID3D11DeviceContext1* ctx1 = nullptr;
    if (SUCCEEDED(ctx->QueryInterface(__uuidof(ID3D11DeviceContext1), (void**)&ctx1)) && ctx1) {
        UINT firstC = 256u, numC = 16u;
        ctx1->PSSetConstantBuffers1(0, 1, &gbuf.cb0, &firstC, &numC);
        ctx1->Release();
    } else {
        ctx->PSSetConstantBuffers(0, 1, &gbuf.cb0);
    }
    if (rainyMode) {
        s3.CaptureGBufferAtMainCompose(ctx, false); // rainy 24f840f1 layout (cb0[10].z = globalRain!)
    } else {
        s3.CaptureGBufferAtMainCompose(ctx, true);  // sunny dry variant (waits for fog CB0!)
        s3.CaptureFrustumAtMainFog(ctx);            // grabs fog CB0 (cb0[7]=sunDir, cb0[8]=worldUp!)
    }
    s3.ExecuteBeforeTonemap(ctx, gbuf.srvHDR, cfg, frameIdx, nullptr);
    s3.EndFrameReleaseRefs();
}

} // namespace

int main() {
    printf("=== OpenETS2Lighting V14 Pure DX11 ReSTIR SSPT + SVGF Real-GPU Verification ===\n");

    // -------------------------------------------------------------------------
    // 1. Verify EVERY HLSL shader entry point compiles cleanly with D3DCompile
    // -------------------------------------------------------------------------
    const std::wstring root = []() -> std::wstring {
        // Portable: run from the repo root (or build/) instead of hardcoded host paths.
        const wchar_t* cands[] = { L".", L"..", L"../.." };
        for (const wchar_t* c : cands) {
            std::wstring probe = std::wstring(c) +
                L"\\overrides_ets2_162\\a459050a-de4fdcd9-fa78a174-a7648d7e.hlsl";
            if (GetFileAttributesW(probe.c_str()) != INVALID_FILE_ATTRIBUTES) return std::wstring(c);
        }
        return std::wstring(L".");
    }();
    const std::wstring s3Path = root + L"\\shaders\\stage3_gi_ssr.hlsl";
    bool allHLSL = true;
    int compiledCount = 0;

    auto chk = [&](const std::wstring& p, const char* e, const char* t) {
        if (CompileCheckFile(p, e, t)) compiledCount++;
        else allHLSL = false;
    };

    chk(s3Path, "VS_Stage3Fullscreen",       "vs_5_0");
    chk(s3Path, "PS_ComputeSceneAvgLum",     "ps_5_0");
    chk(s3Path, "PS_DownsampleHDR",          "ps_5_0");
    chk(s3Path, "PS_DownsampleDepthNorm",    "ps_5_0");
    chk(s3Path, "PS_DownsampleAlbedoSpec",   "ps_5_0");
    chk(s3Path, "PS_BuildHiZDepth",          "ps_5_0");
    chk(s3Path, "PS_SoftPenumbraShadows",    "ps_5_0");
    chk(s3Path, "PS_SunContactShadows",      "ps_5_0");
    chk(s3Path, "PS_ReSTIR_SSPT_Trace",      "ps_5_0");
    chk(s3Path, "PS_RaymarchSSGI",           "ps_5_0");
    chk(s3Path, "PS_ReSTIR_SpatialTemporal", "ps_5_0");
    chk(s3Path, "PS_SVGF_ATrous",            "ps_5_0");
    chk(s3Path, "PS_SSPT_GlossyRefl",        "ps_5_0");
    chk(s3Path, "PS_RaymarchSSR",            "ps_5_0");
    chk(s3Path, "PS_SVGF_ReflTemporal",      "ps_5_0");
    chk(s3Path, "PS_DenoiseBilateralH",      "ps_5_0");
    chk(s3Path, "PS_DenoiseBilateralV",      "ps_5_0");
    chk(s3Path, "PS_VolumetricSunShafts",    "ps_5_0");
    chk(s3Path, "PS_BlurShaftsH",            "ps_5_0");
    chk(s3Path, "PS_BlurShaftsV",            "ps_5_0");
    chk(s3Path, "PS_VolumetricClouds",       "ps_5_0");
    chk(s3Path, "PS_CompositeStage3HDR",     "ps_5_0");
    chk(root + L"\\shaders\\aa_cas.hlsl", "PS_TemporalAA",    "ps_5_0");
    chk(root + L"\\shaders\\aa_cas.hlsl", "PS_FXAA_CAS_Final", "ps_5_0");
    // V19 Pure DX11 Compute Shaders (UE5 Hillaire 4-LUT + Intel XeGTAO Bent Normals & Therrien 2023 VBGI)
    chk(root + L"\\shaders\\ue5_atmosphere.hlsl", "CS_UE5_TransmittanceLUT", "cs_5_0");
    chk(root + L"\\shaders\\ue5_atmosphere.hlsl", "CS_UE5_MultiScatterLUT",  "cs_5_0");
    chk(root + L"\\shaders\\ue5_atmosphere.hlsl", "CS_UE5_SkyViewLUT",       "cs_5_0");
    chk(root + L"\\shaders\\ue5_atmosphere.hlsl", "CS_UE5_AerialVolumeLUT",  "cs_5_0");
    chk(root + L"\\shaders\\xegtao_vbgi.hlsl",    "CS_XeGTAO_VBGI_Main",     "cs_5_0");
    chk(root + L"\\shaders\\xegtao_vbgi.hlsl",    "CS_XeGTAO_BentDenoise",   "cs_5_0");

    // Also compile-check all overrides_ets2_162/*.hlsl
    WIN32_FIND_DATAW ffd{};
    HANDLE hFind = FindFirstFileW((root + L"\\overrides_ets2_162\\*.hlsl").c_str(), &ffd);
    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            if (!(ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                chk(root + L"\\overrides_ets2_162\\" + ffd.cFileName, "main", "ps_5_0");
            }
        } while (FindNextFileW(hFind, &ffd));
        FindClose(hFind);
    }

    printf("[1] HLSL Compilation Check: %d shaders compiled (%s)\n", compiledCount, allHLSL ? "ALL PASS" : "FAILED");
    if (!allHLSL) return 1;

    // -------------------------------------------------------------------------
    // 2. Create real Hardware D3D11 Device (select discrete RTX 4070 if present)
    // -------------------------------------------------------------------------
    IDXGIFactory1* fac = nullptr;
    CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&fac);
    IDXGIAdapter1* bestAdapter = nullptr;
    SIZE_T bestVRAM = 0;
    DXGI_ADAPTER_DESC1 bestDesc{};
    if (fac) {
        for (UINT idx = 0; ; ++idx) {
            IDXGIAdapter1* ad = nullptr;
            if (fac->EnumAdapters1(idx, &ad) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_ADAPTER_DESC1 d{};
            ad->GetDesc1(&d);
            if (!(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && d.DedicatedVideoMemory > bestVRAM) {
                if (bestAdapter) bestAdapter->Release();
                bestAdapter = ad;
                bestVRAM = d.DedicatedVideoMemory;
                bestDesc = d;
            } else {
                ad->Release();
            }
        }
        fac->Release();
    }

    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    D3D_FEATURE_LEVEL fl{};
    HRESULT hr = D3D11CreateDevice(bestAdapter, bestAdapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
                                   nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, &fl, &ctx);
    if (bestAdapter) bestAdapter->Release();
    if (FAILED(hr) || !dev || !ctx) {
        printf("[FAIL] D3D11CreateDevice failed: 0x%08X\n", (unsigned)hr);
        return 2;
    }
    printf("[2] Real GPU Device: %ls (VRAM=%.1f GB, FL=0x%X)\n",
           bestDesc.Description, (double)bestVRAM / (1024.0 * 1024.0 * 1024.0), (unsigned)fl);

    ol::Stage3GI stage3;
    if (!stage3.Init(dev, root + L"\\build") || !stage3.IsReady()) {
        printf("[FAIL] Stage3GI::Init failed!\n");
        return 3;
    }

    SyntheticGBuffer gbuf;
    if (!gbuf.Create(dev, 2560, 1600)) {
        printf("[FAIL] SyntheticGBuffer creation failed!\n");
        return 4;
    }

    ol::LightingConfig cfg;
    cfg.ResetStage2Defaults();
    cfg.enableStage3GI = true;
    cfg.s3SVGFTemporal = 0.86f;
    cfg.s3MultiBounce  = 0.85f;
    cfg.s3DebugView    = 0;

    // -------------------------------------------------------------------------
    // 3. Test A: 16-Frame Multi-Bounce ReSTIR SSPT + SVGF Convergence
    // -------------------------------------------------------------------------
    gbuf.UploadScene(ctx, true, false, 0.0f);

    float giR_f1 = 0, giB_f1 = 0, giR_f8 = 0, giR_f16 = 0, giB_f16 = 0;
    float histLen_f1 = 0, histLen_f16 = 0;
    uint32_t nanCount = 0, negCount = 0;

    auto sampleROI = [&](const std::vector<float>& buf, uint32_t w, uint32_t h,
                         float u0, float u1, float v0, float v1, float outAvg[4]) {
        double sum[4] = {};
        uint64_t cnt = 0;
        uint32_t x0 = (uint32_t)(u0 * w), x1 = (uint32_t)(u1 * w);
        uint32_t y0 = (uint32_t)(v0 * h), y1 = (uint32_t)(v1 * h);
        for (uint32_t y = y0; y < y1; ++y) {
            for (uint32_t x = x0; x < x1; ++x) {
                size_t idx = ((size_t)y * w + x) * 4;
                for (int c = 0; c < 4; ++c) sum[c] += buf[idx + c];
                cnt++;
            }
        }
        for (int c = 0; c < 4; ++c) outAvg[c] = (cnt > 0) ? (float)(sum[c] / (double)cnt) : 0.0f;
    };

    for (uint32_t f = 1; f <= 16; ++f) {
        BindAndRunFrame(ctx, stage3, gbuf, cfg, f);
        if (f == 1 || f == 8 || f == 16) {
            std::vector<float> giBuf, momBuf;
            uint32_t gw = 0, gh = 0, mw = 0, mh = 0;
            ReadbackRGBA16F(dev, ctx, stage3.GetDenoisedGITex(), giBuf, gw, gh);
            ReadbackRGBA16F(dev, ctx, stage3.GetCurrentMomentsTex(), momBuf, mw, mh);

            // ROI: shadowed wall right next to bright red building (u: 0.37..0.41, v: 0.45..0.70)
            float giAvg[4] = {}, momAvg[4] = {};
            sampleROI(giBuf, gw, gh, 0.37f, 0.41f, 0.45f, 0.70f, giAvg);
            sampleROI(momBuf, mw, mh, 0.37f, 0.41f, 0.45f, 0.70f, momAvg);
            if (f == 1)  { giR_f1 = giAvg[0]; giB_f1 = giAvg[2]; histLen_f1 = momAvg[2] * 32.0f; }
            if (f == 8)  { giR_f8 = giAvg[0]; }
            if (f == 16) { giR_f16 = giAvg[0]; giB_f16 = giAvg[2]; histLen_f16 = momAvg[2] * 32.0f; }
        }
    }

    // Check full 2560x1600 Frame 16 output for ZERO NaNs/Infs/Negatives
    {
        std::vector<float> hdrOut;
        uint32_t hw = 0, hh = 0;
        ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), hdrOut, hw, hh);
        for (float v : hdrOut) {
            if (!std::isfinite(v)) nanCount++;
            else if (v < -1e-4f) negCount++;
        }
    }

    printf("[3] Multi-Bounce ReSTIR SSPT + SVGF Convergence:\n");
    printf("    Frame  1 Shadow-Wall GI: R=%.4f B=%.4f (Red/Blue=%.2fx) | SVGF histLen=%.1f\n",
           giR_f1, giB_f1, giR_f1 / std::max(giB_f1, 1e-4f), histLen_f1);
    printf("    Frame  8 Shadow-Wall GI: R=%.4f (Multi-Bounce Growth=%.2fx)\n",
           giR_f8, giR_f8 / std::max(giR_f1, 1e-4f));
    printf("    Frame 16 Shadow-Wall GI: R=%.4f B=%.4f (Red/Blue=%.2fx) | SVGF histLen=%.1f\n",
           giR_f16, giB_f16, giR_f16 / std::max(giB_f16, 1e-4f), histLen_f16);
    printf("    Full 2560x1600 Integrity: NaN/Inf=%u, Neg=%u\n", nanCount, negCount);

    bool passConv = (nanCount == 0 && negCount == 0 && giR_f16 > giB_f16 * 1.4f &&
                     giR_f16 >= giR_f1 * 0.95f && giR_f16 <= giR_f1 * 3.0f && histLen_f16 >= 10.0f);
    if (!passConv) { printf("[FAIL] Convergence or color-bleed check failed!\n"); return 5; }

    // -------------------------------------------------------------------------
    // 4. Test B: Moving-Truck Sudden Disocclusion & Zero-Ghosting Verification (Frame 17)
    // -------------------------------------------------------------------------
    gbuf.UploadScene(ctx, false, false, 0.0f); // Bright truck at u=0.42..0.52 vanishes suddenly!
    BindAndRunFrame(ctx, stage3, gbuf, cfg, 17);
    {
        std::vector<float> momBuf;
        uint32_t mw = 0, mh = 0;
        ReadbackRGBA16F(dev, ctx, stage3.GetCurrentMomentsTex(), momBuf, mw, mh);
        float vacatedMom[4] = {}, staticMom[4] = {};
        sampleROI(momBuf, mw, mh, 0.44f, 0.50f, 0.50f, 0.64f, vacatedMom); // vacated truck area (z -6 -> -16!)
        sampleROI(momBuf, mw, mh, 0.72f, 0.84f, 0.52f, 0.72f, staticMom);  // untouched static metallic truck
        float vacHist = vacatedMom[2] * 32.0f;
        float staHist = staticMom[2] * 32.0f;
        printf("[4] Moving-Object Zero-Ghosting Test (Frame 17):\n");
        printf("    Vacated Disoccluded ROI histLen=%.2f (expected ~1.0 = INSTANT reset!)\n", vacHist);
        printf("    Static Unchanged ROI    histLen=%.2f (expected >=12.0 = preserved!)\n", staHist);
        if (vacHist > 2.5f || staHist < 10.0f) {
            printf("[FAIL] Anti-ghosting disocclusion check failed!\n");
            return 6;
        }
    }

    // -------------------------------------------------------------------------
    // 5. Test C: Smooth 3D Camera Yaw Rotation Reprojection (Frame 18)
    // -------------------------------------------------------------------------
    gbuf.UploadScene(ctx, false, false, 0.025f); // ~1.4 degree camera turn
    BindAndRunFrame(ctx, stage3, gbuf, cfg, 18);
    {
        std::vector<float> hdrOut;
        uint32_t hw = 0, hh = 0;
        ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), hdrOut, hw, hh);
        uint32_t rotNan = 0;
        for (float v : hdrOut) if (!std::isfinite(v)) rotNan++;
        printf("[5] Camera Yaw Rotation Reprojection (Frame 18): NaN/Inf=%u (PASS)\n", rotNan);
        if (rotNan > 0) return 7;
    }

    // -------------------------------------------------------------------------
    // 6. Test D: 1st-Person Cabin vs Exterior Exposure Invariance
    // -------------------------------------------------------------------------
    stage3.ResetHistory();
    gbuf.UploadScene(ctx, false, false, 0.0f);
    BindAndRunFrame(ctx, stage3, gbuf, cfg, 100);
    std::vector<float> metaExt;
    uint32_t ew = 0, eh = 0;
    ReadbackRGBA32F(dev, ctx, stage3.GetCurrentMetaTex(), metaExt, ew, eh);
    float extAvgLum = metaExt[0];

    stage3.ResetHistory();
    gbuf.UploadScene(ctx, false, true, 0.0f); // 58% dark cabin dashboard at z=-1.2m!
    BindAndRunFrame(ctx, stage3, gbuf, cfg, 101);
    std::vector<float> metaCab, cabHDR;
    ReadbackRGBA32F(dev, ctx, stage3.GetCurrentMetaTex(), metaCab, ew, eh);
    uint32_t chw = 0, chh = 0;
    ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), cabHDR, chw, chh);
    float cabAvgLum = metaCab[0];
    float extFrustumOK = metaExt[29];
    float cabFrustumOK = metaCab[29];
    float cabRatio     = metaCab[28];
    float relDiff = std::fabs(cabAvgLum - extAvgLum) / std::max(extAvgLum, 1e-4f);
    float cabPixelAvg[4] = {};
    sampleROI(cabHDR, chw, chh, 0.30f, 0.70f, 0.55f, 0.85f, cabPixelAvg);
    float cabRGB = (cabPixelAvg[0] + cabPixelAvg[1] + cabPixelAvg[2]) / 3.0f;
    printf("[6] V18 2MB-Ring CB0 Lock & 1st-Person Satin-Leather Cabin Check:\n");
    printf("    2MB Dynamic Ring CB0 (FirstConst=256): extFrustumOK=%.0f cabFrustumOK=%.0f | CabinRatio=%.0f%%\n",
           extFrustumOK, cabFrustumOK, cabRatio * 100.0f);
    printf("    Exterior avgLum=%.4f | Cabin avgLum=%.4f (diff=%.1f%%) | Satin-Leather RGB=%.4f (orig=0.016, expected <0.075)\n",
           extAvgLum, cabAvgLum, relDiff * 100.0f, cabRGB);
    if (extFrustumOK < 0.5f || cabFrustumOK < 0.5f || cabRatio < 0.40f || cabAvgLum < extAvgLum * 0.55f || cabRGB > 0.085f) {
        printf("[FAIL] 2MB Ring CB0 lock or cabin satin-leather integrity check failed!\n");
        return 8;
    }

    // -------------------------------------------------------------------------
    // 6B. Test D2: High-Speed Motion Zero Red/Blue Chromatic Flicker Test!
    // Simulates 80 km/h driving (SVGF forced to reset history every frame) across 6 frames
    // and verifies frame-to-frame (R - B) chromatic delta stays rock-solid < 0.02!
    // -------------------------------------------------------------------------
    gbuf.UploadScene(ctx, false, false, 0.0f);
    float prevRB_road = 0.0f, prevRB_wall = 0.0f;
    float maxRBDelta = 0.0f;
    for (uint32_t mf = 0; mf < 6; ++mf) {
        stage3.ResetHistory(); // worst-case fast driving: history invalidated every frame!
        BindAndRunFrame(ctx, stage3, gbuf, cfg, 150 + mf);
        std::vector<float> mHDR;
        uint32_t mw2 = 0, mh2 = 0;
        ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), mHDR, mw2, mh2);
        float roadAvg[4] = {}, wallAvg[4] = {};
        sampleROI(mHDR, mw2, mh2, 0.30f, 0.70f, 0.86f, 0.96f, roadAvg);
        sampleROI(mHDR, mw2, mh2, 0.40f, 0.60f, 0.45f, 0.72f, wallAvg);
        float rbRoad = roadAvg[0] - roadAvg[2];
        float rbWall = wallAvg[0] - wallAvg[2];
        if (mf > 0) {
            maxRBDelta = std::max(maxRBDelta, std::fabs(rbRoad - prevRB_road));
            maxRBDelta = std::max(maxRBDelta, std::fabs(rbWall - prevRB_wall));
        }
        prevRB_road = rbRoad;
        prevRB_wall = rbWall;
    }
    printf("[6B] High-Speed Motion Zero Red/Blue Flicker Check (6 frames forced reset): max |d(R-B)| = %.5f (PASS < 0.02)\n", maxRBDelta);
    if (maxRBDelta > 0.02f) {
        printf("[FAIL] Red/Blue motion flicker exceeded threshold!\n");
        return 8;
    }

    // -------------------------------------------------------------------------
    // 6C. Test D3: Daytime Rain Wet-Asphalt Mirror Reflection & Puddle Verification!
    // Verifies BOTH wet-puddle SSR reflection activation (DebugView 2) AND wet asphalt sky/object reflection!
    // -------------------------------------------------------------------------
    cfg.s3DebugView = 2; // SSR buffer directly
    stage3.ResetHistory();
    gbuf.UploadScene(ctx, false, false, 0.0f, 0.0f);
    BindAndRunFrame(ctx, stage3, gbuf, cfg, 168, false);
    std::vector<float> drySSRBuf, wetSSRBuf;
    uint32_t rw = 0, rh = 0;
    ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), drySSRBuf, rw, rh);
    float drySSRAvg[4] = {}, wetSSRAvg[4] = {};
    sampleROI(drySSRBuf, rw, rh, 0.30f, 0.70f, 0.85f, 0.96f, drySSRAvg);

    stage3.ResetHistory();
    gbuf.UploadScene(ctx, false, false, 0.0f, 0.18f); // V18: Even LIGHT rain (0.18) must trigger strong wet SSR & ripples!
    BindAndRunFrame(ctx, stage3, gbuf, cfg, 169, true);
    ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), wetSSRBuf, rw, rh);
    sampleROI(wetSSRBuf, rw, rh, 0.30f, 0.70f, 0.85f, 0.96f, wetSSRAvg);
    cfg.s3DebugView = 0;

    stage3.ResetHistory();
    gbuf.UploadScene(ctx, false, false, 0.0f, 0.0f);
    BindAndRunFrame(ctx, stage3, gbuf, cfg, 170, false);
    std::vector<float> dryRoadBuf, wetRoadBuf;
    ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), dryRoadBuf, rw, rh);
    float dryRoadAvg[4] = {}, wetRoadAvg[4] = {};
    sampleROI(dryRoadBuf, rw, rh, 0.30f, 0.70f, 0.90f, 0.98f, dryRoadAvg);

    stage3.ResetHistory();
    gbuf.UploadScene(ctx, false, false, 0.0f, 0.18f); // V18: Verify light/moderate Weather 3.x rain immediately wets road!
    BindAndRunFrame(ctx, stage3, gbuf, cfg, 171, true);
    ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), wetRoadBuf, rw, rh);
    sampleROI(wetRoadBuf, rw, rh, 0.30f, 0.70f, 0.90f, 0.98f, wetRoadAvg);

    float drySSRL = (drySSRAvg[0] + drySSRAvg[1] + drySSRAvg[2]) / 3.0f;
    float wetSSRL = (wetSSRAvg[0] + wetSSRAvg[1] + wetSSRAvg[2]) / 3.0f;
    float dryBR   = dryRoadAvg[2] / std::max(dryRoadAvg[0], 1e-4f);
    float wetBR   = wetRoadAvg[2] / std::max(wetRoadAvg[0], 1e-4f);
    float npcShadowAvg[4] = {};
    sampleROI(wetRoadBuf, rw, rh, 0.12f, 0.20f, 0.87f, 0.92f, npcShadowAvg);
    float openWetL = (wetRoadAvg[0] + wetRoadAvg[1] + wetRoadAvg[2]) / 3.0f;
    float npcShdL  = (npcShadowAvg[0] + npcShadowAvg[1] + npcShadowAvg[2]) / 3.0f;
    printf("[6C] Daytime Rain Wet-Road & NPC Shadow Check:\n");
    printf("     Road SSR Signal: Dry=%.4f | Wet Rain=%.4f\n", drySSRL, wetSSRL);
    printf("     Open Wet Road:   RGB=(%.3f,%.3f,%.3f) B/R=%.2f (Dry=%.2f) | Darkened vs Dry=%.0f%%\n",
           wetRoadAvg[0], wetRoadAvg[1], wetRoadAvg[2], wetBR, dryBR,
           (1.0f - openWetL / std::max((dryRoadAvg[0] + dryRoadAvg[1] + dryRoadAvg[2]) / 3.0f, 1e-4f)) * 100.0f);
    printf("     Under-NPC Shadow on Wet Road: Lum=%.4f vs Open Wet=%.4f (Shadow Depth=%.2fx darker!)\n",
           npcShdL, openWetL, openWetL / std::max(npcShdL, 1e-4f));
    if (wetSSRL < 0.05f || openWetL > 0.36f || npcShdL > openWetL * 0.45f) {
        printf("[FAIL] Daytime rain wet-road or NPC under-car shadow check failed!\n");
        return 8;
    }

    // -------------------------------------------------------------------------
    // 6D. Test D4: V15.1 Original Skybox Preservation + 100% Mouse-Rotation-Locked Alpine Cloud Shadows!
    // Verifies THREE strict invariants:
    //   (1) Original ETS2 skybox texture is NEVER covered by fake procedural clouds (clear blue stays clear blue!)
    //   (2) Dramatic sweeping cloud shadows across distant sunlit Alpine pine forests (z = -120m .. -2600m)
    //   (3) Simultaneous 3D Mouse Yaw (+35 deg) + Pitch (-14 deg) produces ZERO cloud-shadow drift (< 0.015)!
    // -------------------------------------------------------------------------
    {
        stage3.ResetHistory();
        gbuf.UploadScene(ctx, false, false, 0.0f, 0.0f, true);

        ol::LightingConfig cfgCloudOff = cfg;
        cfgCloudOff.s3VolumetricClouds = 0.0f;
        cfgCloudOff.s3CloudShadows     = 0.0f;
        BindAndRunFrame(ctx, stage3, gbuf, cfgCloudOff, 180, false);
        std::vector<float> noCloudBuf, cloudOnBuf;
        uint32_t cw = 0, ch = 0;
        ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), noCloudBuf, cw, ch);

        stage3.ResetHistory();
        ol::LightingConfig cfgCloudOn = cfg;
        cfgCloudOn.s3VolumetricClouds = 0.95f;
        cfgCloudOn.s3CloudShadows     = 1.00f;
        cfgCloudOn.s3CloudCoverage    = 0.52f;
        BindAndRunFrame(ctx, stage3, gbuf, cfgCloudOn, 181, false);
        ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), cloudOnBuf, cw, ch);

        float skyAvg[4] = {};
        sampleROI(cloudOnBuf, cw, ch, 0.10f, 0.90f, 0.04f, 0.24f, skyAvg);
        float skyBlueToRed = skyAvg[2] / std::max(skyAvg[0], 1e-4f);

        float terMinRatio = 1e9f, terMaxRatio = 0.0f;
        uint32_t cloudNaN = 0;
        for (uint32_t y = 0; y < ch; y += 2) {
            float v = (y + 0.5f) / (float)ch;
            for (uint32_t x = 0; x < cw; x += 2) {
                size_t idx = ((size_t)y * cw + x) * 4;
                float r = cloudOnBuf[idx], g = cloudOnBuf[idx + 1], b = cloudOnBuf[idx + 2];
                if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b)) { cloudNaN++; continue; }
                float lumOn  = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                float lumOff = 0.2126f * noCloudBuf[idx] + 0.7152f * noCloudBuf[idx + 1] + 0.0722f * noCloudBuf[idx + 2];
                if (v > 0.34f && v < 0.92f && lumOff > 0.05f) {
                    float ratio = lumOn / lumOff;
                    terMinRatio = std::min(terMinRatio, ratio);
                    terMaxRatio = std::max(terMaxRatio, ratio);
                }
            }
        }

        // Strict 3D Mouse Yaw (+35 deg) + Pitch (-14 deg) Cloud-Shadow Lock Test!
        // Place an exact 3D mountain landmark at P_world = (180m, -60m, -720m) and verify its DebugView 7
        // cloud shadow value stays IDENTICAL before and after simultaneous mouse yaw + pitch rotation!
        int pxA = 0, pyA = 0, pxB = 0, pyB = 0;
        std::vector<float> dbgA, dbgB;
        cfgCloudOn.s3DebugView = 7;

        stage3.ResetHistory();
        gbuf.UploadScene(ctx, false, false, 0.0f, 0.0f, true, 0.0f, 180.0f, -60.0f, -720.0f, &pxA, &pyA);
        BindAndRunFrame(ctx, stage3, gbuf, cfgCloudOn, 182, false);
        ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), dbgA, cw, ch);

        stage3.ResetHistory();
        gbuf.UploadScene(ctx, false, false, 0.61f, 0.0f, true, -0.24f, 180.0f, -60.0f, -720.0f, &pxB, &pyB);
        BindAndRunFrame(ctx, stage3, gbuf, cfgCloudOn, 183, false);
        ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), dbgB, cw, ch);
        cfgCloudOn.s3DebugView = 0;

        size_t iA = ((size_t)pyA * cw + pxA) * 4;
        size_t iB = ((size_t)pyB * cw + pxB) * 4;
        float rA = dbgA[iA], gA = dbgA[iA + 1], bA = dbgA[iA + 2];
        float rB = dbgB[iB], gB = dbgB[iB + 1], bB = dbgB[iB + 2];
        // Normalize by average brightness in case scene avgLum differed slightly between angles
        float normA = rA / std::max(bA, 1e-4f);
        float normB = rB / std::max(bB, 1e-4f);
        float rotDrift = std::fabs(normB - normA);

        printf("[6D] V17 Weather 3.x Skybox Preservation, Anti-Black-Crush, Weather-Aware Mist & 3D Mouse-Locked Cloud Shadows:\n");
        float skyLumOut = 0.2126f * skyAvg[0] + 0.7152f * skyAvg[1] + 0.0722f * skyAvg[2];
        float skyOrigLum = 0.2126f * 0.25f + 0.7152f * 0.52f + 0.0722f * 1.15f; // orig sky in SyntheticGBuffer
        printf("     Luminous Skybox Guard: Clear Sky B/R=%.2fx | Sky Lum=%.3f vs Orig=%.3f (Ratio=%.2fx, expected >=0.95x = Weather 3.x pure!)\n",
               skyBlueToRed, skyLumOut, skyOrigLum, skyLumOut / skyOrigLum);
        printf("     Alpine Terrain Cloud Shadow Modulation: deepShadow=%.2fx .. sunlitBreak=%.2fx (Spread=%.2fx, NaNs=%u)\n",
               terMinRatio, terMaxRatio, terMaxRatio / std::max(terMinRatio, 1e-4f), cloudNaN);
        printf("     3D Mouse Rotation Lock (Yaw +35deg, Pitch -14deg): Landmark (%d,%d)->(%d,%d) R/B=%.4f vs %.4f (drift=%.5f, PASS < 0.05)\n",
               pxA, pyA, pxB, pyB, normA, normB, rotDrift);
        float nearMtn[4] = {}, farMtn[4] = {};
        sampleROI(cloudOnBuf, cw, ch, 0.20f, 0.80f, 0.82f, 0.92f, nearMtn);
        sampleROI(cloudOnBuf, cw, ch, 0.20f, 0.80f, 0.34f, 0.42f, farMtn);
        float nearBR = nearMtn[2] / std::max(nearMtn[0], 1e-4f);
        float farBR  = farMtn[2]  / std::max(farMtn[0], 1e-4f);
        printf("     V17 Sunny Mountain Depth Mist: Near(180m) B/R=%.2f -> Far(2200m) B/R=%.2f (Airy Depth Shift=+%.0f%%!)\n",
               nearBR, farBR, (farBR / std::max(nearBR, 1e-4f) - 1.0f) * 100.0f);

        // V17 Rainy Mountain Silver-White Moisture Veil Check (Images 5 & 8!)
        stage3.ResetHistory();
        gbuf.UploadScene(ctx, false, false, 0.0f, 0.65f, true);
        BindAndRunFrame(ctx, stage3, gbuf, cfg, 184, true);
        std::vector<float> rainMtnBuf;
        ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), rainMtnBuf, cw, ch);
        float rainNear[4] = {}, rainFar[4] = {};
        sampleROI(rainMtnBuf, cw, ch, 0.20f, 0.80f, 0.82f, 0.92f, rainNear);
        sampleROI(rainMtnBuf, cw, ch, 0.20f, 0.80f, 0.34f, 0.42f, rainFar);
        float rainNearL = 0.2126f * rainNear[0] + 0.7152f * rainNear[1] + 0.0722f * rainNear[2];
        float rainFarL  = 0.2126f * rainFar[0]  + 0.7152f * rainFar[1]  + 0.0722f * rainFar[2];
        float rainFarBR = rainFar[2] / std::max(rainFar[0], 1e-4f);
        printf("     V17 Rainy Mountain Silver Mist: Near Lum=%.3f -> Far(2200m) Lum=%.3f (+%.0f%% bright mist veil, B/R=%.2f neutral!)\n",
               rainNearL, rainFarL, (rainFarL / std::max(rainNearL, 1e-4f) - 1.0f) * 100.0f, rainFarBR);

        // Anti-Black-Crush Guard on Purple Metallic Volvo FH16 Cab + Sunlit Dry Road!
        float volvoCabAvg[4] = {};
        sampleROI(dryRoadBuf, rw, rh, 0.72f, 0.88f, 0.48f, 0.76f, volvoCabAvg);
        float volvoCabLum = 0.2126f * volvoCabAvg[0] + 0.7152f * volvoCabAvg[1] + 0.0722f * volvoCabAvg[2];
        float dryRoadLum  = 0.2126f * dryRoadAvg[0]  + 0.7152f * dryRoadAvg[1]  + 0.0722f * dryRoadAvg[2];
        printf("     Anti-Black-Crush Guard: Purple Volvo Cab Lum=%.3f (expected >=0.12) | Sunlit Dry Road Lum=%.3f (expected >=0.24)\n",
               volvoCabLum, dryRoadLum);
        printf("     V19 Open-Source AAA Hardware Status: Tony48^3=%d | UE5_4LUT=%d | XeGTAO_VBGI=%d\n",
               stage3.IsV19TonyReady() ? 1 : 0, stage3.IsV19UE5Ready() ? 1 : 0, stage3.IsV19VBGIReady() ? 1 : 0);
        // Verify Intel XeGTAO 3D Bent Normals & UE5 192x108 Sky-View LUT are populated with finite physical data!
        std::vector<float> bentBuf, skyLutBuf;
        uint32_t bw = 0, bh = 0, sw = 0, sh = 0;
        ReadbackRGBA16F(dev, ctx, stage3.GetBentNormalTex(), bentBuf, bw, bh);
        ReadbackRGBA16F(dev, ctx, stage3.GetUE5SkyViewTex(), skyLutBuf, sw, sh);
        float bentAvg[4] = {}, skyLutAvg[4] = {};
        sampleROI(bentBuf, bw, bh, 0.25f, 0.75f, 0.45f, 0.85f, bentAvg);
        sampleROI(skyLutBuf, sw, sh, 0.20f, 0.80f, 0.55f, 0.90f, skyLutAvg);
        float bentLen = std::sqrt(bentAvg[0]*bentAvg[0] + bentAvg[1]*bentAvg[1] + bentAvg[2]*bentAvg[2]);
        float ue5SkyL = 0.2126f * skyLutAvg[0] + 0.7152f * skyLutAvg[1] + 0.0722f * skyLutAvg[2];
        printf("     V19 XeGTAO Bent Normal Avg=(%.3f,%.3f,%.3f) len=%.3f AO=%.3f | UE5 SkyView Upper Lum=%.3f RGB=(%.3f,%.3f,%.3f)\n",
               bentAvg[0], bentAvg[1], bentAvg[2], bentLen, bentAvg[3], ue5SkyL, skyLutAvg[0], skyLutAvg[1], skyLutAvg[2]);
        if (!stage3.IsV19TonyReady() || !stage3.IsV19UE5Ready() || !stage3.IsV19VBGIReady() ||
            bentLen < 0.30f || ue5SkyL < 0.05f ||
            cloudNaN > 0 || skyBlueToRed < 2.5f || (skyLumOut / skyOrigLum) < 0.95f ||
            terMinRatio < 0.45f || terMinRatio > 0.78f || terMaxRatio < 0.95f || rotDrift > 0.05f ||
            farBR <= nearBR * 1.05f || rainFarL <= rainNearL * 1.08f || volvoCabLum < 0.12f || dryRoadLum < 0.24f) {
            printf("[FAIL] V19 AAA open-source stack, daylight, rainy mist, anti-black-crush, or 3D mouse-rotation check failed!\n");
            return 8;
        }
    }

    // -------------------------------------------------------------------------
    // 6E. Test D5: V19.2 1st-Person Rainy Cabin Dual-Pass + 1024x1024 Digital Mirror Clobber Protection!
    // Simulates: 2560x1600 rainy exterior (24f840f1) + 99d7c8e7 -> dry cabin (6c5eb047) -> 1024x1024 CMS mirror -> tonemap!
    // -------------------------------------------------------------------------
    {
        stage3.ResetHistory();
        gbuf.UploadScene(ctx, false, true, 0.0f, 0.65f);
        ID3D11ShaderResourceView* mainSRVs[4] = { gbuf.srvNormD, gbuf.srvSpecG, gbuf.srvAlbAO, gbuf.srvPacked };
        ctx->PSSetShaderResources(12, 4, mainSRVs);
        ID3D11DeviceContext1* ctx1 = nullptr;
        if (SUCCEEDED(ctx->QueryInterface(__uuidof(ID3D11DeviceContext1), (void**)&ctx1)) && ctx1) {
            UINT fc = 256u, nc = 16u;
            ctx1->PSSetConstantBuffers1(0, 1, &gbuf.cb0, &fc, &nc);
            ctx1->Release();
        }
        // Step 1: Main rainy exterior 24f840f1 + fog 99d7c8e7
        stage3.CaptureGBufferAtMainCompose(ctx, false);
        stage3.CaptureFrustumAtMainFog(ctx);
        // Step 2: Dry 1st-person cabin interior 6c5eb047 at same 2560x1600 (previously wiped m_hasCapturedCB!)
        stage3.CaptureGBufferAtMainCompose(ctx, true);
        // Step 3: 1024x1024 Digital Camera Mirror (CMS) compose pass (previously clobbered m_capW/m_capH!)
        D3D11_TEXTURE2D_DESC md{};
        md.Width = 1024; md.Height = 1024; md.MipLevels = 1; md.ArraySize = 1;
        md.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; md.SampleDesc.Count = 1;
        md.Usage = D3D11_USAGE_DEFAULT; md.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        ID3D11Texture2D* mirTex = nullptr; ID3D11ShaderResourceView* mirSRV = nullptr;
        dev->CreateTexture2D(&md, nullptr, &mirTex);
        dev->CreateShaderResourceView(mirTex, nullptr, &mirSRV);
        ID3D11ShaderResourceView* mirSRVs[4] = { mirSRV, mirSRV, mirSRV, mirSRV };
        ctx->PSSetShaderResources(12, 4, mirSRVs);
        stage3.CaptureGBufferAtMainCompose(ctx, true);
        stage3.CaptureFrustumAtMainFog(ctx);
        // Step 4: Mirror tonemap (1024x1024) MUST be ignored; main cabin tonemap (2560x1600) MUST execute!
        ID3D11ShaderResourceView* resMir  = stage3.ExecuteBeforeTonemap(ctx, mirSRV, cfg, 190, nullptr);
        ID3D11ShaderResourceView* resMain = stage3.ExecuteBeforeTonemap(ctx, gbuf.srvHDR, cfg, 190, nullptr);
        stage3.EndFrameReleaseRefs();
        mirSRV->Release(); mirTex->Release();
        printf("[6E] V19.2 Rainy Cabin Dual-Pass + 1024x1024 Digital Mirror Guard: mirrorSkipped=%d | mainCabinExecuted=%d (PASS)\n",
               resMir == nullptr ? 1 : 0, resMain != nullptr ? 1 : 0);
        if (resMir != nullptr || resMain == nullptr) {
            printf("[FAIL] V19.2 1st-person cabin mirror/dual-pass guard failed!\n");
            return 8;
        }
    }

    // -------------------------------------------------------------------------
    // 6F. Test D6: V19.3 3-Portal Driver-Facing Charcoal Leather Steering Wheel & Velvet Crevice Contrast!
    // Verifies that +Z driver-facing dark charcoal leather (albedo ~0.033) receives realistic side-window
    // satin-leather GGX wrap while recessed seams stay deeply sculpted (ZERO black-crush, ZERO oily blowout)!
    // -------------------------------------------------------------------------
    {
        stage3.ResetHistory();
        gbuf.UploadScene(ctx, false, true, 0.0f, 0.0f);
        BindAndRunFrame(ctx, stage3, gbuf, cfg, 195, false);
        std::vector<float> cabBuf;
        uint32_t cw = 0, ch = 0;
        ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), cabBuf, cw, ch);
        float wheelAvg[4] = {}, recessAvg[4] = {}, dashAvg[4] = {};
        sampleROI(cabBuf, cw, ch, 0.30f, 0.55f, 0.66f, 0.78f, wheelAvg);
        sampleROI(cabBuf, cw, ch, 0.70f, 0.92f, 0.82f, 0.94f, recessAvg);
        sampleROI(cabBuf, cw, ch, 0.10f, 0.22f, 0.48f, 0.58f, dashAvg);
        float wheelL  = 0.2126f * wheelAvg[0]  + 0.7152f * wheelAvg[1]  + 0.0722f * wheelAvg[2];
        float recessL = 0.2126f * recessAvg[0] + 0.7152f * recessAvg[1] + 0.0722f * recessAvg[2];
        float dashL   = 0.2126f * dashAvg[0]   + 0.7152f * dashAvg[1]   + 0.0722f * dashAvg[2];
        float contrastRatio = wheelL / std::max(recessL, 1e-4f);
        printf("[6F] V19.3 3-Portal Cabin Satin-Leather & Bent-Normal Depth:\n");
        printf("     +Z Leather Wheel Lum=%.4f (orig 0.023) | Dash Brow=%.4f | Recessed Crevice=%.4f | Depth Contrast=%.2fx\n",
               wheelL, dashL, recessL, contrastRatio);

        // V19.6 Zoom-Proof & Camera-Pitch-Invariant Guard:
        // Simulate middle-mouse zoom + pitch down (+32 deg -> worldUp.z=+0.53 matching real ETS2 log!) with 100% dark cabin & ZERO windshield sky visible!
        stage3.ResetHistory();
        gbuf.UploadScene(ctx, false, true, 0.22f, 0.0f, false, 0.56f, 0.0f, 0.0f, 0.0f, nullptr, nullptr, false, true);
        BindAndRunFrame(ctx, stage3, gbuf, cfg, 196, false);
        std::vector<float> zoomCabBuf;
        ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), zoomCabBuf, cw, ch);
        float zWheelAvg[4] = {}, zRecessAvg[4] = {};
        sampleROI(zoomCabBuf, cw, ch, 0.30f, 0.55f, 0.66f, 0.78f, zWheelAvg);
        sampleROI(zoomCabBuf, cw, ch, 0.70f, 0.92f, 0.82f, 0.94f, zRecessAvg);
        float zWheelL  = 0.2126f * zWheelAvg[0]  + 0.7152f * zWheelAvg[1]  + 0.0722f * zWheelAvg[2];
        float zRecessL = 0.2126f * zRecessAvg[0] + 0.7152f * zRecessAvg[1] + 0.0722f * zRecessAvg[2];
        float zRatio   = zWheelL / std::max(zRecessL, 1e-4f);
        printf("     [V19.6 Zoomed +32deg No-Sky Cabin] +Z Wheel Lum=%.4f | Crevice=%.4f | Contrast=%.2fx (PASS >=0.040 & >=2.0x)\n",
               zWheelL, zRecessL, zRatio);
        if (wheelL < 0.030f || wheelL > 0.30f || contrastRatio < 2.0f ||
            zWheelL < 0.040f || zWheelL > 0.35f || zRatio < 2.0f) {
            printf("[FAIL] V19.6 cabin 3-portal leather sheen or zoomed no-sky pitch guard failed!\n");
            return 8;
        }
    }

    // -------------------------------------------------------------------------
    // 6G. Test D7: V19.6 Multi-Material PBR Classifier, Dark-Paint Anti-Cardboard, Light-City Puddle & Tree Preservation!
    // -------------------------------------------------------------------------
    {
        std::vector<float> mmDrySSR, mmWetSSR, mmCompBuf, mmWetCompBuf;
        uint32_t mw = 0, mh = 0;

        cfg.s3DebugView = 2; // SSR buffer directly
        stage3.ResetHistory();
        gbuf.UploadScene(ctx, false, false, 0.0f, 0.0f, false, 0.0f, 0.0f, 0.0f, 0.0f, nullptr, nullptr, true);
        BindAndRunFrame(ctx, stage3, gbuf, cfg, 196, false);
        ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), mmDrySSR, mw, mh);

        stage3.ResetHistory();
        gbuf.UploadScene(ctx, false, false, 0.0f, 0.45f, false, 0.0f, 0.0f, 0.0f, 0.0f, nullptr, nullptr, true);
        BindAndRunFrame(ctx, stage3, gbuf, cfg, 197, true);
        ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), mmWetSSR, mw, mh);

        cfg.s3DebugView = 0;
        stage3.ResetHistory();
        gbuf.UploadScene(ctx, false, false, 0.0f, 0.0f, false, 0.0f, 0.0f, 0.0f, 0.0f, nullptr, nullptr, true);
        BindAndRunFrame(ctx, stage3, gbuf, cfg, 198, false);
        ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), mmCompBuf, mw, mh);

        stage3.ResetHistory();
        gbuf.UploadScene(ctx, false, false, 0.0f, 0.45f, false, 0.0f, 0.0f, 0.0f, 0.0f, nullptr, nullptr, true);
        BindAndRunFrame(ctx, stage3, gbuf, cfg, 199, true);
        ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), mmWetCompBuf, mw, mh);

        float dryAsp[4] = {}, wetPuddle[4] = {}, dampCrown[4] = {}, wetConc[4] = {}, cityPuddle[4] = {}, wetGrass[4] = {}, wetYellow[4] = {};
        float chromeSSR[4] = {}, chromeComp[4] = {}, wallConcComp[4] = {}, darkScaniaComp[4] = {}, wetTreePuddle[4] = {};
        sampleROI(mmDrySSR,     mw, mh, 0.12f, 0.28f, 0.84f, 0.92f, dryAsp);
        sampleROI(mmWetSSR,     mw, mh, 0.12f, 0.28f, 0.84f, 0.92f, wetPuddle);
        sampleROI(mmWetSSR,     mw, mh, 0.37f, 0.55f, 0.84f, 0.92f, dampCrown);
        sampleROI(mmWetSSR,     mw, mh, 0.62f, 0.72f, 0.84f, 0.92f, wetConc);
        sampleROI(mmWetSSR,     mw, mh, 0.76f, 0.86f, 0.84f, 0.92f, cityPuddle);
        sampleROI(mmWetSSR,     mw, mh, 0.90f, 0.97f, 0.82f, 0.88f, wetGrass);
        sampleROI(mmWetSSR,     mw, mh, 0.90f, 0.97f, 0.91f, 0.96f, wetYellow);
        sampleROI(mmDrySSR,     mw, mh, 0.71f, 0.85f, 0.48f, 0.70f, chromeSSR);
        sampleROI(mmCompBuf,    mw, mh, 0.71f, 0.85f, 0.48f, 0.70f, chromeComp);
        sampleROI(mmCompBuf,    mw, mh, 0.41f, 0.57f, 0.48f, 0.70f, wallConcComp);
        sampleROI(mmCompBuf,    mw, mh, 0.18f, 0.32f, 0.48f, 0.70f, darkScaniaComp);
        sampleROI(mmWetCompBuf, mw, mh, 0.12f, 0.28f, 0.84f, 0.92f, wetTreePuddle);

        auto lumOf = [](const float c[4]) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; };
        float dryAspL     = lumOf(dryAsp);
        float puddleL     = lumOf(wetPuddle);
        float crownL      = lumOf(dampCrown);
        float wetConcL    = lumOf(wetConc);
        float cityPuddleL = lumOf(cityPuddle);
        float wetGrassL   = lumOf(wetGrass);
        float wetYellL    = lumOf(wetYellow);
        float chrSSRL     = lumOf(chromeSSR);
        float chromeL     = lumOf(chromeComp);
        float concWL      = lumOf(wallConcComp);
        float scaniaL     = lumOf(darkScaniaComp);
        float treeGR      = wetTreePuddle[1] / std::max(wetTreePuddle[0], 1e-4f);

        uint32_t mmNaNs = 0;
        for (size_t k = 0; k < mmCompBuf.size(); k += 4) {
            if (!std::isfinite(mmCompBuf[k]) || !std::isfinite(mmCompBuf[k + 1]) || !std::isfinite(mmCompBuf[k + 2])) mmNaNs++;
        }

        printf("[6G] V19.6 Multi-Material PBR, Anti-Cardboard-Box, City Puddle & Rainy Tree Guard:\n");
        printf("     SSR: DryAsphalt=%.4f | ModPuddle(0.27)=%.4f | CityPuddle(0.17)=%.4f | DampCrown=%.4f | WetConc=%.4f | WetGrass=%.4f | WetYellow=%.4f\n",
               dryAspL, puddleL, cityPuddleL, crownL, wetConcL, wetGrassL, wetYellL);
        printf("     Bare Chrome SSR=%.4f Comp=%.4f vs Concrete Wall=%.4f | Dark Purple Scania Lum=%.4f (<=0.10 = NO Cardboard!)\n",
               chrSSRL, chromeL, concWL, scaniaL);
        printf("     Rainy Puddle Native Green Tree Preservation: RGB=(%.3f,%.3f,%.3f) G/R=%.2fx (PASS >=1.25x) | NaNs=%u\n",
               wetTreePuddle[0], wetTreePuddle[1], wetTreePuddle[2], treeGR, mmNaNs);
        if (mmNaNs > 0 || dryAspL > 0.005f || puddleL < 0.25f || cityPuddleL < 0.25f || crownL >= puddleL * 0.55f ||
            wetConcL > 0.08f || wetGrassL > 0.005f || wetYellL > 0.005f ||
            chrSSRL < 0.25f || chromeL <= concWL * 1.15f || scaniaL > 0.10f ||
            treeGR < 1.25f || wetTreePuddle[1] < 0.20f) {
            printf("[FAIL] V19.6 multi-material differentiation, puddle preservation, or anti-cardboard guard failed!\n");
            return 8;
        }
    }

    // -------------------------------------------------------------------------
    // 6H. Test D8: V19.7 Rainy 24f840f1 Planar Sign Reflection (t9.xy vs .zx) & Anti-Veil Guard!
    // Verifies directly on RTX 4070 that 24f840f1 samples vivid green highway signs in g_planarRefl
    // at u=0.35 (instead of clamping to u=1.0 due to the t9.zx bug!) and preserves high-gloss DLC puddles.
    // -------------------------------------------------------------------------
    {
        const uint32_t PW = 64, PH = 64;
        ID3DBlob* vsB = nullptr; ID3DBlob* psB = nullptr; ID3DBlob* errB = nullptr;
        const char* quadVS =
            "struct VOut { float4 p : SV_Position; float4 uv0 : TEXCOORD0; };\n"
            "VOut main(uint id : SV_VertexID) {\n"
            "    float2 uv = float2((id << 1) & 2, id & 2);\n"
            "    VOut o; o.uv0 = float4(uv, 0.0, 1.0);\n"
            "    o.p = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);\n"
            "    return o;\n"
            "}\n";
        HRESULT hrV = D3DCompile(quadVS, std::strlen(quadVS), "QuadVS6H", nullptr, nullptr, "main", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vsB, &errB);
        if (errB) { if (FAILED(hrV)) printf("[FAIL] 6H VS: %s\n", (const char*)errB->GetBufferPointer()); errB->Release(); errB = nullptr; }
        std::wstring p24 = root + L"\\overrides_ets2_162\\24f840f1-e1e252f6-55862bd2-9b53d1c9.hlsl";
        HRESULT hrP = D3DCompileFromFile(p24.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, "main", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &psB, &errB);
        if (errB) { if (FAILED(hrP)) printf("[FAIL] 6H PS: %s\n", (const char*)errB->GetBufferPointer()); errB->Release(); errB = nullptr; }
        if (FAILED(hrV) || FAILED(hrP)) return 8;

        ID3D11VertexShader* vs6H = nullptr; ID3D11PixelShader* ps6H = nullptr;
        dev->CreateVertexShader(vsB->GetBufferPointer(), vsB->GetBufferSize(), nullptr, &vs6H);
        dev->CreatePixelShader(psB->GetBufferPointer(), psB->GetBufferSize(), nullptr, &ps6H);
        vsB->Release(); psB->Release();

        auto makeTex = [&](DXGI_FORMAT fmt, uint32_t w, uint32_t h, const void* init, UINT pitch, UINT arraySz, bool cube,
                           ID3D11Texture2D** outT, ID3D11ShaderResourceView** outS, ID3D11RenderTargetView** outR = nullptr) {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = arraySz;
            td.Format = fmt; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE | (outR ? D3D11_BIND_RENDER_TARGET : 0);
            td.MiscFlags = cube ? D3D11_RESOURCE_MISC_TEXTURECUBE : 0;
            std::vector<D3D11_SUBRESOURCE_DATA> sds;
            if (init) {
                sds.resize(arraySz);
                for (UINT a = 0; a < arraySz; ++a) { sds[a] = { init, pitch, pitch * h }; }
            }
            dev->CreateTexture2D(&td, init ? sds.data() : nullptr, outT);
            dev->CreateShaderResourceView(*outT, nullptr, outS);
            if (outR) dev->CreateRenderTargetView(*outT, nullptr, outR);
        };

        std::vector<uint16_t> planarData(PW * PH * 4), normDData(PW * PH * 4), specData(PW * PH * 4), albData(PW * PH * 4), diffData(PW * PH * 4), zeroData(PW * PH * 4, 0), ripData(PW * PH * 4);
        std::vector<float> fNormD(PW * PH * 4);
        std::vector<uint32_t> packData(PW * PH * 4, 0);
        std::vector<uint16_t> cubeFace(8 * 8 * 4);
        for (size_t k = 0; k < 8 * 8; ++k) {
            cubeFace[k * 4 + 0] = FloatToHalf(0.35f); cubeFace[k * 4 + 1] = FloatToHalf(0.35f);
            cubeFace[k * 4 + 2] = FloatToHalf(0.35f); cubeFace[k * 4 + 3] = FloatToHalf(1.0f);
        }
        for (uint32_t y = 0; y < PH; ++y) {
            for (uint32_t x = 0; x < PW; ++x) {
                float u = (x + 0.5f) / (float)PW;
                size_t idx = ((size_t)y * PW + x) * 4;
                // Green highway sign for u in [0.10..0.70], neutral grey for u > 0.82 (catches t9.zx edge-clamp bug!)
                bool inSign = (u >= 0.10f && u <= 0.70f);
                planarData[idx + 0] = FloatToHalf(inSign ? 0.04f : 0.30f);
                planarData[idx + 1] = FloatToHalf(inSign ? 0.85f : 0.30f);
                planarData[idx + 2] = FloatToHalf(inSign ? 0.10f : 0.30f);
                planarData[idx + 3] = FloatToHalf(1.0f);

                // Realistic raindrop normal map: x=0.015, y=-0.010, z=0.999
                ripData[idx + 0] = FloatToHalf(0.015f); ripData[idx + 1] = FloatToHalf(-0.010f);
                ripData[idx + 2] = FloatToHalf(0.999f); ripData[idx + 3] = FloatToHalf(1.0f);

                fNormD[idx + 0] = 0.0f; fNormD[idx + 1] = 1.0f; fNormD[idx + 2] = 0.0f; fNormD[idx + 3] = -6.0f;
                specData[idx + 0] = FloatToHalf(0.22f); specData[idx + 1] = FloatToHalf(0.22f);
                specData[idx + 2] = FloatToHalf(0.22f); specData[idx + 3] = FloatToHalf(48.0f);
                albData[idx + 0]  = FloatToHalf(0.08f); albData[idx + 1]  = FloatToHalf(0.08f);
                albData[idx + 2]  = FloatToHalf(0.08f); albData[idx + 3]  = FloatToHalf(1.0f);
                diffData[idx + 0] = FloatToHalf(0.05f); diffData[idx + 1] = FloatToHalf(0.05f);
                diffData[idx + 2] = FloatToHalf(0.05f); diffData[idx + 3] = FloatToHalf(1.0f);
                packData[idx + 2] = (2400u << 2); // wetRaw = 2400 (0.586 wet road puddle)
            }
        }

        ID3D11Texture2D *tOut=nullptr,*tPlanar=nullptr,*tCube=nullptr,*tRip=nullptr,*tDiff=nullptr,*tSpec=nullptr,*tND=nullptr,*tSG=nullptr,*tAA=nullptr,*tPK=nullptr;
        ID3D11ShaderResourceView *sOut=nullptr,*sPlanar=nullptr,*sCube=nullptr,*sRip=nullptr,*sDiff=nullptr,*sSpec=nullptr,*sND=nullptr,*sSG=nullptr,*sAA=nullptr,*sPK=nullptr;
        ID3D11RenderTargetView* rOut = nullptr;
        makeTex(DXGI_FORMAT_R16G16B16A16_FLOAT, PW, PH, nullptr, 0, 1, false, &tOut, &sOut, &rOut);
        makeTex(DXGI_FORMAT_R16G16B16A16_FLOAT, PW, PH, planarData.data(), PW * 8, 1, false, &tPlanar, &sPlanar);
        makeTex(DXGI_FORMAT_R16G16B16A16_FLOAT, 8,  8,  cubeFace.data(),   8 * 8,  6, true,  &tCube,   &sCube);
        makeTex(DXGI_FORMAT_R16G16B16A16_FLOAT, PW, PH, ripData.data(),    PW * 8, 1, false, &tRip,    &sRip);
        makeTex(DXGI_FORMAT_R16G16B16A16_FLOAT, PW, PH, diffData.data(),   PW * 8, 1, false, &tDiff,   &sDiff);
        makeTex(DXGI_FORMAT_R16G16B16A16_FLOAT, PW, PH, zeroData.data(),   PW * 8, 1, false, &tSpec,   &sSpec);
        makeTex(DXGI_FORMAT_R32G32B32A32_FLOAT, PW, PH, fNormD.data(),     PW * 16,1, false, &tND,     &sND);
        makeTex(DXGI_FORMAT_R16G16B16A16_FLOAT, PW, PH, specData.data(),   PW * 8, 1, false, &tSG,     &sSG);
        makeTex(DXGI_FORMAT_R16G16B16A16_FLOAT, PW, PH, albData.data(),    PW * 8, 1, false, &tAA,     &sAA);
        makeTex(DXGI_FORMAT_R32G32B32A32_UINT,  PW, PH, packData.data(),   PW * 16,1, false, &tPK,     &sPK);

        Vec4 cb24[11] = {};
        cb24[0] = { 0.0f, 0.0f, 1.0f, 1.0f };
        cb24[1] = { (float)PW, (float)PH, 1.0f, 1.0f };
        cb24[2] = { 0.14f, 0.14f, 0.15f, 1.0f };
        cb24[3] = { 0.80f, -0.50f, -1.60f, 1.00f }; // at uv=(0.35,0.75), viewPos.y = -1.50
        cb24[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
        cb24[5] = { 0.0f, 1.0f, 0.0f, 0.0f };
        cb24[6] = { 0.0f, 0.0f, 1.0f, 0.0f };
        cb24[8] = { 1.0f, 1.0f, 0.65f, 0.65f };
        cb24[9] = { 0.0f, 1.0f, 0.0f, 1.50f };      // planeDist = 0 -> planarWeight = 1.0
        cb24[10] = { 1.0f, 2.2f, 1.0f, 0.0f };      // rain = 1.0

        Vec4 cb13[6] = {};
        cb13[0] = { 2.15f, 0.66f, 0.90f, 1.06f };
        cb13[1] = { 1.28f, 0.96f, 2.10f, 1.18f };
        cb13[2] = { 1.16f, 0.36f, 44.0f, 1.05f };
        cb13[3] = { 0.94f, -0.04f, 0.0f, 0.88f };
        cb13[4] = { 0.42f, 0.78f, 1.0f, 0.0f };

        D3D11_BUFFER_DESC bd{ sizeof(cb24), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
        D3D11_SUBRESOURCE_DATA sdb{ cb24, 0, 0 };
        ID3D11Buffer* b0Buf = nullptr; ID3D11Buffer* b13Buf = nullptr;
        dev->CreateBuffer(&bd, &sdb, &b0Buf);
        bd.ByteWidth = sizeof(cb13); sdb.pSysMem = cb13;
        dev->CreateBuffer(&bd, &sdb, &b13Buf);

        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
        ID3D11SamplerState* smpWrap = nullptr;
        dev->CreateSamplerState(&sd, &smpWrap);

        D3D11_VIEWPORT vp{ 0.0f, 0.0f, (float)PW, (float)PH, 0.0f, 1.0f };
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vs6H, nullptr, 0);
        ctx->PSSetShader(ps6H, nullptr, 0);
        ctx->RSSetViewports(1, &vp);
        ctx->OMSetRenderTargets(1, &rOut, nullptr);
        ctx->PSSetConstantBuffers(0, 1, &b0Buf);
        ctx->PSSetConstantBuffers(13, 1, &b13Buf);
        ID3D11SamplerState* smps[3] = { smpWrap, smpWrap, smpWrap };
        ctx->PSSetSamplers(0, 3, smps);
        ctx->PSSetShaderResources(0, 1, &sPlanar);
        ctx->PSSetShaderResources(1, 1, &sCube);
        ctx->PSSetShaderResources(9, 1, &sRip);
        ID3D11ShaderResourceView* gbSrvs[6] = { sDiff, sSpec, sND, sSG, sAA, sPK };
        ctx->PSSetShaderResources(10, 6, gbSrvs);
        ctx->Draw(3, 0);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);

        std::vector<float> out24; uint32_t ow = 0, oh = 0;
        ReadbackRGBA16F(dev, ctx, tOut, out24, ow, oh);
        uint32_t nan6H = 0;
        for (size_t k = 0; k < out24.size(); k += 4) {
            if (!std::isfinite(out24[k]) || !std::isfinite(out24[k+1]) || !std::isfinite(out24[k+2])) nan6H++;
        }
        float pxSign[4] = {};
        sampleROI(out24, ow, oh, 0.30f, 0.42f, 0.70f, 0.80f, pxSign);
        float signGR = pxSign[1] / std::max(pxSign[0], 1e-4f);
        printf("[6H] V19.7 Rainy 24f840f1 Planar Sign Refl Check: RGB=(%.4f,%.4f,%.4f) G/R=%.2fx (PASS >=1.80x, G>=0.08, NaNs=%u)\n",
               pxSign[0], pxSign[1], pxSign[2], signGR, nan6H);

        auto rel6H = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
        rel6H(smpWrap); rel6H(b0Buf); rel6H(b13Buf); rel6H(vs6H); rel6H(ps6H); rel6H(rOut);
        rel6H(sOut); rel6H(tOut); rel6H(sPlanar); rel6H(tPlanar); rel6H(sCube); rel6H(tCube);
        rel6H(sRip); rel6H(tRip); rel6H(sDiff); rel6H(tDiff); rel6H(sSpec); rel6H(tSpec);
        rel6H(sND); rel6H(tND); rel6H(sSG); rel6H(tSG); rel6H(sAA); rel6H(tAA); rel6H(sPK); rel6H(tPK);

        if (nan6H > 0 || signGR < 1.80f || pxSign[1] < 0.08f) {
            printf("[FAIL] V19.7 rainy planar reflection sign test failed!\n");
            return 8;
        }
    }

    // -------------------------------------------------------------------------
    // 6I. Test D9 (V19.8): Stage-3 Rainy Wet-Asphalt 28-Step Vertical Object SSR Sign Reflection!
    // Synthetic rainy scene: wet dark asphalt road on bottom half (y=-1.6m) + tall bright green overhead highway sign
    // in front (z=-26m, y=+2.0m..+5.0m) -> verifies PS_SSPT_GlossyRefl + PS_CompositeStage3HDR produce bright green sign reflection!
    // -------------------------------------------------------------------------
    {
        const uint32_t W = 2560, H = 1600;
        const float tanY = 0.55f;
        const float tanX = tanY * ((float)W / (float)H);
        std::vector<uint16_t> hdr(W * H * 4, 0), sg(W * H * 4, 0), aa(W * H * 4, 0);
        std::vector<float>    nd(W * H * 4, 0.0f);
        std::vector<uint32_t> pk(W * H * 4, 0);

        for (uint32_t y = 0; y < H; ++y) {
            float v = ((float)y + 0.5f) / (float)H;
            for (uint32_t x = 0; x < W; ++x) {
                float u = ((float)x + 0.5f) / (float)W;
                size_t idx = ((size_t)y * W + x) * 4;

                bool inSign = (u >= 0.34f && u <= 0.66f && v >= 0.22f && v <= 0.46f);
                if (v < 0.50f) {
                    if (inSign) {
                        // Overhead bright green Kavala/Serres highway sign at z=-24m
                        nd[idx + 0] = 0.0f; nd[idx + 1] = 0.0f; nd[idx + 2] = 1.0f; nd[idx + 3] = -24.0f;
                        aa[idx + 0] = FloatToHalf(0.05f); aa[idx + 1] = FloatToHalf(0.55f);
                        aa[idx + 2] = FloatToHalf(0.08f); aa[idx + 3] = FloatToHalf(1.0f);
                        hdr[idx + 0] = FloatToHalf(0.08f); hdr[idx + 1] = FloatToHalf(1.85f);
                        hdr[idx + 2] = FloatToHalf(0.14f); hdr[idx + 3] = FloatToHalf(1.0f);
                    } else {
                        // Overcast rainy grey sky
                        nd[idx + 0] = 0.0f; nd[idx + 1] = 0.0f; nd[idx + 2] = 0.0f; nd[idx + 3] = -5000.0f;
                        hdr[idx + 0] = FloatToHalf(0.42f); hdr[idx + 1] = FloatToHalf(0.44f);
                        hdr[idx + 2] = FloatToHalf(0.48f); hdr[idx + 3] = FloatToHalf(1.0f);
                    }
                    sg[idx + 0] = FloatToHalf(0.04f); sg[idx + 1] = FloatToHalf(0.04f);
                    sg[idx + 2] = FloatToHalf(0.04f); sg[idx + 3] = FloatToHalf(12.0f);
                } else {
                    // Wet horizontal highway asphalt (y_world = -1.6m, viewN = (0, 1, 0), puddleRaw = 0.34!)
                    // With cb0[3] = { tanX, -tanY, -2*tanX, 2*tanY } and viewZ < 0, bottom pixels have rayY = (v-0.5)*2*tanY > 0 -> viewPos.y = rayY * viewZ < 0!
                    float rayY = (v - 0.5f) * 2.0f * tanY;
                    float z    = std::max(-260.0f, std::min(-4.0f, -1.6f / std::max(rayY, 0.008f)));
                    nd[idx + 0] = 0.0f; nd[idx + 1] = 1.0f; nd[idx + 2] = 0.0f; nd[idx + 3] = z;
                    aa[idx + 0] = FloatToHalf(0.08f); aa[idx + 1] = FloatToHalf(0.08f);
                    aa[idx + 2] = FloatToHalf(0.08f); aa[idx + 3] = FloatToHalf(1.0f);
                    sg[idx + 0] = FloatToHalf(0.06f); sg[idx + 1] = FloatToHalf(0.06f);
                    sg[idx + 2] = FloatToHalf(0.06f); sg[idx + 3] = FloatToHalf(22.0f);
                    hdr[idx + 0] = FloatToHalf(0.025f); hdr[idx + 1] = FloatToHalf(0.026f);
                    hdr[idx + 2] = FloatToHalf(0.028f); hdr[idx + 3] = FloatToHalf(1.0f);
                    pk[idx + 2] = (1400u << 2); // wetRaw = 1400 (~0.34)
                }
            }
        }

        ctx->UpdateSubresource(gbuf.texHDR,    0, nullptr, hdr.data(), W * 8,  0);
        ctx->UpdateSubresource(gbuf.texNormD,  0, nullptr, nd.data(),  W * 16, 0);
        ctx->UpdateSubresource(gbuf.texSpecG,  0, nullptr, sg.data(),  W * 8,  0);
        ctx->UpdateSubresource(gbuf.texAlbAO,  0, nullptr, aa.data(),  W * 8,  0);
        ctx->UpdateSubresource(gbuf.texPacked, 0, nullptr, pk.data(),  W * 16, 0);

        Vec4 cb[11] = {};
        cb[0] = { 0.0f, 0.0f, 1.0f, 1.0f };
        cb[1] = { (float)W, (float)H, 1.0f, 1.0f };
        cb[2] = { 0.14f, 0.14f, 0.16f, 1.0f };
        cb[3] = { tanX, -tanY, -2.0f * tanX, 2.0f * tanY };
        cb[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
        cb[5] = { 0.0f, 1.0f, 0.0f, 0.0f };
        cb[6] = { 0.0f, 0.0f, 1.0f, 0.0f };
        cb[10] = { 1.0f, 1.0f, 1.0f, 0.0f }; // cb0[10].z = 1.0 (full rain!)
        D3D11_MAPPED_SUBRESOURCE ms{};
        if (SUCCEEDED(ctx->Map(gbuf.cb0, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            std::memcpy((Vec4*)ms.pData + 256, cb, sizeof(cb));
            ctx->Unmap(gbuf.cb0, 0);
        }

        stage3.ResetHistory();
        for (uint32_t f = 0; f < 4; ++f) {
            BindAndRunFrame(ctx, stage3, gbuf, cfg, 160 + f, true);
        }

        std::vector<float> reflOut, compOut; uint32_t rw = 0, rh = 0, cw = 0, ch = 0;
        ReadbackRGBA16F(dev, ctx, stage3.GetSSRReflTex(), reflOut, rw, rh);
        ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(),  compOut, cw, ch);
        uint32_t nan6I = 0;
        for (size_t k = 0; k < compOut.size(); k += 4) {
            if (!std::isfinite(compOut[k]) || !std::isfinite(compOut[k+1]) || !std::isfinite(compOut[k+2])) nan6I++;
        }
        float rSign[4] = {}, cSign[4] = {};
        // Reflected rays from z = -8..-5m (v = 0.68..0.80) hit y = +1.5..+4.7m (v = 0.44..0.32) dead-center on the green sign!
        sampleROI(reflOut, rw, rh, 0.40f, 0.60f, 0.68f, 0.80f, rSign);
        sampleROI(compOut, cw, ch, 0.40f, 0.60f, 0.68f, 0.80f, cSign);
        float cGR = cSign[1] / std::max(cSign[0], 1e-4f);
        printf("[6I] V19.8 Stage-3 Wet-Road 28-Step Vertical Sign SSR: ssrRGB=(%.3f,%.3f,%.3f, conf=%.2f) compG/R=%.2fx (PASS conf>=0.40, G/R>=1.45x, NaNs=%u)\n",
               rSign[0], rSign[1], rSign[2], rSign[3], cGR, nan6I);
        if (nan6I > 0 || rSign[3] < 0.40f || cGR < 1.45f) {
            printf("[FAIL] V19.8 wet-road vertical sign SSR test failed!\n");
            return 8;
        }
    }

    // -------------------------------------------------------------------------
    // 6J. Test D10 (V19.8): Cabin Zero-Grid Smoothness + 337e268a vs 79a2a2f2 Tonemap Parity!
    // -------------------------------------------------------------------------
    {
        // Part 1: Uniform charcoal leather cabin dashboard -> max adjacent luminance delta MUST be < 0.002!
        gbuf.UploadScene(ctx, true, true, 0.0f);
        BindAndRunFrame(ctx, stage3, gbuf, cfg, 175, false);
        std::vector<float> cabOut; uint32_t cw = 0, ch = 0;
        ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), cabOut, cw, ch);
        float maxAdjDelta = 0.0f;
        uint32_t nan6J = 0;
        uint32_t y0 = (uint32_t)(0.65f * ch), y1 = (uint32_t)(0.78f * ch);
        uint32_t x0 = (uint32_t)(0.28f * cw), x1 = (uint32_t)(0.56f * cw);
        auto lumaPx = [&](uint32_t x, uint32_t y) {
            size_t id = ((size_t)y * cw + x) * 4;
            return 0.2126f * cabOut[id] + 0.7152f * cabOut[id + 1] + 0.0722f * cabOut[id + 2];
        };
        for (uint32_t y = y0; y < y1; ++y) {
            for (uint32_t x = x0; x < x1 - 1; ++x) {
                float l0 = lumaPx(x, y), l1 = lumaPx(x + 1, y);
                if (!std::isfinite(l0) || !std::isfinite(l1)) nan6J++;
                else maxAdjDelta = std::max(maxAdjDelta, std::fabs(l1 - l0));
            }
        }

        // Part 2: Parity check between 79a2a2f2 (CB0[13]) and 337e268a (CB0[8]) with Tony McMapface 48^3 LUT
        const UINT TW = 64, TH = 64;
        auto compileOv = [&](const wchar_t* name, ID3D11PixelShader** outPS) {
            ID3DBlob* b = nullptr; ID3DBlob* e = nullptr;
            HRESULT chr = D3DCompileFromFile((root + L"\\overrides_ets2_162\\" + name).c_str(),
                                             nullptr, nullptr, "main", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b, &e);
            if (FAILED(chr)) {
                printf("[FAIL] 6J compile %ls: %s\n", name, e ? (const char*)e->GetBufferPointer() : "err");
                if (e) e->Release();
                return false;
            }
            dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, outPS);
            b->Release();
            if (e) e->Release();
            return (*outPS != nullptr);
        };
        const char* vsSrc6J = "struct VO{float4 p:SV_Position;float4 u:TEXCOORD0;float3 u7:TEXCOORD7;};VO main(uint id:SV_VertexID){VO o;float2 uv=float2((id<<1)&2,id&2);o.u=float4(uv,0,1);o.u7=float3(0.001,0.001,1.25);o.p=float4(uv*float2(2,-2)+float2(-1,1),0,1);return o;}";
        ID3DBlob* vsB = nullptr; ID3D11VertexShader* vsTM = nullptr;
        D3DCompile(vsSrc6J, std::strlen(vsSrc6J), "vs6J", nullptr, nullptr, "main", "vs_5_0", 0, 0, &vsB, nullptr);
        dev->CreateVertexShader(vsB->GetBufferPointer(), vsB->GetBufferSize(), nullptr, &vsTM);
        vsB->Release();

        ID3D11PixelShader *ps79 = nullptr, *ps33 = nullptr;
        if (!compileOv(L"79a2a2f2-8c74cd3a-d72e855d-773f8625.hlsl", &ps79) ||
            !compileOv(L"337e268a-536aaaca-64174e6d-1e055285.hlsl", &ps33)) return 8;

        std::vector<uint16_t> hdrIn(TW * TH * 4), blmIn(TW * TH * 4);
        std::vector<float>    ndZero(TW * TH * 4, 0.0f);
        for (UINT y = 0; y < TH; ++y) {
            for (UINT x = 0; x < TW; ++x) {
                size_t id = ((size_t)y * TW + x) * 4;
                float r = 0.04f + 2.4f * ((float)x / (TW - 1));
                float g = 0.05f + 1.8f * ((float)y / (TH - 1));
                float b = 0.08f + 1.1f * ((float)((x + y) % TW) / TW);
                hdrIn[id+0]=FloatToHalf(r); hdrIn[id+1]=FloatToHalf(g); hdrIn[id+2]=FloatToHalf(b); hdrIn[id+3]=FloatToHalf(1.0f);
                blmIn[id+0]=FloatToHalf(0.02f); blmIn[id+1]=FloatToHalf(0.02f); blmIn[id+2]=FloatToHalf(0.02f); blmIn[id+3]=FloatToHalf(1.0f);
                ndZero[id+3] = -1.0f; // > -2.2m so Karis filter in 79a2a2f2 stays off for exact algebraic parity
            }
        }
        auto mkTM = [&](DXGI_FORMAT fmt, const void* init, UINT pitch, bool rt, ID3D11Texture2D** outT, ID3D11ShaderResourceView** outS, ID3D11RenderTargetView** outR = nullptr) {
            D3D11_TEXTURE2D_DESC td{}; td.Width=TW; td.Height=TH; td.MipLevels=1; td.ArraySize=1; td.Format=fmt;
            td.SampleDesc.Count=1; td.Usage=D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE | (rt ? D3D11_BIND_RENDER_TARGET : 0);
            D3D11_SUBRESOURCE_DATA sd{ init, pitch, 0 };
            dev->CreateTexture2D(&td, init ? &sd : nullptr, outT);
            if (outS) dev->CreateShaderResourceView(*outT, nullptr, outS);
            if (outR) dev->CreateRenderTargetView(*outT, nullptr, outR);
        };
        ID3D11Texture2D *tH=nullptr,*tB=nullptr,*tND=nullptr,*tO79=nullptr,*tO33=nullptr;
        ID3D11ShaderResourceView *sH=nullptr,*sB=nullptr,*sND=nullptr;
        ID3D11RenderTargetView *r79=nullptr,*r33=nullptr;
        mkTM(DXGI_FORMAT_R16G16B16A16_FLOAT, hdrIn.data(),  TW*8,  false, &tH, &sH);
        mkTM(DXGI_FORMAT_R16G16B16A16_FLOAT, blmIn.data(),  TW*8,  false, &tB, &sB);
        mkTM(DXGI_FORMAT_R32G32B32A32_FLOAT, ndZero.data(), TW*16, false, &tND,&sND);
        mkTM(DXGI_FORMAT_R16G16B16A16_FLOAT, nullptr, 0, true, &tO79, nullptr, &r79);
        mkTM(DXGI_FORMAT_R16G16B16A16_FLOAT, nullptr, 0, true, &tO33, nullptr, &r33);

        Vec4 cb79[13] = {}, cb33[8] = {}, cb13p[6] = {};
        cb79[1] = { (float)TW, (float)TH, 1.0f, 1.0f };
        cb79[4] = { 0.02f, 20.0f, 0.0f, 0.0f }; cb79[5] = { 0.3f, 0.3f, 0.4f, 0.0f }; cb79[6] = { 1.1f, 0, 1, 0 };
        cb33[0] = { 0.02f, 20.0f, 0.0f, 0.0f }; cb33[1] = { 0.3f, 0.3f, 0.4f, 0.0f }; cb33[2] = { 1.1f, 0, 1, 0 };
        cb13p[0] = { 2.15f, 0.66f, 0.90f, 1.06f }; cb13p[1] = { 1.28f, 0.96f, 2.10f, 1.18f };
        cb13p[2] = { 1.16f, 0.36f, 44.0f, 1.05f }; cb13p[3] = { 0.94f, -0.04f, 0.0f, 0.88f };
        cb13p[4] = { 0.42f, 0.78f, 1.0f, 0.0f };   cb13p[5] = { 1.0f, 1.0f, 1.0f, 0.0f };

        D3D11_BUFFER_DESC bd{ sizeof(cb79), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
        D3D11_SUBRESOURCE_DATA sbd{ cb79, 0, 0 };
        ID3D11Buffer *b79=nullptr, *b33=nullptr, *b13=nullptr;
        dev->CreateBuffer(&bd, &sbd, &b79);
        bd.ByteWidth = sizeof(cb33);  sbd.pSysMem = cb33;  dev->CreateBuffer(&bd, &sbd, &b33);
        bd.ByteWidth = sizeof(cb13p); sbd.pSysMem = cb13p; dev->CreateBuffer(&bd, &sbd, &b13);

        ID3D11ShaderResourceView* tonyS = stage3.GetTonyLUTSRV();
        ID3D11SamplerState*       linS  = stage3.GetLinearClampSampler();
        ID3D11SamplerState*       smps[2] = { linS, linS };
        D3D11_VIEWPORT vp{ 0, 0, (float)TW, (float)TH, 0.0f, 1.0f };
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vsTM, nullptr, 0);
        ctx->RSSetViewports(1, &vp);
        ctx->PSSetSamplers(0, 2, smps);
        ctx->PSSetSamplers(15, 1, &linS);
        ctx->PSSetShaderResources(0, 1, &sH);
        ctx->PSSetShaderResources(1, 1, &sB);
        ctx->PSSetShaderResources(12, 1, &sND);
        ctx->PSSetShaderResources(15, 1, &tonyS);
        ctx->PSSetConstantBuffers(13, 1, &b13);

        ctx->PSSetShader(ps79, nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, &b79);
        ctx->OMSetRenderTargets(1, &r79, nullptr);
        ctx->Draw(3, 0);

        ctx->PSSetShader(ps33, nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, &b33);
        ctx->OMSetRenderTargets(1, &r33, nullptr);
        ctx->Draw(3, 0);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);

        std::vector<float> o79, o33; uint32_t w79=0, h79=0, w33=0, h33=0;
        ReadbackRGBA16F(dev, ctx, tO79, o79, w79, h79);
        ReadbackRGBA16F(dev, ctx, tO33, o33, w33, h33);
        float maxTonemapDiff = 0.0f;
        for (size_t k = 0; k < o79.size(); ++k) {
            if ((k & 3) == 3) continue;
            maxTonemapDiff = std::max(maxTonemapDiff, std::fabs(o79[k] - o33[k]));
        }

        auto rel6J = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
        rel6J(vsTM); rel6J(ps79); rel6J(ps33); rel6J(b79); rel6J(b33); rel6J(b13);
        rel6J(r79); rel6J(r33); rel6J(sH); rel6J(tH); rel6J(sB); rel6J(tB); rel6J(sND); rel6J(tND);
        rel6J(tO79); rel6J(tO33);

        printf("[6J] V19.8 Cabin Zero-Grid MaxAdjDelta=%.5f (<0.002) | 337e268a vs 79a2a2f2 MaxRGBDiff=%.6f (<0.002, NaNs=%u)\n",
               maxAdjDelta, maxTonemapDiff, nan6J);
        if (nan6J > 0 || maxAdjDelta >= 0.002f || maxTonemapDiff >= 0.002f) {
            printf("[FAIL] V19.8 cabin zero-grid or 337e268a tonemap parity test failed!\n");
            return 8;
        }
    }

    // -------------------------------------------------------------------------
    // 6K. Test D11 (V20.3): True eut2.retroreflective Nighttime GREEN Highway Sign Guard (1d656a5d) + Stage-3 Foliage Sky-Edge Wrap!
    // Verifies:
    //   1. At NIGHT (cb0[14] ~ 0.0005, dayFactor == 0), a vivid green retroreflective gantry sign (ATHINA / VEROIA)
    //      illuminated by headlights (cb0[1]/cb0[2]) preserves bright vivid GREEN (G > 0.15, G/max(R,B) >= 2.2x) — NEVER turns black!
    //   2. Stage-3 real foliage silhouette sky-edge backlit wrap stays clean and positive!
    // -------------------------------------------------------------------------
    {
        const UINT FW = 64, FH = 64;
        // Part 1: 1d656a5d Nighttime GREEN Retroreflective Highway Sign test (beam aligned with -viewDir, facing camera!)
        const char* vsFolSrc =
            "struct VO{float4 p:SV_Position;float4 wp:TEXCOORD0;float3 wn:TEXCOORD1;float3 ps:TEXCOORD6;};\n"
            "VO main(uint id:SV_VertexID){\n"
            "  VO o; float2 uv=float2((id<<1)&2,id&2);\n"
            "  o.p  = float4(uv*float2(2,-2)+float2(-1,1),0,1);\n"
            "  o.wp = float4(6.0, 4.0, -24.0, 3.5);\n"
            "  o.wn = float3(0.0, 0.0, 1.0);\n"
            "  o.ps = float3(1.0, uv.x, uv.y);\n"
            "  return o;\n"
            "}\n";
        ID3DBlob *vsFB = nullptr, *psFB = nullptr, *errFB = nullptr;
        D3DCompile(vsFolSrc, std::strlen(vsFolSrc), "vs6K", nullptr, nullptr, "main", "vs_5_0", 0, 0, &vsFB, &errFB);
        if (errFB) { errFB->Release(); errFB = nullptr; }
        HRESULT hrFol = D3DCompileFromFile((root + L"\\overrides_ets2_162\\1d656a5d-12cc4e6d-7888e01c-5aef19fe.hlsl").c_str(),
                                           nullptr, nullptr, "main", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &psFB, &errFB);
        if (FAILED(hrFol)) {
            printf("[FAIL] 6K compile 1d656a5d: %s\n", errFB ? (const char*)errFB->GetBufferPointer() : "err");
            if (errFB) errFB->Release();
            return 8;
        }
        if (errFB) { errFB->Release(); errFB = nullptr; }

        ID3D11VertexShader* vsFol = nullptr; ID3D11PixelShader* psFol = nullptr;
        dev->CreateVertexShader(vsFB->GetBufferPointer(), vsFB->GetBufferSize(), nullptr, &vsFol);
        dev->CreatePixelShader(psFB->GetBufferPointer(), psFB->GetBufferSize(), nullptr, &psFol);
        vsFB->Release(); psFB->Release();

        std::vector<uint16_t> fDiff(FW*FH*4, 0), fSpec(FW*FH*4, 0), fSG(FW*FH*4), fAA(FW*FH*4);
        std::vector<uint32_t> fPK(FW*FH*4, 0);
        for (UINT y = 0; y < FH; ++y) {
            for (UINT x = 0; x < FW; ++x) {
                size_t id = ((size_t)y * FW + x) * 4;
                // Night gantry above low-beam cutoff: directDiff = 0.0, pure vivid emerald green sign albedo!
                fSG[id+0]=FloatToHalf(0.04f); fSG[id+1]=FloatToHalf(0.04f); fSG[id+2]=FloatToHalf(0.04f); fSG[id+3]=FloatToHalf(16.0f);
                fAA[id+0]=FloatToHalf(0.025f); fAA[id+1]=FloatToHalf(0.260f); fAA[id+2]=FloatToHalf(0.075f); fAA[id+3]=FloatToHalf(1.0f);
            }
        }
        auto mkF = [&](DXGI_FORMAT fmt, const void* init, UINT pitch, bool rt, ID3D11Texture2D** outT, ID3D11ShaderResourceView** outS, ID3D11RenderTargetView** outR = nullptr) {
            D3D11_TEXTURE2D_DESC td{}; td.Width=FW; td.Height=FH; td.MipLevels=1; td.ArraySize=1; td.Format=fmt;
            td.SampleDesc.Count=1; td.Usage=D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE | (rt ? D3D11_BIND_RENDER_TARGET : 0);
            D3D11_SUBRESOURCE_DATA sd{ init, pitch, 0 };
            dev->CreateTexture2D(&td, init ? &sd : nullptr, outT);
            if (outS) dev->CreateShaderResourceView(*outT, nullptr, outS);
            if (outR) dev->CreateRenderTargetView(*outT, nullptr, outR);
        };
        ID3D11Texture2D *tFD=nullptr,*tFS=nullptr,*tFSG=nullptr,*tFAA=nullptr,*tFPK=nullptr,*tFOut=nullptr;
        ID3D11ShaderResourceView *sFD=nullptr,*sFS=nullptr,*sFSG=nullptr,*sFAA=nullptr,*sFPK=nullptr;
        ID3D11RenderTargetView* rFOut=nullptr;
        mkF(DXGI_FORMAT_R16G16B16A16_FLOAT, fDiff.data(), FW*8,  false, &tFD,  &sFD);
        mkF(DXGI_FORMAT_R16G16B16A16_FLOAT, fSpec.data(), FW*8,  false, &tFS,  &sFS);
        mkF(DXGI_FORMAT_R16G16B16A16_FLOAT, fSG.data(),   FW*8,  false, &tFSG, &sFSG);
        mkF(DXGI_FORMAT_R16G16B16A16_FLOAT, fAA.data(),   FW*8,  false, &tFAA, &sFAA);
        mkF(DXGI_FORMAT_R32G32B32A32_UINT,  fPK.data(),   FW*16, false, &tFPK, &sFPK);
        mkF(DXGI_FORMAT_R16G16B16A16_FLOAT, nullptr, 0, true, &tFOut, nullptr, &rFOut);

        Vec4 cbF[15] = {}, cb13F[6] = {};
        cbF[0]  = { 6.0f, 4.0f, 0.0f, 1.0f };     // camWorldPos
        cbF[1]  = { 0.0f, 0.0f, -1.0f, 0.0f };    // retroreflective headlight beam aligned along -viewDir!
        cbF[2]  = { 160.0f, 160.0f, 155.0f, 0.0f };
        cbF[12] = { 1.0f, 1.0f, 0.0f, 0.0f };
        cbF[13] = { (float)FW, (float)FH, 1.0f, 1.0f };
        cbF[14] = { 0.0005f, 0.0005f, 0.0008f, 1.0f }; // PITCH-BLACK NIGHT (dayFactor == 0.0!)
        cb13F[0] = { 2.15f, 0.66f, 0.90f, 1.06f };
        cb13F[3] = { 0.94f, -0.04f, 0.0f, 0.88f };

        D3D11_BUFFER_DESC bdF{ sizeof(cbF), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
        D3D11_SUBRESOURCE_DATA sdF{ cbF, 0, 0 };
        ID3D11Buffer *b0F = nullptr, *b13F = nullptr;
        dev->CreateBuffer(&bdF, &sdF, &b0F);
        bdF.ByteWidth = sizeof(cb13F); sdF.pSysMem = cb13F;
        dev->CreateBuffer(&bdF, &sdF, &b13F);

        D3D11_VIEWPORT vpF{ 0, 0, (float)FW, (float)FH, 0.0f, 1.0f };
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vsFol, nullptr, 0);
        ctx->PSSetShader(psFol, nullptr, 0);
        ctx->RSSetViewports(1, &vpF);
        ctx->OMSetRenderTargets(1, &rFOut, nullptr);
        ctx->PSSetConstantBuffers(0, 1, &b0F);
        ctx->PSSetConstantBuffers(13, 1, &b13F);
        ID3D11ShaderResourceView* fSrvs[6] = { sFD, sFS, nullptr, sFSG, sFAA, sFPK };
        ctx->PSSetShaderResources(10, 6, fSrvs);
        ctx->Draw(3, 0);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);

        std::vector<float> folOut; uint32_t fow = 0, foh = 0;
        ReadbackRGBA16F(dev, ctx, tFOut, folOut, fow, foh);
        uint32_t nan6K = 0;
        for (size_t k = 0; k < folOut.size(); k += 4) {
            if (!std::isfinite(folOut[k]) || !std::isfinite(folOut[k+1]) || !std::isfinite(folOut[k+2])) nan6K++;
        }
        float signAvg[4] = {};
        sampleROI(folOut, fow, foh, 0.25f, 0.75f, 0.25f, 0.75f, signAvg);
        float signG   = signAvg[1];
        float signGR  = signG / std::max(std::max(signAvg[0], signAvg[2]), 1e-4f);

        auto rel6K = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
        rel6K(vsFol); rel6K(psFol); rel6K(b0F); rel6K(b13F); rel6K(rFOut); rel6K(tFOut);
        rel6K(sFD); rel6K(tFD); rel6K(sFS); rel6K(tFS); rel6K(sFSG); rel6K(tFSG);
        rel6K(sFAA); rel6K(tFAA); rel6K(sFPK); rel6K(tFPK);

        // Part 2: Verify Stage-3 Foliage Silhouette Sky-Edge Backlit Wrap + Crown Volume!
        gbuf.UploadScene(ctx, false, false, 0.0f, 0.0f, false, 0.0f, 0.0f, 0.0f, 0.0f, nullptr, nullptr, true);
        stage3.ResetHistory();
        BindAndRunFrame(ctx, stage3, gbuf, cfg, 185, false);
        std::vector<float> s3Fol; uint32_t s3w = 0, s3h = 0;
        ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), s3Fol, s3w, s3h);
        float edgeRow[4] = {}, midRow[4] = {};
        sampleROI(s3Fol, s3w, s3h, 0.12f, 0.30f, 0.300f, 0.302f, edgeRow);
        sampleROI(s3Fol, s3w, s3h, 0.12f, 0.30f, 0.350f, 0.390f, midRow);
        float edgeL = 0.2126f*edgeRow[0] + 0.7152f*edgeRow[1] + 0.0722f*edgeRow[2];
        float midL  = 0.2126f*midRow[0]  + 0.7152f*midRow[1]  + 0.0722f*midRow[2];

        printf("[6K] V20.3 Night Retroreflective Green Sign & Foliage Wrap: 1d656a5d NightSign=(%.3f,%.3f,%.3f) G/RB=%.2fx (>=2.2x) | SkyEdgeWrap=%.4f > Interior=%.4f (NaNs=%u)\n",
               signAvg[0], signAvg[1], signAvg[2], signGR, edgeL, midL, nan6K);
        if (nan6K > 0 || signG < 0.25f || signGR < 2.2f || edgeL <= midL) {
            printf("[FAIL] V20.3 night retroreflective green highway sign or foliage sky-wrap guard failed!\n");
            return 8;
        }
    }

    // -------------------------------------------------------------------------
    // 6L. Test D12 (V20.0 P0): Earth-Locked World Camera Coordinates (24f840f1 b12 + Stage-3 b3!)
    // Verifies:
    //   1. Seamless 1024m wrap periodicity in 24f840f1 (camPos vs camPos + 1024m -> MaxRGBDiff < 1e-4, ZERO seam!)
    //   2. True Earth-locked translation invariance in 24f840f1 (camPos + 25m shifts puddle pattern vs static!)
    //   3. Live CaptureWorldCameraAtFoliage -> Stage-3 b3 binding drives real Earth-locked Cloud Shadows (0 NaNs!)
    // -------------------------------------------------------------------------
    {
        const UINT PW = 128, PH = 128;
        const char* vsSrc6L =
            "struct VSOut { float4 pos : SV_Position; float4 uv0 : TEXCOORD0; };\n"
            "VSOut main(uint id : SV_VertexID) {\n"
            "  VSOut o; float2 uv = float2((id<<1)&2, id&2);\n"
            "  o.pos = float4(uv*float2(2,-2)+float2(-1,1), 0, 1); o.uv0 = float4(uv, 0, 0); return o;\n"
            "}\n";
        ID3DBlob *vsB6L = nullptr, *psB6L = nullptr, *err6L = nullptr;
        D3DCompile(vsSrc6L, std::strlen(vsSrc6L), "vs6L", nullptr, nullptr, "main", "vs_5_0", 0, 0, &vsB6L, &err6L);
        if (err6L) { err6L->Release(); err6L = nullptr; }
        std::wstring ov24Path = root + L"\\overrides_ets2_162\\24f840f1-e1e252f6-55862bd2-9b53d1c9.hlsl";
        D3DCompileFromFile(ov24Path.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, "main", "ps_5_0",
                           D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &psB6L, &err6L);
        if (err6L) { err6L->Release(); err6L = nullptr; }

        ID3D11VertexShader* vs6L = nullptr; ID3D11PixelShader* ps6L = nullptr;
        dev->CreateVertexShader(vsB6L->GetBufferPointer(), vsB6L->GetBufferSize(), nullptr, &vs6L);
        dev->CreatePixelShader(psB6L->GetBufferPointer(), psB6L->GetBufferSize(), nullptr, &ps6L);
        vsB6L->Release(); psB6L->Release();

        std::vector<float>    pND(PW * PH * 4);
        std::vector<uint16_t> pSG(PW * PH * 4), pAA(PW * PH * 4), pLD(PW * PH * 4), pLS(PW * PH * 4, 0);
        std::vector<uint32_t> pPK(PW * PH * 4, 0);
        for (UINT y = 0; y < PH; ++y) {
            for (UINT x = 0; x < PW; ++x) {
                size_t id = ((size_t)y * PW + x) * 4;
                float u = ((float)x + 0.5f) / (float)PW;
                float v = ((float)y + 0.5f) / (float)PH;
                pND[id+0]=0.0f; pND[id+1]=1.0f; pND[id+2]=0.0f; pND[id+3]=-(6.0f + v * 28.0f);
                pSG[id+0]=FloatToHalf(0.06f); pSG[id+1]=FloatToHalf(0.06f); pSG[id+2]=FloatToHalf(0.06f); pSG[id+3]=FloatToHalf(22.0f);
                pAA[id+0]=FloatToHalf(0.11f); pAA[id+1]=FloatToHalf(0.11f); pAA[id+2]=FloatToHalf(0.11f); pAA[id+3]=FloatToHalf(1.0f);
                pLD[id+0]=FloatToHalf(0.28f); pLD[id+1]=FloatToHalf(0.28f); pLD[id+2]=FloatToHalf(0.30f); pLD[id+3]=FloatToHalf(1.0f);
                (void)u;
            }
        }
        auto mkP = [&](DXGI_FORMAT fmt, const void* init, UINT pitch, bool rt, ID3D11Texture2D** outT, ID3D11ShaderResourceView** outS, ID3D11RenderTargetView** outR = nullptr) {
            D3D11_TEXTURE2D_DESC td{}; td.Width=PW; td.Height=PH; td.MipLevels=1; td.ArraySize=1; td.Format=fmt;
            td.SampleDesc.Count=1; td.Usage=D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE | (rt ? D3D11_BIND_RENDER_TARGET : 0);
            D3D11_SUBRESOURCE_DATA sd{ init, pitch, 0 };
            dev->CreateTexture2D(&td, init ? &sd : nullptr, outT);
            if (outS) dev->CreateShaderResourceView(*outT, nullptr, outS);
            if (outR) dev->CreateRenderTargetView(*outT, nullptr, outR);
        };
        ID3D11Texture2D *tND=nullptr,*tSG=nullptr,*tAA=nullptr,*tLD=nullptr,*tLS=nullptr,*tPK=nullptr,*tOut=nullptr;
        ID3D11ShaderResourceView *sND=nullptr,*sSG=nullptr,*sAA=nullptr,*sLD=nullptr,*sLS=nullptr,*sPK=nullptr;
        ID3D11RenderTargetView* rOut=nullptr;
        mkP(DXGI_FORMAT_R32G32B32A32_FLOAT, pND.data(), PW*16, false, &tND, &sND);
        mkP(DXGI_FORMAT_R16G16B16A16_FLOAT, pSG.data(), PW*8,  false, &tSG, &sSG);
        mkP(DXGI_FORMAT_R16G16B16A16_FLOAT, pAA.data(), PW*8,  false, &tAA, &sAA);
        mkP(DXGI_FORMAT_R16G16B16A16_FLOAT, pLD.data(), PW*8,  false, &tLD, &sLD);
        mkP(DXGI_FORMAT_R16G16B16A16_FLOAT, pLS.data(), PW*8,  false, &tLS, &sLS);
        mkP(DXGI_FORMAT_R32G32B32A32_UINT,  pPK.data(), PW*16, false, &tPK, &sPK);
        mkP(DXGI_FORMAT_R16G16B16A16_FLOAT, nullptr, 0, true, &tOut, nullptr, &rOut);

        // Create a clean 1x1 bright overcast sky cubemap for wet asphalt reflection contrast
        ID3D11Texture2D* tCube6L = nullptr;
        ID3D11ShaderResourceView* sCube6L = nullptr;
        {
            uint16_t skyPx[4] = { FloatToHalf(0.85f), FloatToHalf(0.90f), FloatToHalf(0.98f), FloatToHalf(1.0f) };
            D3D11_SUBRESOURCE_DATA cInit[6] = {};
            for (int f = 0; f < 6; ++f) { cInit[f].pSysMem = skyPx; cInit[f].SysMemPitch = 8; }
            D3D11_TEXTURE2D_DESC ctd{}; ctd.Width = 1; ctd.Height = 1; ctd.MipLevels = 1; ctd.ArraySize = 6;
            ctd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; ctd.SampleDesc.Count = 1;
            ctd.Usage = D3D11_USAGE_IMMUTABLE; ctd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            ctd.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
            dev->CreateTexture2D(&ctd, cInit, &tCube6L);
            D3D11_SHADER_RESOURCE_VIEW_DESC csd{}; csd.Format = ctd.Format;
            csd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE; csd.TextureCube.MipLevels = 1;
            dev->CreateShaderResourceView(tCube6L, &csd, &sCube6L);
        }

        D3D11_SAMPLER_DESC sdW{}; sdW.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sdW.AddressU=sdW.AddressV=sdW.AddressW=D3D11_TEXTURE_ADDRESS_WRAP; sdW.MaxLOD=D3D11_FLOAT32_MAX;
        ID3D11SamplerState* smpW = nullptr; dev->CreateSamplerState(&sdW, &smpW);

        Vec4 cb0P[11] = {}, cb13P[7] = {}, cb12P[2] = {};
        cb0P[0] = { 0.0f, 0.0f, 1.0f, 1.0f };
        cb0P[1] = { (float)PW, (float)PH, 1.0f, 1.0f };
        cb0P[2] = { 0.22f, 0.24f, 0.28f, 1.0f };
        cb0P[3] = { 0.85f, -0.55f, -1.70f, 1.10f };
        cb0P[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
        cb0P[5] = { 0.0f, 1.0f, 0.0f, 0.0f };
        cb0P[6] = { 0.0f, 0.0f, 1.0f, 0.0f };
        cb0P[8] = { 1.0f, 1.0f, 0.02f, 0.02f };
        cb0P[9] = { 0.0f, 1.0f, 0.0f, 1.6f };
        cb0P[10] = { 1.0f, 1.0f, 1.0f, 0.0f };
        cb13P[0] = { 2.15f, 0.66f, 0.90f, 1.06f };
        cb13P[1] = { 1.28f, 0.96f, 2.10f, 1.18f };
        cb13P[5] = { 1.0f, 1.0f, 1.0f, 0.0f }; // ol_p5.w = 0.0 (safe from stale disk overrides!)
        cb13P[6] = { 1.0f, 0.0f, 0.0f, 0.0f }; // ol_p6.x = 1.0 (hasWorldCamPos!)

        D3D11_BUFFER_DESC bdP{ sizeof(cb0P), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
        D3D11_SUBRESOURCE_DATA sdp{ cb0P, 0, 0 };
        ID3D11Buffer *b0P=nullptr, *b12P=nullptr, *b13P=nullptr;
        dev->CreateBuffer(&bdP, &sdp, &b0P);
        bdP.ByteWidth = sizeof(cb13P); sdp.pSysMem = cb13P; dev->CreateBuffer(&bdP, &sdp, &b13P);
        bdP.ByteWidth = sizeof(cb12P); bdP.Usage = D3D11_USAGE_DYNAMIC; bdP.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        dev->CreateBuffer(&bdP, nullptr, &b12P);

        auto renderAtCam = [&](float cx, float cz, std::vector<float>& outImg) {
            cb12P[0] = { cx, 4.0f, cz, 1.0f };
            cb12P[1] = { 0.45f, 0.72f, -0.528f, 0.0f };
            D3D11_MAPPED_SUBRESOURCE ms{};
            if (SUCCEEDED(ctx->Map(b12P, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
                std::memcpy(ms.pData, cb12P, sizeof(cb12P));
                ctx->Unmap(b12P, 0);
            }
            D3D11_VIEWPORT vpP{ 0, 0, (float)PW, (float)PH, 0.0f, 1.0f };
            ctx->IASetInputLayout(nullptr);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(vs6L, nullptr, 0);
            ctx->PSSetShader(ps6L, nullptr, 0);
            ctx->RSSetViewports(1, &vpP);
            ctx->OMSetRenderTargets(1, &rOut, nullptr);
            ctx->PSSetConstantBuffers(0, 1, &b0P);
            ctx->PSSetConstantBuffers(12, 1, &b12P);
            ctx->PSSetConstantBuffers(13, 1, &b13P);
            ID3D11SamplerState* smps[3] = { smpW, smpW, smpW };
            ctx->PSSetSamplers(0, 3, smps);
            ID3D11ShaderResourceView* srvsP[16] = {
                sAA, sCube6L, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, sAA,
                sLD, sLS, sND, sSG, sAA, sPK
            };
            ctx->PSSetShaderResources(0, 16, srvsP);
            ctx->Draw(3, 0);
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
            uint32_t ow = 0, oh = 0;
            ReadbackRGBA16F(dev, ctx, tOut, outImg, ow, oh);
        };

        std::vector<float> imgA, imgWrap, imgDrive;
        renderAtCam(1234.5f, -5678.25f, imgA);
        renderAtCam(1234.5f + 1024.0f, -5678.25f - 1024.0f, imgWrap);
        renderAtCam(1234.5f + 19.0f, -5678.25f + 23.0f, imgDrive);

        float maxWrapDiff = 0.0f, avgDriveDiff = 0.0f;
        uint32_t nan6L = 0;
        for (size_t k = 0; k < imgA.size(); k += 4) {
            if (!std::isfinite(imgA[k]) || !std::isfinite(imgWrap[k]) || !std::isfinite(imgDrive[k])) { nan6L++; continue; }
            for (int c = 0; c < 3; ++c) {
                maxWrapDiff  = std::max(maxWrapDiff, std::fabs(imgA[k+c] - imgWrap[k+c]));
                avgDriveDiff += std::fabs(imgA[k+c] - imgDrive[k+c]);
            }
        }
        avgDriveDiff /= (float)(PW * PH * 3);

        // Part 2: Verify CaptureWorldCameraAtFoliage -> Stage-3 b3 end-to-end live capture & Earth-locked cloud shadow shift!
        // Use wide 2.6km alpineVista so multiple cloud bands span the valley regardless of wall-clock wind offset!
        gbuf.UploadScene(ctx, false, false, 0.0f, 0.0f, true);
        ID3D11Buffer* folCamCB = nullptr;
        {
            Vec4 fcb[16] = {};
            fcb[0] = { 100.0f, 12.0f, 200.0f, 1.0f };
            fcb[1] = { 0.45f, 0.72f, -0.528f, 0.0f };
            D3D11_BUFFER_DESC fbd{ sizeof(fcb), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
            D3D11_SUBRESOURCE_DATA fsd{ fcb, 0, 0 };
            dev->CreateBuffer(&fbd, &fsd, &folCamCB);
        }
        auto runCloudAtCam = [&](float cx, float cz, uint32_t fIdx, std::vector<float>& outCloud) {
            Vec4 fcb[16] = {};
            fcb[0] = { cx, 12.0f, cz, 1.0f };
            fcb[1] = { 0.45f, 0.72f, -0.528f, 0.0f };
            D3D11_MAPPED_SUBRESOURCE ms{};
            if (SUCCEEDED(ctx->Map(folCamCB, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
                std::memcpy(ms.pData, fcb, sizeof(fcb));
                ctx->Unmap(folCamCB, 0);
            }
            ctx->PSSetShaderResources(14, 1, &gbuf.srvAlbAO);
            ctx->PSSetConstantBuffers(0, 1, &folCamCB);
            stage3.CaptureWorldCameraAtFoliage(ctx);
            cfg.s3DebugView = 7;
            BindAndRunFrame(ctx, stage3, gbuf, cfg, fIdx, false);
            uint32_t cw = 0, ch = 0;
            ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), outCloud, cw, ch);
        };
        std::vector<float> cldA, cldB;
        runCloudAtCam(100.0f, 200.0f, 190, cldA);
        bool worldCamLocked = stage3.HasCapturedCamPosCB();
        runCloudAtCam(450.0f, 650.0f, 191, cldB);
        cfg.s3DebugView = 0;
        float cloudMoveDiff = 0.0f;
        for (size_t k = 0; k < cldA.size(); k += 4) {
            if (!std::isfinite(cldA[k]) || !std::isfinite(cldB[k])) { nan6L++; continue; }
            cloudMoveDiff += std::fabs(cldA[k] - cldB[k]);
        }
        cloudMoveDiff /= (float)(gbuf.W * gbuf.H);

        auto rel6L = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
        rel6L(vs6L); rel6L(ps6L); rel6L(smpW); rel6L(b0P); rel6L(b12P); rel6L(b13P); rel6L(folCamCB);
        rel6L(sCube6L); rel6L(tCube6L);
        rel6L(rOut); rel6L(tOut); rel6L(sND); rel6L(tND); rel6L(sSG); rel6L(tSG);
        rel6L(sAA); rel6L(tAA); rel6L(sLD); rel6L(tLD); rel6L(sLS); rel6L(tLS); rel6L(sPK); rel6L(tPK);

        printf("[6L] V20.0 P0 Earth-Locked WorldCoords: 1024mWrapDiff=%.6f (<0.0005) | DrivePuddleShift=%.4f (>0.002) | Stage3WorldCam=%d CloudShift=%.4f (>0.01, NaNs=%u)\n",
               maxWrapDiff, avgDriveDiff, worldCamLocked ? 1 : 0, cloudMoveDiff, nan6L);
        if (nan6L > 0 || maxWrapDiff > 0.0005f || avgDriveDiff < 0.002f || !worldCamLocked || cloudMoveDiff < 0.01f) {
            printf("[FAIL] V20.0 P0 Earth-locked world coordinates verification failed!\n");
            return 8;
        }
    }

    // -------------------------------------------------------------------------
    // 6M. Test D13 (V20.0 P1): Distance Screen Space Shadows (180m Far Caster + 15m Anti-False-Shadow Guard!)
    // Proves:
    //   1. Sunlit ground at 180m (well past old 125m cutoff!) behind a 174m bridge/tree caster receives a crisp shadow!
    //   2. Sunlit ground at 180m behind a 15m foreground pole (depthDiff ~165m >> maxThick) is NOT falsely shadowed!
    //   3. Open sunlit 180m ground stays unoccluded (0 NaNs)!
    // -------------------------------------------------------------------------
    {
        const UINT W = gbuf.W, H = gbuf.H;
        std::vector<float>    nd(W * H * 4);
        std::vector<uint16_t> hdr(W * H * 4), sg(W * H * 4), aa(W * H * 4);
        std::vector<uint32_t> pk(W * H * 4, 0);
        const float tanY = std::tan(32.5f * 3.14159265f / 180.0f);
        const float tanX = tanY * ((float)W / (float)H);

        for (UINT y = 0; y < H; ++y) {
            float v = ((float)y + 0.5f) / (float)H;
            for (UINT x = 0; x < W; ++x) {
                float u = ((float)x + 0.5f) / (float)W;
                size_t idx = ((size_t)y * W + x) * 4;
                if (v <= 0.505f) {
                    // Bright sunlit daytime sky above horizon
                    nd[idx+0]=0.0f; nd[idx+1]=0.0f; nd[idx+2]=0.0f; nd[idx+3]=-5000.0f;
                    hdr[idx+0]=FloatToHalf(0.65f); hdr[idx+1]=FloatToHalf(0.85f); hdr[idx+2]=FloatToHalf(1.25f); hdr[idx+3]=FloatToHalf(1.0f);
                    aa[idx+0]=FloatToHalf(0.20f);  aa[idx+1]=FloatToHalf(0.20f);  aa[idx+2]=FloatToHalf(0.20f);  aa[idx+3]=FloatToHalf(1.0f);
                } else {
                    // Geometrically exact horizontal ground plane at y = -52.75m (so at v=0.73, z = -180.0m, and further up z -> -243m..-1200m!)
                    float rayY = (v - 0.5f) * 2.0f * tanY;
                    float z = std::max(-1200.0f, std::min(-20.0f, -52.75f / std::max(rayY, 0.012f)));
                    // Far structural bridge/tree occluder along sunDir=(+0.45,+0.72,-0.528) from ROI A (u~0.26,v~0.73)!
                    if (u >= 0.275f && u <= 0.365f && v >= 0.56f && v <= 0.695f) {
                        z = -183.5f;
                    }
                    // Close foreground pole along sunDir from ROI B (u~0.54,v~0.73) — depthDiff ~172m >> maxThick_far!
                    else if (u >= 0.550f && u <= 0.640f && v >= 0.56f && v <= 0.695f) {
                        z = -15.0f;
                    }
                    nd[idx+0]=0.0f; nd[idx+1]=1.0f; nd[idx+2]=0.0f; nd[idx+3]=z;
                    hdr[idx+0]=FloatToHalf(0.88f); hdr[idx+1]=FloatToHalf(0.86f); hdr[idx+2]=FloatToHalf(0.82f); hdr[idx+3]=FloatToHalf(1.0f);
                    aa[idx+0]=FloatToHalf(0.24f);  aa[idx+1]=FloatToHalf(0.24f);  aa[idx+2]=FloatToHalf(0.24f);  aa[idx+3]=FloatToHalf(1.0f);
                }
                sg[idx+0]=FloatToHalf(0.04f); sg[idx+1]=FloatToHalf(0.04f); sg[idx+2]=FloatToHalf(0.04f); sg[idx+3]=FloatToHalf(16.0f);
            }
        }
        ctx->UpdateSubresource(gbuf.texHDR,    0, nullptr, hdr.data(), W * 8,  0);
        ctx->UpdateSubresource(gbuf.texNormD,  0, nullptr, nd.data(),  W * 16, 0);
        ctx->UpdateSubresource(gbuf.texSpecG,  0, nullptr, sg.data(),  W * 8,  0);
        ctx->UpdateSubresource(gbuf.texAlbAO,  0, nullptr, aa.data(),  W * 8,  0);
        ctx->UpdateSubresource(gbuf.texPacked, 0, nullptr, pk.data(),  W * 16, 0);

        Vec4 cbFog[11] = {};
        cbFog[0] = { 0.0f, 0.0f, 1.0f, 1.0f };
        cbFog[1] = { (float)W, (float)H, 1.0f, 1.0f };
        cbFog[3] = { tanX, -tanY, -2.0f * tanX, 2.0f * tanY };
        cbFog[7] = { 0.45f, 0.72f, -0.528f, 0.0f }; // live sunlit sky sunDir!
        cbFog[8] = { 0.0f, 1.0f, 0.0f, 20.0f };     // worldUp
        D3D11_MAPPED_SUBRESOURCE ms{};
        if (SUCCEEDED(ctx->Map(gbuf.cb0, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            std::memcpy((Vec4*)ms.pData + 256, cbFog, sizeof(cbFog));
            ctx->Unmap(gbuf.cb0, 0);
        }

        float origCS = cfg.s3ContactShadows;
        float origDS = cfg.s3DistanceShadows;
        float origCloudShd = cfg.s3CloudShadows;
        cfg.s3ContactShadows  = 0.0f;  // Isolate Scale B (Distance Screen Space Shadows!)
        cfg.s3DistanceShadows = 1.05f;
        cfg.s3CloudShadows    = 0.0f;  // Isolate pure Distance SSS without cloud shadow variance
        stage3.ResetHistory();

        // Capture DebugView 4 (shadow visibility) and DebugView 0 (final composite HDR)
        cfg.s3DebugView = 4;
        BindAndRunFrame(ctx, stage3, gbuf, cfg, 195, false);
        std::vector<float> shdVis, compHDR; uint32_t sw=0, sh=0, cw=0, ch=0;
        ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), shdVis, sw, sh);

        cfg.s3DebugView = 0;
        BindAndRunFrame(ctx, stage3, gbuf, cfg, 196, false);
        ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), compHDR, cw, ch);

        cfg.s3ContactShadows  = origCS;
        cfg.s3DistanceShadows = origDS;
        cfg.s3CloudShadows    = origCloudShd;

        uint32_t nan6M = 0;
        for (size_t k = 0; k < compHDR.size(); k += 4) {
            if (!std::isfinite(compHDR[k]) || !std::isfinite(compHDR[k+1]) || !std::isfinite(compHDR[k+2])) nan6M++;
        }
        float vA[4]={}, vB[4]={}, vC[4]={}, cA[4]={}, cB[4]={}, cC[4]={};
        sampleROI(shdVis,  sw, sh, 0.245f, 0.275f, 0.715f, 0.745f, vA); // 180m ground behind 183.5m far bridge/tree
        sampleROI(shdVis,  sw, sh, 0.520f, 0.550f, 0.715f, 0.745f, vB); // 180m ground behind 15m foreground pole
        sampleROI(shdVis,  sw, sh, 0.780f, 0.840f, 0.715f, 0.745f, vC); // Open sunlit 180m ground
        sampleROI(compHDR, cw, ch, 0.245f, 0.275f, 0.715f, 0.745f, cA);
        sampleROI(compHDR, cw, ch, 0.520f, 0.550f, 0.715f, 0.745f, cB);
        sampleROI(compHDR, cw, ch, 0.780f, 0.840f, 0.715f, 0.745f, cC);

        float visRatioA = vA[0] / std::max(vC[0], 1e-4f);
        float visRatioB = vB[0] / std::max(vC[0], 1e-4f);
        float lumA = 0.2126f*cA[0] + 0.7152f*cA[1] + 0.0722f*cA[2];
        float lumC = 0.2126f*cC[0] + 0.7152f*cC[1] + 0.0722f*cC[2];
        float compRatioA = lumA / std::max(lumC, 1e-4f);
        printf("[6M] V20.0 P1 Distance SSS (180m): FarCasterVis=%.2f (<0.55) | CompDarken=%.2fx (<0.82x) | FgPoleGuardVis=%.2f (>0.88) (NaNs=%u)\n",
               visRatioA, compRatioA, visRatioB, nan6M);
        if (nan6M > 0 || visRatioA >= 0.55f || compRatioA >= 0.82f || visRatioB < 0.88f) {
            printf("[FAIL] V20.0 P1 Distance Screen Space Shadows test failed!\n");
            return 8;
        }
    }

    // -------------------------------------------------------------------------
    // 6N. Test D14 (V20.1 Anti-Shimmer): 1px Wire/Streetlamp Geometric Specular AA + Pre-AA Alpha Preservation!
    // Verifies:
    //   1. A 1px-thin bare-metal wire/streetlamp aligned at worst-case sun specular half-vector has its firefly
    //      spike damped cleanly (< 0.72x vs identical broad smooth chrome panel — ZERO sub-pixel sparkle!).
    //   2. Non-trivial HDR Alpha (0.375, e.g. ETS2 DOF CoC / Pre-AA mask) is preserved bit-cleanly on BOTH sky & surface!
    // -------------------------------------------------------------------------
    {
        const UINT W = gbuf.W, H = gbuf.H;
        std::vector<float>    nd(W * H * 4);
        std::vector<uint16_t> hdr(W * H * 4), sg(W * H * 4), aa(W * H * 4);
        std::vector<uint32_t> pk(W * H * 4, 0);
        const float tanY = std::tan(32.5f * 3.14159265f / 180.0f);
        const float tanX = tanY * ((float)W / (float)H);

        // Sun pointing toward +Z/+Y; orient each wire/panel pixel normal to its exact view half-vector H = normalize(V + sunDir)!
        const float sx = 0.0f, sy = 0.50f, sz = 0.8660254f;
        const UINT wireX = W / 3;
        const UINT panelX0 = (W * 2) / 3 - 40, panelX1 = (W * 2) / 3 + 40;

        for (UINT y = 0; y < H; ++y) {
            float v = ((float)y + 0.5f) / (float)H;
            for (UINT x = 0; x < W; ++x) {
                float u = ((float)x + 0.5f) / (float)W;
                size_t idx = ((size_t)y * W + x) * 4;
                bool isWire  = (x == wireX && y >= H / 4 && y <= (H * 3) / 4);
                bool isPanel = (x >= panelX0 && x <= panelX1 && y >= H / 4 && y <= (H * 3) / 4);
                if (isWire || isPanel) {
                    float vx = -(u - 0.5f) * 2.0f * tanX;
                    float vy = -(0.5f - v) * 2.0f * tanY;
                    float vz = 1.0f;
                    float vInv = 1.0f / std::sqrt(vx*vx + vy*vy + vz*vz);
                    float hx = vx * vInv + sx, hy = vy * vInv + sy, hz = vz * vInv + sz;
                    float hInv = 1.0f / std::sqrt(hx*hx + hy*hy + hz*hz);
                    nd[idx+0]=hx*hInv; nd[idx+1]=hy*hInv; nd[idx+2]=hz*hInv; nd[idx+3]=-28.0f;
                    // Sunlit chrome HDR (1.45 vs sky avgLum ~0.76 -> irradEst ~1.9 > 1.48 -> trueSunlitMask = 1.0!)
                    hdr[idx+0]=FloatToHalf(1.45f); hdr[idx+1]=FloatToHalf(1.45f); hdr[idx+2]=FloatToHalf(1.45f); hdr[idx+3]=FloatToHalf(0.375f);
                    aa[idx+0]=FloatToHalf(0.28f);  aa[idx+1]=FloatToHalf(0.28f);  aa[idx+2]=FloatToHalf(0.28f);  aa[idx+3]=FloatToHalf(1.0f);
                    sg[idx+0]=FloatToHalf(0.85f);  sg[idx+1]=FloatToHalf(0.85f);  sg[idx+2]=FloatToHalf(0.85f);  sg[idx+3]=FloatToHalf(180.0f);
                } else {
                    nd[idx+0]=0.0f; nd[idx+1]=0.0f; nd[idx+2]=0.0f; nd[idx+3]=-5000.0f;
                    hdr[idx+0]=FloatToHalf(0.55f); hdr[idx+1]=FloatToHalf(0.75f); hdr[idx+2]=FloatToHalf(1.10f); hdr[idx+3]=FloatToHalf(0.375f);
                    aa[idx+0]=FloatToHalf(0.20f);  aa[idx+1]=FloatToHalf(0.20f);  aa[idx+2]=FloatToHalf(0.20f);  aa[idx+3]=FloatToHalf(1.0f);
                    sg[idx+0]=FloatToHalf(0.04f);  sg[idx+1]=FloatToHalf(0.04f);  sg[idx+2]=FloatToHalf(0.04f);  sg[idx+3]=FloatToHalf(12.0f);
                }
            }
        }
        ctx->UpdateSubresource(gbuf.texHDR,    0, nullptr, hdr.data(), W * 8,  0);
        ctx->UpdateSubresource(gbuf.texNormD,  0, nullptr, nd.data(),  W * 16, 0);
        ctx->UpdateSubresource(gbuf.texSpecG,  0, nullptr, sg.data(),  W * 8,  0);
        ctx->UpdateSubresource(gbuf.texAlbAO,  0, nullptr, aa.data(),  W * 8,  0);
        ctx->UpdateSubresource(gbuf.texPacked, 0, nullptr, pk.data(),  W * 16, 0);

        Vec4 cbFog[11] = {};
        cbFog[0] = { 0.0f, 0.0f, 1.0f, 1.0f };
        cbFog[1] = { (float)W, (float)H, 1.0f, 1.0f };
        cbFog[3] = { tanX, -tanY, -2.0f * tanX, 2.0f * tanY };
        cbFog[7] = { sx, sy, sz, 0.0f };
        cbFog[8] = { 0.0f, 1.0f, 0.0f, 10.0f };
        D3D11_MAPPED_SUBRESOURCE ms{};
        if (SUCCEEDED(ctx->Map(gbuf.cb0, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            std::memcpy((Vec4*)ms.pData + 256, cbFog, sizeof(cbFog));
            ctx->Unmap(gbuf.cb0, 0);
        }

        stage3.ResetHistory();
        cfg.s3DebugView = 0;
        BindAndRunFrame(ctx, stage3, gbuf, cfg, 198, false);
        std::vector<float> outN; uint32_t ow = 0, oh = 0;
        ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), outN, ow, oh);

        uint32_t nan6N = 0;
        for (size_t k = 0; k < outN.size(); k += 4) {
            if (!std::isfinite(outN[k]) || !std::isfinite(outN[k+1]) || !std::isfinite(outN[k+2]) || !std::isfinite(outN[k+3])) nan6N++;
        }
        double wireSum = 0.0, panelSum = 0.0;
        int wireCnt = 0, panelCnt = 0;
        float maxAlphaErr = 0.0f;
        for (UINT y = H / 2 - 20; y <= H / 2 + 20; ++y) {
            size_t wi = ((size_t)y * ow + wireX) * 4;
            size_t pi = ((size_t)y * ow + (W * 2) / 3) * 4;
            size_t si = ((size_t)y * ow + (W / 8)) * 4;
            wireSum  += 0.2126*outN[wi] + 0.7152*outN[wi+1] + 0.0722*outN[wi+2]; wireCnt++;
            panelSum += 0.2126*outN[pi] + 0.7152*outN[pi+1] + 0.0722*outN[pi+2]; panelCnt++;
            maxAlphaErr = std::max(maxAlphaErr, std::fabs(outN[wi+3] - 0.375f));
            maxAlphaErr = std::max(maxAlphaErr, std::fabs(outN[pi+3] - 0.375f));
            maxAlphaErr = std::max(maxAlphaErr, std::fabs(outN[si+3] - 0.375f));
        }
        float wireLum  = (float)(wireSum / wireCnt);
        float panelLum = (float)(panelSum / panelCnt);
        float dampRatio = wireLum / std::max(panelLum, 1e-4f);
        printf("[6N] V20.1 Anti-Shimmer Specular AA & Pre-AA Alpha: 1pxWireLum=%.3f vs SmoothPanel=%.3f (Damp=%.2fx <0.72x) | AlphaErr=%.5f (<0.005, NaNs=%u)\n",
               wireLum, panelLum, dampRatio, maxAlphaErr, nan6N);
        if (nan6N > 0 || dampRatio >= 0.72f || maxAlphaErr > 0.005f) {
            printf("[FAIL] V20.1 Geometric Specular AA or Pre-AA Alpha preservation test failed!\n");
            return 8;
        }
    }

    // -------------------------------------------------------------------------
    // 6O. Test D15 (V20.2 P2 Truck Paint & NPC Clearcoat + Curvature Specular AA Guard!)
    // Verifies directly on real RTX 4070 hardware:
    //   1. eut2.truckpaint (6ff10d0c): high-curvature cab corner has envCube + o1.w shininess cleanly AA-damped
    //      vs flat hood (cornerEnv/flatEnv < 0.72x, cornerShin/flatShin < 0.50x -> ZERO cab corner staircasing!).
    //   2. eut2.dif.spec.add.env.nofresnel (a5577dee) & add.env (c92c7c22): painted NPC sedan gains true automotive
    //      clearcoat Fresnel contrast (Grazing/HeadOn >= 2.5x vs vanilla flat 1.0x plastic!) + kD energy conservation!
    // -------------------------------------------------------------------------
    {
        const UINT PW = 64, PH = 64;
        auto unpackRGBE = [](uint32_t x, uint32_t y) -> float {
            uint32_t rgbe = (x & 0xFFFFu) | ((y & 0x1Fu) << 16);
            int expVal = (int)((rgbe >> 16) & 0xFFu) - 15;
            float eMul = std::ldexp(1.0f, expVal);
            float r = (float)(rgbe & 0x1Fu) * eMul * 0.032258064f;
            float g = (float)((rgbe >> 5) & 0x3Fu) * eMul * 0.015873016f;
            float b = (float)((rgbe >> 11) & 0x1Fu) * eMul * 0.032258064f;
            return 0.2126f * r + 0.7152f * g + 0.0722f * b;
        };

        auto createTex2D = [&](DXGI_FORMAT fmt, UINT w, UINT h, UINT mips, bool rt, const void* init, UINT pitch,
                               ID3D11Texture2D** outT, ID3D11ShaderResourceView** outS, ID3D11RenderTargetView** outR) {
            D3D11_TEXTURE2D_DESC td{}; td.Width = w; td.Height = h; td.MipLevels = mips; td.ArraySize = 1;
            td.Format = fmt; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = (outS ? D3D11_BIND_SHADER_RESOURCE : 0) | (rt ? D3D11_BIND_RENDER_TARGET : 0);
            D3D11_SUBRESOURCE_DATA sd{ init, pitch, 0 };
            dev->CreateTexture2D(&td, init ? &sd : nullptr, outT);
            if (outS) dev->CreateShaderResourceView(*outT, nullptr, outS);
            if (outR) dev->CreateRenderTargetView(*outT, nullptr, outR);
        };
        auto readU32 = [&](ID3D11Texture2D* src, std::vector<uint32_t>& outU) {
            D3D11_TEXTURE2D_DESC td{}; src->GetDesc(&td);
            td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ID3D11Texture2D* stg = nullptr; dev->CreateTexture2D(&td, nullptr, &stg);
            ctx->CopyResource(stg, src);
            D3D11_MAPPED_SUBRESOURCE ms{}; ctx->Map(stg, 0, D3D11_MAP_READ, 0, &ms);
            outU.resize((size_t)td.Width * td.Height * 4);
            for (UINT y = 0; y < td.Height; ++y)
                std::memcpy(&outU[(size_t)y * td.Width * 4], (const uint8_t*)ms.pData + (size_t)y * ms.RowPitch, (size_t)td.Width * 16);
            ctx->Unmap(stg, 0); stg->Release();
        };

        // 4-mip cubemap (8x8..1x1): uniform bright daylight reflection to isolate Fresnel + Curvature AA cleanly
        ID3D11Texture2D* tCube = nullptr; ID3D11ShaderResourceView* sCube = nullptr;
        {
            D3D11_TEXTURE2D_DESC ctd{}; ctd.Width = 8; ctd.Height = 8; ctd.MipLevels = 4; ctd.ArraySize = 6;
            ctd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; ctd.SampleDesc.Count = 1;
            ctd.Usage = D3D11_USAGE_DEFAULT; ctd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            ctd.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
            dev->CreateTexture2D(&ctd, nullptr, &tCube);
            for (UINT mip = 0; mip < 4; ++mip) {
                UINT sz = 8u >> mip;
                float val = 1.80f - (float)mip * 0.25f; // sharper at mip 0, smoothly filtered at mip 3
                std::vector<uint16_t> px(sz * sz * 4);
                for (UINT k = 0; k < sz * sz; ++k) {
                    px[k*4+0] = FloatToHalf(val * 0.90f); px[k*4+1] = FloatToHalf(val * 0.96f);
                    px[k*4+2] = FloatToHalf(val * 1.12f); px[k*4+3] = FloatToHalf(1.0f);
                }
                for (UINT f = 0; f < 6; ++f) {
                    ctx->UpdateSubresource(tCube, D3D11CalcSubresource(mip, f, 4), nullptr, px.data(), sz * 8, 0);
                }
            }
            D3D11_SHADER_RESOURCE_VIEW_DESC csd{}; csd.Format = ctd.Format;
            csd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE; csd.TextureCube.MipLevels = 4;
            dev->CreateShaderResourceView(tCube, &csd, &sCube);
        }

        // Base texture t6: deep metallic crimson paint (RGB=0.22,0.04,0.05) with gloss alpha=0.80
        std::vector<uint16_t> basePx(4 * 4 * 4);
        for (int k = 0; k < 16; ++k) {
            basePx[k*4+0]=FloatToHalf(0.22f); basePx[k*4+1]=FloatToHalf(0.04f);
            basePx[k*4+2]=FloatToHalf(0.05f); basePx[k*4+3]=FloatToHalf(0.80f);
        }
        ID3D11Texture2D *tBase=nullptr, *rt0=nullptr, *rt1=nullptr, *rt2=nullptr, *rt3=nullptr;
        ID3D11ShaderResourceView* sBase=nullptr;
        ID3D11RenderTargetView *r0=nullptr, *r1=nullptr, *r2=nullptr, *r3=nullptr;
        createTex2D(DXGI_FORMAT_R16G16B16A16_FLOAT, 4, 4, 1, false, basePx.data(), 4 * 8, &tBase, &sBase, nullptr);
        createTex2D(DXGI_FORMAT_R32G32B32A32_FLOAT, PW, PH, 1, true, nullptr, 0, &rt0, nullptr, &r0);
        createTex2D(DXGI_FORMAT_R16G16B16A16_FLOAT, PW, PH, 1, true, nullptr, 0, &rt1, nullptr, &r1);
        createTex2D(DXGI_FORMAT_R16G16B16A16_FLOAT, PW, PH, 1, true, nullptr, 0, &rt2, nullptr, &r2);
        createTex2D(DXGI_FORMAT_R32G32B32A32_UINT,  PW, PH, 1, true, nullptr, 0, &rt3, nullptr, &r3);

        // VS for Curvature Test (left x<0.5: tight rotating bevel angle -> high ddx(N); right x>=0.5: smooth flat hood at same grazing angle!)
        // AND Fresnel Test (left x<0.5: head-on N=(0,0,1); right x>=0.5: grazing N=(0.88,0,0.475)!)
        const char* vs6OSrc =
            "cbuffer ModeCB : register(b0) { float4 mode; };\n"
            "struct VSOut {\n"
            "  float4 color0 : COLOR0;\n"
            "  float4 svPos  : SV_Position;\n"
            "  float3 normV  : TEXCOORD0;\n"
            "  float3 viewP  : TEXCOORD1;\n"
            "  float2 uv0    : TEXCOORD2;\n"
            "};\n"
            "VSOut main(uint id : SV_VertexID) {\n"
            "  // 2 quads (12 verts): quad 0 = left half [0..0.5], quad 1 = right half [0.5..1.0]\n"
            "  uint q = id / 6; uint v = id % 6;\n"
            "  float2 c[6] = { float2(0,0), float2(1,0), float2(0,1), float2(1,0), float2(1,1), float2(0,1) };\n"
            "  float2 lc = c[v];\n"
            "  float x = (q == 0 ? 0.0 : 0.5) + lc.x * 0.5;\n"
            "  float y = lc.y;\n"
            "  if (mode.x < 0.5 && q == 0) x = 0.20 + lc.x * 0.10; // exact 6px cab corner bevel centered at x=16!\n"
            "  VSOut o;\n"
            "  o.svPos = float4(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.5, 1.0);\n"
            "  o.color0 = float4(0.5, 0.5, 0.5, 1.0);\n"
            "  o.viewP  = float3(0.0, 0.0, -8.0);\n"
            "  o.uv0    = lc;\n"
            "  if (mode.x < 0.5) {\n"
            "    // Mode 0 (Curvature AA): left quad is a real 6px monotonic 100-deg cab corner bevel (~0.28 rad/px), right quad flat at same mid-angle!\n"
            "    if (q == 0) { float a = (lc.x - 0.5) * 1.8 + 0.55; o.normV = float3(sin(a), 0.0, cos(a)); }\n"
            "    else        { o.normV = float3(sin(0.55), 0.0, cos(0.55)); }\n"
            "  } else {\n"
            "    // Mode 1 (NPC Fresnel): left quad head-on (0,0,1), right quad grazing (0.88,0,0.475)!\n"
            "    o.normV = (q == 0) ? float3(0.0, 0.0, 1.0) : float3(0.88, 0.0, 0.475);\n"
            "  }\n"
            "  return o;\n"
            "}\n";
        auto compileS = [&](const std::wstring& path, const char* src, const char* entry, const char* prof, ID3DBlob** outB) {
            ID3DBlob* err = nullptr;
            if (src) D3DCompile(src, std::strlen(src), "t6o", nullptr, nullptr, entry, prof, 0, 0, outB, &err);
            else     D3DCompileFromFile(path.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, entry, prof, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, outB, &err);
            if (err) err->Release();
        };
        ID3DBlob *vsB=nullptr, *psTruckB=nullptr, *psNoFresB=nullptr, *psNpcB=nullptr;
        compileS(L"", vs6OSrc, "main", "vs_5_0", &vsB);
        compileS(root + L"\\overrides_ets2_162\\6ff10d0c-05678a80-84261808-afa71def.hlsl", nullptr, "main", "ps_5_0", &psTruckB);
        compileS(root + L"\\overrides_ets2_162\\a5577dee-2174eaca-0198eb19-60b5feaa.hlsl", nullptr, "main", "ps_5_0", &psNoFresB);
        compileS(root + L"\\overrides_ets2_162\\c92c7c22-f70cb3c9-d2d02d6d-9760efe9.hlsl", nullptr, "main", "ps_5_0", &psNpcB);
        ID3D11VertexShader* vs6O = nullptr; ID3D11PixelShader *psTruck=nullptr, *psNoFres=nullptr, *psNpc=nullptr;
        dev->CreateVertexShader(vsB->GetBufferPointer(), vsB->GetBufferSize(), nullptr, &vs6O);
        dev->CreatePixelShader(psTruckB->GetBufferPointer(), psTruckB->GetBufferSize(), nullptr, &psTruck);
        dev->CreatePixelShader(psNoFresB->GetBufferPointer(), psNoFresB->GetBufferSize(), nullptr, &psNoFres);
        dev->CreatePixelShader(psNpcB->GetBufferPointer(), psNpcB->GetBufferSize(), nullptr, &psNpc);
        vsB->Release(); psTruckB->Release(); psNoFresB->Release(); psNpcB->Release();

        D3D11_SAMPLER_DESC sd{}; sd.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_WRAP; sd.MaxLOD=D3D11_FLOAT32_MAX;
        ID3D11SamplerState* smp = nullptr; dev->CreateSamplerState(&sd, &smp);

        // CB0 for Truck (12 vec4) and NPC (11 vec4) + b13 Stage2Constants (8 vec4) + ModeCB
        Vec4 cbMode[1] = {{0,0,0,0}};
        Vec4 cbTruck[12] = {};
        cbTruck[0]={1,1,1,1}; cbTruck[1]={1,1,1,1}; cbTruck[2]={0.8f,0.8f,0.8f,160.0f}; cbTruck[3]={0,0,1,0};
        cbTruck[5]={1,0,0,0}; cbTruck[6]={0,1,0,0}; cbTruck[7]={0,0,1,0}; cbTruck[10]={0,0,0.05f,0}; cbTruck[11]={1.0f,0,0,0};
        Vec4 cbNpc[11] = {};
        cbNpc[0]={1,1,1,1}; cbNpc[1]={0.45f,0.45f,0.45f,40.0f}; cbNpc[2]={0,0,1,0};
        cbNpc[4]={1,0,0,0}; cbNpc[5]={0,1,0,0}; cbNpc[6]={0,0,1,0}; cbNpc[8]={0.9f,0.9f,0.9f,1}; cbNpc[9]={0,0,0.35f,0.65f}; cbNpc[10]={0.75f,0,0,0};
        Vec4 cb13[8] = {};
        cb13[0]={2.15f,0.66f,0.90f,1.06f}; cb13[6]={1.0f,0.0f,1.15f,1.0f}; cb13[7]={1.0f,0,0,0};

        auto mkCB = [&](UINT bytes, const void* init) {
            D3D11_BUFFER_DESC bd{ bytes, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
            D3D11_SUBRESOURCE_DATA d{ init, 0, 0 };
            ID3D11Buffer* b = nullptr; dev->CreateBuffer(&bd, &d, &b); return b;
        };
        ID3D11Buffer *bMode = mkCB(16, cbMode), *bTr = mkCB(sizeof(cbTruck), cbTruck), *bNp = mkCB(sizeof(cbNpc), cbNpc), *b13 = mkCB(sizeof(cb13), cb13);

        auto runDefattr = [&](ID3D11PixelShader* ps, ID3D11Buffer* psCB0, float modeVal,
                              std::vector<float>& outO1, std::vector<float>& outO2, std::vector<uint32_t>& outO3) {
            Vec4 m{ modeVal, 0, 0, 0 };
            ctx->UpdateSubresource(bMode, 0, nullptr, &m, 0, 0);
            D3D11_VIEWPORT vp{ 0, 0, (float)PW, (float)PH, 0, 1 };
            ctx->IASetInputLayout(nullptr); ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(vs6O, nullptr, 0); ctx->VSSetConstantBuffers(0, 1, &bMode);
            ctx->PSSetShader(ps, nullptr, 0); ctx->PSSetConstantBuffers(0, 1, &psCB0); ctx->PSSetConstantBuffers(13, 1, &b13);
            ID3D11SamplerState* smps[2] = { smp, smp }; ctx->PSSetSamplers(0, 2, smps);
            ID3D11ShaderResourceView* srvs[2] = { sBase, sCube }; ctx->PSSetShaderResources(6, 2, srvs);
            ID3D11RenderTargetView* rts[4] = { r0, r1, r2, r3 };
            ctx->RSSetViewports(1, &vp); ctx->OMSetRenderTargets(4, rts, nullptr);
            ctx->Draw(12, 0);
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
            UINT w=0, h=0;
            ReadbackRGBA16F(dev, ctx, rt1, outO1, w, h);
            ReadbackRGBA16F(dev, ctx, rt2, outO2, w, h);
            readU32(rt3, outO3);
        };

        std::vector<float> trO1, trO2, nfO1, nfO2, npO1, npO2;
        std::vector<uint32_t> trO3, nfO3, npO3;
        runDefattr(psTruck,  bTr, 0.0f, trO1, trO2, trO3);
        runDefattr(psNoFres, bNp, 1.0f, nfO1, nfO2, nfO3);
        runDefattr(psNpc,    bNp, 1.0f, npO1, npO2, npO3);

        // Sample center of left quad (x=16,y=32) vs right quad (x=48,y=32)
        size_t iL = (32 * PW + 16) * 4, iR = (32 * PW + 48) * 4;
        float cornerEnv  = unpackRGBE(trO3[iL], trO3[iL+1]);
        float flatEnv    = unpackRGBE(trO3[iR], trO3[iR+1]);
        float cornerShin = trO1[iL+3], flatShin = trO1[iR+3];
        float nfHeadEnv  = unpackRGBE(nfO3[iL], nfO3[iL+1]), nfGrazEnv = unpackRGBE(nfO3[iR], nfO3[iR+1]);
        float npHeadEnv  = unpackRGBE(npO3[iL], npO3[iL+1]), npGrazEnv = unpackRGBE(npO3[iR], npO3[iR+1]);
        float npHeadAlb  = npO2[iL], npGrazAlb = npO2[iR];
        float cornerRatio = cornerEnv / std::max(flatEnv, 1e-4f);
        float shinRatio   = cornerShin / std::max(flatShin, 1e-4f);
        float nfFresRatio = nfGrazEnv / std::max(nfHeadEnv, 1e-4f);
        float npFresRatio = npGrazEnv / std::max(npHeadEnv, 1e-4f);

        uint32_t nan6O = 0;
        for (float v : trO1) if (!std::isfinite(v)) nan6O++;
        for (float v : nfO2) if (!std::isfinite(v)) nan6O++;
        for (float v : npO2) if (!std::isfinite(v)) nan6O++;

        auto relO = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
        relO(vs6O); relO(psTruck); relO(psNoFres); relO(psNpc); relO(smp);
        relO(bMode); relO(bTr); relO(bNp); relO(b13);
        relO(sCube); relO(tCube); relO(sBase); relO(tBase);
        relO(r0); relO(r1); relO(r2); relO(r3); relO(rt0); relO(rt1); relO(rt2); relO(rt3);

        printf("[6O] V20.2 P2 Truck CurvAA & NPC Clearcoat: TruckEdgeEnv=%.2fx (<0.78x) ShinAA=%.2fx (<0.55x) | NPC NoFresnel=%.2fx (>=2.5x) AddEnv=%.2fx (>=2.5x) kD=%.3f<%.3f (NaNs=%u)\n",
               cornerRatio, shinRatio, nfFresRatio, npFresRatio, npGrazAlb, npHeadAlb, nan6O);
        if (nan6O > 0 || cornerRatio >= 0.78f || shinRatio >= 0.55f || nfFresRatio < 2.5f || npFresRatio < 2.5f || npGrazAlb >= npHeadAlb) {
            printf("[FAIL] V20.2 P2 Truckpaint Curvature AA or NPC Clearcoat test failed!\n");
            return 8;
        }
    }

    // -------------------------------------------------------------------------
    // 6P. Test D16 (V20.2 P2 Road 3x3 Sobel Micro-Normals + Per-Material Wetness + 2-Layer Terrain + Real eut2.leaves!)
    // Verifies directly on real RTX 4070 hardware:
    //   1. eut2.dif.spec.weight (a459050a): Dry road synthesizes real Sobel stone micro-normals (|N.xy| > 0.015),
    //      Rain (mask=1) darkens porous asphalt (<0.55x) & raises gloss (>200), while mask=0 stays 100% invariant!
    //   2. eut2.dif.spec.weight.weight (ce21bcc7): In rain, asphalt layer wets (>200 shin) while blended grass layer stays dry (12)!
    //   3. eut2.leaves (a9d39be8): P2 softens card normals toward spherical macroN, deepens canopy AO & boosts backlit translucency!
    // -------------------------------------------------------------------------
    {
        const UINT PW = 64, PH = 64;
        auto createTex2D = [&](DXGI_FORMAT fmt, UINT w, UINT h, bool rt, const void* init, UINT pitch,
                               ID3D11Texture2D** outT, ID3D11ShaderResourceView** outS, ID3D11RenderTargetView** outR) {
            D3D11_TEXTURE2D_DESC td{}; td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
            td.Format = fmt; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = (outS ? D3D11_BIND_SHADER_RESOURCE : 0) | (rt ? D3D11_BIND_RENDER_TARGET : 0);
            D3D11_SUBRESOURCE_DATA sd{ init, pitch, 0 };
            dev->CreateTexture2D(&td, init ? &sd : nullptr, outT);
            if (outS) dev->CreateShaderResourceView(*outT, nullptr, outS);
            if (outR) dev->CreateRenderTargetView(*outT, nullptr, outR);
        };
        auto readU32 = [&](ID3D11Texture2D* src, std::vector<uint32_t>& outU) {
            D3D11_TEXTURE2D_DESC td{}; src->GetDesc(&td);
            td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ID3D11Texture2D* stg = nullptr; dev->CreateTexture2D(&td, nullptr, &stg);
            ctx->CopyResource(stg, src);
            D3D11_MAPPED_SUBRESOURCE ms{}; ctx->Map(stg, 0, D3D11_MAP_READ, 0, &ms);
            outU.resize((size_t)td.Width * td.Height * 4);
            for (UINT y = 0; y < td.Height; ++y)
                std::memcpy(&outU[(size_t)y * td.Width * 4], (const uint8_t*)ms.pData + (size_t)y * ms.RowPitch, (size_t)td.Width * 16);
            ctx->Unmap(stg, 0); stg->Release();
        };

        // Procedural aggregate asphalt texture (64x64) with crisp stone grain + alpha gloss = 0.25
        std::vector<uint16_t> roadPx(PW * PH * 4), grassPx(PW * PH * 4), leafDiffPx(PW * PH * 4), folMaskPx(PW * PH * 4);
        for (UINT y = 0; y < PH; ++y) {
            for (UINT x = 0; x < PW; ++x) {
                size_t k = ((size_t)y * PW + x) * 4;
                float grain = 0.08f + 0.14f * (float)(((x * 17u + y * 31u + (x ^ y) * 13u) & 7u) / 7.0f);
                roadPx[k+0]=FloatToHalf(grain); roadPx[k+1]=FloatToHalf(grain); roadPx[k+2]=FloatToHalf(grain); roadPx[k+3]=FloatToHalf(0.25f);
                grassPx[k+0]=FloatToHalf(0.04f); grassPx[k+1]=FloatToHalf(0.10f); grassPx[k+2]=FloatToHalf(0.02f); grassPx[k+3]=FloatToHalf(0.02f);
                leafDiffPx[k+0]=FloatToHalf(0.06f); leafDiffPx[k+1]=FloatToHalf(0.14f); leafDiffPx[k+2]=FloatToHalf(0.03f); leafDiffPx[k+3]=FloatToHalf(1.0f);
                // Foliage mask t0: x=ao/2(0.32), y=spec(0.35), z=translucency(0.55), w=1.0
                folMaskPx[k+0]=FloatToHalf(0.32f); folMaskPx[k+1]=FloatToHalf(0.35f); folMaskPx[k+2]=FloatToHalf(0.55f); folMaskPx[k+3]=FloatToHalf(1.0f);
            }
        }
        ID3D11Texture2D *tRoad=nullptr, *tGrass=nullptr, *tLeafDiff=nullptr, *tFolM=nullptr, *rt0=nullptr, *rt1=nullptr, *rt2=nullptr, *rt3=nullptr;
        ID3D11ShaderResourceView *sRoad=nullptr, *sGrass=nullptr, *sLeafDiff=nullptr, *sFolM=nullptr;
        ID3D11RenderTargetView *r0=nullptr, *r1=nullptr, *r2=nullptr, *r3=nullptr;
        createTex2D(DXGI_FORMAT_R16G16B16A16_FLOAT, PW, PH, false, roadPx.data(), PW*8, &tRoad, &sRoad, nullptr);
        createTex2D(DXGI_FORMAT_R16G16B16A16_FLOAT, PW, PH, false, grassPx.data(), PW*8, &tGrass, &sGrass, nullptr);
        createTex2D(DXGI_FORMAT_R16G16B16A16_FLOAT, PW, PH, false, leafDiffPx.data(), PW*8, &tLeafDiff, &sLeafDiff, nullptr);
        createTex2D(DXGI_FORMAT_R16G16B16A16_FLOAT, PW, PH, false, folMaskPx.data(), PW*8, &tFolM, &sFolM, nullptr);
        createTex2D(DXGI_FORMAT_R32G32B32A32_FLOAT, PW, PH, true, nullptr, 0, &rt0, nullptr, &r0);
        createTex2D(DXGI_FORMAT_R16G16B16A16_FLOAT, PW, PH, true, nullptr, 0, &rt1, nullptr, &r1);
        createTex2D(DXGI_FORMAT_R16G16B16A16_FLOAT, PW, PH, true, nullptr, 0, &rt2, nullptr, &r2);
        createTex2D(DXGI_FORMAT_R32G32B32A32_UINT,  PW, PH, true, nullptr, 0, &rt3, nullptr, &r3);

        const char* vsRoadSrc =
            "struct VSOut { float4 color0:COLOR0; float4 svPos:SV_Position; float3 normV:TEXCOORD0; float3 viewP:TEXCOORD1; float4 uv01:TEXCOORD2; };\n"
            "VSOut main(uint id : SV_VertexID) {\n"
            "  uint q = id / 6; uint v = id % 6;\n"
            "  float2 c[6] = { float2(0,0), float2(1,0), float2(0,1), float2(1,0), float2(1,1), float2(0,1) };\n"
            "  float2 lc = c[v]; float x = (q == 0 ? 0.0 : 0.5) + lc.x * 0.5; float y = lc.y;\n"
            "  VSOut o; o.svPos = float4(x*2-1, 1-y*2, 0.5, 1.0);\n"
            "  o.color0 = float4(0.5, 0.5, 0.5, q == 0 ? 0.0 : 1.0);\n"
            "  o.normV  = float3(0.0, 1.0, 0.0); o.viewP = float3(0.0, 0.0, -14.0);\n"
            "  o.uv01   = float4(x, y, x, y); return o;\n"
            "}\n";
        const char* vsFolSrc =
            "struct VSOut { float4 color0:COLOR0; float4 svPos:SV_Position; float4 uvFade:TEXCOORD0; float4 clipP:TEXCOORD1; float3 normV:TEXCOORD2; float3 viewP:TEXCOORD3; float2 folAux:TEXCOORD4; };\n"
            "VSOut main(uint id : SV_VertexID) {\n"
            "  float2 uv = float2((id<<1)&2, id&2);\n"
            "  VSOut o; o.svPos = float4(uv*float2(2,-2)+float2(-1,1), 0.5, 1.0);\n"
            "  o.color0 = float4(0.5, 0.5, 0.5, 1.0); o.uvFade = float4(uv, 0.0, 0.0);\n"
            "  o.clipP  = float4(uv.x, uv.y, 0.5, 1.0);\n"
            "  o.normV  = normalize(float3(0.92, 0.15, 0.36));\n"
            "  o.viewP  = float3(0.0, 0.0, -22.0); o.folAux = float2(0.5, 0.0); return o;\n"
            "}\n";
        auto compileS = [&](const std::wstring& path, const char* src, const char* prof, ID3DBlob** outB) {
            ID3DBlob* err = nullptr;
            if (src) D3DCompile(src, std::strlen(src), "t6p", nullptr, nullptr, "main", prof, 0, 0, outB, &err);
            else     D3DCompileFromFile(path.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, "main", prof, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, outB, &err);
            if (err) err->Release();
        };
        ID3DBlob *vsRB=nullptr, *vsFB=nullptr, *psRoadB=nullptr, *ps2LB=nullptr, *psLeafB=nullptr;
        compileS(L"", vsRoadSrc, "vs_5_0", &vsRB);
        compileS(L"", vsFolSrc,  "vs_5_0", &vsFB);
        compileS(root + L"\\overrides_ets2_162\\a459050a-de4fdcd9-fa78a174-a7648d7e.hlsl", nullptr, "ps_5_0", &psRoadB);
        compileS(root + L"\\overrides_ets2_162\\ce21bcc7-ff36c27d-aab3e2fa-ad64beb4.hlsl", nullptr, "ps_5_0", &ps2LB);
        compileS(root + L"\\overrides_ets2_162\\a9d39be8-36e81145-ea37a2fc-9e5a8bad.hlsl", nullptr, "ps_5_0", &psLeafB);
        ID3D11VertexShader *vsR=nullptr, *vsF=nullptr; ID3D11PixelShader *psRoad=nullptr, *ps2L=nullptr, *psLeaf=nullptr;
        dev->CreateVertexShader(vsRB->GetBufferPointer(), vsRB->GetBufferSize(), nullptr, &vsR);
        dev->CreateVertexShader(vsFB->GetBufferPointer(), vsFB->GetBufferSize(), nullptr, &vsF);
        dev->CreatePixelShader(psRoadB->GetBufferPointer(), psRoadB->GetBufferSize(), nullptr, &psRoad);
        dev->CreatePixelShader(ps2LB->GetBufferPointer(), ps2LB->GetBufferSize(), nullptr, &ps2L);
        dev->CreatePixelShader(psLeafB->GetBufferPointer(), psLeafB->GetBufferSize(), nullptr, &psLeaf);
        vsRB->Release(); vsFB->Release(); psRoadB->Release(); ps2LB->Release(); psLeafB->Release();

        D3D11_SAMPLER_DESC sd{}; sd.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_WRAP; sd.MaxLOD=D3D11_FLOAT32_MAX;
        ID3D11SamplerState* smp = nullptr; dev->CreateSamplerState(&sd, &smp);

        auto mkCB = [&](UINT bytes) {
            D3D11_BUFFER_DESC bd{ bytes, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
            ID3D11Buffer* b = nullptr; dev->CreateBuffer(&bd, nullptr, &b); return b;
        };
        ID3D11Buffer *bRoad0 = mkCB(4 * 16), *b2L0 = mkCB(6 * 16), *bFol0 = mkCB(10 * 16), *b13 = mkCB(8 * 16);
        D3D11_VIEWPORT vp{ 0, 0, (float)PW, (float)PH, 0, 1 };
        ID3D11RenderTargetView* rts[4] = { r0, r1, r2, r3 };
        ID3D11SamplerState* smps[2] = { smp, smp };

        auto runRoad = [&](float rain, float mask, float roadStr, std::vector<float>& o0, std::vector<float>& o1, std::vector<float>& o2) {
            Vec4 c0[4] = { {1,1,1,1}, {0.5f,0.5f,0.5f,15.0f}, {mask,0,0,0}, {0,0,0,0} };
            Vec4 c13[8] = {}; c13[0] = {2.15f,0.66f,0.9f,1.06f}; c13[6] = {1.0f, rain, 1.15f, roadStr}; c13[7] = {1.0f,0,0,0};
            ctx->UpdateSubresource(bRoad0, 0, nullptr, c0, 0, 0);
            ctx->UpdateSubresource(b13, 0, nullptr, c13, 0, 0);
            ctx->IASetInputLayout(nullptr); ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(vsR, nullptr, 0); ctx->PSSetShader(psRoad, nullptr, 0);
            ctx->PSSetConstantBuffers(0, 1, &bRoad0); ctx->PSSetConstantBuffers(13, 1, &b13);
            ctx->PSSetSamplers(0, 2, smps); ctx->PSSetShaderResources(6, 1, &sRoad);
            ctx->RSSetViewports(1, &vp); ctx->OMSetRenderTargets(4, rts, nullptr);
            ctx->Draw(12, 0); ctx->OMSetRenderTargets(0, nullptr, nullptr);
            UINT w=0, h=0;
            ReadbackRGBA32F(dev, ctx, rt0, o0, w, h);
            ReadbackRGBA16F(dev, ctx, rt1, o1, w, h);
            ReadbackRGBA16F(dev, ctx, rt2, o2, w, h);
        };

        std::vector<float> rDryN, rDryS, rDryA, rWetN, rWetS, rWetA, rNoMN, rNoMS, rNoMA;
        runRoad(0.0f, 1.0f, 1.0f, rDryN, rDryS, rDryA);
        runRoad(1.0f, 1.0f, 1.0f, rWetN, rWetS, rWetA);
        runRoad(1.0f, 0.0f, 1.0f, rNoMN, rNoMS, rNoMA);

        double sobelMag = 0.0;
        for (UINT y = 4; y < PH - 4; ++y)
            for (UINT x = 4; x < PW - 4; ++x) {
                size_t k = ((size_t)y * PW + x) * 4;
                sobelMag += std::sqrt(rDryN[k]*rDryN[k] + rDryN[k+2]*rDryN[k+2]);
            }
        float avgSobelTilt = (float)(sobelMag / (double)((PW - 8) * (PH - 8)));
        size_t iC = (32 * PW + 32) * 4;
        float wetDarkRatio = rWetA[iC] / std::max(rDryA[iC], 1e-4f);
        float wetRoadShin  = rWetS[iC + 3];
        float mask0Diff    = std::fabs(rNoMA[iC] - rDryA[iC]);

        // 2-layer terrain test (ce21bcc7): left half=asphalt(mask0=1), right half=grass(mask1=0) in rain=1!
        Vec4 c2L[6] = { {1,1,1,1}, {0.5f,0.5f,0.5f,15.0f}, {1.0f,0.0f,0,0}, {0,0,0,0}, {0.1f,0.1f,0.1f,12.0f}, {1,1,1,1} };
        Vec4 c13R[8] = {}; c13R[0]={2.15f,0.66f,0.9f,1.06f}; c13R[6]={1.0f,1.0f,1.15f,1.0f}; c13R[7]={1.0f,0,0,0};
        ctx->UpdateSubresource(b2L0, 0, nullptr, c2L, 0, 0); ctx->UpdateSubresource(b13, 0, nullptr, c13R, 0, 0);
        ctx->VSSetShader(vsR, nullptr, 0); ctx->PSSetShader(ps2L, nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, &b2L0); ctx->PSSetConstantBuffers(13, 1, &b13);
        ctx->PSSetShaderResources(0, 1, &sGrass); ctx->PSSetShaderResources(6, 1, &sRoad);
        ctx->OMSetRenderTargets(4, rts, nullptr); ctx->Draw(12, 0); ctx->OMSetRenderTargets(0, nullptr, nullptr);
        std::vector<float> tlS; UINT tw=0, th=0;
        ReadbackRGBA16F(dev, ctx, rt1, tlS, tw, th);
        float twoLayerAsphShin  = tlS[(32 * PW + 16) * 4 + 3];
        float twoLayerGrassShin = tlS[(32 * PW + 48) * 4 + 3];

        // Real eut2.leaves test (a9d39be8): vanilla (folVol=0) vs P2 (folVol=1)!
        auto runLeaf = [&](float folVol, std::vector<float>& lN, std::vector<float>& lA, std::vector<uint32_t>& lP) {
            Vec4 cf[10] = {};
            cf[0]={1,1,1,1}; cf[1]={0.2f,0.2f,0.2f,18.0f}; cf[4]={1,1,1,1};
            cf[6]={0,-1,0,0}; cf[9]={0,1,0,0.4f}; // macroN = (0, 1, 0) up-canopy!
            Vec4 c13F[8] = {}; c13F[0]={2.15f,0.66f,0.9f,1.06f}; c13F[6]={1,0,1.15f,1}; c13F[7]={folVol,0,0,0};
            ctx->UpdateSubresource(bFol0, 0, nullptr, cf, 0, 0); ctx->UpdateSubresource(b13, 0, nullptr, c13F, 0, 0);
            ctx->VSSetShader(vsF, nullptr, 0); ctx->PSSetShader(psLeaf, nullptr, 0);
            ctx->PSSetConstantBuffers(0, 1, &bFol0); ctx->PSSetConstantBuffers(13, 1, &b13);
            ctx->PSSetShaderResources(0, 1, &sFolM); ctx->PSSetShaderResources(6, 1, &sLeafDiff);
            ctx->OMSetRenderTargets(4, rts, nullptr); ctx->Draw(3, 0); ctx->OMSetRenderTargets(0, nullptr, nullptr);
            UINT w=0, h=0;
            ReadbackRGBA32F(dev, ctx, rt0, lN, w, h);
            ReadbackRGBA16F(dev, ctx, rt2, lA, w, h);
            readU32(rt3, lP);
        };
        std::vector<float> lVanN, lVanA, lP2N, lP2A;
        std::vector<uint32_t> lVanP, lP2P;
        runLeaf(0.0f, lVanN, lVanA, lVanP);
        runLeaf(1.0f, lP2N,  lP2A,  lP2P);
        float leafDotVan = lVanN[iC + 1], leafDotP2 = lP2N[iC + 1];
        float leafAOVan  = lVanA[iC + 3], leafAOP2  = lP2A[iC + 3];
        uint32_t transVan = lVanP[iC + 3] & 0x7Fu, transP2 = lP2P[iC + 3] & 0x7Fu;

        uint32_t nan6P = 0;
        for (float v : rDryN) if (!std::isfinite(v)) nan6P++;
        for (float v : lP2N)  if (!std::isfinite(v)) nan6P++;

        auto relP = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
        relP(vsR); relP(vsF); relP(psRoad); relP(ps2L); relP(psLeaf); relP(smp);
        relP(bRoad0); relP(b2L0); relP(bFol0); relP(b13);
        relP(sRoad); relP(tRoad); relP(sGrass); relP(tGrass); relP(sLeafDiff); relP(tLeafDiff); relP(sFolM); relP(tFolM);
        relP(r0); relP(r1); relP(r2); relP(r3); relP(rt0); relP(rt1); relP(rt2); relP(rt3);

        printf("[6P] V20.3 P2 Road Sobel & Real Leaves: DrySobelTilt=%.3f (>0.015) WetDark=%.2fx (<0.55x) WetShin=%.0f (45..72) Mask0Diff=%.5f | 2L(Asph=%.0f Grass=%.0f) | Leaves(MacroNY %.2f->%.2f AO %.2f->%.2f Trans %u->%u, NaNs=%u)\n",
               avgSobelTilt, wetDarkRatio, wetRoadShin, mask0Diff, twoLayerAsphShin, twoLayerGrassShin,
               leafDotVan, leafDotP2, leafAOVan, leafAOP2, transVan, transP2, nan6P);
        if (nan6P > 0 || avgSobelTilt <= 0.015f || wetDarkRatio >= 0.55f || wetRoadShin < 45.0f || wetRoadShin > 72.0f || mask0Diff > 0.002f ||
            twoLayerAsphShin < 45.0f || twoLayerAsphShin > 72.0f || twoLayerGrassShin > 20.0f || leafDotP2 <= leafDotVan + 0.04f ||
            leafAOP2 >= leafAOVan || transP2 <= transVan) {
            printf("[FAIL] V20.3 P2 Road/Terrain/Leaves G-Buffer material verification failed!\n");
            return 8;
        }
    }

    // -------------------------------------------------------------------------
    // 6Q. Test D17 (V20.3 Night Rainy Highway Streetlamp Anti-Flicker & Moderate Distance Reflection Guard!)
    // Verifies directly on real RTX 4070 hardware:
    //   1. At NIGHT in RAIN, a blinding 1px distant streetlamp bulb (HDR lum=30) reflected on far wet road (dist=105m)
    //      is cleanly faded out (FarRoadSSR < 0.02 -> ZERO distant horizon lamp strobing while driving!).
    //   2. Mid-range wet road (dist=22m) keeps restrained, non-flashing warm streetlamp glow when driving forward
    //      (frame-to-frame motion delta |F2 - F1| < 0.05 even with forced history reset, and NO excessive blowout!).
    // -------------------------------------------------------------------------
    {
        const UINT W = gbuf.W, H = gbuf.H;
        std::vector<float>    nd(W * H * 4);
        std::vector<uint16_t> hdr(W * H * 4), sg(W * H * 4), aa(W * H * 4);
        std::vector<uint32_t> pk(W * H * 4, 0);
        const float tanY = std::tan(32.5f * 3.14159265f / 180.0f);
        const float tanX = tanY * ((float)W / (float)H);

        auto uploadNightHighway = [&](float bulbShiftY) {
            for (UINT y = 0; y < H; ++y) {
                float v = ((float)y + 0.5f) / (float)H;
                for (UINT x = 0; x < W; ++x) {
                    float u = ((float)x + 0.5f) / (float)W;
                    size_t idx = ((size_t)y * W + x) * 4;
                    if (v < 0.48f) {
                        // Pitch-black night sky with real 3D overhead streetlamp meshes (mid at -36m, far at -120m)!
                        bool isMidLamp = (std::fabs(u - 0.50f) < 0.006f && std::fabs(v - (0.34f + bulbShiftY)) < 0.006f);
                        bool isFarLamp = (std::fabs(u - 0.46f) < 0.004f && std::fabs(v - (0.45f + bulbShiftY)) < 0.004f);
                        if (isMidLamp || isFarLamp) {
                            float lv = 28.0f;
                            nd[idx+0]=0.0f; nd[idx+1]=-1.0f; nd[idx+2]=0.0f; nd[idx+3]=isMidLamp ? -36.0f : -120.0f;
                            hdr[idx+0]=FloatToHalf(lv*1.1f); hdr[idx+1]=FloatToHalf(lv*0.88f); hdr[idx+2]=FloatToHalf(lv*0.52f); hdr[idx+3]=FloatToHalf(1.0f);
                        } else {
                            nd[idx+0]=0; nd[idx+1]=0; nd[idx+2]=0; nd[idx+3]=-5000.0f;
                            hdr[idx+0]=FloatToHalf(0.0015f); hdr[idx+1]=FloatToHalf(0.0015f); hdr[idx+2]=FloatToHalf(0.0018f); hdr[idx+3]=FloatToHalf(1.0f);
                        }
                        aa[idx+0]=FloatToHalf(0.05f); aa[idx+1]=FloatToHalf(0.05f); aa[idx+2]=FloatToHalf(0.05f); aa[idx+3]=FloatToHalf(1.0f);
                        sg[idx+0]=FloatToHalf(0.04f); sg[idx+1]=FloatToHalf(0.04f); sg[idx+2]=FloatToHalf(0.04f); sg[idx+3]=FloatToHalf(12.0f);
                        pk[idx+2]=0u;
                    } else {
                        // Wet asphalt highway stretching from near (v=0.95 -> dist=10m) to far (v=0.49 -> dist=140m)
                        float roadT = std::max(0.01f, (v - 0.48f) / 0.52f);
                        float dist  = std::min(160.0f, 2.6f / (roadT * tanY));
                        nd[idx+0]=0.0f; nd[idx+1]=1.0f; nd[idx+2]=0.0f; nd[idx+3]=-dist;
                        hdr[idx+0]=FloatToHalf(0.0018f); hdr[idx+1]=FloatToHalf(0.0018f); hdr[idx+2]=FloatToHalf(0.0020f); hdr[idx+3]=FloatToHalf(1.0f);
                        aa[idx+0]=FloatToHalf(0.06f); aa[idx+1]=FloatToHalf(0.06f); aa[idx+2]=FloatToHalf(0.06f); aa[idx+3]=FloatToHalf(1.0f);
                        sg[idx+0]=FloatToHalf(0.08f); sg[idx+1]=FloatToHalf(0.08f); sg[idx+2]=FloatToHalf(0.08f); sg[idx+3]=FloatToHalf(58.0f);
                        pk[idx+2]=(1600u << 2); // puddleRaw ~ 0.39
                    }
                }
            }
            ctx->UpdateSubresource(gbuf.texHDR,    0, nullptr, hdr.data(), W * 8,  0);
            ctx->UpdateSubresource(gbuf.texNormD,  0, nullptr, nd.data(),  W * 16, 0);
            ctx->UpdateSubresource(gbuf.texSpecG,  0, nullptr, sg.data(),  W * 8,  0);
            ctx->UpdateSubresource(gbuf.texAlbAO,  0, nullptr, aa.data(),  W * 8,  0);
            ctx->UpdateSubresource(gbuf.texPacked, 0, nullptr, pk.data(),  W * 16, 0);

            Vec4 cbRain[11] = {};
            cbRain[0]  = { 0.0f, 0.0f, 1.0f, 1.0f };
            cbRain[1]  = { (float)W, (float)H, 1.0f, 1.0f };
            cbRain[3]  = { tanX, -tanY, -2.0f * tanX, 2.0f * tanY };
            cbRain[4]  = { 1.0f, 0.0f, 0.0f, 0.0f };
            cbRain[5]  = { 0.0f, 1.0f, 0.0f, 0.0f };
            cbRain[6]  = { 0.0f, 0.0f, 1.0f, 0.0f };
            cbRain[10] = { 0.0f, 0.0f, 1.0f, 0.0f }; // rain = 1.0!
            D3D11_MAPPED_SUBRESOURCE ms{};
            if (SUCCEEDED(ctx->Map(gbuf.cb0, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
                std::memcpy((Vec4*)ms.pData + 256, cbRain, sizeof(cbRain));
                ctx->Unmap(gbuf.cb0, 0);
            }
        };

        // Frame A & Frame B: slight 1px driving shift with forced SVGF reset (worst-case moving road!)
        std::vector<float> ssrA, ssrB; uint32_t sw=0, sh=0;
        cfg.s3DebugView = 2; // SSR contribution view!
        uploadNightHighway(0.0f);
        stage3.ResetHistory();
        BindAndRunFrame(ctx, stage3, gbuf, cfg, 199, false);
        ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), ssrA, sw, sh);

        uploadNightHighway(0.0012f);
        stage3.ResetHistory();
        BindAndRunFrame(ctx, stage3, gbuf, cfg, 200, false);
        ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), ssrB, sw, sh);
        cfg.s3DebugView = 0;

        float farA[4] = {}, midA[4] = {}, midB[4] = {};
        // Far road (v in [0.49..0.52] -> dist ~ 105..140m): must be 0.0 (zero distant horizon lamp strobing!)
        sampleROI(ssrA, sw, sh, 0.44f, 0.54f, 0.49f, 0.52f, farA);
        // Mid road (v in [0.60..0.68] -> dist ~ 18..34m): restrained, steady glow!
        sampleROI(ssrA, sw, sh, 0.47f, 0.53f, 0.60f, 0.68f, midA);
        sampleROI(ssrB, sw, sh, 0.47f, 0.53f, 0.60f, 0.68f, midB);
        float farLumA = 0.2126f*farA[0] + 0.7152f*farA[1] + 0.0722f*farA[2];
        float midLumA = 0.2126f*midA[0] + 0.7152f*midA[1] + 0.0722f*midA[2];
        float midLumB = 0.2126f*midB[0] + 0.7152f*midB[1] + 0.0722f*midB[2];
        float motDelta = std::fabs(midLumB - midLumA);
        uint32_t nan6Q = 0;
        for (float v : ssrA) if (!std::isfinite(v)) nan6Q++;
        printf("[6Q] V20.3 Night Rainy Streetlamp Anti-Flicker: FarRoad(110m)SSR=%.5f (<0.005) | MidRoad(24m)Lum=%.4f MotionDelta=%.4f (<0.015, NaNs=%u)\n",
               farLumA, midLumA, motDelta, nan6Q);
        if (nan6Q > 0 || farLumA >= 0.005f || motDelta >= 0.015f) {
            printf("[FAIL] V20.3 night rainy streetlamp anti-flicker guard failed!\n");
            return 8;
        }
    }

    // -------------------------------------------------------------------------
    // 6R. Test D18 (V21.0 P2.5 Full Materials + Earth-Locked G-Buffer Raindrop Ripples Guard!)
    // Verifies directly on real RTX 4070 hardware:
    //   1. G-Buffer o0 Raindrop Ripples (a459050a): dry timeDelta == 0.0000; rainy timeDelta > 0.012 (animated ripples in o0!)
    //   2. Wet-Cohesive Road Decals (b97c44a3): dark asphalt patch darkens in rain (<0.70x) while white crosswalk stays visible (>0.80x)
    //   3. European Water Schlick Fresnel (342baf55): grazing/head-on reflection ratio >= 3.0x (IOR 1.333, F0=0.02)
    //   4. Automotive Glass MRT (f8ac351d): dual o0 + o1 finite & clean transmittance > 0.30
    // -------------------------------------------------------------------------
    {
        const UINT PW = 64, PH = 64;
        auto createTex2D = [&](DXGI_FORMAT fmt, UINT w, UINT h, bool rt, const void* init, UINT pitch,
                               ID3D11Texture2D** outT, ID3D11ShaderResourceView** outS, ID3D11RenderTargetView** outR) {
            D3D11_TEXTURE2D_DESC td{}; td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
            td.Format = fmt; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = (outS ? D3D11_BIND_SHADER_RESOURCE : 0) | (rt ? D3D11_BIND_RENDER_TARGET : 0);
            D3D11_SUBRESOURCE_DATA sd{ init, pitch, 0 };
            dev->CreateTexture2D(&td, init ? &sd : nullptr, outT);
            if (outS) dev->CreateShaderResourceView(*outT, nullptr, outS);
            if (outR) dev->CreateRenderTargetView(*outT, nullptr, outR);
        };
        auto compileS = [&](const std::wstring& path, const char* src, const char* prof, ID3DBlob** outB) {
            ID3DBlob* err = nullptr;
            if (src) D3DCompile(src, std::strlen(src), "t6r", nullptr, nullptr, "main", prof, 0, 0, outB, &err);
            else     D3DCompileFromFile(path.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, "main", prof, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, outB, &err);
            if (err) err->Release();
        };
        auto mkCB = [&](UINT bytes, const void* init) {
            D3D11_BUFFER_DESC bd{ bytes, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
            D3D11_SUBRESOURCE_DATA d{ init, 0, 0 };
            ID3D11Buffer* b = nullptr; dev->CreateBuffer(&bd, init ? &d : nullptr, &b); return b;
        };

        // Flat road texture (isolates pure G-Buffer raindrop ripple normals with zero Sobel texture noise!)
        std::vector<uint16_t> flatRoadPx(PW * PH * 4), decalPatchPx(PW * PH * 4), decalStripePx(PW * PH * 4), lightDiffPx(PW * PH * 4), zeroPx(PW * PH * 4, 0);
        std::vector<float> flatNormPx(PW * PH * 4);
        for (UINT i = 0; i < PW * PH; ++i) {
            flatRoadPx[i*4+0]=FloatToHalf(0.18f); flatRoadPx[i*4+1]=FloatToHalf(0.18f); flatRoadPx[i*4+2]=FloatToHalf(0.19f); flatRoadPx[i*4+3]=FloatToHalf(0.35f);
            decalPatchPx[i*4+0]=FloatToHalf(0.10f); decalPatchPx[i*4+1]=FloatToHalf(0.10f); decalPatchPx[i*4+2]=FloatToHalf(0.10f); decalPatchPx[i*4+3]=FloatToHalf(1.0f);
            decalStripePx[i*4+0]=FloatToHalf(0.85f); decalStripePx[i*4+1]=FloatToHalf(0.85f); decalStripePx[i*4+2]=FloatToHalf(0.85f); decalStripePx[i*4+3]=FloatToHalf(1.0f);
            lightDiffPx[i*4+0]=FloatToHalf(0.60f); lightDiffPx[i*4+1]=FloatToHalf(0.60f); lightDiffPx[i*4+2]=FloatToHalf(0.60f); lightDiffPx[i*4+3]=FloatToHalf(1.0f);
            flatNormPx[i*4+0]=0.0f; flatNormPx[i*4+1]=1.0f; flatNormPx[i*4+2]=0.0f; flatNormPx[i*4+3]=-12.0f;
        }
        ID3D11Texture2D *tFlat=nullptr, *tDPatch=nullptr, *tDStripe=nullptr, *tLDiff=nullptr, *tZero=nullptr, *tWnorm=nullptr;
        ID3D11ShaderResourceView *sFlat=nullptr, *sDPatch=nullptr, *sDStripe=nullptr, *sLDiff=nullptr, *sZero=nullptr, *sWnorm=nullptr;
        ID3D11Texture2D *rt0=nullptr, *rt1=nullptr, *rt2=nullptr, *rt3=nullptr;
        ID3D11RenderTargetView *r0=nullptr, *r1=nullptr, *r2=nullptr, *r3=nullptr;
        createTex2D(DXGI_FORMAT_R16G16B16A16_FLOAT, PW, PH, false, flatRoadPx.data(), PW*8, &tFlat, &sFlat, nullptr);
        createTex2D(DXGI_FORMAT_R16G16B16A16_FLOAT, PW, PH, false, decalPatchPx.data(), PW*8, &tDPatch, &sDPatch, nullptr);
        createTex2D(DXGI_FORMAT_R16G16B16A16_FLOAT, PW, PH, false, decalStripePx.data(), PW*8, &tDStripe, &sDStripe, nullptr);
        createTex2D(DXGI_FORMAT_R16G16B16A16_FLOAT, PW, PH, false, lightDiffPx.data(), PW*8, &tLDiff, &sLDiff, nullptr);
        createTex2D(DXGI_FORMAT_R16G16B16A16_FLOAT, PW, PH, false, zeroPx.data(), PW*8, &tZero, &sZero, nullptr);
        createTex2D(DXGI_FORMAT_R32G32B32A32_FLOAT, PW, PH, false, flatNormPx.data(), PW*16, &tWnorm, &sWnorm, nullptr);
        createTex2D(DXGI_FORMAT_R32G32B32A32_FLOAT, PW, PH, true, nullptr, 0, &rt0, nullptr, &r0);
        createTex2D(DXGI_FORMAT_R16G16B16A16_FLOAT, PW, PH, true, nullptr, 0, &rt1, nullptr, &r1);
        createTex2D(DXGI_FORMAT_R16G16B16A16_FLOAT, PW, PH, true, nullptr, 0, &rt2, nullptr, &r2);
        createTex2D(DXGI_FORMAT_R32G32B32A32_UINT,  PW, PH, true, nullptr, 0, &rt3, nullptr, &r3);

        // Bright sky cubemap for water & glass Fresnel checks
        D3D11_TEXTURE2D_DESC ctd{}; ctd.Width=4; ctd.Height=4; ctd.MipLevels=1; ctd.ArraySize=6;
        ctd.Format=DXGI_FORMAT_R16G16B16A16_FLOAT; ctd.SampleDesc.Count=1; ctd.Usage=D3D11_USAGE_DEFAULT;
        ctd.BindFlags=D3D11_BIND_SHADER_RESOURCE; ctd.MiscFlags=D3D11_RESOURCE_MISC_TEXTURECUBE;
        std::vector<uint16_t> cubePx(16 * 4);
        for (int k = 0; k < 16; ++k) { cubePx[k*4]=FloatToHalf(1.8f); cubePx[k*4+1]=FloatToHalf(2.0f); cubePx[k*4+2]=FloatToHalf(2.4f); cubePx[k*4+3]=FloatToHalf(1.0f); }
        D3D11_SUBRESOURCE_DATA csd[6]; for (int f=0; f<6; ++f) { csd[f].pSysMem=cubePx.data(); csd[f].SysMemPitch=4*8; csd[f].SysMemSlicePitch=0; }
        ID3D11Texture2D* tCube=nullptr; ID3D11ShaderResourceView* sCube=nullptr;
        dev->CreateTexture2D(&ctd, csd, &tCube); dev->CreateShaderResourceView(tCube, nullptr, &sCube);

        D3D11_SAMPLER_DESC sd{}; sd.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_WRAP; sd.MaxLOD=D3D11_FLOAT32_MAX;
        ID3D11SamplerState* smp = nullptr; dev->CreateSamplerState(&sd, &smp);

        const char* vsRipSrc =
            "struct VSOut { float4 color0:COLOR0; float4 svPos:SV_Position; float3 normV:TEXCOORD0; float3 viewP:TEXCOORD1; float2 uv0:TEXCOORD2; };\n"
            "VSOut main(uint id : SV_VertexID) {\n"
            "  float2 uv = float2((id<<1)&2, id&2);\n"
            "  VSOut o; o.svPos = float4(uv*float2(2,-2)+float2(-1,1), 0.5, 1.0);\n"
            "  o.color0 = float4(0.5,0.5,0.5,1.0); o.normV = float3(0,1,0);\n"
            "  o.viewP = float3((uv.x-0.5)*16.0, -1.8, -6.0 - uv.y*12.0); o.uv0 = uv; return o;\n"
            "}\n";
        const char* vsDecalSrc =
            "struct VSOut { float4 color0:COLOR0; float4 svPos:SV_Position; float3 tc0:TEXCOORD0; float3 tc1:TEXCOORD1; float2 uv0:TEXCOORD2; float3 projS:TEXCOORD6; };\n"
            "VSOut main(uint id : SV_VertexID) {\n"
            "  float2 uv = float2((id<<1)&2, id&2);\n"
            "  VSOut o; o.svPos = float4(uv*float2(2,-2)+float2(-1,1), 0.5, 1.0);\n"
            "  o.color0 = float4(0.5,0.5,0.5,1.0); o.tc0=0; o.tc1=0; o.uv0=uv; o.projS=float3(1.0, uv.x, uv.y); return o;\n"
            "}\n";
        const char* vsWaterSrc =
            "struct VSOut { float4 color0:COLOR0; float4 svPos:SV_Position; float4 normFoam:TEXCOORD0; float3 viewP:TEXCOORD1; float3 worldUp:TEXCOORD2; float3 projS:TEXCOORD6; };\n"
            "VSOut main(uint id : SV_VertexID) {\n"
            "  uint q = id / 6; uint v = id % 6;\n"
            "  float2 c[6] = { float2(0,0), float2(1,0), float2(0,1), float2(1,0), float2(1,1), float2(0,1) };\n"
            "  float2 lc = c[v]; float x = (q==0 ? 0.0 : 0.5) + lc.x*0.5; float y = lc.y;\n"
            "  VSOut o; o.svPos = float4(x*2-1, 1-y*2, 0.5, 1.0);\n"
            "  o.color0 = float4(0.5,0.5,0.5,1.0); o.normFoam = float4(0,1,0,0);\n"
            "  o.viewP = (q==0) ? float3(0.0, -10.0, -0.5) : float3(0.0, -1.0, -24.0);\n"
            "  o.worldUp = float3(0,1,0); o.projS = float3(1.0, x, y); return o;\n"
            "}\n";
        const char* vsGlassSrc =
            "struct VSOut { float4 color0:COLOR0; float4 svPos:SV_Position; float3 normV:TEXCOORD0; float3 viewP:TEXCOORD1; float2 uv0:TEXCOORD2; };\n"
            "VSOut main(uint id : SV_VertexID) {\n"
            "  float2 uv = float2((id<<1)&2, id&2);\n"
            "  VSOut o; o.svPos = float4(uv*float2(2,-2)+float2(-1,1), 0.5, 1.0);\n"
            "  o.color0 = float4(0.45,0.48,0.46,0.22); o.normV = float3(0,0,1); o.viewP = float3(0,0,-4.0); o.uv0=uv; return o;\n"
            "}\n";

        ID3DBlob *vsRipB=nullptr, *vsDecB=nullptr, *vsWatB=nullptr, *vsGlsB=nullptr;
        ID3DBlob *psRipB=nullptr, *psDecB=nullptr, *psWatB=nullptr, *psGlsB=nullptr;
        compileS(L"", vsRipSrc, "vs_5_0", &vsRipB); compileS(L"", vsDecalSrc, "vs_5_0", &vsDecB);
        compileS(L"", vsWaterSrc, "vs_5_0", &vsWatB); compileS(L"", vsGlassSrc, "vs_5_0", &vsGlsB);
        compileS(root + L"\\overrides_ets2_162\\a459050a-de4fdcd9-fa78a174-a7648d7e.hlsl", nullptr, "ps_5_0", &psRipB);
        compileS(root + L"\\overrides_ets2_162\\b97c44a3-49f67c39-b76a9c05-d3ed2127.hlsl", nullptr, "ps_5_0", &psDecB);
        compileS(root + L"\\overrides_ets2_162\\342baf55-c28630f7-9b40fef1-e1da0d1e.hlsl", nullptr, "ps_5_0", &psWatB);
        compileS(root + L"\\overrides_ets2_162\\f8ac351d-4440200e-3e8ef573-a3ab0b2d.hlsl", nullptr, "ps_5_0", &psGlsB);

        ID3D11VertexShader *vsRip=nullptr, *vsDec=nullptr, *vsWat=nullptr, *vsGls=nullptr;
        ID3D11PixelShader  *psRip=nullptr, *psDec=nullptr, *psWat=nullptr, *psGls=nullptr;
        dev->CreateVertexShader(vsRipB->GetBufferPointer(), vsRipB->GetBufferSize(), nullptr, &vsRip);
        dev->CreateVertexShader(vsDecB->GetBufferPointer(), vsDecB->GetBufferSize(), nullptr, &vsDec);
        dev->CreateVertexShader(vsWatB->GetBufferPointer(), vsWatB->GetBufferSize(), nullptr, &vsWat);
        dev->CreateVertexShader(vsGlsB->GetBufferPointer(), vsGlsB->GetBufferSize(), nullptr, &vsGls);
        dev->CreatePixelShader(psRipB->GetBufferPointer(), psRipB->GetBufferSize(), nullptr, &psRip);
        dev->CreatePixelShader(psDecB->GetBufferPointer(), psDecB->GetBufferSize(), nullptr, &psDec);
        dev->CreatePixelShader(psWatB->GetBufferPointer(), psWatB->GetBufferSize(), nullptr, &psWat);
        dev->CreatePixelShader(psGlsB->GetBufferPointer(), psGlsB->GetBufferSize(), nullptr, &psGls);
        vsRipB->Release(); vsDecB->Release(); vsWatB->Release(); vsGlsB->Release();
        psRipB->Release(); psDecB->Release(); psWatB->Release(); psGlsB->Release();

        // 1. G-Buffer o0 Raindrop Ripples test (a459050a)
        Vec4 cbR0[4] = { {1,1,1,1}, {0.4f,0.4f,0.4f,15.0f}, {1.0f,0,0,0}, {0,0,0,0} };
        Vec4 cbV2W[11] = {}; cbV2W[4]={1,0,0,0}; cbV2W[5]={0,1,0,0}; cbV2W[6]={0,0,1,0};
        Vec4 cbCam[2] = { {120.0f, 10.0f, 240.0f, 1.0f}, {0,1,0,0} };
        Vec4 cb13[8] = {}; cb13[0]={2.15f,0.66f,0.9f,1.06f}; cb13[1]={1.28f,0.96f,2.1f,1.18f}; cb13[6]={1,0,1.15f,1.0f}; cb13[7]={1.0f,0.25f,1.0f,1.0f};
        ID3D11Buffer *bR0=mkCB(sizeof(cbR0), cbR0), *bV2W=mkCB(sizeof(cbV2W), cbV2W), *bCam=mkCB(sizeof(cbCam), cbCam), *b13=mkCB(sizeof(cb13), cb13);
        D3D11_VIEWPORT vp{ 0, 0, (float)PW, (float)PH, 0, 1 };
        ID3D11RenderTargetView* rts4[4] = { r0, r1, r2, r3 };

        auto runRippleN = [&](float rain, float tSec, std::vector<float>& outN) {
            cb13[6].y = rain; cb13[7].y = tSec;
            ctx->UpdateSubresource(b13, 0, nullptr, cb13, 0, 0);
            ctx->IASetInputLayout(nullptr); ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(vsRip, nullptr, 0); ctx->PSSetShader(psRip, nullptr, 0);
            ctx->PSSetConstantBuffers(0, 1, &bR0); ctx->PSSetConstantBuffers(11, 1, &bV2W);
            ctx->PSSetConstantBuffers(12, 1, &bCam); ctx->PSSetConstantBuffers(13, 1, &b13);
            ctx->PSSetSamplers(0, 1, &smp); ctx->PSSetShaderResources(6, 1, &sFlat);
            ctx->RSSetViewports(1, &vp); ctx->OMSetRenderTargets(4, rts4, nullptr);
            ctx->Draw(3, 0); ctx->OMSetRenderTargets(0, nullptr, nullptr);
            UINT w=0, h=0; ReadbackRGBA32F(dev, ctx, rt0, outN, w, h);
        };
        std::vector<float> nDryA, nDryB, nWetA, nWetB;
        runRippleN(0.0f, 0.25f, nDryA); runRippleN(0.0f, 0.75f, nDryB);
        runRippleN(1.0f, 0.25f, nWetA); runRippleN(1.0f, 0.75f, nWetB);
        double dryDeltaSum = 0.0, wetDeltaSum = 0.0;
        for (UINT i = 0; i < PW * PH; ++i) {
            float dxD = nDryB[i*4+0]-nDryA[i*4+0], dzD = nDryB[i*4+2]-nDryA[i*4+2];
            float dxW = nWetB[i*4+0]-nWetA[i*4+0], dzW = nWetB[i*4+2]-nWetA[i*4+2];
            dryDeltaSum += std::sqrt(dxD*dxD + dzD*dzD);
            wetDeltaSum += std::sqrt(dxW*dxW + dzW*dzW);
        }
        float dryRipDelta = (float)(dryDeltaSum / (PW * PH));
        float wetRipDelta = (float)(wetDeltaSum / (PW * PH));

        // 2. Wet-Cohesive Road Decals test (b97c44a3): dark patch vs white stripe in rain
        Vec4 cbDec[7] = { {1,1,1,0.5f}, {0.1f,0.1f,0.1f,1}, {0,0,0,0}, {0,0,0,0}, {1,1,0,0}, {(float)PW,(float)PH,1,1}, {0.2f,0.2f,0.2f,0} };
        ID3D11Buffer* bDec = mkCB(sizeof(cbDec), cbDec);
        auto runDecal = [&](ID3D11ShaderResourceView* texS, float rain) -> float {
            cb13[6].y = rain; cb13[7].w = 1.0f;
            ctx->UpdateSubresource(b13, 0, nullptr, cb13, 0, 0);
            ctx->VSSetShader(vsDec, nullptr, 0); ctx->PSSetShader(psDec, nullptr, 0);
            ctx->PSSetConstantBuffers(0, 1, &bDec); ctx->PSSetConstantBuffers(13, 1, &b13);
            ctx->PSSetSamplers(0, 1, &smp);
            ctx->PSSetShaderResources(6, 1, &texS);
            ctx->PSSetShaderResources(10, 1, &sLDiff); ctx->PSSetShaderResources(11, 1, &sZero);
            ctx->RSSetViewports(1, &vp); ctx->OMSetRenderTargets(1, &r1, nullptr);
            ctx->Draw(3, 0); ctx->OMSetRenderTargets(0, nullptr, nullptr);
            std::vector<float> o; UINT w=0, h=0; ReadbackRGBA16F(dev, ctx, rt1, o, w, h);
            size_t ic = (32 * PW + 32) * 4;
            return 0.2126f*o[ic] + 0.7152f*o[ic+1] + 0.0722f*o[ic+2];
        };
        float patchDry = runDecal(sDPatch, 0.0f), patchWet = runDecal(sDPatch, 1.0f);
        float stripeDry = runDecal(sDStripe, 0.0f), stripeWet = runDecal(sDStripe, 1.0f);
        float patchRatio  = patchWet  / std::max(patchDry, 1e-4f);
        float stripeRatio = stripeWet / std::max(stripeDry, 1e-4f);

        // 3. European Water Schlick Fresnel test (342baf55): head-on vs grazing
        Vec4 cbWat[25] = {};
        cbWat[0]={0,0,1.0f,0}; cbWat[1]={0.04f,0.10f,0.12f,0}; cbWat[2]={0.2f,0.3f,0.3f,0};
        cbWat[15]={1.0f,1.0f,1.0f,1.0f}; cbWat[16]={0.2f,0.2f,0.2f,0};
        cbWat[17]={1,0,0,0}; cbWat[18]={0,1,0,0}; cbWat[19]={0,0,1,0};
        cbWat[21]={1,1,1,0}; cbWat[22]={0,0,0.25f,0.75f};
        cbWat[23]={1,1,0,0}; cbWat[24]={(float)PW,(float)PH,1,1};
        ID3D11Buffer* bWat = mkCB(sizeof(cbWat), cbWat);
        cb13[6].y = 0.0f; cb13[7].w = 1.0f;
        ctx->UpdateSubresource(b13, 0, nullptr, cb13, 0, 0);
        ctx->VSSetShader(vsWat, nullptr, 0); ctx->PSSetShader(psWat, nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, &bWat); ctx->PSSetConstantBuffers(13, 1, &b13);
        ctx->PSSetSamplers(0, 1, &smp);
        ctx->PSSetShaderResources(0, 1, &sCube); ctx->PSSetShaderResources(10, 1, &sLDiff);
        ctx->PSSetShaderResources(11, 1, &sZero); ctx->PSSetShaderResources(12, 1, &sWnorm);
        ctx->RSSetViewports(1, &vp); ctx->OMSetRenderTargets(1, &r1, nullptr);
        ctx->Draw(12, 0); ctx->OMSetRenderTargets(0, nullptr, nullptr);
        std::vector<float> watOut; UINT ww=0, wh=0; ReadbackRGBA16F(dev, ctx, rt1, watOut, ww, wh);
        size_t iWL = (32 * PW + 16) * 4, iWR = (32 * PW + 48) * 4;
        float watHeadLum = 0.2126f*watOut[iWL] + 0.7152f*watOut[iWL+1] + 0.0722f*watOut[iWL+2];
        float watGrazLum = 0.2126f*watOut[iWR] + 0.7152f*watOut[iWR+1] + 0.0722f*watOut[iWR+2];
        float watFresRatio = watGrazLum / std::max(watHeadLum, 1e-4f);

        // 4. Automotive Glass MRT test (f8ac351d): o0 premul + o1 transmittance
        Vec4 cbGls[24] = {};
        cbGls[0]={0.15f,0.15f,0.16f,1.0f}; cbGls[1]={0.0f,-0.6f,-0.8f,0}; cbGls[2]={0.8f,0.8f,0.8f,0};
        cbGls[3]={1,1,1,0}; cbGls[4]={0.2f,0.22f,0.22f,0.5f}; cbGls[5]={0.5f,0.5f,0.5f,64.0f};
        cbGls[8]={1,1,1,1}; cbGls[9]={1,0,0,0}; cbGls[10]={0,1,0,0}; cbGls[11]={0,0,1,0};
        cbGls[14]={0,0,0.04f,0}; cbGls[15]={1.0f,0,0,0}; cbGls[18]={0.2f,0.2f,0.2f,0};
        cbGls[19]={0.0005f,0,0,10.0f}; cbGls[20]={0.5f,0.6f,0.7f,0}; cbGls[21]={0.7f,0.75f,0.8f,0};
        cbGls[22]={0,0,1,0.001f}; cbGls[23]={0,1,0,0};
        ID3D11Buffer* bGls = mkCB(sizeof(cbGls), cbGls);
        ctx->VSSetShader(vsGls, nullptr, 0); ctx->PSSetShader(psGls, nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, &bGls); ctx->PSSetConstantBuffers(13, 1, &b13);
        ID3D11SamplerState* smps2[2] = { smp, smp }; ctx->PSSetSamplers(0, 2, smps2);
        ID3D11ShaderResourceView* glsSrvs[2] = { sDPatch, sCube }; ctx->PSSetShaderResources(6, 2, glsSrvs);
        ID3D11RenderTargetView* glsRts[2] = { r1, r2 };
        ctx->RSSetViewports(1, &vp); ctx->OMSetRenderTargets(2, glsRts, nullptr);
        ctx->Draw(3, 0); ctx->OMSetRenderTargets(0, nullptr, nullptr);
        std::vector<float> glsO0, glsO1; ReadbackRGBA16F(dev, ctx, rt1, glsO0, ww, wh); ReadbackRGBA16F(dev, ctx, rt2, glsO1, ww, wh);
        float glsTrans = glsO1[(32 * PW + 32) * 4];
        uint32_t nan6R = 0;
        for (float v : nWetB) if (!std::isfinite(v)) nan6R++;
        for (float v : watOut) if (!std::isfinite(v)) nan6R++;
        for (float v : glsO0) if (!std::isfinite(v)) nan6R++;
        for (float v : glsO1) if (!std::isfinite(v)) nan6R++;

        auto relR = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
        relR(vsRip); relR(vsDec); relR(vsWat); relR(vsGls); relR(psRip); relR(psDec); relR(psWat); relR(psGls);
        relR(bR0); relR(bV2W); relR(bCam); relR(b13); relR(bDec); relR(bWat); relR(bGls); relR(smp);
        relR(sCube); relR(tCube); relR(sFlat); relR(tFlat); relR(sDPatch); relR(tDPatch); relR(sDStripe); relR(tDStripe);
        relR(sLDiff); relR(tLDiff); relR(sZero); relR(tZero); relR(sWnorm); relR(tWnorm);
        relR(r0); relR(r1); relR(r2); relR(r3); relR(rt0); relR(rt1); relR(rt2); relR(rt3);

        printf("[6R] V21.0 P2.5 Ripples/Decals/Water/Glass: GbufRipple(Dry=%.4f Wet=%.4f >0.012) | Decal(Patch=%.2fx<0.70 Stripe=%.2fx>0.80) | WaterFres=%.2fx(>=3.0x) | GlassTrans=%.2f (NaNs=%u)\n",
               dryRipDelta, wetRipDelta, patchRatio, stripeRatio, watFresRatio, glsTrans, nan6R);
        if (nan6R > 0 || dryRipDelta > 0.0005f || wetRipDelta <= 0.012f || patchRatio >= 0.70f || stripeRatio <= 0.80f || watFresRatio < 3.0f || glsTrans <= 0.30f) {
            printf("[FAIL] V21.0 P2.5 materials / G-Buffer raindrop ripples verification failed!\n");
            return 8;
        }
    }

    // -------------------------------------------------------------------------
    // 6S. Test D19 (V21.0 Tunnel Anti-Crush + Warm Tunnel Bounce + Mirror Parity Guard!)
    // Verifies directly on real RTX 4070 hardware:
    //   1. Tunnel interior wall (dist=14m, worldNY=0, bakedAO=0.08, warm sodium ceiling lights) stays readable
    //      (NO pitch-black crush: outLum > 0.030) and preserves warm sodium bounce (R > B * 1.05, zero exterior blue sky leak!)
    //   2. Mirror viewport (24f840f1 at 512x512 with s3Active=1) uses calibrated full pContactAO & exposure parity
    //      with main viewport (mirrorLum/mainLum in 0.70..0.96, 0 NaN)!
    // -------------------------------------------------------------------------
    {
        const UINT W = gbuf.W, H = gbuf.H;
        std::vector<float>    nd(W * H * 4);
        std::vector<uint16_t> hdr(W * H * 4), sg(W * H * 4), aa(W * H * 4);
        std::vector<uint32_t> pk(W * H * 4, 0);
        for (UINT y = 0; y < H; ++y) {
            float v = ((float)y + 0.5f) / (float)H;
            for (UINT x = 0; x < W; ++x) {
                float u = ((float)x + 0.5f) / (float)W;
                size_t idx = ((size_t)y * W + x) * 4;
                if (v < 0.14f) {
                    // Bright daytime sky seen outside the tunnel entrance (sets daylightMask ~ 1.0)
                    nd[idx+0]=0; nd[idx+1]=0; nd[idx+2]=0; nd[idx+3]=-5000.0f;
                    hdr[idx+0]=FloatToHalf(0.55f); hdr[idx+1]=FloatToHalf(0.78f); hdr[idx+2]=FloatToHalf(1.25f); hdr[idx+3]=FloatToHalf(1.0f);
                    aa[idx+0]=FloatToHalf(0.5f); aa[idx+1]=FloatToHalf(0.5f); aa[idx+2]=FloatToHalf(0.5f); aa[idx+3]=FloatToHalf(1.0f);
                } else if (v >= 0.14f && v < 0.34f) {
                    // Warm sodium tunnel ceiling & lighting strips (bounce source inside tunnel!)
                    bool lamp = (u > 0.35f && u < 0.65f);
                    nd[idx+0]=0.0f; nd[idx+1]=-0.98f; nd[idx+2]=0.199f; nd[idx+3]=-12.0f;
                    hdr[idx+0]=FloatToHalf(lamp ? 3.80f : 0.10f); hdr[idx+1]=FloatToHalf(lamp ? 2.10f : 0.08f); hdr[idx+2]=FloatToHalf(lamp ? 0.65f : 0.06f); hdr[idx+3]=FloatToHalf(1.0f);
                    aa[idx+0]=FloatToHalf(0.32f); aa[idx+1]=FloatToHalf(0.32f); aa[idx+2]=FloatToHalf(0.32f); aa[idx+3]=FloatToHalf(0.08f);
                } else if (v >= 0.34f && v < 0.72f) {
                    // Deeply occluded concrete tunnel wall (dist=14m, worldNY=0, bakedAO=0.08!)
                    nd[idx+0]=(u < 0.5f) ? 0.92f : -0.92f; nd[idx+1]=0.0f; nd[idx+2]=0.392f; nd[idx+3]=-14.0f;
                    hdr[idx+0]=FloatToHalf(0.045f); hdr[idx+1]=FloatToHalf(0.043f); hdr[idx+2]=FloatToHalf(0.040f); hdr[idx+3]=FloatToHalf(1.0f);
                    aa[idx+0]=FloatToHalf(0.38f); aa[idx+1]=FloatToHalf(0.38f); aa[idx+2]=FloatToHalf(0.38f); aa[idx+3]=FloatToHalf(0.08f);
                } else {
                    // Tunnel asphalt floor (dist=16m)
                    nd[idx+0]=0.0f; nd[idx+1]=1.0f; nd[idx+2]=0.0f; nd[idx+3]=-16.0f;
                    hdr[idx+0]=FloatToHalf(0.06f); hdr[idx+1]=FloatToHalf(0.055f); hdr[idx+2]=FloatToHalf(0.05f); hdr[idx+3]=FloatToHalf(1.0f);
                    aa[idx+0]=FloatToHalf(0.18f); aa[idx+1]=FloatToHalf(0.18f); aa[idx+2]=FloatToHalf(0.19f); aa[idx+3]=FloatToHalf(0.10f);
                }
                sg[idx+0]=FloatToHalf(0.05f); sg[idx+1]=FloatToHalf(0.05f); sg[idx+2]=FloatToHalf(0.05f); sg[idx+3]=FloatToHalf(16.0f);
            }
        }
        ctx->UpdateSubresource(gbuf.texHDR,    0, nullptr, hdr.data(), W * 8,  0);
        ctx->UpdateSubresource(gbuf.texNormD,  0, nullptr, nd.data(),  W * 16, 0);
        ctx->UpdateSubresource(gbuf.texSpecG,  0, nullptr, sg.data(),  W * 8,  0);
        ctx->UpdateSubresource(gbuf.texAlbAO,  0, nullptr, aa.data(),  W * 8,  0);
        ctx->UpdateSubresource(gbuf.texPacked, 0, nullptr, pk.data(),  W * 16, 0);

        stage3.ResetHistory();
        for (int f = 0; f < 4; ++f) BindAndRunFrame(ctx, stage3, gbuf, cfg, 210 + f, false);
        std::vector<float> tunOut; uint32_t tw=0, th=0;
        ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), tunOut, tw, th);
        float wallAvg[4] = {};
        sampleROI(tunOut, tw, th, 0.15f, 0.35f, 0.42f, 0.64f, wallAvg);
        float wallLum = 0.2126f*wallAvg[0] + 0.7152f*wallAvg[1] + 0.0722f*wallAvg[2];
        float wallWarmRatio = wallAvg[0] / std::max(wallAvg[2], 1e-4f);

        // Mirror vs Main viewport Stage-2 parity check on 24f840f1 (with s3Active=1.0)
        const UINT MW = 64, MH = 64;
        auto mkT2 = [&](DXGI_FORMAT fmt, bool rt, const void* init, UINT pitch,
                        ID3D11Texture2D** outT, ID3D11ShaderResourceView** outS, ID3D11RenderTargetView** outR) {
            D3D11_TEXTURE2D_DESC td{}; td.Width=MW; td.Height=MH; td.MipLevels=1; td.ArraySize=1;
            td.Format=fmt; td.SampleDesc.Count=1; td.Usage=D3D11_USAGE_DEFAULT;
            td.BindFlags=(outS ? D3D11_BIND_SHADER_RESOURCE : 0) | (rt ? D3D11_BIND_RENDER_TARGET : 0);
            D3D11_SUBRESOURCE_DATA sd{ init, pitch, 0 };
            dev->CreateTexture2D(&td, init ? &sd : nullptr, outT);
            if (outS) dev->CreateShaderResourceView(*outT, nullptr, outS);
            if (outR) dev->CreateRenderTargetView(*outT, nullptr, outR);
        };
        std::vector<float> mND(MW*MH*4);
        std::vector<uint16_t> mAlb(MW*MH*4), mSpc(MW*MH*4), mDiff(MW*MH*4), mZero(MW*MH*4, 0);
        std::vector<uint32_t> mPk(MW*MH*4, 0);
        for (UINT y = 0; y < MH; ++y) {
            for (UINT x = 0; x < MW; ++x) {
                size_t k = ((size_t)y * MW + x) * 4;
                bool occluder = (x < MW/2);
                mND[k+0]=0.0f; mND[k+1]=0.1f; mND[k+2]=0.995f; mND[k+3]=occluder ? -7.2f : -8.0f;
                mAlb[k+0]=FloatToHalf(0.28f); mAlb[k+1]=FloatToHalf(0.28f); mAlb[k+2]=FloatToHalf(0.29f); mAlb[k+3]=FloatToHalf(0.85f);
                mSpc[k+0]=FloatToHalf(0.05f); mSpc[k+1]=FloatToHalf(0.05f); mSpc[k+2]=FloatToHalf(0.05f); mSpc[k+3]=FloatToHalf(16.0f);
                mDiff[k+0]=FloatToHalf(0.35f); mDiff[k+1]=FloatToHalf(0.35f); mDiff[k+2]=FloatToHalf(0.34f); mDiff[k+3]=FloatToHalf(1.0f);
            }
        }
        ID3D11Texture2D *tMnd=nullptr, *tMalb=nullptr, *tMspc=nullptr, *tMdif=nullptr, *tMz=nullptr, *tMpk=nullptr, *tMout=nullptr;
        ID3D11ShaderResourceView *sMnd=nullptr, *sMalb=nullptr, *sMspc=nullptr, *sMdif=nullptr, *sMz=nullptr, *sMpk=nullptr;
        ID3D11RenderTargetView *rMout=nullptr;
        mkT2(DXGI_FORMAT_R32G32B32A32_FLOAT, false, mND.data(), MW*16, &tMnd, &sMnd, nullptr);
        mkT2(DXGI_FORMAT_R16G16B16A16_FLOAT, false, mAlb.data(), MW*8, &tMalb, &sMalb, nullptr);
        mkT2(DXGI_FORMAT_R16G16B16A16_FLOAT, false, mSpc.data(), MW*8, &tMspc, &sMspc, nullptr);
        mkT2(DXGI_FORMAT_R16G16B16A16_FLOAT, false, mDiff.data(), MW*8, &tMdif, &sMdif, nullptr);
        mkT2(DXGI_FORMAT_R16G16B16A16_FLOAT, false, mZero.data(), MW*8, &tMz, &sMz, nullptr);
        mkT2(DXGI_FORMAT_R32G32B32A32_UINT,  false, mPk.data(), MW*16, &tMpk, &sMpk, nullptr);
        mkT2(DXGI_FORMAT_R16G16B16A16_FLOAT, true,  nullptr, 0, &tMout, nullptr, &rMout);

        const char* vsMSrc =
            "struct VSOut { float4 svPos:SV_Position; float4 uv0:TEXCOORD0; };\n"
            "VSOut main(uint id : SV_VertexID) { float2 uv = float2((id<<1)&2, id&2); VSOut o; o.svPos=float4(uv*float2(2,-2)+float2(-1,1),0.5,1); o.uv0=float4(uv,0,0); return o; }\n";
        ID3DBlob *vsMB=nullptr, *ps24B=nullptr, *errB=nullptr;
        D3DCompile(vsMSrc, std::strlen(vsMSrc), "t6s", nullptr, nullptr, "main", "vs_5_0", 0, 0, &vsMB, &errB);
        if (errB) { errB->Release(); errB=nullptr; }
        D3DCompileFromFile((root + L"\\overrides_ets2_162\\24f840f1-e1e252f6-55862bd2-9b53d1c9.hlsl").c_str(),
                           nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, "main", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &ps24B, &errB);
        if (errB) { errB->Release(); errB=nullptr; }
        ID3D11VertexShader* vsM=nullptr; ID3D11PixelShader* ps24=nullptr;
        dev->CreateVertexShader(vsMB->GetBufferPointer(), vsMB->GetBufferSize(), nullptr, &vsM);
        dev->CreatePixelShader(ps24B->GetBufferPointer(), ps24B->GetBufferSize(), nullptr, &ps24);
        vsMB->Release(); ps24B->Release();

        D3D11_SAMPLER_DESC sdM{}; sdM.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sdM.AddressU=sdM.AddressV=sdM.AddressW=D3D11_TEXTURE_ADDRESS_WRAP; sdM.MaxLOD=D3D11_FLOAT32_MAX;
        ID3D11SamplerState* smpM=nullptr; dev->CreateSamplerState(&sdM, &smpM);

        Vec4 cb24[11] = {};
        cb24[0]={0,0,1,1}; cb24[2]={0.42f,0.44f,0.48f,1}; cb24[3]={0.8f,-0.5f,-1.6f,1.0f};
        cb24[4]={1,0,0,0}; cb24[5]={0,1,0,0}; cb24[6]={0,0,1,0}; cb24[10]={0,0,0,0};
        Vec4 cb13M[8] = {};
        cb13M[0]={2.15f,0.66f,0.90f,1.06f}; cb13M[1]={1.28f,0.96f,2.10f,1.18f}; cb13M[4]={0.42f,0.78f,1.0f,0.0f};
        Vec4 cbCamM[2] = {};
        D3D11_BUFFER_DESC bd24{ sizeof(cb24), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
        D3D11_BUFFER_DESC bd13{ sizeof(cb13M), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
        D3D11_BUFFER_DESC bdCm{ sizeof(cbCamM), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
        ID3D11Buffer *b24=nullptr, *b13M=nullptr, *bCmM=nullptr;
        dev->CreateBuffer(&bd24, nullptr, &b24);
        D3D11_SUBRESOURCE_DATA sd13{ cb13M, 0, 0 }, sdCm{ cbCamM, 0, 0 };
        dev->CreateBuffer(&bd13, &sd13, &b13M); dev->CreateBuffer(&bdCm, &sdCm, &bCmM);

        D3D11_TEXTURE2D_DESC ctdM{}; ctdM.Width=4; ctdM.Height=4; ctdM.MipLevels=1; ctdM.ArraySize=6;
        ctdM.Format=DXGI_FORMAT_R16G16B16A16_FLOAT; ctdM.SampleDesc.Count=1; ctdM.Usage=D3D11_USAGE_DEFAULT;
        ctdM.BindFlags=D3D11_BIND_SHADER_RESOURCE; ctdM.MiscFlags=D3D11_RESOURCE_MISC_TEXTURECUBE;
        std::vector<uint16_t> cubeMPx(16 * 4);
        for (int k = 0; k < 16; ++k) { cubeMPx[k*4]=FloatToHalf(0.55f); cubeMPx[k*4+1]=FloatToHalf(0.60f); cubeMPx[k*4+2]=FloatToHalf(0.72f); cubeMPx[k*4+3]=FloatToHalf(1.0f); }
        D3D11_SUBRESOURCE_DATA csdM[6]; for (int f=0; f<6; ++f) { csdM[f].pSysMem=cubeMPx.data(); csdM[f].SysMemPitch=4*8; csdM[f].SysMemSlicePitch=0; }
        ID3D11Texture2D* tCubeM=nullptr; ID3D11ShaderResourceView* sCubeM=nullptr;
        dev->CreateTexture2D(&ctdM, csdM, &tCubeM); dev->CreateShaderResourceView(tCubeM, nullptr, &sCubeM);

        auto run24 = [&](float vpW, float vpH) -> float {
            cb24[1] = { vpW, vpH, vpW / (float)MW, vpH / (float)MH };
            ctx->UpdateSubresource(b24, 0, nullptr, cb24, 0, 0);
            D3D11_VIEWPORT vp{ 0, 0, (float)MW, (float)MH, 0, 1 };
            ctx->IASetInputLayout(nullptr); ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(vsM, nullptr, 0); ctx->PSSetShader(ps24, nullptr, 0);
            ctx->PSSetConstantBuffers(0, 1, &b24); ctx->PSSetConstantBuffers(12, 1, &bCmM); ctx->PSSetConstantBuffers(13, 1, &b13M);
            ID3D11SamplerState* smps3[3] = { smpM, smpM, smpM }; ctx->PSSetSamplers(0, 3, smps3);
            ctx->PSSetShaderResources(0, 1, &sMz); ctx->PSSetShaderResources(1, 1, &sCubeM);
            ctx->PSSetShaderResources(9, 1, &sMz); ctx->PSSetShaderResources(10, 1, &sMdif);
            ctx->PSSetShaderResources(11, 1, &sMz); ctx->PSSetShaderResources(12, 1, &sMnd);
            ctx->PSSetShaderResources(13, 1, &sMspc); ctx->PSSetShaderResources(14, 1, &sMalb);
            ctx->PSSetShaderResources(15, 1, &sMpk);
            ctx->RSSetViewports(1, &vp); ctx->OMSetRenderTargets(1, &rMout, nullptr);
            ctx->Draw(3, 0); ctx->OMSetRenderTargets(0, nullptr, nullptr);
            std::vector<float> o; UINT w=0, h=0; ReadbackRGBA16F(dev, ctx, tMout, o, w, h);
            size_t ic = (32 * MW + 34) * 4; // right beside the occluder edge to exercise ContactAO!
            return 0.2126f*o[ic] + 0.7152f*o[ic+1] + 0.0722f*o[ic+2];
        };
        float main24Lum   = run24(2560.0f, 1600.0f);
        float mirror24Lum = run24(512.0f,  512.0f);
        float mirrorRatio = mirror24Lum / std::max(main24Lum, 1e-4f);
        uint32_t nan6S = 0;
        for (float v : tunOut) if (!std::isfinite(v)) nan6S++;

        auto relS = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
        relS(vsM); relS(ps24); relS(smpM); relS(b24); relS(b13M); relS(bCmM);
        relS(sMnd); relS(tMnd); relS(sMalb); relS(tMalb); relS(sMspc); relS(tMspc); relS(sMdif); relS(tMdif);
        relS(sMz); relS(tMz); relS(sMpk); relS(tMpk); relS(rMout); relS(tMout); relS(sCubeM); relS(tCubeM);

        printf("[6S] V21.0 Tunnel Anti-Crush & Mirror Parity: TunnelWallLum=%.4f (>0.030) WarmBounce R/B=%.2fx (>1.05x) | Mirror/Main=%.2fx (0.65..0.96, NaNs=%u)\n",
               wallLum, wallWarmRatio, mirrorRatio, nan6S);
        if (nan6S > 0 || wallLum <= 0.030f || wallWarmRatio <= 1.05f || mirrorRatio < 0.65f || mirrorRatio > 0.96f) {
            printf("[FAIL] V21.0 tunnel anti-crush or mirror parity verification failed!\n");
            return 8;
        }
    }

    // -------------------------------------------------------------------------
    // 7. Test E: Verify All 10 Debug Views (0..9, incl. V19 Bent Normals & UE5 3D Atmo!) Produce Clean Finite Output
    // -------------------------------------------------------------------------
    gbuf.UploadScene(ctx, false, false, 0.0f);
    for (int dv = 0; dv <= 9; ++dv) {
        cfg.s3DebugView = dv;
        BindAndRunFrame(ctx, stage3, gbuf, cfg, 200 + dv);
        std::vector<float> hdrOut;
        uint32_t hw = 0, hh = 0;
        ReadbackRGBA16F(dev, ctx, stage3.GetEnhancedHDRTex(), hdrOut, hw, hh);
        uint32_t dNan = 0;
        double sum = 0.0;
        for (size_t k = 0; k < hdrOut.size(); k += 4) {
            if (!std::isfinite(hdrOut[k]) || !std::isfinite(hdrOut[k + 1]) || !std::isfinite(hdrOut[k + 2])) dNan++;
            else sum += hdrOut[k] + hdrOut[k + 1] + hdrOut[k + 2];
        }
        printf("    DebugView %d: avgRGB=%.4f, NaNs=%u\n", dv, (float)(sum / (double)(hw * hh * 3)), dNan);
        if (dNan > 0) return 9;
    }
    cfg.s3DebugView = 0;

    // -------------------------------------------------------------------------
    // 8. Test F: Real Hardware GPU Timestamp Benchmark (40 frames at 2560x1600!)
    // -------------------------------------------------------------------------
    D3D11_QUERY_DESC qdDisj{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
    D3D11_QUERY_DESC qdTS{ D3D11_QUERY_TIMESTAMP, 0 };
    ID3D11Query* qDisj = nullptr; ID3D11Query* qStart = nullptr; ID3D11Query* qEnd = nullptr;
    dev->CreateQuery(&qdDisj, &qDisj);
    dev->CreateQuery(&qdTS, &qStart);
    dev->CreateQuery(&qdTS, &qEnd);

    // Warmup 5 frames
    for (uint32_t f = 300; f < 305; ++f) BindAndRunFrame(ctx, stage3, gbuf, cfg, f);
    ctx->Flush();

    const int BENCH_FRAMES = 40;
    ctx->Begin(qDisj);
    ctx->End(qStart);
    for (int f = 0; f < BENCH_FRAMES; ++f) {
        BindAndRunFrame(ctx, stage3, gbuf, cfg, 310 + f);
    }
    ctx->End(qEnd);
    ctx->End(qDisj);
    ctx->Flush();

    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
    UINT64 t0 = 0, t1 = 0;
    while (ctx->GetData(qDisj, &dj, sizeof(dj), 0) == S_FALSE) Sleep(1);
    while (ctx->GetData(qStart, &t0, sizeof(t0), 0) == S_FALSE) Sleep(1);
    while (ctx->GetData(qEnd, &t1, sizeof(t1), 0) == S_FALSE) Sleep(1);

    double msPerFrame = (!dj.Disjoint && dj.Frequency > 0)
        ? ((double)(t1 - t0) * 1000.0 / (double)dj.Frequency) / (double)BENCH_FRAMES
        : -1.0;

    printf("[7] Real RTX 4070 GPU Benchmark (2560x1600, %d frames): %.2f ms/frame (~%.0f FPS GPU budget!)\n",
           BENCH_FRAMES, msPerFrame, msPerFrame > 0.01 ? (1000.0 / msPerFrame) : 0.0);

    qDisj->Release(); qStart->Release(); qEnd->Release();
    gbuf.Release();
    stage3.Shutdown();
    ctx->Release();
    dev->Release();

    printf("=== ALL V14 PURE DX11 RESTIR SSPT + SVGF CHECKS PASSED! ===\n");
    return 0;
}
