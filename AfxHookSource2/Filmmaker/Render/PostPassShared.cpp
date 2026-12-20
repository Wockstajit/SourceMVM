#define NOMINMAX
#include "PostPassShared.h"

#include "RenderPrivateTextureScope.h"
#include "../Debug/MvmDebugLog.h"
#include "../Environment/EnvironmentShaderCompiler.h"

#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cstdint>

namespace Filmmaker::PostPassShared {

using Microsoft::WRL::ComPtr;

namespace {

constexpr char kFullscreenVsHlsl[] = R"HLSL(
struct VsOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VsOut VS(uint id : SV_VertexID) {
    VsOut o;
    float2 p = float2((id << 1) & 2, id & 2);
    o.pos = float4(p * float2(2, -2) + float2(-1, 1), 0, 1);
    o.uv = p;
    return o;
}
)HLSL";

struct State {
	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11VertexShader> fullscreenVs;
	ComPtr<ID3D11RasterizerState> raster;
	ComPtr<ID3D11DepthStencilState> dsOff;
	ComPtr<ID3D11BlendState> blendOpaque;
	ComPtr<ID3D11SamplerState> linearClamp;

	ComPtr<ID3D11Texture2D> depthCopy;
	ComPtr<ID3D11ShaderResourceView> depthSrv;
	D3D11_TEXTURE2D_DESC depthDesc{};

	uint64_t frameId = 1;
	uint64_t cachedFrameId = 0;
	ID3D11DepthStencilView* cachedDsv = nullptr;
	UINT cachedDepthW = 0;
	UINT cachedDepthH = 0;
	bool cachedDepthMsaa = false;
	bool commonFailed = false;
} g; // render thread only

ComPtr<ID3DBlob> g_vsBlob;
bool g_vsCompileTried = false;

void ResetDeviceObjects(ID3D11Device* device) {
	g.fullscreenVs.Reset();
	g.raster.Reset();
	g.dsOff.Reset();
	g.blendOpaque.Reset();
	g.linearClamp.Reset();
	g.depthCopy.Reset();
	g.depthSrv.Reset();
	g.depthDesc = {};
	g.cachedFrameId = 0;
	g.cachedDsv = nullptr;
	g.cachedDepthW = 0;
	g.cachedDepthH = 0;
	g.cachedDepthMsaa = false;
	g.commonFailed = false;
	g.device = device;
}

bool EnsureVsBlob() {
	if (g_vsBlob) return true;
	if (g_vsCompileTried) return false;
	g_vsCompileTried = true;
	ComPtr<ID3DBlob> err;
	const HRESULT hr = Environment::CompileEnvironmentShader(
		kFullscreenVsHlsl, sizeof(kFullscreenVsHlsl) - 1, "PostPassSharedVS",
		nullptr, "VS", "vs_5_0", D3DCOMPILE_ENABLE_STRICTNESS, &g_vsBlob, &err);
	if (FAILED(hr) || !g_vsBlob) {
		MvmDebugLog_LinefAlways("postpass.shared", "fullscreen VS compile failed: %s",
			err ? static_cast<const char*>(err->GetBufferPointer()) : "compiler unavailable");
		g_vsBlob.Reset();
		return false;
	}
	return true;
}

} // namespace

DXGI_FORMAT TypedColorFormat(DXGI_FORMAT format) {
	switch (format) {
	case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
	case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
	case DXGI_FORMAT_B8G8R8X8_TYPELESS: return DXGI_FORMAT_B8G8R8X8_UNORM;
	case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
	case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
	default: return format;
	}
}

DXGI_FORMAT DepthSrvFormat(DXGI_FORMAT format) {
	switch (format) {
	case DXGI_FORMAT_D24_UNORM_S8_UINT:
	case DXGI_FORMAT_R24G8_TYPELESS: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
	case DXGI_FORMAT_D32_FLOAT:
	case DXGI_FORMAT_R32_TYPELESS: return DXGI_FORMAT_R32_FLOAT;
	case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
	case DXGI_FORMAT_R32G8X24_TYPELESS: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
	case DXGI_FORMAT_D16_UNORM:
	case DXGI_FORMAT_R16_TYPELESS: return DXGI_FORMAT_R16_UNORM;
	default: return DXGI_FORMAT_UNKNOWN;
	}
}

DXGI_FORMAT DepthTypelessFormat(DXGI_FORMAT format) {
	switch (format) {
	case DXGI_FORMAT_D24_UNORM_S8_UINT:
	case DXGI_FORMAT_R24G8_TYPELESS: return DXGI_FORMAT_R24G8_TYPELESS;
	case DXGI_FORMAT_D32_FLOAT:
	case DXGI_FORMAT_R32_TYPELESS: return DXGI_FORMAT_R32_TYPELESS;
	case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
	case DXGI_FORMAT_R32G8X24_TYPELESS: return DXGI_FORMAT_R32G8X24_TYPELESS;
	case DXGI_FORMAT_D16_UNORM:
	case DXGI_FORMAT_R16_TYPELESS: return DXGI_FORMAT_R16_TYPELESS;
	default: return DXGI_FORMAT_UNKNOWN;
	}
}

