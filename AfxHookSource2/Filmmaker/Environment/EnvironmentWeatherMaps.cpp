#define NOMINMAX
#include "EnvironmentWeatherMaps.h"
#include "EnvironmentWeatherMath.h"
#include "../Debug/GpuPassProfiler.h"
#include <wrl/client.h>

namespace Filmmaker::Environment {
namespace {
using Microsoft::WRL::ComPtr;
struct Image {
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
};
struct {
    ComPtr<ID3D11Device> device;
    Image gusts, ground, runs;
    ComPtr<ID3D11SamplerState> sampler;
    float rainTime = 0, rainSeed = 0;
    bool rainDrawn = false;
} state;

// The rain image, with a full chain of mips: distance averages the rings away by itself.
bool CreateRainImage(ID3D11Device *device, Image &image) {
    D3D11_TEXTURE2D_DESC d{};
    d.Width = d.Height = kRainMapSize;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    d.SampleDesc.Count = 1;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_RENDER_TARGET;
    d.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    ComPtr<ID3D11Texture2D> texture;
    return SUCCEEDED(device->CreateTexture2D(&d, nullptr, &texture)) &&
           SUCCEEDED(device->CreateShaderResourceView(texture.Get(), nullptr, &image.srv)) &&
           SUCCEEDED(device->CreateUnorderedAccessView(texture.Get(), nullptr, &image.uav));
}
bool CreateGustGrid(ID3D11Device *device, Image &image) {
    D3D11_TEXTURE3D_DESC d{};
    d.Width = kGustFroxelsX;
    d.Height = kGustFroxelsY;
    d.Depth = kGustFroxelsZ;
    d.MipLevels = 1;
    d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    ComPtr<ID3D11Texture3D> texture;
    return SUCCEEDED(device->CreateTexture3D(&d, nullptr, &texture)) &&
           SUCCEEDED(device->CreateShaderResourceView(texture.Get(), nullptr, &image.srv)) &&
           SUCCEEDED(device->CreateUnorderedAccessView(texture.Get(), nullptr, &image.uav));
}
ID3D11Device *Device(ID3D11DeviceContext *ctx) {
    ComPtr<ID3D11Device> device;
    ctx->GetDevice(&device);
    if (device != state.device) {
        EndWeatherMaps();
        state.device = device;
    }
    return state.device.Get();
}
} // namespace

bool DrawRainMaps(ID3D11DeviceContext *ctx, ID3D11ComputeShader *shader, ID3D11Buffer *constants, float time, float seed) {
    if (!ctx || !shader) return false;
    auto *device = Device(ctx);
    if (!state.ground.uav && !CreateRainImage(device, state.ground)) return false;
    if (!state.runs.uav && !CreateRainImage(device, state.runs)) return false;
    if (!state.sampler) {
        D3D11_SAMPLER_DESC s{};
        s.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
        s.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(device->CreateSamplerState(&s, &state.sampler))) return false;
    }
    if (state.rainDrawn && state.rainTime == time && state.rainSeed == seed) return true;
    GPU_PASS_SCOPE(ctx, "weather: rain images");
    BindWeatherMaps(ctx, false, false);
    ID3D11UnorderedAccessView *views[2] = {state.ground.uav.Get(), state.runs.uav.Get()};
    ctx->CSSetConstantBuffers(0, 1, &constants);
    ctx->CSSetUnorderedAccessViews(6, 2, views, nullptr);
    ctx->CSSetShader(shader, nullptr, 0);
    ctx->Dispatch(kRainMapSize / 8, kRainMapSize / 8, 1);
    ID3D11UnorderedAccessView *none[2] = {};
    ctx->CSSetUnorderedAccessViews(6, 2, none, nullptr);
    ctx->CSSetShader(nullptr, nullptr, 0);
    ctx->GenerateMips(state.ground.srv.Get());
    ctx->GenerateMips(state.runs.srv.Get());
    state.rainTime = time;
    state.rainSeed = seed;
    state.rainDrawn = true;
    return true;
}

bool DrawGustGrid(ID3D11DeviceContext *ctx, ID3D11ComputeShader *shader) {
    if (!ctx || !shader) return false;
    auto *device = Device(ctx);
    if (!state.gusts.uav && !CreateGustGrid(device, state.gusts)) return false;
    GPU_PASS_SCOPE(ctx, "weather: gust grid");
    ID3D11ShaderResourceView *noGrid = nullptr;
    ctx->PSSetShaderResources(66, 1, &noGrid);
    ctx->VSSetShaderResources(66, 1, &noGrid);
    ctx->CSSetShaderResources(66, 1, &noGrid);
    ID3D11UnorderedAccessView *view = state.gusts.uav.Get();
    ctx->CSSetUnorderedAccessViews(0, 1, &view, nullptr);
    ctx->CSSetShader(shader, nullptr, 0);
    ctx->Dispatch(kGustFroxelsX / 8, kGustFroxelsY / 6, 1);
    view = nullptr;
    ctx->CSSetUnorderedAccessViews(0, 1, &view, nullptr);
    ctx->CSSetShader(nullptr, nullptr, 0);
    return true;
}

void BindWeatherMaps(ID3D11DeviceContext *ctx, bool gusts, bool rain) {
    if (!ctx) return;
    ID3D11ShaderResourceView *views[3] = {gusts ? state.gusts.srv.Get() : nullptr, rain ? state.ground.srv.Get() : nullptr,
                                          rain ? state.runs.srv.Get() : nullptr};
    ID3D11SamplerState *sampler = state.sampler.Get();
    ctx->PSSetShaderResources(66, 3, views);
    ctx->VSSetShaderResources(66, 3, views);
    ctx->CSSetShaderResources(66, 3, views);
    ctx->PSSetSamplers(13, 1, &sampler);
}

void EndWeatherMaps() { state = {}; }
} // namespace Filmmaker::Environment
