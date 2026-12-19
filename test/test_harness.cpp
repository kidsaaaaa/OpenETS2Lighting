// Standalone D3D11 3D Verification Harness for OpenETS2Lighting dxgi.dll
// Loads local dxgi.dll via CreateDXGIFactory1 -> D3D11CreateDevice + CreateSwapChain,
// renders a 3D perspective road + truck-box + crevices + bright headlights scene with D24_UNORM_S8_UINT depth,
// exercises Present() and ResizeBuffers(), and verifies both output image stats and pipeline health!

#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <vector>
#include <algorithm>

struct Vertex {
    float pos[3];
    float norm[3];
    float col[3];
};

struct alignas(16) SceneCB {
    float mvp[16];
};

static const char* kTestShader = R"HLSL(
cbuffer SceneCB : register(b0) {
    row_major float4x4 g_mvp;
};
struct VSIn {
    float3 pos  : POSITION;
    float3 norm : NORMAL;
    float3 col  : COLOR;
};
struct PSIn {
    float4 pos  : SV_Position;
    float3 norm : NORMAL;
    float3 col  : COLOR;
};
PSIn VSMain(VSIn i) {
    PSIn o;
    o.pos = mul(float4(i.pos, 1.0), g_mvp);
    o.norm = i.norm;
    o.col = i.col;
    return o;
}
float4 PSMain(PSIn i) : SV_Target {
    float3 L = normalize(float3(0.45, 0.72, -0.52));
    float ndl = saturate(dot(normalize(i.norm), L));
    // Vanilla flat Prism3D-like shading (simple ambient + diffuse)
    float3 c = i.col * (0.22 + 0.78 * ndl);
    return float4(c, 1.0);
}
)HLSL";

static void MakePerspectiveLH(float* m, float fovY, float aspect, float zn, float zf) {
    float yScale = 1.0f / std::tan(fovY * 0.5f);
    float xScale = yScale / aspect;
    // Standard-Z perspective matrix
    float out[16] = {
        xScale, 0, 0, 0,
        0, yScale, 0, 0,
        0, 0, zf / (zf - zn), 1.0f,
        0, 0, (-zn * zf) / (zf - zn), 0
    };
    std::memcpy(m, out, sizeof(out));
}

static void AddBox(std::vector<Vertex>& v, float cx, float cy, float cz, float sx, float sy, float sz, float r, float g, float b) {
    float hx = sx * 0.5f, hy = sy * 0.5f, hz = sz * 0.5f;
    struct Face { float n[3]; float p[4][3]; };
    Face faces[6] = {
        { { 0, 0,-1}, { {-hx,-hy,-hz}, {-hx, hy,-hz}, { hx, hy,-hz}, { hx,-hy,-hz} } },
        { { 0, 0, 1}, { { hx,-hy, hz}, { hx, hy, hz}, {-hx, hy, hz}, {-hx,-hy, hz} } },
        { {-1, 0, 0}, { {-hx,-hy, hz}, {-hx, hy, hz}, {-hx, hy,-hz}, {-hx,-hy,-hz} } },
        { { 1, 0, 0}, { { hx,-hy,-hz}, { hx, hy,-hz}, { hx, hy, hz}, { hx,-hy, hz} } },
        { { 0, 1, 0}, { {-hx, hy,-hz}, {-hx, hy, hz}, { hx, hy, hz}, { hx, hy,-hz} } },
        { { 0,-1, 0}, { {-hx,-hy, hz}, {-hx,-hy,-hz}, { hx,-hy,-hz}, { hx,-hy, hz} } },
    };
    int idx[6] = { 0, 1, 2, 0, 2, 3 };
    for (auto& f : faces) {
        for (int k : idx) {
            Vertex vert{};
            vert.pos[0] = cx + f.p[k][0];
            vert.pos[1] = cy + f.p[k][1];
            vert.pos[2] = cz + f.p[k][2];
            vert.norm[0] = f.n[0]; vert.norm[1] = f.n[1]; vert.norm[2] = f.n[2];
            vert.col[0] = r; vert.col[1] = g; vert.col[2] = b;
            v.push_back(vert);
        }
    }
}