void BeginDevice(ID3D11Device* device) {
	if (device && g.device.Get() == device) return;
	ResetDeviceObjects(device);
}

void EndDevice() {
	ResetDeviceObjects(nullptr);
}

void BeginFrame() {
	++g.frameId;
	if (g.frameId == 0) g.frameId = 1;
	g.cachedDsv = nullptr;
}

bool GetCommonStates(ID3D11Device* device, CommonStates& out) {
	if (!device) return false;
	if (g.device.Get() != device) ResetDeviceObjects(device);
	if (!g.fullscreenVs) {
		if (g.commonFailed || !EnsureVsBlob()) {
			g.commonFailed = true;
			return false;
		}
		RenderPrivateTextureScope priv;
		D3D11_RASTERIZER_DESC rd{};
		rd.FillMode = D3D11_FILL_SOLID;
		rd.CullMode = D3D11_CULL_NONE;
		rd.DepthClipEnable = TRUE;

		D3D11_DEPTH_STENCIL_DESC dd{};
		dd.DepthEnable = FALSE;
		dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;

		D3D11_BLEND_DESC bd{};
		bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;

		D3D11_SAMPLER_DESC sd{};
		sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		sd.MaxLOD = D3D11_FLOAT32_MAX;

		const bool ok =
			SUCCEEDED(device->CreateVertexShader(g_vsBlob->GetBufferPointer(), g_vsBlob->GetBufferSize(), nullptr, &g.fullscreenVs))
			&& SUCCEEDED(device->CreateRasterizerState(&rd, &g.raster))
			&& SUCCEEDED(device->CreateDepthStencilState(&dd, &g.dsOff))
			&& SUCCEEDED(device->CreateBlendState(&bd, &g.blendOpaque))
			&& SUCCEEDED(device->CreateSamplerState(&sd, &g.linearClamp));
		if (!ok) {
			ResetDeviceObjects(device);
			g.commonFailed = true;
			return false;
		}
	}
	out.fullscreenVs = g.fullscreenVs.Get();
	out.raster = g.raster.Get();
	out.dsOff = g.dsOff.Get();
	out.blendOpaque = g.blendOpaque.Get();
	out.linearClamp = g.linearClamp.Get();
	return true;
}

bool AcquireDepthCopy(ID3D11Device* device, ID3D11DeviceContext* immediate,
	ID3D11DepthStencilView* dsv, DepthCopyView& out) {
	if (!device || !immediate || !dsv) return false;
	if (g.device.Get() != device) ResetDeviceObjects(device);

	if (g.depthSrv && g.cachedFrameId == g.frameId && g.cachedDsv == dsv) {
		out.srv = g.depthSrv.Get();
		out.width = g.cachedDepthW;
		out.height = g.cachedDepthH;
		out.isMsaa = g.cachedDepthMsaa;
		return true;
	}

	ComPtr<ID3D11Resource> res;
	dsv->GetResource(&res);
	ComPtr<ID3D11Texture2D> tex;
	if (!res || FAILED(res.As(&tex))) return false;
	D3D11_TEXTURE2D_DESC d{};
	tex->GetDesc(&d);
	if (d.ArraySize != 1) return false;
	const DXGI_FORMAT typeless = DepthTypelessFormat(d.Format);
	const DXGI_FORMAT srvFmt = DepthSrvFormat(d.Format);
	if (typeless == DXGI_FORMAT_UNKNOWN || srvFmt == DXGI_FORMAT_UNKNOWN) return false;

	const bool isMsaa = d.SampleDesc.Count > 1;
	if (!g.depthCopy || g.depthDesc.Width != d.Width || g.depthDesc.Height != d.Height
		|| g.depthDesc.Format != typeless || g.depthDesc.SampleDesc.Count != d.SampleDesc.Count
		|| g.depthDesc.SampleDesc.Quality != d.SampleDesc.Quality) {
		RenderPrivateTextureScope priv;
		g.depthCopy.Reset();
		g.depthSrv.Reset();
		D3D11_TEXTURE2D_DESC td = d;
		td.Format = typeless;
		td.MipLevels = 1;
		td.ArraySize = 1;
		td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		td.CPUAccessFlags = 0;
		td.MiscFlags = 0;
		D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
		sd.Format = srvFmt;
		sd.ViewDimension = isMsaa ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
		if (!isMsaa) sd.Texture2D.MipLevels = 1;
		if (FAILED(device->CreateTexture2D(&td, nullptr, &g.depthCopy))
			|| FAILED(device->CreateShaderResourceView(g.depthCopy.Get(), &sd, &g.depthSrv))) {
			g.depthCopy.Reset();
			g.depthSrv.Reset();
			return false;
		}
		g.depthDesc = td;
	}

	immediate->CopyResource(g.depthCopy.Get(), tex.Get());
	g.cachedFrameId = g.frameId;
	g.cachedDsv = dsv;
	g.cachedDepthW = d.Width;
	g.cachedDepthH = d.Height;
	g.cachedDepthMsaa = isMsaa;

	out.srv = g.depthSrv.Get();
	out.width = d.Width;
	out.height = d.Height;
	out.isMsaa = isMsaa;
	return true;
}

} // namespace Filmmaker::PostPassShared
