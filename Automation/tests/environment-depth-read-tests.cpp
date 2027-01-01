// Scene depth under render scaling (FidelityFX Super Resolution): the world is drawn into the top
// left part of the depth texture and the Environment passes run over the whole, larger frame. The
// real shader functions (DepthTexelCenter, SurfaceNormal, RelightNormal, SurfacePointAt) run on WARP
// over a synthetic floor, wall and box, as ShadeSample uses them, and must give the surface's own
// position and normal at every output pixel. Pairing the nearest depth texel with the output pixel's
// own ray drew a dark line across every floor and up every wall, one for each repeated row or column
// of depth. Each scale runs with a plain and with a multisampled depth buffer (MSAA 4x).
#define NOMINMAX
#include "../../AfxHookSource2/Filmmaker/Environment/EnvironmentShaderPrograms.h"
#include <d3d11.h>
#include <d3d11shader.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
using namespace Filmmaker::Environment;

namespace {

int failures = 0;
void Check(bool ok, const char* label) {
    if (!ok) {
        std::printf("FAIL: %s\n", label);
        ++failures;
    }
}

// View space is world space: x right, y up, z forward. Reversed depth, d = kNear / z.
constexpr float kNear = 4.f, kTanX = 1.f, kTanY = .75f;
constexpr float kFloor = -64.f, kWall = 120.f, kBoxZ = 180.f;
constexpr unsigned kWidth = 960, kHeight = 720;

struct Hit {
    float z = 0;
    int surface = 0; // 0 sky, 1 floor, 2 wall, 3 box front
};
Hit Trace(float ndcX, float ndcY) {
    const float dx = ndcX * kTanX, dy = ndcY * kTanY;
    Hit hit;
    auto take = [&](float z, int surface) {
        if (z > kNear && (!hit.surface || z < hit.z)) hit = {z, surface};
    };
    if (dy < 0) take(kFloor / dy, 1);
    if (dx > 0) take(kWall / dx, 2);
    const float x = dx * kBoxZ, y = dy * kBoxZ;
    if (x > -70 && x < -10 && y > kFloor && y < -10) take(kBoxZ, 3);
    return hit;
}

const char* kEntry = R"HLSL(
RWTexture2D<float4> testNormal : register(u0);
RWTexture2D<float4> testRelight : register(u1);
RWTexture2D<float4> testPosition : register(u2);
[numthreads(8,8,1)] void DepthReadTestCS(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= (uint2)dimensions.xy)) return;
    float2 pixel = id.xy + .5;
    float depth = ReadScene(pixel);
    if (IsSky(depth)) { testNormal[id.xy] = 0; testRelight[id.xy] = 0; testPosition[id.xy] = 0; return; }
    float2 at = DepthTexelCenter(pixel);
    float3 normal = SurfaceNormal(pixel, depth, 0, false);
    testNormal[id.xy] = float4(normal, depth);
    testRelight[id.xy] = float4(RelightNormal(pixel, depth, 0, false), ReadSampleDepth(pixel, 0));
    float3 position = World(at, depth);
    if (any(at != pixel)) position = SurfacePointAt(pixel, position, normal);
    testPosition[id.xy] = float4(position, 1);
}
)HLSL";
// Copies the flat depth into every sample of a multisampled target.
const char* kSpread = R"HLSL(
Texture2D<float> flatDepth : register(t0);
float4 VS(uint id : SV_VertexID) : SV_Position { return float4(id == 2 ? 3 : -1, id == 1 ? 3 : -1, 0, 1); }
float PS(float4 p : SV_Position) : SV_Target { return flatDepth.Load(int3(p.xy, 0)); }
)HLSL";

struct Image {
    std::vector<float> data;
    const float* At(unsigned x, unsigned y) const { return &data[(size_t(y) * kWidth + x) * 4]; }
};

struct Fixture {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11ComputeShader> shaders[2]; // plain, multisampled depth
    ComPtr<ID3D11VertexShader> spreadVS;
    ComPtr<ID3D11PixelShader> spreadPS;
    ComPtr<ID3D11Buffer> constants;
    std::vector<uint8_t> values;
    ComPtr<ID3D11ShaderReflection> reflection;

    void Set(const char* name, const float* source, unsigned count) {
        auto variable = reflection->GetConstantBufferByName("FrameConstants")->GetVariableByName(name);
        D3D11_SHADER_VARIABLE_DESC desc{};
        if (FAILED(variable->GetDesc(&desc))) {
            Check(false, name);
            return;
        }
        std::memcpy(values.data() + desc.StartOffset, source, count * sizeof(float));
    }

