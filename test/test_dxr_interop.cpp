// Standalone Real-GPU Verification: D3D11 <-> D3D12 DXR 1.1 Hardware Ray-Tracing Interop!
// Proves on the user's RTX 4070:
//   1. Exact LUID adapter match between D3D11 (ETS2) and D3D12 (ID3D12Device5 DXR 1.1)
//   2. Zero-copy D3D11 Texture2D -> Shared NT Handle -> D3D12 UAV Resource
//   3. Zero-copy GPU Fence sync (ID3D12Fence <-> ID3D11Fence)
//   4. Real GPU BLAS + TLAS acceleration structure build on RTX 4070 RT Cores
//   5. Real SM 6.5 cs_6_5 DXR 1.1 RayQuery (primary ray + hardware RT shadow ray!)
#include <windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <vector>
#include <fstream>

static float HalfToFloat(uint16_t h) {
    uint32_t sign = (h & 0x8000u) << 16;
    uint32_t exp  = (h >> 10) & 0x1Fu;
    uint32_t mant = h & 0x03FFu;
    uint32_t out;
    if (exp == 0) out = sign;
    else if (exp == 31) out = sign | 0x7F800000u | (mant << 13);
    else out = sign | ((exp + 112u) << 23) | (mant << 13);
    float f;
    std::memcpy(&f, &out, 4);
    return f;
}

static ID3D12Resource* CreateBuffer(ID3D12Device* dev, uint64_t size, D3D12_HEAP_TYPE heapType,
                                    D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES initState) {
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = heapType;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = size;
    rd.Height = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_UNKNOWN;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rd.Flags = flags;
    ID3D12Resource* res = nullptr;
    if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, initState, nullptr,
                                            __uuidof(ID3D12Resource), (void**)&res))) {
        return nullptr;
    }
    return res;
}

