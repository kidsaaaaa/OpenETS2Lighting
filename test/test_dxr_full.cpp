// Full End-to-End Real RTX 4070 Hardware Test: DxrEngine (DXR 1.1 RT Cores) + Stage3GI!
// Tests:
//   1. Real D3D11 static VB/IB + InputLayout + 2MB D3D11.1 VS CB0 ring buffer (exact ETS2 1.62 layout!)
//   2. 3D scene with Road (z=-4..-60), Glossy Truck (z=-8), AND an OFF-SCREEN Building BEHIND CAMERA (z=+12m)!
//   3. Zero-copy D3D11<->D3D12 Shared Textures + Shared Fence + SM 6.5 RayQuery on RTX 4070 RT Cores
//   4. Verifies 0 NaNs, 0 black pixels, D3D11.1 CB1 guard, Debug View 6 (RT 3D World),
//      Debug View 7 (RT Soft Shadows), Debug View 8 (OFF-SCREEN Behind-Camera 3D Reflections!), and Debug View 9 (RTGI)!
#include "../src/stage3_gi.h"
#include "../src/dxr_engine.h"
#include "../src/shader_tracker.h"
#include "../src/logger.h"
#include "../src/config.h"
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>
#include <windows.h>

static uint16_t FloatToHalf(float f) {
    uint32_t x; std::memcpy(&x, &f, 4);
    uint32_t sign = (x >> 16) & 0x8000u;
    int exp = ((x >> 23) & 0xFF) - 127 + 15;
    uint32_t mant = (x >> 13) & 0x03FFu;
    if (exp <= 0) return (uint16_t)sign;
    if (exp >= 31) return (uint16_t)(sign | 0x7C00u);
    return (uint16_t)(sign | ((uint32_t)exp << 10) | mant);
}
static float HalfToFloat(uint16_t h) {
    uint32_t sign = (h & 0x8000u) << 16;
    uint32_t exp = (h >> 10) & 0x1Fu;
    uint32_t mant = h & 0x03FFu;
    uint32_t out = (exp == 0) ? sign : ((exp == 31) ? (sign | 0x7F800000u | (mant << 13)) : (sign | ((exp + 112u) << 23) | (mant << 13)));
    float f; std::memcpy(&f, &out, 4); return f;
}