    bool Start() {
        D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &level, 1, D3D11_SDK_VERSION,
                                     &device, nullptr, &context)))
            return false;
        HMODULE module = EnvironmentShaderCompiler();
        using Reflect = HRESULT(WINAPI*)(LPCVOID, SIZE_T, REFIID, void**);
        auto reflect = module ? reinterpret_cast<Reflect>(GetProcAddress(module, "D3DReflect")) : nullptr;
        if (!reflect) return false;
        const std::string fullSource = EnvironmentShaderSource() + kEntry;
        const std::string reachSource = ShaderReachText(ParseShaderReach(fullSource), "DepthReadTestCS");
        const std::string& source = reachSource.empty() ? fullSource : reachSource;
        ComPtr<ID3DBlob> code, errors;
        auto build = [&](const std::string& text, const D3D_SHADER_MACRO* macros, const char* entry, const char* profile) {
            code.Reset();
            errors.Reset();
            const bool ok = SUCCEEDED(CompileEnvironmentShader(text.data(), text.size(), "DepthReadTest", macros, entry,
                                                               profile, D3DCOMPILE_OPTIMIZATION_LEVEL1, &code, &errors)) &&
                            code;
            if (!ok && errors) std::printf("%s\n", static_cast<const char*>(errors->GetBufferPointer()));
            return ok;
        };
        if (!build(kSpread, nullptr, "VS", "vs_5_0") ||
            FAILED(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &spreadVS)) ||
            !build(kSpread, nullptr, "PS", "ps_5_0") ||
            FAILED(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &spreadPS)))
            return false;
        for (int ms = 1; ms >= 0; --ms) {
            const D3D_SHADER_MACRO macros[] = {{"DEPTH_MS", ms ? "1" : "0"}, {"COLOR_MS", "0"}, {nullptr, nullptr}};
            if (!build(source, macros, "DepthReadTestCS", "cs_5_0") ||
                FAILED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shaders[ms])))
                return false;
        }
        if (FAILED(reflect(code->GetBufferPointer(), code->GetBufferSize(), __uuidof(ID3D11ShaderReflection),
                           reinterpret_cast<void**>(reflection.GetAddressOf()))))
            return false;
        D3D11_SHADER_BUFFER_DESC buffer{};
        if (FAILED(reflection->GetConstantBufferByName("FrameConstants")->GetDesc(&buffer))) return false;
        values.assign(buffer.Size, 0);
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = buffer.Size;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        return SUCCEEDED(device->CreateBuffer(&desc, nullptr, &constants));
    }

    // worldWidth x worldHeight: the part of the depth texture the world was drawn into.
    bool Run(unsigned worldWidth, unsigned worldHeight, bool multisampled, Image (&out)[3], std::vector<float>& depth) {
        depth.assign(size_t(kWidth) * kHeight, 0.f);
        for (unsigned y = 0; y < worldHeight; ++y)
            for (unsigned x = 0; x < worldWidth; ++x) {
                const Hit hit = Trace((x + .5f) / worldWidth * 2 - 1, 1 - (y + .5f) / worldHeight * 2);
                depth[size_t(y) * kWidth + x] = hit.surface ? kNear / hit.z : 0.f;
            }
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = kWidth;
        desc.Height = kHeight;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R32_FLOAT;
        desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA initial{depth.data(), kWidth * sizeof(float), 0};
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11ShaderResourceView> view;
        if (FAILED(device->CreateTexture2D(&desc, &initial, &texture)) ||
            FAILED(device->CreateShaderResourceView(texture.Get(), nullptr, &view)))
            return false;
        if (multisampled) {
            auto samples = desc;
            samples.SampleDesc.Count = 4;
            samples.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            ComPtr<ID3D11Texture2D> spread;
            ComPtr<ID3D11RenderTargetView> target;
            ComPtr<ID3D11ShaderResourceView> spreadView;
            if (FAILED(device->CreateTexture2D(&samples, nullptr, &spread)) ||
                FAILED(device->CreateRenderTargetView(spread.Get(), nullptr, &target)) ||
                FAILED(device->CreateShaderResourceView(spread.Get(), nullptr, &spreadView)))
                return false;
            const D3D11_VIEWPORT port{0, 0, float(kWidth), float(kHeight), 0, 1};
            context->RSSetViewports(1, &port);
            context->OMSetRenderTargets(1, target.GetAddressOf(), nullptr);
            context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            context->VSSetShader(spreadVS.Get(), nullptr, 0);
            context->PSSetShader(spreadPS.Get(), nullptr, 0);
            context->PSSetShaderResources(0, 1, view.GetAddressOf());
            context->Draw(3, 0);
            context->OMSetRenderTargets(0, nullptr, nullptr);
            view = spreadView;
        }

        // The cbuffer's matrices are column_major unless declared otherwise: stored by column.
        const float rows[4][4] = {{kTanX * kNear, 0, 0, 0}, {0, kTanY * kNear, 0, 0}, {0, 0, 0, kNear}, {0, 0, 1, 0}};
        float matrix[16];
        auto variable = reflection->GetConstantBufferByName("FrameConstants")->GetVariableByName("inverseViewProjection");
        D3D11_SHADER_TYPE_DESC type{};
        if (FAILED(variable->GetType()->GetDesc(&type))) return false;
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c)
                matrix[type.Class == D3D_SVC_MATRIX_ROWS ? r * 4 + c : c * 4 + r] = rows[r][c];
        Set("inverseViewProjection", matrix, 16);
        const float dimensions[4] = {float(kWidth), float(kHeight), float(worldWidth), float(worldHeight)};
        Set("dimensions", dimensions, 4);
        const float camera[4] = {0, 0, 0, 1}; // w 1 = reversed depth
        Set("camera", camera, 4);
        const float range[4] = {0, 1, 0, 0};
        Set("depthRange", range, 4);
        context->UpdateSubresource(constants.Get(), 0, nullptr, values.data(), 0, 0);

        desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        ComPtr<ID3D11Texture2D> targets[3], staging[3];
        ComPtr<ID3D11UnorderedAccessView> uavs[3];
        for (int i = 0; i < 3; ++i) {
            if (FAILED(device->CreateTexture2D(&desc, nullptr, &targets[i])) ||
                FAILED(device->CreateUnorderedAccessView(targets[i].Get(), nullptr, &uavs[i])))
                return false;
        }
        context->CSSetShader(shaders[multisampled].Get(), nullptr, 0);
        context->CSSetConstantBuffers(0, 1, constants.GetAddressOf());
        context->CSSetShaderResources(1, 1, view.GetAddressOf());
        ID3D11UnorderedAccessView* bound[3] = {uavs[0].Get(), uavs[1].Get(), uavs[2].Get()};
        context->CSSetUnorderedAccessViews(0, 3, bound, nullptr);
        context->Dispatch((kWidth + 7) / 8, (kHeight + 7) / 8, 1);
        ID3D11UnorderedAccessView* none[3] = {};
        context->CSSetUnorderedAccessViews(0, 3, none, nullptr);
        for (int i = 0; i < 3; ++i) {
            auto copy = desc;
            copy.Usage = D3D11_USAGE_STAGING;
            copy.BindFlags = 0;
            copy.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(device->CreateTexture2D(&copy, nullptr, &staging[i]))) return false;
            context->CopyResource(staging[i].Get(), targets[i].Get());
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (FAILED(context->Map(staging[i].Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
            out[i].data.resize(size_t(kWidth) * kHeight * 4);
            for (unsigned y = 0; y < kHeight; ++y)
                std::memcpy(&out[i].data[size_t(y) * kWidth * 4],
                            static_cast<const char*>(mapped.pData) + size_t(y) * mapped.RowPitch,
                            kWidth * 4 * sizeof(float));
            context->Unmap(staging[i].Get(), 0);
        }
        return true;
    }
};

} // namespace