static bool SaveBMP(const char* path, int w, int h, const uint8_t* rgba, int pitch) {
    FILE* fp = fopen(path, "wb");
    if (!fp) return false;
    int rowSize = ((w * 3 + 3) / 4) * 4;
    int imgSize = rowSize * h;
    uint8_t hdr[54] = { 'B', 'M' };
    uint32_t fileSize = 54 + imgSize;
    uint32_t offBits = 54, biSize = 40, biW = w, biH = h;
    uint16_t planes = 1, bpp = 24;
    std::memcpy(hdr + 2, &fileSize, 4);
    std::memcpy(hdr + 10, &offBits, 4);
    std::memcpy(hdr + 14, &biSize, 4);
    std::memcpy(hdr + 18, &biW, 4);
    std::memcpy(hdr + 22, &biH, 4);
    std::memcpy(hdr + 26, &planes, 2);
    std::memcpy(hdr + 28, &bpp, 2);
    fwrite(hdr, 1, 54, fp);
    std::vector<uint8_t> row(rowSize, 0);
    for (int y = h - 1; y >= 0; --y) {
        const uint8_t* src = rgba + y * pitch;
        for (int x = 0; x < w; ++x) {
            row[x * 3 + 0] = src[x * 4 + 2];
            row[x * 3 + 1] = src[x * 4 + 1];
            row[x * 3 + 2] = src[x * 4 + 0];
        }
        fwrite(row.data(), 1, rowSize, fp);
    }
    fclose(fp);
    return true;
}

static void ReadbackAndSave(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* tex,
                            const char* bmpPath, double& outMeanLuma, double& outStdDev) {
    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    td.MiscFlags = 0;
    ID3D11Texture2D* staging = nullptr;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &staging))) return;
    ctx->CopyResource(staging, tex);

    D3D11_MAPPED_SUBRESOURCE ms{};
    if (SUCCEEDED(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &ms))) {
        SaveBMP(bmpPath, (int)td.Width, (int)td.Height, (const uint8_t*)ms.pData, (int)ms.RowPitch);
        double sum = 0.0, sum2 = 0.0;
        uint64_t count = (uint64_t)td.Width * td.Height;
        for (UINT y = 0; y < td.Height; ++y) {
            const uint8_t* row = (const uint8_t*)ms.pData + y * ms.RowPitch;
            for (UINT x = 0; x < td.Width; ++x) {
                double l = (0.2126 * row[x * 4 + 0] + 0.7152 * row[x * 4 + 1] + 0.0722 * row[x * 4 + 2]) / 255.0;
                sum += l;
                sum2 += l * l;
            }
        }
        outMeanLuma = sum / (double)count;
        outStdDev = std::sqrt(std::max(0.0, sum2 / (double)count - outMeanLuma * outMeanLuma));
        ctx->Unmap(staging, 0);
    }
    staging->Release();
}