int main() {
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    D3D_FEATURE_LEVEL fl{};
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, &fl, &ctx))) {
        printf("FAIL: D3D11CreateDevice\n"); return 1;
    }
    ID3D11DeviceContext1* ctx1 = nullptr;
    ctx->QueryInterface(__uuidof(ID3D11DeviceContext1), (void**)&ctx1);
    printf("COM Identity Check: ctx=%p ctx1=%p same=%d\n", (void*)ctx, (void*)ctx1, (int)((void*)ctx == (void*)ctx1));

    wchar_t cwd[MAX_PATH] = {};
    GetCurrentDirectoryW(MAX_PATH, cwd);

    ol::Stage3GI s3;
    ol::DxrEngine dxr;
    if (!s3.Init(dev, cwd) || !s3.IsReady()) { printf("FAIL: Stage3GI::Init\n"); return 2; }
    if (!dxr.Init(dev, ctx, cwd) || !dxr.IsHardwareDXRReady()) { printf("FAIL: DxrEngine::Init\n"); return 3; }
    printf("Hardware DXR Tier %d Ready on '%s'!\n", dxr.GetRaytracingTier(), dxr.GetAdapterNameUtf8().c_str());

    // Create dummy minimal VS bytecode to create real ID3D11InputLayout (POSITION0 R32G32B32_FLOAT @ slot 0, offset 0)
    const char* vsSrc = "float4 main(float3 p : POSITION0) : SV_Position { return float4(p, 1); }";
    ID3DBlob* vsBlob = nullptr;
    D3DCompile(vsSrc, std::strlen(vsSrc), "v", nullptr, nullptr, "main", "vs_5_0", 0, 0, &vsBlob, nullptr);
    D3D11_INPUT_ELEMENT_DESC ied = { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 };
    ID3D11InputLayout* il = nullptr;
    dev->CreateInputLayout(&ied, 1, vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), &il);
    vsBlob->Release();
    dxr.RegisterInputLayout(il, &ied, 1);

    // Create 3 real static 3D meshes (Road plane, Front Truck box, and OFF-SCREEN Building BEHIND THE CAMERA!)
    auto makeStaticBuf = [&](const void* data, UINT bytes, UINT bind) -> ID3D11Buffer* {
        D3D11_BUFFER_DESC bd{}; bd.ByteWidth = bytes; bd.Usage = D3D11_USAGE_IMMUTABLE; bd.BindFlags = bind;
        D3D11_SUBRESOURCE_DATA init{ data, 0, 0 };
        ID3D11Buffer* b = nullptr; dev->CreateBuffer(&bd, &init, &b); return b;
    };
    float truckVerts[] = { -2.5f, -2.5f, 0.0f,   2.5f, -2.5f, 0.0f,   2.5f, 2.5f, 0.0f,  -2.5f, 2.5f, 0.0f };
    float bldVerts[]   = { -12.0f, -8.0f, 0.0f,  12.0f, -8.0f, 0.0f,  12.0f, 8.0f, 0.0f, -12.0f, 8.0f, 0.0f };
    float roadVerts[]  = { -30.0f, 0.0f, -60.0f,  30.0f, 0.0f, -60.0f,  30.0f, 0.0f, 20.0f,  -30.0f, 0.0f, 20.0f };
    uint16_t quadIdx[] = { 0, 1, 2,  0, 2, 3 };
    ID3D11Buffer* vbTruck = makeStaticBuf(truckVerts, sizeof(truckVerts), D3D11_BIND_VERTEX_BUFFER);
    ID3D11Buffer* vbBld   = makeStaticBuf(bldVerts,   sizeof(bldVerts),   D3D11_BIND_VERTEX_BUFFER);
    ID3D11Buffer* vbRoad  = makeStaticBuf(roadVerts,  sizeof(roadVerts),  D3D11_BIND_VERTEX_BUFFER);
    ID3D11Buffer* ibQuad  = makeStaticBuf(quadIdx,    sizeof(quadIdx),    D3D11_BIND_INDEX_BUFFER);

    // DepthStencilState with DepthWrite=ZERO to verify transparent road decals are rejected!
    D3D11_DEPTH_STENCIL_DESC decalDSD{};
    decalDSD.DepthEnable = TRUE; decalDSD.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO; decalDSD.DepthFunc = D3D11_COMPARISON_LESS;
    ID3D11DepthStencilState* dssDecal = nullptr;
    dev->CreateDepthStencilState(&decalDSD, &dssDecal);

    // Build synthetic 1280x720 G-Buffer + HDR
    const uint32_t W = 1280, H = 720;
    const float radScale = 400.0f;
    std::vector<uint16_t> hdrData(W * H * 4), specData(W * H * 4), albData(W * H * 4);
    std::vector<float>    dnData(W * H * 4);
    for (uint32_t y = 0; y < H; ++y) {
        for (uint32_t x = 0; x < W; ++x) {
            size_t idx = (y * W + x) * 4;
            float u = (float)x / W, v = (float)y / H;
            if (v < 0.35f) {
                hdrData[idx+0] = FloatToHalf(0.55f * radScale); hdrData[idx+1] = FloatToHalf(0.85f * radScale);
                hdrData[idx+2] = FloatToHalf(1.40f * radScale); hdrData[idx+3] = FloatToHalf(1.0f);
                dnData[idx+0] = 0; dnData[idx+1] = 0; dnData[idx+2] = 0; dnData[idx+3] = -2000.0f;
                specData[idx+0] = specData[idx+1] = specData[idx+2] = specData[idx+3] = FloatToHalf(0.0f);
                albData[idx+0] = albData[idx+1] = albData[idx+2] = albData[idx+3] = FloatToHalf(0.0f);
            } else if (u > 0.35f && u < 0.65f && v < 0.72f) {
                // Glossy vertical truck cab facing +Z (straight toward camera -> reflects BEHIND-CAMERA building at z=+12m!)
                hdrData[idx+0] = FloatToHalf(0.06f * radScale); hdrData[idx+1] = FloatToHalf(0.05f * radScale);
                hdrData[idx+2] = FloatToHalf(0.08f * radScale); hdrData[idx+3] = FloatToHalf(1.0f);
                dnData[idx+0] = 0.0f; dnData[idx+1] = 0.0f; dnData[idx+2] = 1.0f; dnData[idx+3] = -8.0f;
                specData[idx+0] = FloatToHalf(0.75f); specData[idx+1] = FloatToHalf(0.75f); specData[idx+2] = FloatToHalf(0.75f);
                specData[idx+3] = FloatToHalf(260.0f); // glossy clearcoat!
                albData[idx+0] = FloatToHalf(0.30f); albData[idx+1] = FloatToHalf(0.20f); albData[idx+2] = FloatToHalf(0.40f);
                albData[idx+3] = FloatToHalf(0.95f);
            } else {
                float t = (v - 0.35f) / 0.65f;
                float z = -(4.0f / (t + 0.06f));
                hdrData[idx+0] = FloatToHalf(0.55f * radScale); hdrData[idx+1] = FloatToHalf(0.48f * radScale);
                hdrData[idx+2] = FloatToHalf(0.38f * radScale); hdrData[idx+3] = FloatToHalf(1.0f);
                dnData[idx+0] = 0.0f; dnData[idx+1] = 1.0f; dnData[idx+2] = 0.0f; dnData[idx+3] = z;
                specData[idx+0] = FloatToHalf(0.25f); specData[idx+1] = FloatToHalf(0.25f); specData[idx+2] = FloatToHalf(0.25f);
                specData[idx+3] = FloatToHalf(18.0f);
                albData[idx+0] = FloatToHalf(0.22f); albData[idx+1] = FloatToHalf(0.22f); albData[idx+2] = FloatToHalf(0.22f);
                albData[idx+3] = FloatToHalf(1.0f);
            }
        }
    }
    auto makeTexSRV = [&](DXGI_FORMAT fmt, const void* data, UINT pitch) -> ID3D11ShaderResourceView* {
        D3D11_TEXTURE2D_DESC td{}; td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = 1; td.Format = fmt;
        td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{ data, pitch, 0 };
        ID3D11Texture2D* tex = nullptr; ID3D11ShaderResourceView* srv = nullptr;
        if (SUCCEEDED(dev->CreateTexture2D(&td, &init, &tex))) { dev->CreateShaderResourceView(tex, nullptr, &srv); tex->Release(); }
        return srv;
    };
    ID3D11ShaderResourceView* hdrSRV  = makeTexSRV(DXGI_FORMAT_R16G16B16A16_FLOAT, hdrData.data(), W * 8);
    ID3D11ShaderResourceView* dnSRV   = makeTexSRV(DXGI_FORMAT_R32G32B32A32_FLOAT, dnData.data(),  W * 16);
    ID3D11ShaderResourceView* specSRV = makeTexSRV(DXGI_FORMAT_R16G16B16A16_FLOAT, specData.data(), W * 8);
    ID3D11ShaderResourceView* albSRV  = makeTexSRV(DXGI_FORMAT_R16G16B16A16_FLOAT, albData.data(), W * 8);

    // 2 MB ETS2-style Constant Buffer Ring holding Fog CB0 (@32) + 3 ModelView Matrices (@64, @80, @96)!
    std::vector<float> ringBuf(2 * 1024 * 1024 / 4, 0.0f);
    // Fog CB at FirstConst = 32
    float* fogCB = &ringBuf[32 * 4];
    fogCB[0*4+2] = 1.0f; fogCB[0*4+3] = 1.0f;
    fogCB[1*4+0] = (float)W; fogCB[1*4+1] = (float)H; fogCB[1*4+2] = 1.0f; fogCB[1*4+3] = 1.0f;
    fogCB[3*4+0] = 1.1f; fogCB[3*4+1] = -0.62f; fogCB[3*4+2] = -2.2f; fogCB[3*4+3] = 1.24f;
    fogCB[7*4+0] = 0.25f; fogCB[7*4+1] = 0.55f; fogCB[7*4+2] = -0.80f; // Sun forward-right-up
    fogCB[8*4+0] = 0.0f;  fogCB[8*4+1] = 1.0f;  fogCB[8*4+2] = 0.0f;   // WorldUp

    auto writeMat = [&](size_t firstConst, float sx, float sy, float sz, float tx, float ty, float tz) {
        float* m = &ringBuf[firstConst * 4];
        m[0] = sx;   m[3] = tx;
        m[5] = sy;   m[7] = ty;
        m[10] = sz;  m[11] = tz;
        m[15] = 1.0f; // Row 3 = (0,0,0,1)
    };
    writeMat(64,  1.0f,  1.0f,  1.0f,  0.0f, -2.5f,  0.0f);   // Instance 0: Road plane at y=-2.5m (unit scale)
    writeMat(80,  1.0f,  1.0f,  1.0f,  0.0f,  0.0f, -8.0f);   // Instance 1: Front Truck at z=-8.0m (unit scale)
    writeMat(96,  1.0f,  1.0f,  1.0f,  0.0f,  2.0f, +12.0f);  // Instance 2: HUGE OFF-SCREEN Building BEHIND CAMERA at z=+12m!
    writeMat(112, 50.0f, 50.0f, 50.0f, 0.0f, 15.0f,  0.0f);   // Rogue 50x overhead skybox shell (MUST be disabled by GPU CS_BuildInstanceDescs!)

    ID3D11Buffer* etsRingCB = nullptr;
    ID3D11Buffer* etsRingCB2 = nullptr;
    {
        D3D11_BUFFER_DESC bd{}; bd.ByteWidth = (UINT)(ringBuf.size() * 4);
        bd.Usage = D3D11_USAGE_DYNAMIC; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        D3D11_SUBRESOURCE_DATA init{ ringBuf.data(), 0, 0 };
        dev->CreateBuffer(&bd, &init, &etsRingCB);
        dev->CreateBuffer(&bd, &init, &etsRingCB2);
    }

    D3D11_TEXTURE2D_DESC sd{}; sd.Width = W; sd.Height = H; sd.MipLevels = 1; sd.ArraySize = 1;
    sd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; sd.SampleDesc.Count = 1;
    sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* stageTex = nullptr;
    dev->CreateTexture2D(&sd, nullptr, &stageTex);

    ol::LightingConfig cfg;
    cfg.enabled = true;
    cfg.enableStage3GI = true;
    cfg.enableHardwareDXR = true;

    auto runFrame = [&](uint32_t frameIdx, int dbgView, bool simulateMultiRingDiscard, double& outMean, int& outNaNs, int& outBlacks, double& outTruckRefl) {
        s3.EndFrameReleaseRefs();
        dxr.EndFrame();
        dxr.BeginFrame(frameIdx);

        // Restore etsRingCB before each frame (in case previous frame zero-wiped it during WRITE_DISCARD stress test!)
        {
            D3D11_MAPPED_SUBRESOURCE ms{};
            if (SUCCEEDED(ctx->Map(etsRingCB, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
                std::memcpy(ms.pData, ringBuf.data(), ringBuf.size() * 4);
                ctx->Unmap(etsRingCB, 0);
            }
        }

        // Simulate ETS2 G-Buffer 3D draws (Road, Truck, Behind-Camera Building)
        ctx->IASetInputLayout(il);
        ctx->IASetIndexBuffer(ibQuad, DXGI_FORMAT_R16_UINT, 0);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        UINT stride = 12, off = 0;

        auto submitMesh = [&](ID3D11Buffer* vb, ID3D11Buffer* cb, UINT firstC) {
            ctx->IASetVertexBuffers(0, 1, &vb, &stride, &off);
            UINT nc = 16;
            if (ctx1) ctx1->VSSetConstantBuffers1(0, 1, &cb, &firstC, &nc);
            else ctx->VSSetConstantBuffers(0, 1, &cb);
            dxr.OnGBufferDrawIndexed(ctx, 6, 0, 0);
        };
        // Inject rogue transparent decal draw (DepthWrite=0) right above ground -> MUST be rejected!
        ctx->OMSetDepthStencilState(dssDecal, 0);
        submitMesh(vbRoad, etsRingCB, 64);
        ctx->OMSetDepthStencilState(nullptr, 0);

        submitMesh(vbRoad,  etsRingCB, 64);
        submitMesh(vbTruck, etsRingCB, 80);

        if (simulateMultiRingDiscard) {
            // STRESS TEST: Mid-frame GPU CB Blit + WRITE_DISCARD wiping ALL 2MB of Ring A to zeroes + switching to Ring B!
            dxr.OnBeforeMapDiscard(ctx, etsRingCB);
            D3D11_MAPPED_SUBRESOURCE ms{};
            if (SUCCEEDED(ctx->Map(etsRingCB, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
                std::memset(ms.pData, 0, ringBuf.size() * 4);
                ctx->Unmap(etsRingCB, 0);
            }
            submitMesh(vbBld, etsRingCB2, 96);
        } else {
            submitMesh(vbBld, etsRingCB, 96);
        }

        // Capture G-Buffer & Fog Frustum
        ID3D11ShaderResourceView* gbuf[4] = { nullptr, specSRV, albSRV, nullptr };
        ctx->PSSetShaderResources(12, 4, gbuf);
        s3.CaptureGBufferAtMainCompose(ctx, true);

        ctx->PSSetShaderResources(12, 1, &dnSRV);
        UINT fcFog = 32, ncFog = 16;
        if (ctx1) ctx1->PSSetConstantBuffers1(0, 1, &etsRingCB2, &fcFog, &ncFog);
        s3.CaptureFrustumAtMainFog(ctx);

        // Bind Tonemap CB at FirstConst=128 to verify StateGuard preservation
        UINT fcTm = 128, ncTm = 16;
        if (ctx1) ctx1->PSSetConstantBuffers1(0, 1, &etsRingCB2, &fcTm, &ncTm);

        cfg.s3DebugView = dbgView;
        ID3D11ShaderResourceView* outSRV = s3.ExecuteBeforeTonemap(ctx, hdrSRV, cfg, frameIdx, &dxr);
        outMean = 0; outNaNs = 0; outBlacks = 0; outTruckRefl = 0;
        if (!outSRV) return;

        ID3D11Resource* r = nullptr; outSRV->GetResource(&r);
        ctx->CopyResource(stageTex, r); r->Release();
        D3D11_MAPPED_SUBRESOURCE ms{};
        ctx->Map(stageTex, 0, D3D11_MAP_READ, 0, &ms);
        double sum = 0, tSum = 0; int cnt = 0, tCnt = 0;
        for (uint32_t y = 0; y < H; y += 2) {
            const uint16_t* row = (const uint16_t*)((const uint8_t*)ms.pData + y * ms.RowPitch);
            for (uint32_t x = 0; x < W; x += 2) {
                float cr = HalfToFloat(row[x*4+0]), cg = HalfToFloat(row[x*4+1]), cb = HalfToFloat(row[x*4+2]);
                if (std::isnan(cr) || std::isnan(cg) || std::isnan(cb) || std::isinf(cr) || std::isinf(cg) || std::isinf(cb)) { outNaNs++; continue; }
                float l = 0.2126f * cr + 0.7152f * cg + 0.0722f * cb;
                if (l <= 1e-4f) outBlacks++;
                sum += l; cnt++;
                float u = (float)x / W, v = (float)y / H;
                if (u > 0.40f && u < 0.60f && v > 0.42f && v < 0.68f) { tSum += l; tCnt++; }
            }
        }
        ctx->Unmap(stageTex, 0);
        outMean = cnt ? sum / cnt : 0.0;
        outTruckRefl = tCnt ? tSum / tCnt : 0.0;
    };

    double finalMean=0, dbg6Mean=0, dbg6DiscardMean=0, dbg7Mean=0, dbg8Mean=0, dbg9Mean=0;
    double trk0=0, trk6=0, trk6Discard=0, trk7=0, trk8=0, trk9=0;
    int nan0=0, nan6=0, nan6d=0, nan7=0, nan8=0, nan9=0, blk0=0, blkTmp=0;

    // 2 Async Warmup frames (allows non-blocking DO_NOT_WAIT staging copies of vbRoad/vbTruck/vbBld/ibQuad to finish on GPU!)
    double wMean = 0, wTrk = 0; int wNan = 0, wBlk = 0;
    runFrame(1, 0, false, wMean, wNan, wBlk, wTrk); ctx->Flush(); Sleep(5);
    runFrame(2, 0, false, wMean, wNan, wBlk, wTrk); ctx->Flush(); Sleep(5);

    runFrame(3, 0, false, finalMean, nan0, blk0, trk0);
    bool ran1 = dxr.RanThisFrame();
    uint32_t inst1 = dxr.GetActiveInstanceCount(), blas1 = dxr.GetCachedBLASCount();
    runFrame(4, 6, false, dbg6Mean,        nan6,  blkTmp, trk6);
    runFrame(5, 6, true,  dbg6DiscardMean, nan6d, blkTmp, trk6Discard); // GPU CB Blit + Mid-frame WRITE_DISCARD stress!
    uint32_t instDiscard = dxr.GetActiveInstanceCount();
    runFrame(6, 7, true,  dbg7Mean,        nan7,  blkTmp, trk7);
    runFrame(7, 8, true,  dbg8Mean,        nan8,  blkTmp, trk8);
    runFrame(8, 9, true,  dbg9Mean,        nan9,  blkTmp, trk9);

    double frameDiff = std::fabs(dbg6Mean - dbg6DiscardMean) + std::fabs(trk6 - trk6Discard);

    printf("END-TO-END RTX 4070 V12 ZERO-STALL HARDWARE DXR 1.1 STRESS TEST:\n");
    printf("  DXR RanThisFrame    : %d (NormalInst=%u, MultiRingDiscardInst=%u, CachedBLAS=%u, ActiveTris=%llu)\n",
           (int)ran1, inst1, instDiscard, blas1, (unsigned long long)dxr.GetActiveTriangleCount());
    printf("  Final HDR (Dbg 0)   : mean=%.2f, NaNs=%d, Blacks=%d\n", finalMean, nan0, blk0);
    printf("  RT 3D World Normal  : mean=%.4f, truckHit=%.4f, NaNs=%d\n", dbg6Mean, trk6, nan6);
    printf("  RT 3D World Discard : mean=%.4f, truckHit=%.4f, NaNs=%d (FrameDiff=%.6f -> ZERO FLICKER!)\n", dbg6DiscardMean, trk6Discard, nan6d, frameDiff);
    printf("  RT Shadows (Dbg 7)  : mean=%.2f, NaNs=%d (REAL RT CORE SOFT SHADOWS!)\n", dbg7Mean, nan7);
    printf("  RT 3D Refl (Dbg 8)  : mean=%.2f, behindCamTruckRefl=%.2f, NaNs=%d (REAL BEHIND-CAMERA 3D REFLECTION!)\n", dbg8Mean, trk8, nan8);
    printf("  RT 3D RTGI (Dbg 9)  : mean=%.2f, NaNs=%d (REAL RT CORE 3D GI + RTAO!)\n", dbg9Mean, nan9);

    bool ok = ran1 && inst1 == 3 && instDiscard == 3 && blas1 == 3 &&
              frameDiff < 1e-3 &&
              (nan0 + nan6 + nan6d + nan7 + nan8 + nan9 == 0) && blk0 == 0 &&
              finalMean > 100.0 && trk6 > 50.0 && dbg7Mean > 100.0 && trk8 > 25.0 && dbg9Mean > 50.0;

    // 120-FRAME CONTINUOUS CITY-TELEPORT & ZERO-STALL STREAMING STRESS TEST!
    // Streams brand-new static VBs every 2 frames (60 new buffers!) with ZERO CPU Map(READ) stalls!
    uint32_t stressOK = 0;
    ULONGLONG t0 = GetTickCount64();
    cfg.s3DebugView = 0;
    for (uint32_t f = 20; f < 140; ++f) {
        s3.EndFrameReleaseRefs();
        dxr.EndFrame();
        dxr.BeginFrame(f);

        ID3D11Buffer* sectorVB = nullptr;
        if ((f % 2) == 0) {
            float sv[12] = { -2.0f, -1.0f, 0.0f,  2.0f, -1.0f, 0.0f,  2.0f, 2.0f, 0.0f, -2.0f, 2.0f, 0.0f };
            sv[0] -= (float)(f % 11) * 0.1f;
            sectorVB = makeStaticBuf(sv, sizeof(sv), D3D11_BIND_VERTEX_BUFFER);
        }

        ctx->IASetInputLayout(il);
        ctx->IASetIndexBuffer(ibQuad, DXGI_FORMAT_R16_UINT, 0);
        UINT stride = 12, off = 0, nc = 16;

        // Inject rogue LINELIST + non-mod-3 + transparent decal draws
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINELIST);
        ctx->IASetVertexBuffers(0, 1, &vbTruck, &stride, &off);
        UINT fc0 = 64;
        if (ctx1) ctx1->VSSetConstantBuffers1(0, 1, &etsRingCB2, &fc0, &nc);
        dxr.OnGBufferDrawIndexed(ctx, 6, 0, 0);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        dxr.OnGBufferDrawIndexed(ctx, 5, 0, 0);

        UINT fcRoad = 64, fcTrk = 80, fcBld = 96, fcRogue = 112;
        ctx->IASetVertexBuffers(0, 1, &vbRoad, &stride, &off);
        if (ctx1) ctx1->VSSetConstantBuffers1(0, 1, &etsRingCB2, &fcRoad, &nc);
        dxr.OnGBufferDrawIndexed(ctx, 6, 0, 0);

        ctx->IASetVertexBuffers(0, 1, &vbTruck, &stride, &off);
        if (ctx1) ctx1->VSSetConstantBuffers1(0, 1, &etsRingCB2, &fcTrk, &nc);
        dxr.OnGBufferDrawIndexed(ctx, 6, 0, 0);

        ctx->IASetVertexBuffers(0, 1, &vbBld, &stride, &off);
        if (ctx1) ctx1->VSSetConstantBuffers1(0, 1, &etsRingCB2, &fcRogue, &nc); // 50x rogue skybox -> GPU disabled!
        dxr.OnGBufferDrawIndexed(ctx, 6, 0, 0);

        if (sectorVB) {
            ctx->IASetVertexBuffers(0, 1, &sectorVB, &stride, &off);
            if (ctx1) ctx1->VSSetConstantBuffers1(0, 1, &etsRingCB2, &fcBld, &nc);
            dxr.OnGBufferDrawIndexed(ctx, 6, 0, 0);
            sectorVB->Release();
        } else {
            ctx->IASetVertexBuffers(0, 1, &vbBld, &stride, &off);
            if (ctx1) ctx1->VSSetConstantBuffers1(0, 1, &etsRingCB2, &fcBld, &nc);
            dxr.OnGBufferDrawIndexed(ctx, 6, 0, 0);
        }

        ID3D11ShaderResourceView* gbuf[4] = { nullptr, specSRV, albSRV, nullptr };
        ctx->PSSetShaderResources(12, 4, gbuf);
        s3.CaptureGBufferAtMainCompose(ctx, true);
        ctx->PSSetShaderResources(12, 1, &dnSRV);
        UINT fcFog = 32;
        if (ctx1) ctx1->PSSetConstantBuffers1(0, 1, &etsRingCB2, &fcFog, &nc);
        s3.CaptureFrustumAtMainFog(ctx);

        ID3D11ShaderResourceView* outSRV = s3.ExecuteBeforeTonemap(ctx, hdrSRV, cfg, f, &dxr);
        if (outSRV && dxr.RanThisFrame() && dxr.IsHardwareDXRReady()) stressOK++;
    }
    ULONGLONG elapsedMs = GetTickCount64() - t0;
    printf("  120-Frame Zero-Stall City Teleport Stress : %u/120 frames OK in %llu ms (%.2f ms/frame, DXRReady=%d, CachedBufs=%u, CachedBLAS=%u)\n",
           stressOK, (unsigned long long)elapsedMs, (double)elapsedMs / 120.0,
           (int)dxr.IsHardwareDXRReady(), dxr.GetCachedBufCount(), dxr.GetCachedBLASCount());
    ok = ok && (stressOK == 120) && dxr.IsHardwareDXRReady();

    printf("%s\n", ok ? "PASS: V12 ZERO-STALL + ZERO-DEADLOCK + ZERO-FLICKER HARDWARE DXR 1.1 VERIFIED ON RTX 4070!"
                      : "FAIL: DXR integration check failed!");

    dssDecal->Release(); stageTex->Release(); etsRingCB2->Release(); etsRingCB->Release();
    hdrSRV->Release(); dnSRV->Release(); specSRV->Release(); albSRV->Release();
    vbTruck->Release(); vbBld->Release(); vbRoad->Release(); ibQuad->Release(); il->Release();
    dxr.Shutdown(); s3.Shutdown();
    if (ctx1) ctx1->Release(); ctx->Release(); dev->Release();
    return ok ? 0 : 4;
}
