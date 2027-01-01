#define NOMINMAX
#include "PostPassShared.h"

#include "OwnShaderCreationScope.h"
#include "RenderPrivateTextureScope.h"
#include "../Debug/MvmDebugLog.h"
#include "../Environment/EnvironmentShaderCompiler.h"

#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>

namespace Filmmaker::PostPassShared {

using Microsoft::WRL::ComPtr;

namespace {

constexpr unsigned kIdleEvictFrames = 120;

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

struct ColorSlot {
	ComPtr<ID3D11Texture2D> tex;
	ComPtr<ID3D11ShaderResourceView> srv;
	UINT width = 0;
	UINT height = 0;
	UINT mipLevels = 0;
	DXGI_FORMAT texFormat = DXGI_FORMAT_UNKNOWN;
	DXGI_FORMAT srvFormat = DXGI_FORMAT_UNKNOWN;
	uint64_t cachedFrameId = 0;
	uint64_t cachedWriteGen = 0;
	ID3D11Texture2D* cachedSrc = nullptr;
	unsigned idleFrames = 0;

	void Reset() {
		tex.Reset();
		srv.Reset();
		width = height = mipLevels = 0;
		texFormat = srvFormat = DXGI_FORMAT_UNKNOWN;
		cachedFrameId = 0;
		cachedWriteGen = 0;
		cachedSrc = nullptr;
		idleFrames = 0;
	}
};

struct State {
	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> deferredCtx;
	ComPtr<ID3D11VertexShader> fullscreenVs;
	ComPtr<ID3D11RasterizerState> raster;
	ComPtr<ID3D11DepthStencilState> dsOff;
	ComPtr<ID3D11BlendState> blendOpaque;
	ComPtr<ID3D11BlendState> blendAlpha;
	ComPtr<ID3D11SamplerState> linearClamp;
	ComPtr<ID3D11SamplerState> pointClamp;

	ComPtr<ID3D11Texture2D> depthCopy;
	ComPtr<ID3D11ShaderResourceView> depthSrv;
	D3D11_TEXTURE2D_DESC depthDesc{};
	unsigned depthIdleFrames = 0;

	ColorSlot colorFlat;
	ColorSlot colorMipped;