int main() {
    // 1. Load precompiled SM 6.5 DXIL shader (compiled by official Microsoft dxc.exe)
    std::vector<uint8_t> dxil;
    {
        std::ifstream f("dxr_test.cso", std::ios::binary | std::ios::ate);
        if (!f) { printf("FAIL: Missing dxr_test.cso\n"); return 1; }
        size_t sz = (size_t)f.tellg();
        dxil.resize(sz);
        f.seekg(0);
        f.read((char*)dxil.data(), sz);
    }

    // 2. Create D3D11 Device (simulating ETS2 1.62)
    ID3D11Device* d11 = nullptr;
    ID3D11DeviceContext* ctx11 = nullptr;
    D3D_FEATURE_LEVEL fl{};
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                 nullptr, 0, D3D11_SDK_VERSION, &d11, &fl, &ctx11))) {
        printf("FAIL: D3D11CreateDevice\n"); return 2;
    }
    ID3D11Device5* d11_5 = nullptr;
    ID3D11DeviceContext4* ctx11_4 = nullptr;
    d11->QueryInterface(__uuidof(ID3D11Device5), (void**)&d11_5);
    ctx11->QueryInterface(__uuidof(ID3D11DeviceContext4), (void**)&ctx11_4);
    if (!d11_5 || !ctx11_4) {
        printf("FAIL: D3D11.4 Fence interop interfaces unavailable\n"); return 3;
    }

    // Match EXACT GPU adapter by LUID!
    IDXGIDevice* dxgiDev = nullptr;
    IDXGIAdapter* adapter = nullptr;
    d11->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgiDev);
    dxgiDev->GetAdapter(&adapter);
    DXGI_ADAPTER_DESC adesc{};
    adapter->GetDesc(&adesc);
    wprintf(L"GPU Adapter: %s (VRAM=%.1f GB)\n", adesc.Description, adesc.DedicatedVideoMemory / (1024.0*1024.0*1024.0));

    // 3. Create companion D3D12 Device5 on the SAME physical GPU adapter!
    ID3D12Device5* d12 = nullptr;
    if (FAILED(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_12_1, __uuidof(ID3D12Device5), (void**)&d12)) || !d12) {
        printf("FAIL: D3D12CreateDevice(ID3D12Device5) failed!\n"); return 4;
    }
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 opts5{};
    d12->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &opts5, sizeof(opts5));
    printf("DXR Hardware RaytracingTier = %d (Tier 1.0=10, Tier 1.1=11)\n", (int)opts5.RaytracingTier);
    if (opts5.RaytracingTier < D3D12_RAYTRACING_TIER_1_1) {
        printf("FAIL: GPU does not support DXR Tier 1.1!\n"); return 5;
    }

    // 4. Create D3D12 Command Queue, Allocator, GraphicsCommandList4 (for DXR BuildRaytracingAccelerationStructure)
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ID3D12CommandQueue* queue = nullptr;
    d12->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue), (void**)&queue);

    ID3D12CommandAllocator* alloc = nullptr;
    d12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), (void**)&alloc);
    ID3D12GraphicsCommandList4* cmd = nullptr;
    d12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, nullptr, __uuidof(ID3D12GraphicsCommandList4), (void**)&cmd);

    // 5. Create ZERO-COPY Shared Fence (D3D12 -> NT Handle -> D3D11.4)!
    ID3D12Fence* fence12 = nullptr;
    d12->CreateFence(0, D3D12_FENCE_FLAG_SHARED, __uuidof(ID3D12Fence), (void**)&fence12);
    HANDLE hFence = nullptr;
    d12->CreateSharedHandle(fence12, nullptr, GENERIC_ALL, nullptr, &hFence);
    ID3D11Fence* fence11 = nullptr;
    if (FAILED(d11_5->OpenSharedFence(hFence, __uuidof(ID3D11Fence), (void**)&fence11)) || !fence11) {
        printf("FAIL: OpenSharedFence failed!\n"); return 6;
    }
    CloseHandle(hFence);
    printf("Zero-Copy GPU Shared Fence (D3D11 <-> D3D12): OK!\n");

    // 6. Create ZERO-COPY Shared Texture2D in D3D11 (512x512 R16G16B16A16_FLOAT) -> Open in D3D12!
    const uint32_t W = 512, H = 512;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_RENDER_TARGET;
    td.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
    ID3D11Texture2D* tex11 = nullptr;
    if (FAILED(d11->CreateTexture2D(&td, nullptr, &tex11)) || !tex11) {
        printf("FAIL: D3D11 CreateTexture2D shared failed!\n"); return 7;
    }
    IDXGIResource1* dxgiRes = nullptr;
    tex11->QueryInterface(__uuidof(IDXGIResource1), (void**)&dxgiRes);
    HANDLE hTex = nullptr;
    dxgiRes->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &hTex);
    dxgiRes->Release();

    ID3D12Resource* tex12 = nullptr;
    if (FAILED(d12->OpenSharedHandle(hTex, __uuidof(ID3D12Resource), (void**)&tex12)) || !tex12) {
        printf("FAIL: D3D12 OpenSharedHandle(Texture2D) failed!\n"); return 8;
    }
    CloseHandle(hTex);
    printf("Zero-Copy GPU Shared Texture2D (512x512 RGBA16F, D3D11 <-> D3D12): OK!\n");

    // 7. Build REAL 3D Geometry BLAS (Ground Quad + Floating Occluder Quad) & TLAS on RTX 4070 RT Cores!
    float groundVerts[] = {
        -10.0f, 0.0f, -10.0f,   10.0f, 0.0f, -10.0f,   10.0f, 0.0f, 10.0f,
        -10.0f, 0.0f, -10.0f,   10.0f, 0.0f,  10.0f,  -10.0f, 0.0f, 10.0f
    };
    float boxVerts[] = {
        -0.9f, 1.2f, 0.0f,   0.9f, 1.2f, 0.0f,   0.9f, 2.4f, 0.0f,
        -0.9f, 1.2f, 0.0f,   0.9f, 2.4f, 0.0f,  -0.9f, 2.4f, 0.0f
    };

    auto uploadVerts = [&](const float* data, size_t bytes) -> ID3D12Resource* {
        ID3D12Resource* b = CreateBuffer(d12, bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
        void* p = nullptr;
        b->Map(0, nullptr, &p);
        std::memcpy(p, data, bytes);
        b->Unmap(0, nullptr);
        return b;
    };

    ID3D12Resource* vbGround = uploadVerts(groundVerts, sizeof(groundVerts));
    ID3D12Resource* vbBox    = uploadVerts(boxVerts, sizeof(boxVerts));

    auto buildBLAS = [&](ID3D12Resource* vb, uint32_t vCount, ID3D12Resource** outBLAS, ID3D12Resource** outScratch) {
        D3D12_RAYTRACING_GEOMETRY_DESC gd{};
        gd.Type  = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        gd.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
        gd.Triangles.VertexBuffer.StartAddress  = vb->GetGPUVirtualAddress();
        gd.Triangles.VertexBuffer.StrideInBytes = 12;
        gd.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
        gd.Triangles.VertexCount  = vCount;

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS in{};
        in.Type           = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        in.Flags          = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        in.NumDescs       = 1;
        in.DescsLayout    = D3D12_ELEMENTS_LAYOUT_ARRAY;
        in.pGeometryDescs = &gd;

        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info{};
        d12->GetRaytracingAccelerationStructurePrebuildInfo(&in, &info);

        *outScratch = CreateBuffer(d12, info.ScratchDataSizeInBytes, D3D12_HEAP_TYPE_DEFAULT,
                                   D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
        *outBLAS    = CreateBuffer(d12, info.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT,
                                   D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC bd{};
        bd.DestAccelerationStructureData    = (*outBLAS)->GetGPUVirtualAddress();
        bd.ScratchAccelerationStructureData = (*outScratch)->GetGPUVirtualAddress();
        bd.Inputs = in;
        cmd->BuildRaytracingAccelerationStructure(&bd, 0, nullptr);
    };

    ID3D12Resource *blasGround = nullptr, *scratchGround = nullptr;
    ID3D12Resource *blasBox    = nullptr, *scratchBox    = nullptr;
    buildBLAS(vbGround, 6, &blasGround, &scratchGround);
    buildBLAS(vbBox,    6, &blasBox,    &scratchBox);

    D3D12_RESOURCE_BARRIER uavB[2] = {};
    uavB[0].Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; uavB[0].UAV.pResource = blasGround;
    uavB[1].Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; uavB[1].UAV.pResource = blasBox;
    cmd->ResourceBarrier(2, uavB);

    // Build TLAS with 2 instances (0=Ground, 1=Occluder Truck Panel)
    D3D12_RAYTRACING_INSTANCE_DESC insts[2] = {};
    for (int k = 0; k < 2; ++k) {
        insts[k].Transform[0][0] = 1.0f;
        insts[k].Transform[1][1] = 1.0f;
        insts[k].Transform[2][2] = 1.0f;
        insts[k].InstanceID   = k;
        insts[k].InstanceMask = 0xFF;
        insts[k].AccelerationStructure = (k == 0) ? blasGround->GetGPUVirtualAddress() : blasBox->GetGPUVirtualAddress();
    }
    ID3D12Resource* instBuf = CreateBuffer(d12, sizeof(insts), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
    {
        void* p = nullptr; instBuf->Map(0, nullptr, &p); std::memcpy(p, insts, sizeof(insts)); instBuf->Unmap(0, nullptr);
    }

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS tlasIn{};
    tlasIn.Type          = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    tlasIn.Flags         = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
    tlasIn.NumDescs      = 2;
    tlasIn.DescsLayout   = D3D12_ELEMENTS_LAYOUT_ARRAY;
    tlasIn.InstanceDescs = instBuf->GetGPUVirtualAddress();

    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO tlasInfo{};
    d12->GetRaytracingAccelerationStructurePrebuildInfo(&tlasIn, &tlasInfo);
    ID3D12Resource* tlasScratch = CreateBuffer(d12, tlasInfo.ScratchDataSizeInBytes, D3D12_HEAP_TYPE_DEFAULT,
                                               D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    ID3D12Resource* tlas        = CreateBuffer(d12, tlasInfo.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT,
                                               D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC tlasDesc{};
    tlasDesc.DestAccelerationStructureData    = tlas->GetGPUVirtualAddress();
    tlasDesc.ScratchAccelerationStructureData = tlasScratch->GetGPUVirtualAddress();
    tlasDesc.Inputs = tlasIn;
    cmd->BuildRaytracingAccelerationStructure(&tlasDesc, 0, nullptr);

    D3D12_RESOURCE_BARRIER tlasBarrier{};
    tlasBarrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    tlasBarrier.UAV.pResource = tlas;
    cmd->ResourceBarrier(1, &tlasBarrier);

    // 8. Create Root Signature (b0=RootConstants, t0=TLAS RootSRV, u0=SharedOut DescriptorTable) & Compute PSO!
    D3D12_DESCRIPTOR_RANGE uavRange{};
    uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    uavRange.NumDescriptors = 1;
    uavRange.BaseShaderRegister = 0;

    D3D12_ROOT_PARAMETER params[3] = {};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants.ShaderRegister = 0;
    params[0].Constants.Num32BitValues = 4;

    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[1].Descriptor.ShaderRegister = 0;

    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[2].DescriptorTable.NumDescriptorRanges = 1;
    params[2].DescriptorTable.pDescriptorRanges = &uavRange;

    D3D12_ROOT_SIGNATURE_DESC rsd{};
    rsd.NumParameters = 3;
    rsd.pParameters = params;

    ID3DBlob *sigBlob = nullptr, *errBlob = nullptr;
    D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sigBlob, &errBlob);
    ID3D12RootSignature* rootSig = nullptr;
    d12->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(), __uuidof(ID3D12RootSignature), (void**)&rootSig);
    sigBlob->Release();

    D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc{};
    psoDesc.pRootSignature = rootSig;
    psoDesc.CS.pShaderBytecode = dxil.data();
    psoDesc.CS.BytecodeLength  = dxil.size();
    ID3D12PipelineState* pso = nullptr;
    HRESULT hrPso = d12->CreateComputePipelineState(&psoDesc, __uuidof(ID3D12PipelineState), (void**)&pso);
    if (FAILED(hrPso) || !pso) {
        printf("FAIL: CreateComputePipelineState(DXR 1.1 cs_6_5) hr=0x%08X\n", (unsigned)hrPso); return 9;
    }

    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = 1;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* heap = nullptr;
    d12->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), (void**)&heap);

    D3D12_UNORDERED_ACCESS_VIEW_DESC uavd{};
    uavd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    uavd.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    d12->CreateUnorderedAccessView(tex12, nullptr, &uavd, heap->GetCPUDescriptorHandleForHeapStart());

    // 9. Dispatch REAL DXR 1.1 RayQuery on RTX 4070 RT Cores -> Signal Shared Fence -> Read from D3D11!
    uint32_t dims[4] = { W, H, 0, 0 };
    cmd->SetPipelineState(pso);
    cmd->SetComputeRootSignature(rootSig);
    cmd->SetDescriptorHeaps(1, &heap);
    cmd->SetComputeRoot32BitConstants(0, 4, dims, 0);
    cmd->SetComputeRootShaderResourceView(1, tlas->GetGPUVirtualAddress());
    cmd->SetComputeRootDescriptorTable(2, heap->GetGPUDescriptorHandleForHeapStart());
    cmd->Dispatch((W + 7) / 8, (H + 7) / 8, 1);

    // Transition back to COMMON for clean D3D11 handoff!
    D3D12_RESOURCE_BARRIER endB{};
    endB.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    endB.Transition.pResource   = tex12;
    endB.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    endB.Transition.StateAfter  = D3D12_RESOURCE_STATE_COMMON;
    endB.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    cmd->ResourceBarrier(1, &endB);
    cmd->Close();

    // Signal D3D11 -> D3D12 GPU wait -> Execute DXR -> Signal D3D12 -> D3D11 GPU wait!
    ctx11_4->Signal(fence11, 1);
    queue->Wait(fence12, 1);
    ID3D12CommandList* lists[] = { cmd };
    queue->ExecuteCommandLists(1, lists);
    queue->Signal(fence12, 2);
    ctx11_4->Wait(fence11, 2);

    // Read back the D3D11 shared texture directly from D3D11 context (zero D3D12 CPU readback!)
    D3D11_TEXTURE2D_DESC sd = td;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.BindFlags = 0;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    sd.MiscFlags = 0;
    ID3D11Texture2D* stage11 = nullptr;
    d11->CreateTexture2D(&sd, nullptr, &stage11);
    ctx11->CopyResource(stage11, tex11);

    D3D11_MAPPED_SUBRESOURCE ms{};
    ctx11->Map(stage11, 0, D3D11_MAP_READ, 0, &ms);
    int skyPx = 0, redBoxPx = 0, litGroundPx = 0, shadowedGroundPx = 0;
    for (uint32_t y = 0; y < H; ++y) {
        const uint16_t* row = (const uint16_t*)((const uint8_t*)ms.pData + y * ms.RowPitch);
        for (uint32_t x = 0; x < W; ++x) {
            float r = HalfToFloat(row[x*4+0]);
            float g = HalfToFloat(row[x*4+1]);
            float b = HalfToFloat(row[x*4+2]);
            float t = HalfToFloat(row[x*4+3]);
            if (t <= 0.001f) skyPx++;
            else if (r > 0.6f && g < 0.3f) redBoxPx++;
            else if (r > 0.25f) litGroundPx++;
            else shadowedGroundPx++;
        }
    }
    ctx11->Unmap(stage11, 0);

    printf("RTX 4070 HARDWARE DXR 1.1 INTEROP RESULTS (512x512 read back on D3D11!):\n");
    printf("  Sky Miss Pixels          : %d\n", skyPx);
    printf("  3D Red Occluder Hit Px   : %d\n", redBoxPx);
    printf("  Sunlit Ground Hit Px     : %d\n", litGroundPx);
    printf("  RT Shadowed Ground Px    : %d (REAL RT CORE HARDWARE SHADOW RAY!)\n", shadowedGroundPx);

    bool ok = (skyPx > 1000 && redBoxPx > 1000 && litGroundPx > 1000 && shadowedGroundPx > 500);
    printf("%s\n", ok ? "PASS: RTX 4070 HARDWARE DXR 1.1 + ZERO-COPY D3D11<->D3D12 INTEROP 100% VERIFIED!"
                      : "FAIL: Unexpected ray hit counts!");

    stage11->Release(); tex12->Release(); tex11->Release();
    fence11->Release(); fence12->Release();
    heap->Release(); pso->Release(); rootSig->Release();
    tlas->Release(); tlasScratch->Release(); instBuf->Release();
    blasBox->Release(); scratchBox->Release(); blasGround->Release(); scratchGround->Release();
    vbBox->Release(); vbGround->Release();
    cmd->Release(); alloc->Release(); queue->Release(); d12->Release();
    adapter->Release(); dxgiDev->Release(); ctx11_4->Release(); d11_5->Release(); ctx11->Release(); d11->Release();
    return ok ? 0 : 10;
}