int main() {
    Fixture fixture;
    if (!fixture.Start()) {
        std::printf("FAIL: could not build the depth read shader\n");
        return 1;
    }
    // Native, then FSR's Ultra Quality, Quality, Balanced and Performance.
    const float scales[] = {1.f, .77f, .67f, .59f, .5f};
    for (const float scale : scales) {
        const unsigned worldWidth = unsigned(std::lround(kWidth * scale)), worldHeight = unsigned(std::lround(kHeight * scale));
        Image out[3];
        std::vector<float> depth;
        Image samples[3];
        if (!fixture.Run(worldWidth, worldHeight, true, samples, depth) || !fixture.Run(worldWidth, worldHeight, false, out, depth)) {
            Check(false, "run");
            break;
        }
        for (int i = 0; i < 3; ++i) Check(samples[i].data == out[i].data, "a multisampled depth buffer gives the same picture");
        // At an object's edge the pixel belongs to one surface or the other, never to a place between
        // them: a depth blended across the edge drew broken lines at the foot of every object.
        unsigned edges = 0, between = 0;
        for (unsigned y = 2; y + 2 < kHeight; ++y)
            for (unsigned x = 2; x + 2 < kWidth; ++x) {
                const Hit hit = Trace((x + .5f) / kWidth * 2 - 1, 1 - (y + .5f) / kHeight * 2);
                const Hit across = Trace((x + 2.5f) / kWidth * 2 - 1, 1 - (y + .5f) / kHeight * 2);
                const Hit down = Trace((x + .5f) / kWidth * 2 - 1, 1 - (y + 2.5f) / kHeight * 2);
                if (!hit.surface || !across.surface || !down.surface || hit.z > 700 ||
                    (hit.surface == across.surface && hit.surface == down.surface)) continue;
                const float* p = out[2].At(x, y);
                if (p[2] <= 0) continue;
                ++edges;
                const float off = (std::min)({std::fabs(p[1] - kFloor), std::fabs(p[0] - kWall), std::fabs(p[2] - kBoxZ)});
                between += off > (std::max)(1.f, p[2] * .01f);
            }
        // Output pixels a silhouette can spread over, RelightNormal's 6-pixel taps included.
        const int reach = (std::max)(8, int(std::ceil(2.f / scale)) + 1);
        unsigned checked = 0, badNormal = 0, badRelight = 0, badPosition = 0, moved = 0, bySurface[4] = {};
        for (unsigned y = 2; y + 2 < kHeight; ++y)
            for (unsigned x = 2; x + 2 < kWidth; ++x) {
                const float ndcX = (x + .5f) / kWidth * 2 - 1, ndcY = 1 - (y + .5f) / kHeight * 2;
                const Hit hit = Trace(ndcX, ndcY);
                if (!hit.surface) continue;
                bool edge = false;
                for (int dy = -1; dy <= 1 && !edge; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        const Hit beside = Trace((x + .5f + dx * reach) / kWidth * 2 - 1, 1 - (y + .5f + dy * reach) / kHeight * 2);
                        edge = edge || beside.surface != hit.surface;
                    }
                if (edge) continue;
                // SurfaceNormal falls back to the view direction where neighbouring pixels are too far
                // apart to be one surface (the far floor near the horizon). Skip that band at any scale.
                const float r = hit.z * std::sqrt(1 + ndcX * ndcX * kTanX * kTanX + ndcY * ndcY * kTanY * kTanY);
                bool coarse = false;
                for (int k = 0; k < 2; ++k) {
                    const float stepX = k == 0 ? 2.f : 0.f, stepY = k == 1 ? 2.f : 0.f;
                    const float nx = (x + .5f + stepX) / kWidth * 2 - 1, ny = 1 - (y + .5f + stepY) / kHeight * 2;
                    const Hit next = Trace(nx, ny);
                    const float dx = nx * kTanX * next.z - ndcX * kTanX * hit.z;
                    const float dy = ny * kTanY * next.z - ndcY * kTanY * hit.z, dz = next.z - hit.z;
                    coarse = coarse || std::sqrt(dx * dx + dy * dy + dz * dz) > (std::max)(2.f, r * .0316f);
                }
                if (coarse) continue;
                ++checked;
                const float expected[3] = {hit.surface == 2 ? -1.f : 0.f, hit.surface == 1 ? 1.f : 0.f, hit.surface == 3 ? -1.f : 0.f};
                auto wrong = [&](const float* n) { return n[0] * expected[0] + n[1] * expected[1] + n[2] * expected[2] < .999f; };
                badNormal += wrong(out[0].At(x, y));
                bySurface[hit.surface] += wrong(out[0].At(x, y));
                badRelight += wrong(out[1].At(x, y));
                const float* p = out[2].At(x, y);
                const float position[3] = {ndcX * kTanX * hit.z, ndcY * kTanY * hit.z, hit.z};
                float error = 0;
                for (int k = 0; k < 3; ++k) error = (std::max)(error, std::fabs(p[k] - position[k]));
                badPosition += error > hit.z * .0005f;
                // At 100% render scale the depth is the texel's own value, untouched.
                if (scale == 1.f && out[0].At(x, y)[3] != depth[size_t(y) * kWidth + x]) ++moved;
            }
        std::printf("scale %.2f: %u pixels, wrong normal %u (floor %u, wall %u, box %u), wrong relight normal %u, wrong position %u; %u of %u edge pixels off every surface\n",
                    scale, checked, badNormal, bySurface[1], bySurface[2], bySurface[3], badRelight, badPosition, between, edges);
        Check(edges > 200 && between * 50 <= edges, "edges keep to the surfaces");
        Check(checked > 20000, "enough of the scene is checked");
        Check(badNormal == 0, "surface normals match the surface");
        Check(badRelight == 0, "relight normals match the surface");
        Check(badPosition == 0, "reconstructed positions lie on the surface");
        Check(moved == 0, "native resolution reads depth unchanged");
    }
    return failures ? 1 : 0;
}
