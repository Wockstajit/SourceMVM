#define NOMINMAX
#include "../../AfxHookSource2/Filmmaker/Environment/EnvironmentRaySun.h"
#include "../../AfxHookSource2/Filmmaker/Environment/EnvironmentCasterMath.h"
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>
#include <cstdint>
#include <iostream>
#include <vector>

using namespace Filmmaker::Environment;
using Microsoft::WRL::ComPtr;

namespace {

void Check(bool ok, const char *label) {
    if (!ok) {
        std::cerr << "FAIL: " << label << " (" << DxrSunStatus() << ")\n";
        std::exit(1);
    }
}

Matrix MakeOrthoClipToWorld() {
    Matrix m{};
    m[0] = 100.0f;
    m[5] = 100.0f;
    m[10] = -200.0f;
    m[11] = 200.0f;
    m[15] = 1.0f;
    return m;
}

} // namespace

int main(int argc, char **argv) {
    ComPtr<IDXGIFactory6> factory;
    Check(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))), "CreateDXGIFactory1");

    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> cand;
        if (factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                IID_PPV_ARGS(&cand)) == DXGI_ERROR_NOT_FOUND)
            break;
        ComPtr<ID3D12Device> rayDevice;
        D3D12_FEATURE_DATA_D3D12_OPTIONS5 caps{};
        if (FAILED(D3D12CreateDevice(cand.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&rayDevice))) ||
            FAILED(rayDevice->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &caps, sizeof(caps))) ||
            caps.RaytracingTier < D3D12_RAYTRACING_TIER_1_1) continue;
        D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
        if (SUCCEEDED(D3D11CreateDevice(cand.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, &fl, &ctx))) {
            adapter = cand;
            break;
        }
    }
    if (!device) {
        std::cerr << "SKIP: No DXR 1.1 hardware adapter available\n";
        return 77;
    }

    constexpr UINT W = 128, H = 128;

    // Reversed depth: 0.0 = sky (y < 16), 1.0 = ground plane at world.z = 0
    std::vector<float> depthData(W * H, 1.0f);
    for (UINT y = 0; y < 16; ++y)
        for (UINT x = 0; x < W; ++x)
            depthData[y * W + x] = 0.0f;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = W;
    td.Height = H;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R32_FLOAT;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{depthData.data(), W * sizeof(float), 0};

    ComPtr<ID3D11Texture2D> depthTex;
    ComPtr<ID3D11ShaderResourceView> depthSrv;
    Check(SUCCEEDED(device->CreateTexture2D(&td, &init, &depthTex)), "Create depth texture");
    Check(SUCCEEDED(device->CreateShaderResourceView(depthTex.Get(), nullptr, &depthSrv)), "Create depth SRV");

    // Physics collision has a giant bogus roof covering EVERYTHING; visual render geometry ONLY has a 40x40 roof at (0,0).
    // This verifies DXR uses VisualCasters render geometry (not physics clip planes)!
    auto mesh = std::make_shared<OcclusionMesh>();
    mesh->positions = {{-100, -100, 80}, {100, -100, 80}, {100, 100, 80}, {-100, 100, 80}};
    mesh->indices = {0, 1, 2, 0, 2, 3};

    auto visual = std::make_shared<VisualCasters>();
    visual->renderGeometry = true;
    visual->rigidPositions = {{-20, -20, 50}, {20, -20, 50}, {20, 20, 50}, {-20, 20, 50}};
    visual->rigidIndices = {0, 1, 2, 0, 2, 3};

    // Cutout foliage quad at x in [40, 80], y in [-20, 20], z = 40:
    // Left half (u < 0.5) has alpha = 255 (opaque leaf -> casts shadow); right half (u >= 0.5) has alpha = 0 (transparent -> lit!)
    CutoutCaster leaf;
    leaf.width = 2;
    leaf.height = 1;
    leaf.cutoff = 0.5f;
    leaf.alpha = {255, 0};
    leaf.vertices = {
        {{40, -20, 40}, 0.0f, 0.0f, {}},
        {{80, -20, 40}, 1.0f, 0.0f, {}},
        {{80,  20, 40}, 1.0f, 1.0f, {}},
        {{40,  20, 40}, 0.0f, 1.0f, {}},
    };
    leaf.indices = {0, 1, 2, 0, 2, 3};
    visual->batches.push_back(std::move(leaf));
    mesh->visual = visual;

    // Dynamic player quad in D3D11 buffer at x in [-80, -40], y in [-20, 20], z = 30
    std::vector<Vec3> dynVerts = {
        {-80, -20, 30}, {-40, -20, 30}, {-40, 20, 30},
        {-80, -20, 30}, {-40,  20, 30}, {-80, 20, 30},
    };
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = UINT(dynVerts.size() * sizeof(Vec3));
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA dynInit{dynVerts.data(), 0, 0};
    ComPtr<ID3D11Buffer> dynBuf;
    Check(SUCCEEDED(device->CreateBuffer(&bd, &dynInit, &dynBuf)), "Create dynamic actor buffer");

    BeginRaySun(device.Get());
    SetDxrSunEnabled(true);
    SetDxrSunSamples(4);

    D3D11_VIEWPORT vp{0, 0, float(W), float(H), 0.0f, 1.0f};
    const Matrix clipToWorld = MakeOrthoClipToWorld();
    const Vec3 camera{0.0f, 0.0f, 200.0f};
    const Vec3 sunDir{0.0f, 0.0f, 1.0f};

    std::vector<DynamicCasterStream> streams{{dynBuf.Get(), UINT(dynVerts.size())}};
    ID3D11ShaderResourceView *visSrv = RaySunVisibility(
        ctx.Get(), depthSrv.Get(), W, H, 1, /*reversedDepth=*/true, vp, clipToWorld,
        camera, sunDir, /*tanHalfAngle=*/0.0f, mesh, streams);

    Check(visSrv != nullptr, "DXR visibility failed on supported adapter");
    Check(DxrSunStatus().find("effectiveSamples=1 ") != std::string::npos, "hard sun uses one ray");

    ComPtr<ID3D11Resource> visRes;
    visSrv->GetResource(&visRes);
    D3D11_TEXTURE2D_DESC stageDesc{};
    stageDesc.Width = W;
    stageDesc.Height = H;
    stageDesc.MipLevels = 1;
    stageDesc.ArraySize = 1;
    stageDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    stageDesc.SampleDesc.Count = 1;
    stageDesc.Usage = D3D11_USAGE_STAGING;
    stageDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

    ComPtr<ID3D11Texture2D> staging;
    Check(SUCCEEDED(device->CreateTexture2D(&stageDesc, nullptr, &staging)), "Create staging texture");
    ctx->CopyResource(staging.Get(), visRes.Get());

    D3D11_MAPPED_SUBRESOURCE mapped{};
    Check(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "Map staging");

    auto pixelAt = [&](UINT x, UINT y) {
        const auto *row = static_cast<const uint8_t *>(mapped.pData) + y * mapped.RowPitch;
        return std::pair<uint8_t, uint8_t>{row[x * 4 + 0], row[x * 4 + 3]};
    };
    // Note: pixel x -> ndc.x = ((x + 0.5)/128)*2 - 1 -> world.x = ndc.x * 100
    //   x=64 -> world.x=0 (visual roof)
    //   x=25 -> world.x=-60 (dynamic player quad [-80, -40])
    //   x=96 -> world.x=+50 (cutout leaf opaque half [40, 60])
    //   x=109 -> world.x=+70 (cutout leaf transparent half [60, 80])
    //   x=10, y=110 -> open ground
    auto [skyVis, skyAlpha] = pixelAt(64, 4);
    auto [roofVis, roofAlpha] = pixelAt(64, 64);
    auto [dynVis, dynAlpha] = pixelAt(25, 64);
    auto [leafOpaqueVis, leafOpaqueAlpha] = pixelAt(96, 64);
    auto [leafClearVis, leafClearAlpha] = pixelAt(109, 64);
    auto [litVis, litAlpha] = pixelAt(10, 110);

    ctx->Unmap(staging.Get(), 0);
    std::string status = DxrSunStatus();
    for (auto &v : dynVerts) v.y += 50;
    ctx->UpdateSubresource(dynBuf.Get(), 0, nullptr, dynVerts.data(), 0, 0);
    visSrv = RaySunVisibility(ctx.Get(), depthSrv.Get(), W, H, 1, true, vp, clipToWorld,
        camera, sunDir, 0.04f, mesh, streams, true, {0, -60, 30}, {0, -60, 23});
    Check(visSrv != nullptr && DxrSunStatus().find("effectiveSamples=4 ") != std::string::npos, "soft sun");
    visRes.Reset();
    visSrv->GetResource(&visRes);
    ctx->CopyResource(staging.Get(), visRes.Get());
    Check(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "read moving caster");
    Check(pixelAt(25, 64).first >= 245 && pixelAt(25, 32).first <= 10, "moving caster updates");
    Check(pixelAt(64, 102).first < 200, "first person shadow");
    ctx->Unmap(staging.Get(), 0);
    // The shared actor buffer can hold 87,381 complete triangles. A crowded
    // frame must request the raster path, with a diagnostic for every omission.
    std::vector<Vec3> crowded(262146, Vec3{0,0,0});
    bd.ByteWidth = UINT(crowded.size() * sizeof(Vec3));
    D3D11_SUBRESOURCE_DATA crowdInit{crowded.data(), 0, 0};
    ComPtr<ID3D11Buffer> crowd;
    Check(SUCCEEDED(device->CreateBuffer(&bd, &crowdInit, &crowd)), "crowd buffer");
    Check(!RaySunVisibility(ctx.Get(), depthSrv.Get(), W, H, 1, true, vp, clipToWorld,
        camera, sunDir, 0, mesh, {{crowd.Get(), UINT(crowded.size())}, streams.front()}), "overflow fallback");
    Check(DxrSunStatus().find("skippedDynTris=3 ") != std::string::npos, "omitted triangle count");
    auto nextMap = std::make_shared<OcclusionMesh>(*mesh);
    vp.Width = vp.Height = 64;
    Check(RaySunVisibility(ctx.Get(), depthSrv.Get(), 64, 64, 1, true, vp, clipToWorld,
        camera, sunDir, 0, nextMap) != nullptr, "map change and resize");
    Check(DxrSunStatus().find("skippedDynTris=0 ") != std::string::npos &&
          DxrSunStatus().find("error=") == std::string::npos, "recovered from fallback");
    if (argc == 2 && std::string(argv[1]) == "--benchmark") {
        // Time completed frames, including shared-resource handoff and CPU
        // submission. This tiny synthetic scene measures resolution scaling.
        using Clock = std::chrono::steady_clock;
        D3D11_QUERY_DESC doneDesc{D3D11_QUERY_EVENT, 0};
        ComPtr<ID3D11Query> done;
        Check(SUCCEEDED(device->CreateQuery(&doneDesc, &done)), "completion query");
        for (UINT width : {1920u, 3840u}) {
            const UINT height = width * 9 / 16;
            td.Width = width;
            td.Height = height;
            std::vector<float> plane(width * height, 1.0f);
            D3D11_SUBRESOURCE_DATA data{plane.data(), width * UINT(sizeof(float)), 0};
            ComPtr<ID3D11Texture2D> surface;
            ComPtr<ID3D11ShaderResourceView> depth;
            Check(SUCCEEDED(device->CreateTexture2D(&td, &data, &surface)), "benchmark surface");
            Check(SUCCEEDED(device->CreateShaderResourceView(surface.Get(), nullptr, &depth)), "benchmark depth");
            vp.Width = float(width);
            vp.Height = float(height);
            for (unsigned samples : {1u, 4u, 8u}) {
                SetDxrSunSamples(samples);
                std::vector<double> times;
                for (int frame = -5; frame < 40; ++frame) {
                    const auto start = Clock::now();
                    Check(RaySunVisibility(ctx.Get(), depth.Get(), width, height, 1, true, vp, clipToWorld,
                        camera, sunDir, 0.04f, nextMap, streams) != nullptr, "benchmark dispatch");
                    ctx->End(done.Get());
                    ctx->Flush();
                    HRESULT hr;
                    while ((hr = ctx->GetData(done.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH)) == S_FALSE)
                        Check(Clock::now() - start < std::chrono::seconds(5), "benchmark timeout");
                    Check(hr == S_OK, "benchmark completion");
                    if (frame >= 0)
                        times.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
                }
                Check(DxrSunStatus().find("effectiveSamples=" + std::to_string(samples) + " ") != std::string::npos,
                      "benchmark sample count");
                std::sort(times.begin(), times.end());
                std::cout << "DXR " << width << "x" << height << " samples=" << samples
                          << " medianMs=" << (times[19] + times[20]) / 2 << " p95Ms=" << times[37] << std::endl;
            }
        }
    }
    SetDxrSunEnabled(false);
    Check(!RaySunVisibility(ctx.Get(), depthSrv.Get(), 64, 64, 1, true, vp, clipToWorld,
        camera, sunDir, 0, nextMap), "disabled DXR uses raster fallback");
    EndRaySun();

    std::cout << "DXR Sun Test [" << status << "]:\n"
              << "  sky=(" << int(skyVis) << "," << int(skyAlpha) << ")\n"
              << "  visualRoof=(" << int(roofVis) << "," << int(roofAlpha) << ")\n"
              << "  dynPlayer=(" << int(dynVis) << "," << int(dynAlpha) << ")\n"
              << "  leafOpaque=(" << int(leafOpaqueVis) << "," << int(leafOpaqueAlpha) << ")\n"
              << "  leafClear=(" << int(leafClearVis) << "," << int(leafClearAlpha) << ")\n"
              << "  openGround=(" << int(litVis) << "," << int(litAlpha) << ")\n";

    Check(skyAlpha == 0, "Sky pixel must have invalid alpha (0)");
    Check(roofAlpha == 255 && roofVis <= 10, "Under visual roof must be shadowed");
    Check(dynAlpha == 255 && dynVis <= 10, "Under dynamic player must be shadowed");
    Check(leafOpaqueAlpha == 255 && leafOpaqueVis <= 10, "Under opaque cutout leaf must be shadowed");
    Check(leafClearAlpha == 255 && leafClearVis >= 245, "Under transparent cutout leaf must be lit");
    Check(litAlpha == 255 && litVis >= 245, "Open ground must be lit (physics collision ignored!)");

    std::cout << "PASS: EnvironmentRaySunTests\n";
    return 0;
}