	uint64_t frameId = 1;
	uint64_t sceneColorWriteGen = 1;
	uint64_t cachedFrameId = 0;
	ID3D11DepthStencilView* cachedDsv = nullptr;
	UINT cachedDepthW = 0;
	UINT cachedDepthH = 0;
	bool cachedDepthMsaa = false;
	bool commonFailed = false;
} g; // render thread only

ComPtr<ID3DBlob> g_vsBlob;
bool g_vsCompileTried = false;

void ResetTransientTargets() {
	g.depthCopy.Reset();
	g.depthSrv.Reset();
	g.depthDesc = {};
	g.depthIdleFrames = 0;
	g.cachedFrameId = 0;
	g.cachedDsv = nullptr;
	g.cachedDepthW = 0;
	g.cachedDepthH = 0;
	g.cachedDepthMsaa = false;
	g.colorFlat.Reset();
	g.colorMipped.Reset();
}

void ResetDeviceObjects(ID3D11Device* device) {
	ResetTransientTargets();
	g.deferredCtx.Reset();
	g.fullscreenVs.Reset();
	g.raster.Reset();
	g.dsOff.Reset();
	g.blendOpaque.Reset();
	g.blendAlpha.Reset();
	g.linearClamp.Reset();
	g.pointClamp.Reset();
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
		nullptr, "VS", "vs_5_0", D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
		&g_vsBlob, &err);
	if (FAILED(hr) || !g_vsBlob) {
		MvmDebugLog_LinefAlways("postpass.shared", "fullscreen VS compile failed: %s",
			err ? static_cast<const char*>(err->GetBufferPointer()) : "compiler unavailable");
		g_vsBlob.Reset();
		return false;
	}
	return true;
}

bool EnsureColorSlot(ID3D11Device* device, ColorSlot& slot, UINT width, UINT height,
	DXGI_FORMAT storageFmt, DXGI_FORMAT viewFmt, bool needMips) {
	UINT levels = 1;
	if (needMips) {
		for (UINT s = (std::max)(width, height); s > 1; s >>= 1) ++levels;
		levels = (std::min)(levels, 9u);
	}

	const bool texMatch = slot.tex && slot.width == width && slot.height == height
		&& slot.mipLevels == levels && slot.texFormat == storageFmt;
	if (!texMatch) {
		slot.Reset();
		RenderPrivateTextureScope priv;
		D3D11_TEXTURE2D_DESC td{};
		td.Width = width;
		td.Height = height;
		td.MipLevels = levels;
		td.ArraySize = 1;
		td.Format = storageFmt;
		td.SampleDesc.Count = 1;
		td.SampleDesc.Quality = 0;
		td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
		td.MiscFlags = needMips ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0;
		if (FAILED(device->CreateTexture2D(&td, nullptr, &slot.tex)) || !slot.tex) {
			slot.Reset();
			return false;
		}
		slot.width = width;
		slot.height = height;
		slot.mipLevels = levels;
		slot.texFormat = storageFmt;
	}

	if (!slot.srv || slot.srvFormat != viewFmt) {
		slot.srv.Reset();
		D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
		sd.Format = viewFmt;
		sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		sd.Texture2D.MostDetailedMip = 0;
		sd.Texture2D.MipLevels = levels;
		if (FAILED(device->CreateShaderResourceView(slot.tex.Get(), &sd, &slot.srv)) || !slot.srv) {
			slot.srvFormat = DXGI_FORMAT_UNKNOWN;
			return false;
		}
		slot.srvFormat = viewFmt;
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

DXGI_FORMAT TypelessColorFormat(DXGI_FORMAT format) {
	switch (format) {
	case DXGI_FORMAT_R8G8B8A8_TYPELESS:
	case DXGI_FORMAT_R8G8B8A8_UNORM:
	case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return DXGI_FORMAT_R8G8B8A8_TYPELESS;
	case DXGI_FORMAT_B8G8R8A8_TYPELESS:
	case DXGI_FORMAT_B8G8R8A8_UNORM:
	case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_TYPELESS;
	case DXGI_FORMAT_B8G8R8X8_TYPELESS:
	case DXGI_FORMAT_B8G8R8X8_UNORM:
	case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8X8_TYPELESS;
	case DXGI_FORMAT_R10G10B10A2_TYPELESS:
	case DXGI_FORMAT_R10G10B10A2_UNORM: return DXGI_FORMAT_R10G10B10A2_TYPELESS;
	case DXGI_FORMAT_R16G16B16A16_TYPELESS:
	case DXGI_FORMAT_R16G16B16A16_FLOAT: return DXGI_FORMAT_R16G16B16A16_TYPELESS;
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

void OnResize() {
	ResetTransientTargets();
}

void BeginFrame() {
	if (g.depthCopy && g.cachedFrameId != g.frameId) {
		if (++g.depthIdleFrames >= kIdleEvictFrames) {
			g.depthCopy.Reset();
			g.depthSrv.Reset();
			g.depthDesc = {};
			g.depthIdleFrames = 0;
		}
	}
	if (g.colorFlat.tex && g.colorFlat.cachedFrameId != g.frameId) {
		if (++g.colorFlat.idleFrames >= kIdleEvictFrames)
			g.colorFlat.Reset();
	}
	if (g.colorMipped.tex && g.colorMipped.cachedFrameId != g.frameId) {
		if (++g.colorMipped.idleFrames >= kIdleEvictFrames)
			g.colorMipped.Reset();
	}
	++g.frameId;
	if (g.frameId == 0) g.frameId = 1;
	++g.sceneColorWriteGen;
	if (g.sceneColorWriteGen == 0) g.sceneColorWriteGen = 1;
	g.cachedDsv = nullptr;
	g.colorFlat.cachedSrc = nullptr;
	g.colorMipped.cachedSrc = nullptr;
}

void EndPresent(bool beforeUiRan) {
	if (!beforeUiRan) {
		BeginFrame();
		return;
	}
	++g.sceneColorWriteGen;
	if (g.sceneColorWriteGen == 0) g.sceneColorWriteGen = 1;
	g.cachedDsv = nullptr;
	g.colorFlat.cachedSrc = nullptr;
	g.colorMipped.cachedSrc = nullptr;
}

void InvalidateSceneColor() {
	++g.sceneColorWriteGen;
	if (g.sceneColorWriteGen == 0) g.sceneColorWriteGen = 1;
	g.colorFlat.cachedSrc = nullptr;
	g.colorMipped.cachedSrc = nullptr;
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
		Filmmaker::Render::ScopedOwnShaderCreation ownShaderScope;
		D3D11_RASTERIZER_DESC rd{};
		rd.FillMode = D3D11_FILL_SOLID;
		rd.CullMode = D3D11_CULL_NONE;
		rd.DepthClipEnable = TRUE;

		D3D11_DEPTH_STENCIL_DESC dd{};
		dd.DepthEnable = FALSE;
		dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;

		D3D11_BLEND_DESC bd{};
		bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;

		D3D11_BLEND_DESC abd{};
		abd.RenderTarget[0].BlendEnable = TRUE;
		abd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
		abd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
		abd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
		abd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
		abd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
		abd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
		abd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;

		D3D11_SAMPLER_DESC sd{};
		sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		sd.MaxLOD = D3D11_FLOAT32_MAX;

		D3D11_SAMPLER_DESC psd = sd;
		psd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;

		const bool ok =
			SUCCEEDED(device->CreateVertexShader(g_vsBlob->GetBufferPointer(), g_vsBlob->GetBufferSize(), nullptr, &g.fullscreenVs))
			&& SUCCEEDED(device->CreateRasterizerState(&rd, &g.raster))
			&& SUCCEEDED(device->CreateDepthStencilState(&dd, &g.dsOff))
			&& SUCCEEDED(device->CreateBlendState(&bd, &g.blendOpaque))
			&& SUCCEEDED(device->CreateBlendState(&abd, &g.blendAlpha))
			&& SUCCEEDED(device->CreateSamplerState(&sd, &g.linearClamp))
			&& SUCCEEDED(device->CreateSamplerState(&psd, &g.pointClamp));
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
	out.blendAlpha = g.blendAlpha.Get();
	out.linearClamp = g.linearClamp.Get();
	out.pointClamp = g.pointClamp.Get();
	return true;
}

ID3D11DeviceContext* SharedDeferredContext(ID3D11Device* device) {
	if (!device) return nullptr;
	if (g.device.Get() != device) ResetDeviceObjects(device);
	if (!g.deferredCtx) {
		if (FAILED(device->CreateDeferredContext(0, &g.deferredCtx)))
			g.deferredCtx.Reset();
	}
	return g.deferredCtx.Get();
}

bool ResolveTargetInfo(ID3D11RenderTargetView* target, ID3D11Texture2D** outTex,
	D3D11_TEXTURE2D_DESC& outDesc, DXGI_FORMAT& outViewFormat) {
	if (outTex) *outTex = nullptr;
	outDesc = {};
	outViewFormat = DXGI_FORMAT_UNKNOWN;
	if (!target) return false;

	ID3D11Resource* res = nullptr;
	target->GetResource(&res);
	if (!res) return false;
	ID3D11Texture2D* tex = nullptr;
	const HRESULT hr = res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&tex));
	res->Release();
	if (FAILED(hr) || !tex) return false;

	tex->GetDesc(&outDesc);
	D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
	target->GetDesc(&rtvDesc);
	outViewFormat = rtvDesc.Format != DXGI_FORMAT_UNKNOWN ? rtvDesc.Format : TypedColorFormat(outDesc.Format);

	if (outTex) *outTex = tex;
	else tex->Release();
	return true;
}

bool AcquireDepthCopy(ID3D11Device* device, ID3D11DeviceContext* immediate,
	ID3D11DepthStencilView* dsv, DepthCopyView& out) {
	if (!device || !immediate || !dsv) return false;
	if (g.device.Get() != device) ResetDeviceObjects(device);

	if (g.depthSrv && g.cachedFrameId == g.frameId && g.cachedDsv == dsv) {
		g.depthIdleFrames = 0;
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
	g.depthIdleFrames = 0;

	out.srv = g.depthSrv.Get();
	out.width = d.Width;
	out.height = d.Height;
	out.isMsaa = isMsaa;
	return true;
}

bool AcquireColorCopyFromTexture(ID3D11Device* device, ID3D11DeviceContext* copyCtx,
	ID3D11Texture2D* srcTex, const D3D11_TEXTURE2D_DESC& srcDesc, DXGI_FORMAT viewFormat,
	ColorCopyView& out, bool needMips, bool forceRefresh) {
	if (!device || !copyCtx || !srcTex || srcDesc.Width == 0 || srcDesc.Height == 0) return false;
	if (g.device.Get() != device) ResetDeviceObjects(device);

	const DXGI_FORMAT typedFmt = TypedColorFormat(viewFormat != DXGI_FORMAT_UNKNOWN ? viewFormat : srcDesc.Format);
	const DXGI_FORMAT storageFmt = TypelessColorFormat(srcDesc.Format);
	if (typedFmt == DXGI_FORMAT_UNKNOWN || storageFmt == DXGI_FORMAT_UNKNOWN) return false;

	ColorSlot& slot = needMips ? g.colorMipped : g.colorFlat;
	const bool isImmediate = (copyCtx->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE);

	if (isImmediate && !forceRefresh && slot.tex && slot.srv
		&& slot.cachedFrameId == g.frameId && slot.cachedWriteGen == g.sceneColorWriteGen
		&& slot.cachedSrc == srcTex && slot.width == srcDesc.Width && slot.height == srcDesc.Height
		&& slot.texFormat == storageFmt && slot.srvFormat == typedFmt) {
		slot.idleFrames = 0;
		out.tex = slot.tex.Get();
		out.srv = slot.srv.Get();
		out.width = slot.width;
		out.height = slot.height;
		out.mipLevels = slot.mipLevels;
		out.format = slot.texFormat;
		out.viewFormat = slot.srvFormat;
		return true;
	}

	if (!EnsureColorSlot(device, slot, srcDesc.Width, srcDesc.Height, storageFmt, typedFmt, needMips))
		return false;

	if (srcDesc.SampleDesc.Count > 1) {
		copyCtx->ResolveSubresource(slot.tex.Get(), 0, srcTex, 0, typedFmt);
	} else if (slot.mipLevels > 1 || srcDesc.MipLevels != 1) {
		copyCtx->CopySubresourceRegion(slot.tex.Get(), 0, 0, 0, 0, srcTex, 0, nullptr);
	} else {
		copyCtx->CopyResource(slot.tex.Get(), srcTex);
	}
	if (needMips)
		copyCtx->GenerateMips(slot.srv.Get());

	slot.idleFrames = 0;
	if (isImmediate) {
		slot.cachedFrameId = g.frameId;
		slot.cachedWriteGen = g.sceneColorWriteGen;
		slot.cachedSrc = srcTex;
	} else {
		// Deferred context has not executed yet; mark frame touched so idle timer resets,
		// without exposing an unexecuted copy to other immediate-context callers.
		slot.cachedFrameId = g.frameId;
		slot.cachedSrc = nullptr;
	}

	out.tex = slot.tex.Get();
	out.srv = slot.srv.Get();
	out.width = slot.width;
	out.height = slot.height;
	out.mipLevels = slot.mipLevels;
	out.format = slot.texFormat;
	out.viewFormat = slot.srvFormat;
	return true;
}

bool AcquireColorCopy(ID3D11Device* device, ID3D11DeviceContext* copyCtx,
	ID3D11RenderTargetView* target, ColorCopyView& out,
	bool needMips, bool forceRefresh) {
	ID3D11Texture2D* srcTex = nullptr;
	D3D11_TEXTURE2D_DESC srcDesc{};
	DXGI_FORMAT viewFmt = DXGI_FORMAT_UNKNOWN;
	if (!ResolveTargetInfo(target, &srcTex, srcDesc, viewFmt) || !srcTex)
		return false;
	const bool ok = AcquireColorCopyFromTexture(device, copyCtx, srcTex, srcDesc, viewFmt, out, needMips, forceRefresh);
	srcTex->Release();
	return ok;
}

} // namespace Filmmaker::PostPassShared