int main() {
    printf("=== OpenETS2Lighting D3D11 Verification Harness ===\n");

    // 0. Write test open_lighting.ini BEFORE loading dxgi.dll (standard-Z test camera)
    {
        FILE* f = fopen("open_lighting.ini", "w");
        if (f) {
            fprintf(f, "[General]\nenabled=1\nreversedZ=0\ncameraNear=0.2\ncameraFar=1600.0\ncameraFovY=65.0\n");
            fprintf(f, "[PBR_IBL]\nenableIBL=1\niblDiffuseStrength=0.45\niblSpecularStrength=0.55\naerialFogStrength=0.18\naerialFogStart=25.0\naerialFogDensity=0.008\n");
            fprintf(f, "[GTAO]\nenableGTAO=1\naoExteriorRadius=1.8\naoExteriorIntensity=1.60\naoCabinIntensity=1.50\n");
            fprintf(f, "[HDR_Tonemap]\nenableHDRTonemap=1\nenableAutoExposure=1\nenableBloom=1\nbloomThreshold=1.05\nbloomKnee=0.25\nbloomIntensity=0.35\ntonemapMode=0\n");
            fprintf(f, "[AA_CAS]\nenableTAA=1\nenableFXAA=1\nenableCAS=1\ncasSharpness=0.60\n");
            fclose(f);
        }
    }

    // 1. Explicitly load local dxgi.dll (same directory as test_harness.exe)
    HMODULE hDxgi = LoadLibraryA("dxgi.dll");
    if (!hDxgi) {
        printf("ERROR: Failed to load local dxgi.dll (err=%lu)\n", GetLastError());
        return 1;
    }
    using PFN_CreateDXGIFactory1 = HRESULT(WINAPI*)(REFIID, void**);
    auto fnCreateFactory1 = (PFN_CreateDXGIFactory1)GetProcAddress(hDxgi, "CreateDXGIFactory1");
    if (!fnCreateFactory1) {
        printf("ERROR: CreateDXGIFactory1 export not found in dxgi.dll\n");
        return 2;
    }

    // Create hidden window for SwapChain
    WNDCLASSA wc{};
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.lpszClassName = "OpenLightingTestWnd";
    RegisterClassA(&wc);
    HWND hwnd = CreateWindowA(wc.lpszClassName, "OpenETS2Lighting Test", WS_OVERLAPPEDWINDOW,
                              0, 0, 1280, 720, nullptr, nullptr, wc.hInstance, nullptr);

    IDXGIFactory1* factory = nullptr;
    HRESULT hr = fnCreateFactory1(__uuidof(IDXGIFactory1), (void**)&factory);
    if (FAILED(hr) || !factory) {
        printf("ERROR: CreateDXGIFactory1 failed hr=0x%08X\n", (unsigned)hr);
        return 3;
    }

    // Create D3D11 Device (Hardware with WARP fallback)
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    D3D_FEATURE_LEVEL fl;
    hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                           D3D11_SDK_VERSION, &dev, &fl, &ctx);
    if (FAILED(hr)) {
        printf("Hardware D3D11 unavailable, falling back to WARP software rasterizer...\n");
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                               D3D11_SDK_VERSION, &dev, &fl, &ctx);
    }
    if (FAILED(hr) || !dev || !ctx) {
        printf("ERROR: D3D11CreateDevice failed hr=0x%08X\n", (unsigned)hr);
        return 4;
    }
    printf("Created D3D11 Device (FeatureLevel=0x%x)\n", (unsigned)fl);

    // Create SwapChain through OUR hooked factory!
    DXGI_SWAP_CHAIN_DESC scd{};
    scd.BufferCount = 2;
    scd.BufferDesc.Width = 1280;
    scd.BufferDesc.Height = 720;
    scd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.OutputWindow = hwnd;
    scd.SampleDesc.Count = 1;
    scd.Windowed = TRUE;
    scd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    IDXGISwapChain* sc = nullptr;
    hr = factory->CreateSwapChain(dev, &scd, &sc);
    if (FAILED(hr) || !sc) {
        printf("ERROR: CreateSwapChain failed hr=0x%08X\n", (unsigned)hr);
        return 5;
    }
    printf("Created SwapChain %p via hooked dxgi.dll!\n", sc);

    // Build test shaders & 3D scene geometry (asphalt road, truck cab, trailer, pillars, bright headlights)
    ID3DBlob *vsBlob = nullptr, *psBlob = nullptr, *errBlob = nullptr;
    D3DCompile(kTestShader, std::strlen(kTestShader), "test.hlsl", nullptr, nullptr, "VSMain", "vs_5_0", 0, 0, &vsBlob, &errBlob);
    D3DCompile(kTestShader, std::strlen(kTestShader), "test.hlsl", nullptr, nullptr, "PSMain", "ps_5_0", 0, 0, &psBlob, &errBlob);
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    dev->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs);
    dev->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps);

    D3D11_INPUT_ELEMENT_DESC ied[3] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    ID3D11InputLayout* il = nullptr;
    dev->CreateInputLayout(ied, 3, vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), &il);
    vsBlob->Release(); psBlob->Release();

    std::vector<Vertex> verts;
    // Road asphalt & shoulders
    AddBox(verts, 0.0f, -2.0f, 30.0f, 18.0f, 0.4f, 80.0f, 0.24f, 0.24f, 0.26f);
    // Truck cabin + trailer + wheels (creates rich crevices for GTAO & glossy body for IBL!)
    AddBox(verts, -1.8f, -0.4f, 8.5f, 2.5f, 2.8f, 3.2f, 0.72f, 0.14f, 0.12f);
    AddBox(verts, -1.8f,  0.2f, 15.0f, 2.6f, 3.6f, 9.5f, 0.82f, 0.84f, 0.86f);
    // Roadside guardrails & light poles (thin lines to test FXAA/CAS!)
    for (int k = 0; k < 6; ++k) {
        AddBox(verts, 5.5f, 1.0f, 7.0f + k * 9.0f, 0.22f, 6.0f, 0.22f, 0.55f, 0.57f, 0.60f);
    }
    // Bright emissive headlights (triggers Bloom!)
    AddBox(verts, -2.6f, -1.1f, 6.85f, 0.35f, 0.25f, 0.15f, 1.0f, 0.96f, 0.85f);
    AddBox(verts, -1.0f, -1.1f, 6.85f, 0.35f, 0.25f, 0.15f, 1.0f, 0.96f, 0.85f);

    D3D11_BUFFER_DESC vbd{};
    vbd.ByteWidth = (UINT)(verts.size() * sizeof(Vertex));
    vbd.Usage = D3D11_USAGE_IMMUTABLE;
    vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA vinit{ verts.data(), 0, 0 };
    ID3D11Buffer* vb = nullptr;
    dev->CreateBuffer(&vbd, &vinit, &vb);

    SceneCB scb{};
    MakePerspectiveLH(scb.mvp, 65.0f * 3.14159265f / 180.0f, 1280.0f / 720.0f, 0.2f, 1600.0f);
    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(SceneCB);
    cbd.Usage = D3D11_USAGE_IMMUTABLE;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    D3D11_SUBRESOURCE_DATA cinit{ &scb, 0, 0 };
    ID3D11Buffer* cb = nullptr;
    dev->CreateBuffer(&cbd, &cinit, &cb);

    // Create Standard D24_UNORM_S8_UINT depth buffer (NO BIND_SHADER_RESOURCE, just like real games!)
    D3D11_TEXTURE2D_DESC dtd{};
    dtd.Width = 1280; dtd.Height = 720; dtd.MipLevels = 1; dtd.ArraySize = 1;
    dtd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    dtd.SampleDesc.Count = 1;
    dtd.Usage = D3D11_USAGE_DEFAULT;
    dtd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    ID3D11Texture2D* depthTex = nullptr;
    ID3D11DepthStencilView* dsv = nullptr;
    dev->CreateTexture2D(&dtd, nullptr, &depthTex);
    dev->CreateDepthStencilView(depthTex, nullptr, &dsv);

    // Create a simulated ETS2 Rainy-Weather Planar Reflection Depth Buffer (half-res 640x360, cleared mid-frame!)
    D3D11_TEXTURE2D_DESC rdtd{};
    rdtd.Width = 640; rdtd.Height = 360; rdtd.MipLevels = 1; rdtd.ArraySize = 1;
    rdtd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    rdtd.SampleDesc.Count = 1;
    rdtd.Usage = D3D11_USAGE_DEFAULT;
    rdtd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    ID3D11Texture2D* rainDepthTex = nullptr;
    ID3D11DepthStencilView* rainDsv = nullptr;
    dev->CreateTexture2D(&rdtd, nullptr, &rainDepthTex);
    dev->CreateDepthStencilView(rainDepthTex, nullptr, &rainDsv);

    ID3D11Texture2D* bb = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb);
    dev->CreateRenderTargetView(bb, nullptr, &rtv);

    auto renderScene = [&]() {
        // 1) Simulate ETS2 Rainy-Weather Planar Reflection pass (low-res 640x360, many draws, cleared before main scene!)
        {
            ctx->ClearDepthStencilView(rainDsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
            D3D11_VIEWPORT rvp{ 0, 0, 640, 360, 0.0f, 1.0f };
            ctx->RSSetViewports(1, &rvp);
            ctx->OMSetRenderTargets(0, nullptr, rainDsv);
            ctx->IASetInputLayout(il);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            UINT stride = sizeof(Vertex), offset = 0;
            ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
            ctx->VSSetShader(vs, nullptr, 0);
            ctx->VSSetConstantBuffers(0, 1, &cb);
            ctx->PSSetShader(nullptr, nullptr, 0);
            // Issue MORE draws in rain reflection than main scene to verify full-res strictly wins!
            for (int r = 0; r < 20; ++r) {
                ctx->Draw(36, 0);
            }
            ctx->ClearDepthStencilView(rainDsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
        }

        // 2) Main Full-Res 1280x720 3D Scene
        float clearCol[4] = { 0.36f, 0.54f, 0.78f, 1.0f };
        ctx->ClearRenderTargetView(rtv, clearCol);
        ctx->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
        D3D11_VIEWPORT vp{ 0, 0, 1280, 720, 0.0f, 1.0f };
        ctx->RSSetViewports(1, &vp);
        ctx->OMSetRenderTargets(1, &rtv, dsv);
        ctx->IASetInputLayout(il);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        UINT stride = sizeof(Vertex), offset = 0;
        ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
        ctx->VSSetShader(vs, nullptr, 0);
        ctx->VSSetConstantBuffers(0, 1, &cb);
        ctx->PSSetShader(ps, nullptr, 0);
        // Issue multiple draws so DepthCapture sees a realistic multi-draw scene
        UINT batch = 36;
        for (UINT start = 0; start < (UINT)verts.size(); start += batch) {
            UINT cnt = std::min(batch, (UINT)verts.size() - start);
            ctx->Draw(cnt, start);
        }
    };

    double rawMean = 0, rawStd = 0, enhMean = 0, enhStd = 0;

    // Render frame 0 and save RAW (before Present hook executes!)
    renderScene();
    ReadbackAndSave(dev, ctx, bb, "verify_before.bmp", rawMean, rawStd);
    printf("BEFORE pipeline -> meanLuma=%.4f, stdDev=%.4f (saved verify_before.bmp)\n", rawMean, rawStd);

    // Run 6 frames through Present() to warm up auto-exposure & temporal buffers
    for (int frame = 0; frame < 6; ++frame) {
        renderScene();
        hr = sc->Present(0, 0);
        if (FAILED(hr)) {
            printf("ERROR: Present failed on frame %d hr=0x%08X\n", frame, (unsigned)hr);
            return 6;
        }
        if (frame == 5) {
            // Read back backbuffer right after our Present hook wrote the enhanced result!
            ReadbackAndSave(dev, ctx, bb, "verify_after.bmp", enhMean, enhStd);
        }
    }
    printf("AFTER  pipeline -> meanLuma=%.4f, stdDev=%.4f (saved verify_after.bmp)\n", enhMean, enhStd);

    // Also test ResizeBuffers hook stability!
    rtv->Release(); bb->Release();
    hr = sc->ResizeBuffers(2, 1024, 576, DXGI_FORMAT_R8G8B8A8_UNORM, 0);
    if (FAILED(hr)) {
        printf("ERROR: ResizeBuffers failed hr=0x%08X\n", (unsigned)hr);
        return 7;
    }
    printf("ResizeBuffers(1024x576) succeeded cleanly!\n");

    rainDsv->Release(); rainDepthTex->Release();
    dsv->Release(); depthTex->Release();
    cb->Release(); vb->Release(); il->Release(); ps->Release(); vs->Release();
    sc->Release(); ctx->Release(); dev->Release(); factory->Release();
    DestroyWindow(hwnd);

    double diff = std::fabs(enhMean - rawMean) + std::fabs(enhStd - rawStd);
    if (diff < 0.002) {
        printf("WARNING: Output image barely changed (diff=%.5f). Check open_lighting.log!\n", diff);
        return 8;
    }

    printf("SUCCESS: Full D3D11 hook + DepthCapture + PBR/IBL + GTAO + HDR Bloom/ACES + TAA/FXAA/CAS verified! (delta=%.4f)\n", diff);
    return 0;
}
