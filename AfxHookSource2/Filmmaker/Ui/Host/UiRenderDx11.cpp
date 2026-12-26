// The native UI's D3D11 renderer. See UiRenderDx11.h.

#include "UiRenderDx11.h"

#include "../UiDraw.h"
#include "../../Debug/MvmDebugLog.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "../../Environment/EnvironmentShaderCompiler.h"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <string>
#include <thread>

static_assert(sizeof(ImDrawIdx) == 4, "the native UI draws with 32-bit indices (Ui/UiImConfig.h)");

namespace Filmmaker {
namespace Ui {

namespace {

template <class T> void SafeRelease(T*& p) {
	if (p) { p->Release(); p = nullptr; }
}

// One source, eight entry points. Everything works in the back buffer's own encoding (as the game
// stored it), like a browser's backdrop-filter, so the UI's sRGB colours blend as designed.
const char kShaderSource[] = R"HLSL(
cbuffer Cb : register(b0) {
	float4x4 proj;
	float4 p0;       // PsDown: source uv rect (u0 v0 u1 v1). PsBlur: texel size (xy), direction (zw). PsBackdrop/PsCopy: uv scale (xy)
	float4 p1;       // PsDown: source texel size (xy). PsBlur: center weight (x), pair count (y)
	float4 p2;       // PsBlur: uv clamp (minX, minY, maxX, maxY) for high-water-mark blur targets
	float4 taps[12]; // PsBlur: precomputed bilinear pairs (offset in texels, combined weight, 0, 0)
};
Texture2D tex0 : register(t0);
SamplerState smp : register(s0);

struct VsIn { float2 pos : POSITION; float2 uv : TEXCOORD0; float4 col : COLOR0; };
struct PsIn { float4 pos : SV_POSITION; float4 col : COLOR0; float2 uv : TEXCOORD0; };

PsIn VsUi(VsIn i) {
	PsIn o;
	o.pos = mul(proj, float4(i.pos.xy, 0.0, 1.0));
	o.col = i.col;
	o.uv = i.uv;
	return o;
}
float4 PsRgba(PsIn i) : SV_Target { return i.col * tex0.Sample(smp, i.uv); }
float4 PsAlpha(PsIn i) : SV_Target { return float4(i.col.rgb, i.col.a * tex0.Sample(smp, i.uv).r); }
float4 PsBackdrop(PsIn i) : SV_Target { return i.col * tex0.Sample(smp, clamp(i.uv * p0.xy, p2.xy, p2.zw)); }

PsIn VsFull(uint id : SV_VertexID) {
	PsIn o;
	float2 uv = float2((id << 1) & 2, id & 2);
	o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
	o.col = float4(1.0, 1.0, 1.0, 1.0);
	o.uv = uv;
	return o;
}
// A quarter-size copy: four bilinear taps cover the 4x4 source texels under each target pixel.
float4 PsDown(PsIn i) : SV_Target {
	float2 uv = lerp(p0.xy, p0.zw, i.uv);
	float2 t = p1.xy;
	float3 c = tex0.SampleLevel(smp, uv + float2(-t.x, -t.y), 0).rgb
		+ tex0.SampleLevel(smp, uv + float2(t.x, -t.y), 0).rgb
		+ tex0.SampleLevel(smp, uv + float2(-t.x, t.y), 0).rgb
		+ tex0.SampleLevel(smp, uv + float2(t.x, t.y), 0).rgb;
	return float4(c * 0.25, 1.0);
}
// Plain 1-tap copy inside the active sub-region (used for hole fill and history easing).
float4 PsCopy(PsIn i) : SV_Target {
	return float4(tex0.SampleLevel(smp, i.uv * p0.xy, 0).rgb, 1.0);
}
// Exact separable gaussian using CPU-precomputed weights and bilinear paired taps (0 GPU exp() calls,
// half the texture fetches, bit-identical kernel to summing exp(-k^2/(2*sigma^2)) over -R..R).
float4 PsBlur(PsIn i) : SV_Target {
	float2 uv = i.uv * p0.xy; // maps [0,1] across active subrect into high-water-mark target UV
	float2 stepUv = p0.zw;    // texel size * direction (already scaled by 1/allocW, 1/allocH)
	int pairs = (int)p1.y;
	float3 sum = tex0.SampleLevel(smp, clamp(uv, p2.xy, p2.zw), 0).rgb * p1.x;
	[loop] for (int k = 0; k < pairs; ++k) {
		float2 off = stepUv * taps[k].x;
		float w = taps[k].y;
		sum += (tex0.SampleLevel(smp, clamp(uv + off, p2.xy, p2.zw), 0).rgb
			+ tex0.SampleLevel(smp, clamp(uv - off, p2.xy, p2.zw), 0).rgb) * w;
	}
	return float4(sum, 1.0);
}
)HLSL";

enum ShaderId { kVsUi = 0, kPsRgba, kPsAlpha, kPsBackdrop, kVsFull, kPsDown, kPsCopy, kPsBlur, kShaderCount };
const char* const kEntry[kShaderCount] = { "VsUi", "PsRgba", "PsAlpha", "PsBackdrop", "VsFull", "PsDown", "PsCopy", "PsBlur" };
const char* const kTarget[kShaderCount] = { "vs_5_0", "ps_5_0", "ps_5_0", "ps_5_0", "vs_5_0", "ps_5_0", "ps_5_0", "ps_5_0" };

// Bytecode does not depend on the device, so it is compiled once per process, off the render thread.
struct CompiledShaders {
	std::atomic<int> state{ 0 }; // 0 not started, 1 compiling, 2 ready, 3 failed
	ID3DBlob* blobs[kShaderCount] = {};
	std::string error;
	double ms = 0.0;

	void Start() {
		int expected = 0;
		if (!state.compare_exchange_strong(expected, 1)) return;
		std::thread([this]() {
			const unsigned long long t0 = GetTickCount64();
			HMODULE library = Environment::EnvironmentShaderCompiler();
			pD3DCompile compile = library ? reinterpret_cast<pD3DCompile>(GetProcAddress(library, "D3DCompile")) : nullptr;
			if (!compile) {
				error = "d3dcompiler_47 is not available";
				state.store(3);
				return;
			}
			for (int i = 0; i < kShaderCount; ++i) {
				ID3DBlob* code = nullptr;
				ID3DBlob* errors = nullptr;
				const HRESULT hr = compile(kShaderSource, sizeof(kShaderSource) - 1, "NativeUi.hlsl", nullptr, nullptr,
					kEntry[i], kTarget[i], D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
				if (FAILED(hr) || !code) {
					error = std::string(kEntry[i]) + ": " + (errors ? (const char*)errors->GetBufferPointer() : "compile failed");
					SafeRelease(errors);
					SafeRelease(code);
					state.store(3);
					return;
				}
				SafeRelease(errors);
				blobs[i] = code;
			}
			ms = (double)(GetTickCount64() - t0);
			state.store(2);
		}).detach();
	}
};

CompiledShaders& Shaders() {
	static CompiledShaders s;
	return s;
}

DXGI_FORMAT TypedFormat(DXGI_FORMAT f) {
	switch (f) {
	case DXGI_FORMAT_R8G8B8A8_TYPELESS: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return DXGI_FORMAT_R8G8B8A8_UNORM;
	case DXGI_FORMAT_B8G8R8A8_TYPELESS: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_UNORM;
	case DXGI_FORMAT_B8G8R8X8_TYPELESS: case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8X8_UNORM;
	case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
	case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
	default: return f;
	}
}

DXGI_FORMAT TypelessFormat(DXGI_FORMAT f) {
	switch (f) {
	case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return DXGI_FORMAT_R8G8B8A8_TYPELESS;
	case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_TYPELESS;
	case DXGI_FORMAT_B8G8R8X8_UNORM: case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8X8_TYPELESS;
	case DXGI_FORMAT_R10G10B10A2_UNORM: return DXGI_FORMAT_R10G10B10A2_TYPELESS;
	case DXGI_FORMAT_R16G16B16A16_FLOAT: return DXGI_FORMAT_R16G16B16A16_TYPELESS;
	default: return f;
	}
}

// Why a present went out without the UI on it (render thread only). A skipped present after a drawn
// one is a frame with no editor on screen: a flash. Logged as it happens (throttled) and as a
// per-second tally, so a flicker report can be matched to a reason.
enum SkipReason { kSkipNoDevice = 0, kSkipEmpty, kSkipStale, kSkipPipeline, kSkipBackBuffer, kSkipRtv, kSkipBuffers,
	kSkipNoBackdrop, kSkipCount };
const char* const kSkipName[kSkipCount] = { "no-device", "empty", "stale", "pipeline", "backbuffer", "rtv", "buffers",
	"no-backdrop" };
struct SkipProbe {
	unsigned counts[kSkipCount] = {};
	unsigned drawn = 0, blurRecreated = 0, flashes = 0;
	bool lastDrew = false;
	unsigned long long lastSummaryMs = 0, lastFlashLogMs = 0;
	unsigned flashLogsThisSecond = 0;

	void Skip(SkipReason why) {
		++counts[why];
		// "empty" while the UI is closed is the normal idle state, not a flash.
		if (lastDrew && why != kSkipEmpty && MvmDebugLog_Active()) {
			++flashes;
			const unsigned long long now = GetTickCount64();
			if (now - lastFlashLogMs >= 1000) { lastFlashLogMs = now; flashLogsThisSecond = 0; }
			if (flashLogsThisSecond++ < 10)
				MvmDebugLog_Linef("nativeui.flash", "present without the UI after a drawn one: %s", kSkipName[why]);
		}
		if (why != kSkipNoBackdrop) lastDrew = false;
		Summary();
	}
	void Drew() { ++drawn; lastDrew = true; Summary(); }
	void Summary() {
		const unsigned long long now = GetTickCount64();
		if (now - lastSummaryMs < 1000) return;
		lastSummaryMs = now;
		unsigned skipped = 0;
		for (int i = 0; i < kSkipCount; ++i) skipped += (i == kSkipEmpty ? 0 : counts[i]);
		if (MvmDebugLog_Active() && (skipped || blurRecreated))
			MvmDebugLog_Linef("nativeui.skip", "last second: drawn=%u flashes=%u blurRecreated=%u | stale=%u pipeline=%u backbuffer=%u "
				"rtv=%u buffers=%u noBackdrop=%u noDevice=%u empty=%u", drawn, flashes, blurRecreated, counts[kSkipStale],
				counts[kSkipPipeline], counts[kSkipBackBuffer], counts[kSkipRtv], counts[kSkipBuffers], counts[kSkipNoBackdrop],
				counts[kSkipNoDevice], counts[kSkipEmpty]);
		for (unsigned& c : counts) c = 0;
		drawn = blurRecreated = flashes = 0;
	}
};
SkipProbe g_skip;

struct Constants {
	float proj[4][4];
	float p0[4];
	float p1[4];
	float p2[4];
	float taps[12][4];
};

// Precomputes normalized symmetric bilinear-paired Gaussian taps on CPU (0 GPU exp() calls, exact).
void FillGaussianTaps(float sigma, int radius, Constants& c) {
	radius = std::clamp(radius, 0, 24);
	double w[25] = {};
	const double inv2s2 = 1.0 / (2.0 * (double)sigma * (double)sigma);
	w[0] = 1.0;
	double wsum = 1.0;
	for (int k = 1; k <= radius; ++k) {
		w[k] = std::exp(-(double)(k * k) * inv2s2);
		wsum += 2.0 * w[k];
	}
	const double norm = 1.0 / wsum;
	c.p1[0] = (float)(w[0] * norm);
	int pairs = 0;
	for (int k = 1; k <= radius && pairs < 12; k += 2) {
		const double wa = w[k] * norm;
		const double wb = (k + 1 <= radius) ? w[k + 1] * norm : 0.0;
		const double ws = wa + wb;
		const double off = ws > 0.0 ? ((double)k * wa + (double)(k + 1) * wb) / ws : (double)k;
		c.taps[pairs][0] = (float)off;
		c.taps[pairs][1] = (float)ws;
		c.taps[pairs][2] = 0.0f;
		c.taps[pairs][3] = 0.0f;
		++pairs;
	}
	c.p1[1] = (float)pairs;
}

UINT Align64(UINT v) { return std::max(64u, (v + 63u) & ~63u); }

// Everything the renderer sets, saved before and put back after (imgui_impl_dx11's list, plus the
// render targets, the PS constant buffer and the hull and domain stages, which this renderer also
// binds or clears).
struct StateBackup {
	UINT scissorCount = 0, viewportCount = 0;
	D3D11_RECT scissors[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
	D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
	ID3D11RasterizerState* rs = nullptr;
	ID3D11BlendState* blend = nullptr;
	FLOAT blendFactor[4] = {};
	UINT sampleMask = 0;
	UINT stencilRef = 0;
	ID3D11DepthStencilState* depth = nullptr;
	ID3D11ShaderResourceView* psSrv = nullptr;
	ID3D11SamplerState* psSampler = nullptr;
	ID3D11PixelShader* ps = nullptr;
	ID3D11VertexShader* vs = nullptr;
	ID3D11GeometryShader* gs = nullptr;
	ID3D11HullShader* hs = nullptr;
	ID3D11DomainShader* ds = nullptr;
	UINT psInstCount = 0, vsInstCount = 0, gsInstCount = 0, hsInstCount = 0, dsInstCount = 0;
	ID3D11ClassInstance* psInst[256] = {};
	ID3D11ClassInstance* vsInst[256] = {};
	ID3D11ClassInstance* gsInst[256] = {};
	ID3D11ClassInstance* hsInst[256] = {};
	ID3D11ClassInstance* dsInst[256] = {};
	D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
	ID3D11Buffer* ib = nullptr;
	ID3D11Buffer* vb = nullptr;
	ID3D11Buffer* vsCb = nullptr;
	ID3D11Buffer* psCb = nullptr;
	UINT ibOffset = 0, vbStride = 0, vbOffset = 0;
	DXGI_FORMAT ibFormat = DXGI_FORMAT_UNKNOWN;
	ID3D11InputLayout* layout = nullptr;
	ID3D11RenderTargetView* rtv[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
	ID3D11DepthStencilView* dsv = nullptr;

	void Save(ID3D11DeviceContext* c) {
		scissorCount = viewportCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
		c->RSGetScissorRects(&scissorCount, scissors);
		c->RSGetViewports(&viewportCount, viewports);
		c->RSGetState(&rs);
		c->OMGetBlendState(&blend, blendFactor, &sampleMask);
		c->OMGetDepthStencilState(&depth, &stencilRef);
		c->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtv, &dsv);
		c->PSGetShaderResources(0, 1, &psSrv);
		c->PSGetSamplers(0, 1, &psSampler);
		psInstCount = vsInstCount = gsInstCount = hsInstCount = dsInstCount = 256;
		c->PSGetShader(&ps, psInst, &psInstCount);
		c->VSGetShader(&vs, vsInst, &vsInstCount);
		c->GSGetShader(&gs, gsInst, &gsInstCount);
		c->HSGetShader(&hs, hsInst, &hsInstCount);
		c->DSGetShader(&ds, dsInst, &dsInstCount);
		c->VSGetConstantBuffers(0, 1, &vsCb);
		c->PSGetConstantBuffers(0, 1, &psCb);
		c->IAGetPrimitiveTopology(&topology);
		c->IAGetIndexBuffer(&ib, &ibFormat, &ibOffset);
		c->IAGetVertexBuffers(0, 1, &vb, &vbStride, &vbOffset);
		c->IAGetInputLayout(&layout);
	}

	void Restore(ID3D11DeviceContext* c) {
		c->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtv, dsv);
		for (ID3D11RenderTargetView*& v : rtv) SafeRelease(v);
		SafeRelease(dsv);
		c->RSSetScissorRects(scissorCount, scissors);
		c->RSSetViewports(viewportCount, viewports);
		c->RSSetState(rs); SafeRelease(rs);
		c->OMSetBlendState(blend, blendFactor, sampleMask); SafeRelease(blend);
		c->OMSetDepthStencilState(depth, stencilRef); SafeRelease(depth);
		c->PSSetShaderResources(0, 1, &psSrv); SafeRelease(psSrv);
		c->PSSetSamplers(0, 1, &psSampler); SafeRelease(psSampler);
		c->PSSetShader(ps, psInst, psInstCount); SafeRelease(ps);
		for (UINT i = 0; i < psInstCount; ++i) SafeRelease(psInst[i]);
		c->VSSetShader(vs, vsInst, vsInstCount); SafeRelease(vs);
		for (UINT i = 0; i < vsInstCount; ++i) SafeRelease(vsInst[i]);
		c->GSSetShader(gs, gsInst, gsInstCount); SafeRelease(gs);
		for (UINT i = 0; i < gsInstCount; ++i) SafeRelease(gsInst[i]);
		c->HSSetShader(hs, hsInst, hsInstCount); SafeRelease(hs);
		for (UINT i = 0; i < hsInstCount; ++i) SafeRelease(hsInst[i]);
		c->DSSetShader(ds, dsInst, dsInstCount); SafeRelease(ds);
		for (UINT i = 0; i < dsInstCount; ++i) SafeRelease(dsInst[i]);
		c->VSSetConstantBuffers(0, 1, &vsCb); SafeRelease(vsCb);
		c->PSSetConstantBuffers(0, 1, &psCb); SafeRelease(psCb);
		c->IASetPrimitiveTopology(topology);
		c->IASetIndexBuffer(ib, ibFormat, ibOffset); SafeRelease(ib);
		c->IASetVertexBuffers(0, 1, &vb, &vbStride, &vbOffset); SafeRelease(vb);
		c->IASetInputLayout(layout); SafeRelease(layout);
	}
};

} // namespace

struct Renderer::Impl {
	ID3D11Device* device = nullptr;
	ID3D11DeviceContext* ctx = nullptr;

	ID3D11VertexShader* vsUi = nullptr;
	ID3D11VertexShader* vsFull = nullptr;
	ID3D11PixelShader* psRgba = nullptr;
	ID3D11PixelShader* psAlpha = nullptr;
	ID3D11PixelShader* psBackdrop = nullptr;
	ID3D11PixelShader* psDown = nullptr;
	ID3D11PixelShader* psCopy = nullptr;
	ID3D11PixelShader* psBlur = nullptr;
	ID3D11InputLayout* layout = nullptr;
	ID3D11Buffer* cb = nullptr;
	ID3D11Buffer* vb = nullptr;
	ID3D11Buffer* ib = nullptr;
	int vbSize = 0, ibSize = 0;
	ID3D11BlendState* blend = nullptr;
	ID3D11BlendState* blendOpaque = nullptr;
	ID3D11RasterizerState* raster = nullptr;
	ID3D11DepthStencilState* depthOff = nullptr;
	ID3D11SamplerState* sampler = nullptr;
	ID3D11ShaderResourceView* white = nullptr;
	bool pipelineReady = false;
	bool pipelineFailed = false;

	ID3D11ShaderResourceView* font = nullptr;
	uint64_t fontVersion = 0;
	struct Image { ID3D11ShaderResourceView* srv = nullptr; uint64_t version = 0; };
	std::unordered_map<uint64_t, Image> images;
	struct Kept {
		ID3D11Texture2D* tex = nullptr;
		ID3D11RenderTargetView* rtv = nullptr;
		ID3D11ShaderResourceView* srv = nullptr;
		int w = 0, h = 0;
		void Release() { SafeRelease(srv); SafeRelease(rtv); SafeRelease(tex); w = h = 0; }
	};
	std::unordered_map<uint64_t, Kept> shots;
	uint64_t lastShot = 0;
	uint64_t texVersion = 0;

	// The backdrop: the back buffer copied whole, then shrunk and blurred between two targets
	// ([0], [1]). [2] is the running average the panels sample: the blur eased toward over about a
	// sixth of a second, so a muzzle flash, a flashbang or a cut does not flash every panel with it.
	static constexpr int kBlurTargets = 3;
	static constexpr int kHistory = 2;
	ID3D11Texture2D* copyTex = nullptr;
	ID3D11ShaderResourceView* copySrv = nullptr;
	D3D11_TEXTURE2D_DESC copyDesc = {};
	ID3D11Texture2D* blurTex[kBlurTargets] = {};
	ID3D11RenderTargetView* blurRtv[kBlurTargets] = {};
	ID3D11ShaderResourceView* blurSrv[kBlurTargets] = {};
	UINT blurAllocW = 0, blurAllocH = 0; // high-water-mark RT dimensions (64-px granularity)
	UINT blurW = 0, blurH = 0;           // active sub-region dimensions this frame
	ID3D11BlendState* blendHistory = nullptr; // src * factor + dest * (1 - factor)
	bool historyValid = false;
	LARGE_INTEGER historyAt = {};

	StateBackup backup;

	// Logging: what was last reported, so a line is written only on a change.
	UINT loggedW = 0, loggedH = 0;
	DXGI_FORMAT loggedFormat = DXGI_FORMAT_UNKNOWN;
	int loggedRect[4] = { -1, -1, -1, -1 };

	void ReleaseBackdrop() {
		SafeRelease(copySrv);
		SafeRelease(copyTex);
		copyDesc = {};
		for (int i = 0; i < kBlurTargets; ++i) { SafeRelease(blurSrv[i]); SafeRelease(blurRtv[i]); SafeRelease(blurTex[i]); }
		blurAllocW = blurAllocH = 0;
		blurW = blurH = 0;
		historyValid = false;
	}

	void ReleaseAll() {
		ReleaseBackdrop();
		SafeRelease(blendHistory);
		SafeRelease(font);
		fontVersion = 0;
		for (auto& kv : images) SafeRelease(kv.second.srv);
		images.clear();
		for (auto& kv : shots) kv.second.Release();
		shots.clear();
		texVersion = 0;
		SafeRelease(white);
		SafeRelease(sampler);
		SafeRelease(depthOff);
		SafeRelease(raster);
		SafeRelease(blendOpaque);
		SafeRelease(blend);
		SafeRelease(ib);
		SafeRelease(vb);
		vbSize = ibSize = 0;
		SafeRelease(cb);
		SafeRelease(layout);
		SafeRelease(psBlur);
		SafeRelease(psCopy);
		SafeRelease(psDown);
		SafeRelease(psBackdrop);
		SafeRelease(psAlpha);
		SafeRelease(psRgba);
		SafeRelease(vsFull);
		SafeRelease(vsUi);
		pipelineReady = false;
		pipelineFailed = false;
		SafeRelease(ctx);
		SafeRelease(device);
		loggedW = loggedH = 0;
		loggedFormat = DXGI_FORMAT_UNKNOWN;
	}

	ID3D11ShaderResourceView* MakeTexture(const void* pixels, int w, int h, DXGI_FORMAT format, int bytesPerPixel) {
		if (!device || !pixels || w <= 0 || h <= 0) return nullptr;
		D3D11_TEXTURE2D_DESC d = {};
		d.Width = (UINT)w; d.Height = (UINT)h; d.MipLevels = 1; d.ArraySize = 1; d.Format = format;
		d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_IMMUTABLE; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		D3D11_SUBRESOURCE_DATA init = {};
		init.pSysMem = pixels;
		init.SysMemPitch = (UINT)(w * bytesPerPixel);
		ID3D11Texture2D* tex = nullptr;
		if (FAILED(device->CreateTexture2D(&d, &init, &tex)) || !tex) return nullptr;
		ID3D11ShaderResourceView* srv = nullptr;
		device->CreateShaderResourceView(tex, nullptr, &srv);
		tex->Release();
		return srv;
	}

	// States, buffers and shaders. False until the bytecode is ready (compiled on another thread).
	bool EnsurePipeline() {
		if (pipelineReady) return true;
		if (pipelineFailed) return false;
		CompiledShaders& sh = Shaders();
		sh.Start();
		const int state = sh.state.load();
		if (state == 3) {
			pipelineFailed = true;
			MvmDebugLog_LinefAlways("nativeui.render", "shader compile failed: %s", sh.error.c_str());
			return false;
		}
		if (state != 2) return false;

		bool ok = true;
		auto blob = [&](int i) { return sh.blobs[i]; };
		ok = ok && SUCCEEDED(device->CreateVertexShader(blob(kVsUi)->GetBufferPointer(), blob(kVsUi)->GetBufferSize(), nullptr, &vsUi));
		ok = ok && SUCCEEDED(device->CreateVertexShader(blob(kVsFull)->GetBufferPointer(), blob(kVsFull)->GetBufferSize(), nullptr, &vsFull));
		ok = ok && SUCCEEDED(device->CreatePixelShader(blob(kPsRgba)->GetBufferPointer(), blob(kPsRgba)->GetBufferSize(), nullptr, &psRgba));
		ok = ok && SUCCEEDED(device->CreatePixelShader(blob(kPsAlpha)->GetBufferPointer(), blob(kPsAlpha)->GetBufferSize(), nullptr, &psAlpha));
		ok = ok && SUCCEEDED(device->CreatePixelShader(blob(kPsBackdrop)->GetBufferPointer(), blob(kPsBackdrop)->GetBufferSize(), nullptr, &psBackdrop));
		ok = ok && SUCCEEDED(device->CreatePixelShader(blob(kPsDown)->GetBufferPointer(), blob(kPsDown)->GetBufferSize(), nullptr, &psDown));
		ok = ok && SUCCEEDED(device->CreatePixelShader(blob(kPsCopy)->GetBufferPointer(), blob(kPsCopy)->GetBufferSize(), nullptr, &psCopy));
		ok = ok && SUCCEEDED(device->CreatePixelShader(blob(kPsBlur)->GetBufferPointer(), blob(kPsBlur)->GetBufferSize(), nullptr, &psBlur));
		if (ok) {
			const D3D11_INPUT_ELEMENT_DESC elements[] = {
				{ "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, (UINT)offsetof(ImDrawVert, pos), D3D11_INPUT_PER_VERTEX_DATA, 0 },
				{ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, (UINT)offsetof(ImDrawVert, uv), D3D11_INPUT_PER_VERTEX_DATA, 0 },
				{ "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, (UINT)offsetof(ImDrawVert, col), D3D11_INPUT_PER_VERTEX_DATA, 0 },
			};
			ok = SUCCEEDED(device->CreateInputLayout(elements, 3, blob(kVsUi)->GetBufferPointer(), blob(kVsUi)->GetBufferSize(), &layout));
		}
		if (ok) {
			D3D11_BUFFER_DESC d = {};
			d.ByteWidth = sizeof(Constants);
			d.Usage = D3D11_USAGE_DYNAMIC;
			d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
			d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
			ok = SUCCEEDED(device->CreateBuffer(&d, nullptr, &cb));
		}
		if (ok) {
			D3D11_BLEND_DESC d = {};
			d.RenderTarget[0].BlendEnable = TRUE;
			d.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
			d.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
			d.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
			d.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
			d.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
			d.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
			d.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
			ok = SUCCEEDED(device->CreateBlendState(&d, &blend));
			D3D11_BLEND_DESC o = {};
			o.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
			ok = ok && SUCCEEDED(device->CreateBlendState(&o, &blendOpaque));
			D3D11_BLEND_DESC h = {};
			h.RenderTarget[0].BlendEnable = TRUE;
			h.RenderTarget[0].SrcBlend = h.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_BLEND_FACTOR;
			h.RenderTarget[0].DestBlend = h.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_BLEND_FACTOR;
			h.RenderTarget[0].BlendOp = h.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
			h.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
			ok = ok && SUCCEEDED(device->CreateBlendState(&h, &blendHistory));
		}
		if (ok) {
			D3D11_RASTERIZER_DESC d = {};
			d.FillMode = D3D11_FILL_SOLID;
			d.CullMode = D3D11_CULL_NONE;
			d.ScissorEnable = TRUE;
			d.DepthClipEnable = TRUE;
			ok = SUCCEEDED(device->CreateRasterizerState(&d, &raster));
		}
		if (ok) {
			D3D11_DEPTH_STENCIL_DESC d = {};
			d.DepthEnable = FALSE;
			d.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
			d.DepthFunc = D3D11_COMPARISON_ALWAYS;
			d.StencilEnable = FALSE;
			d.FrontFace.StencilFailOp = d.FrontFace.StencilDepthFailOp = d.FrontFace.StencilPassOp = D3D11_STENCIL_OP_KEEP;
			d.FrontFace.StencilFunc = D3D11_COMPARISON_ALWAYS;
			d.BackFace = d.FrontFace;
			ok = SUCCEEDED(device->CreateDepthStencilState(&d, &depthOff));
		}
		if (ok) {
			D3D11_SAMPLER_DESC d = {};
			d.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
			d.AddressU = d.AddressV = d.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
			d.ComparisonFunc = D3D11_COMPARISON_ALWAYS;
			d.MaxLOD = D3D11_FLOAT32_MAX;
			ok = SUCCEEDED(device->CreateSamplerState(&d, &sampler));
		}
		if (ok) {
			const uint32_t px = 0xffffffffu;
			white = MakeTexture(&px, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 4);
			ok = white != nullptr;
		}
		if (!ok) {
			pipelineFailed = true;
			MvmDebugLog_LinefAlways("nativeui.render", "pipeline creation failed on device %p", (void*)device);
			return false;
		}
		pipelineReady = true;
		MvmDebugLog_LinefAlways("nativeui.render", "renderer created on device %p (shaders compiled in %.0f ms)",
			(void*)device, sh.ms);
		return true;
	}

	bool EnsureBuffers(int vertices, int indices) {
		if (!vb || vbSize < vertices) {
			SafeRelease(vb);
			vbSize = vertices + 5000;
			D3D11_BUFFER_DESC d = {};
			d.Usage = D3D11_USAGE_DYNAMIC;
			d.ByteWidth = (UINT)(vbSize * sizeof(ImDrawVert));
			d.BindFlags = D3D11_BIND_VERTEX_BUFFER;
			d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
			if (FAILED(device->CreateBuffer(&d, nullptr, &vb))) { vbSize = 0; return false; }
		}
		if (!ib || ibSize < indices) {
			SafeRelease(ib);
			ibSize = indices + 10000;
			D3D11_BUFFER_DESC d = {};
			d.Usage = D3D11_USAGE_DYNAMIC;
			d.ByteWidth = (UINT)(ibSize * sizeof(ImDrawIdx));
			d.BindFlags = D3D11_BIND_INDEX_BUFFER;
			d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
			if (FAILED(device->CreateBuffer(&d, nullptr, &ib))) { ibSize = 0; return false; }
		}
		return true;
	}

	bool WriteConstants(const Constants& c) {
		D3D11_MAPPED_SUBRESOURCE m = {};
		if (FAILED(ctx->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
		memcpy(m.pData, &c, sizeof(c));
		ctx->Unmap(cb, 0);
		return true;
	}

	// The copy of the back buffer the blur reads. Typeless where the back buffer is typed, so the
	// view can read it without the sRGB conversion.
	bool EnsureCopy(const D3D11_TEXTURE2D_DESC& bb) {
		const DXGI_FORMAT want = bb.SampleDesc.Count > 1 ? TypedFormat(bb.Format) : TypelessFormat(bb.Format);
		if (copyTex && copyDesc.Width == bb.Width && copyDesc.Height == bb.Height && copyDesc.Format == want) return true;
		SafeRelease(copySrv);
		SafeRelease(copyTex);
		D3D11_TEXTURE2D_DESC d = {};
		d.Width = bb.Width; d.Height = bb.Height; d.MipLevels = 1; d.ArraySize = 1; d.Format = want;
		d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		if (FAILED(device->CreateTexture2D(&d, nullptr, &copyTex))) { copyDesc = {}; return false; }
		D3D11_SHADER_RESOURCE_VIEW_DESC v = {};
		v.Format = TypedFormat(want);
		v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		v.Texture2D.MipLevels = 1;
		if (FAILED(device->CreateShaderResourceView(copyTex, &v, &copySrv))) { SafeRelease(copyTex); copyDesc = {}; return false; }
		copyDesc = d;
		return true;
	}

	bool EnsureBlurTargets(UINT w, UINT h) {
		const UINT wantW = Align64(w);
		const UINT wantH = Align64(h);
		if (blurTex[0] && w <= blurAllocW && h <= blurAllocH && blurAllocW <= wantW * 2 && blurAllocH <= wantH * 2) {
			if (blurW != w || blurH != h) {
				blurW = w;
				blurH = h;
				historyValid = false; // subrect dimensions changed: reset easing without reallocating RTs
			}
			return true;
		}
		++g_skip.blurRecreated;
		for (int i = 0; i < kBlurTargets; ++i) { SafeRelease(blurSrv[i]); SafeRelease(blurRtv[i]); SafeRelease(blurTex[i]); }
		blurAllocW = blurAllocH = 0;
		blurW = blurH = 0;
		historyValid = false;
		for (int i = 0; i < kBlurTargets; ++i) {
			D3D11_TEXTURE2D_DESC d = {};
			d.Width = wantW; d.Height = wantH; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
			d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT;
			d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
			if (FAILED(device->CreateTexture2D(&d, nullptr, &blurTex[i]))
				|| FAILED(device->CreateRenderTargetView(blurTex[i], nullptr, &blurRtv[i]))
				|| FAILED(device->CreateShaderResourceView(blurTex[i], nullptr, &blurSrv[i]))) {
				for (int j = 0; j < kBlurTargets; ++j) { SafeRelease(blurSrv[j]); SafeRelease(blurRtv[j]); SafeRelease(blurTex[j]); }
				return false;
			}
		}
		blurAllocW = wantW; blurAllocH = wantH;
		blurW = w; blurH = h;
		return true;
	}

	void FullscreenPass(ID3D11RenderTargetView* target, ID3D11ShaderResourceView* source, ID3D11PixelShader* ps, UINT w, UINT h,
		const Constants& c, const D3D11_RECT* only = nullptr) {
		ID3D11ShaderResourceView* none = nullptr;
		ctx->PSSetShaderResources(0, 1, &none);
		ctx->OMSetRenderTargets(1, &target, nullptr);
		D3D11_VIEWPORT vp = {};
		vp.Width = (float)w; vp.Height = (float)h; vp.MaxDepth = 1.0f;
		ctx->RSSetViewports(1, &vp);
		D3D11_RECT sc = only ? *only : D3D11_RECT{ 0, 0, (LONG)w, (LONG)h };
		ctx->RSSetScissorRects(1, &sc);
		WriteConstants(c);
		ctx->PSSetShader(ps, nullptr, 0);
		ctx->PSSetShaderResources(0, 1, &source);
		ctx->Draw(3, 0);
	}

	// Copies the snapshot's backdrop rect out of the back buffer and blurs it. Returns the view the
	// panels sample, or nullptr when there is none this frame.
	ID3D11ShaderResourceView* BuildBackdrop(ID3D11Texture2D* backBuffer, const D3D11_TEXTURE2D_DESC& bb, const DrawSnapshot& s) {
		if (!EnsureCopy(bb)) return nullptr;
		const float sx = (float)bb.Width / std::max(1.0f, s.displayW);
		const float sy = (float)bb.Height / std::max(1.0f, s.displayH);
		const int x0 = std::clamp((int)std::floor(s.backdropRect[0] * sx), 0, (int)bb.Width);
		const int y0 = std::clamp((int)std::floor(s.backdropRect[1] * sy), 0, (int)bb.Height);
		const int x1 = std::clamp((int)std::ceil(s.backdropRect[2] * sx), 0, (int)bb.Width);
		const int y1 = std::clamp((int)std::ceil(s.backdropRect[3] * sy), 0, (int)bb.Height);
		if (x1 - x0 < 8 || y1 - y0 < 8) return nullptr;
		const UINT w = (UINT)std::max(1, (x1 - x0 + 3) / 4);
		const UINT h = (UINT)std::max(1, (y1 - y0 + 3) / 4);
		if (!EnsureBlurTargets(w, h)) return nullptr;

		if (MvmDebugLog_Active() && (x0 != loggedRect[0] || y0 != loggedRect[1] || x1 != loggedRect[2] || y1 != loggedRect[3])) {
			loggedRect[0] = x0; loggedRect[1] = y0; loggedRect[2] = x1; loggedRect[3] = y1;
			MvmDebugLog_Linef("nativeui.backdrop", "source %d,%d..%d,%d of %ux%u back buffer -> %ux%u blur target",
				x0, y0, x1, y1, bb.Width, bb.Height, w, h);
		}

		if (bb.SampleDesc.Count > 1) ctx->ResolveSubresource(copyTex, 0, backBuffer, 0, copyDesc.Format);
		else if (!s.shot.serial) {
			// Copy only the padded backdrop subrect when no off-rect ModelStage shot is requested.
			const UINT cx0 = (UINT)std::max(0, x0 - 2);
			const UINT cy0 = (UINT)std::max(0, y0 - 2);
			const UINT cx1 = (UINT)std::min((int)bb.Width, x1 + 2);
			const UINT cy1 = (UINT)std::min((int)bb.Height, y1 + 2);
			if (cx0 > 0 || cy0 > 0 || cx1 < bb.Width || cy1 < bb.Height) {
				D3D11_BOX box = { cx0, cy0, 0, cx1, cy1, 1 };
				ctx->CopySubresourceRegion(copyTex, 0, cx0, cy0, 0, backBuffer, 0, &box);
			} else {
				ctx->CopyResource(copyTex, backBuffer);
			}
		} else {
			ctx->CopyResource(copyTex, backBuffer);
		}

		ctx->IASetInputLayout(nullptr);
		ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		ctx->VSSetShader(vsFull, nullptr, 0);
		ctx->VSSetConstantBuffers(0, 1, &cb);
		ctx->PSSetConstantBuffers(0, 1, &cb);
		ctx->PSSetSamplers(0, 1, &sampler);
		const float factor[4] = { 0, 0, 0, 0 };
		ctx->OMSetBlendState(blendOpaque, factor, 0xffffffffu);

		Constants c = {};
		c.p0[0] = (float)x0 / (float)bb.Width;
		c.p0[1] = (float)y0 / (float)bb.Height;
		c.p0[2] = (float)x1 / (float)bb.Width;
		c.p0[3] = (float)y1 / (float)bb.Height;
		c.p1[0] = 1.0f / (float)bb.Width;
		c.p1[1] = 1.0f / (float)bb.Height;
		FullscreenPass(blurRtv[0], copySrv, psDown, w, h, c);

		const float activeU = (float)w / (float)blurAllocW;
		const float activeV = (float)h / (float)blurAllocH;

		// What stands behind the panels only to be pictured is no part of the glass: the average already
		// there takes its place, and the blur keeps filling it in from around it.
		if (historyValid && s.hole[2] > s.hole[0] && s.hole[3] > s.hole[1]) {
			const D3D11_RECT hole = {
				std::clamp((LONG)std::floor((s.hole[0] * sx - x0) / 4.0f) - 1, 0L, (LONG)w), std::clamp((LONG)std::floor((s.hole[1] * sy - y0) / 4.0f) - 1, 0L, (LONG)h),
				std::clamp((LONG)std::ceil((s.hole[2] * sx - x0) / 4.0f) + 1, 0L, (LONG)w), std::clamp((LONG)std::ceil((s.hole[3] * sy - y0) / 4.0f) + 1, 0L, (LONG)h) };
			Constants fill = {};
			fill.p0[0] = activeU; fill.p0[1] = activeV;
			if (hole.right > hole.left && hole.bottom > hole.top) FullscreenPass(blurRtv[0], blurSrv[kHistory], psCopy, w, h, fill, &hole);
		}

		// The panels show this rect stretched to cover the screen (UiDraw.cpp SetBackdrop), so the
		// blur is sized for the screen: about CSS blur(28px) at 1080p whatever the source rect is.
		const float srcW = std::max(1.0f, s.backdropRect[2] - s.backdropRect[0]);
		const float srcH = std::max(1.0f, s.backdropRect[3] - s.backdropRect[1]);
		const float magnify = std::max(s.displayW / srcW, s.displayH / srcH);
		const float sigmaDisplay = 28.0f * (s.displayH / 1080.0f) / std::max(1.0f, magnify);
		const float sigmaTarget = sigmaDisplay * sy / 4.0f;
		const float sigmaPass = sigmaTarget / 1.41421356f; // two passes add up to sigmaTarget
		if (sigmaPass >= 0.5f) {
			const int radius = std::min(24, (int)std::ceil(sigmaPass * 2.5f));
			Constants b = {};
			b.p0[0] = activeU;
			b.p0[1] = activeV;
			b.p2[0] = 0.5f / (float)blurAllocW;
			b.p2[1] = 0.5f / (float)blurAllocH;
			b.p2[2] = ((float)w - 0.5f) / (float)blurAllocW;
			b.p2[3] = ((float)h - 0.5f) / (float)blurAllocH;
			FillGaussianTaps(sigmaPass, radius, b);
			for (int pass = 0; pass < 2; ++pass) {
				b.p0[2] = 1.0f / (float)blurAllocW; b.p0[3] = 0.0f;
				FullscreenPass(blurRtv[1], blurSrv[0], psBlur, w, h, b);
				b.p0[2] = 0.0f; b.p0[3] = 1.0f / (float)blurAllocH;
				FullscreenPass(blurRtv[0], blurSrv[1], psBlur, w, h, b);
			}
		}

		// Ease the average toward this frame's blur (a plain copy when there is no history yet). The
		// factor comes from the real time since the last frame, so the easing is the same at any fps.
		LARGE_INTEGER now = {}, freq = {};
		QueryPerformanceCounter(&now);
		QueryPerformanceFrequency(&freq);
		float k = 1.0f;
		if (historyValid && freq.QuadPart > 0) {
			const double dt = std::clamp((double)(now.QuadPart - historyAt.QuadPart) / (double)freq.QuadPart, 0.0, 0.5);
			constexpr double kTau = 0.15; // seconds: a 1-3 frame flash keeps about a fifth of its strength
			k = (float)(1.0 - std::exp(-dt / kTau));
		}
		historyAt = now;
		historyValid = true;
		Constants copy = {};
		copy.p0[0] = activeU; copy.p0[1] = activeV;
		const float easing[4] = { k, k, k, k };
		ctx->OMSetBlendState(blendHistory, easing, 0xffffffffu);
		FullscreenPass(blurRtv[kHistory], blurSrv[0], psCopy, w, h, copy);
		ctx->OMSetBlendState(blendOpaque, factor, 0xffffffffu);

		ID3D11ShaderResourceView* none = nullptr;
		ctx->PSSetShaderResources(0, 1, &none);
		return blurSrv[kHistory];
	}

	// Keeps the part of the frame a snapshot asked for. Right after BuildBackdrop, whose copy and
	// full-screen pass state it uses.
	bool TakeShot(const DrawSnapshot::Shot& q, const DrawSnapshot& s) {
		if (q.w < 1 || q.h < 1 || q.w > 4096 || q.h > 4096) return false;
		Kept& k = shots[q.texture];
		if (!k.tex || k.w != q.w || k.h != q.h) {
			k.Release();
			D3D11_TEXTURE2D_DESC d = {};
			d.Width = (UINT)q.w; d.Height = (UINT)q.h; d.MipLevels = 0; d.ArraySize = 1; d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
			d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT;
			d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
			d.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
			if (FAILED(device->CreateTexture2D(&d, nullptr, &k.tex)) || FAILED(device->CreateRenderTargetView(k.tex, nullptr, &k.rtv))
				|| FAILED(device->CreateShaderResourceView(k.tex, nullptr, &k.srv))) {
				k.Release();
				return false;
			}
			k.w = q.w; k.h = q.h;
		}
		Constants c = {};
		c.p0[0] = q.rect[0] / s.displayW; c.p0[1] = q.rect[1] / s.displayH;
		c.p0[2] = q.rect[2] / s.displayW; c.p0[3] = q.rect[3] / s.displayH;
		c.p1[0] = (c.p0[2] - c.p0[0]) / (float)q.w * 0.25f; // four taps inside each kept pixel
		c.p1[1] = (c.p0[3] - c.p0[1]) / (float)q.h * 0.25f;
		FullscreenPass(k.rtv, copySrv, psDown, (UINT)q.w, (UINT)q.h, c);
		ID3D11ShaderResourceView* none = nullptr;
		ID3D11RenderTargetView* noTarget = nullptr;
		ctx->PSSetShaderResources(0, 1, &none);
		ctx->OMSetRenderTargets(1, &noTarget, nullptr);
		ctx->GenerateMips(k.srv);
		return true;
	}
};

// ------------------------------------------------------------------------------------- main thread

void Renderer::Publish() {
	m_buf[m_write].publishedMs = GetTickCount64();
	std::lock_guard<std::mutex> lk(m_swapMutex);
	std::swap(m_write, m_ready);
	m_fresh.store(true, std::memory_order_release); // inside the lock: set after a take, it would hand back the old frame
}

void Renderer::SetFont(const unsigned char* alpha, int w, int h) {
	if (!alpha || w <= 0 || h <= 0) return;
	std::lock_guard<std::mutex> lk(m_texMutex);
	m_font.alpha.assign(alpha, alpha + (size_t)w * (size_t)h);
	m_font.w = w;
	m_font.h = h;
	m_font.version = ++m_texVersion;
}

void Renderer::SetImage(uint64_t id, const unsigned char* rgba, int w, int h) {
	if (id < kTexFirstImage) return;
	std::lock_guard<std::mutex> lk(m_texMutex);
	PendingImage& img = m_images[id];
	if (!rgba || w <= 0 || h <= 0) {
		std::vector<unsigned char>().swap(img.rgba);
		img.w = img.h = 0;
		img.remove = true;
	} else {
		img.rgba.assign(rgba, rgba + (size_t)w * (size_t)h * 4);
		img.w = w; img.h = h;
		img.remove = false;
	}
	img.version = ++m_texVersion;
}

void Renderer::ReleaseShot(uint64_t id) {
	if (id < kTexFirstShot) return;
	std::lock_guard<std::mutex> lk(m_texMutex);
	if (!m_releaseAllShots) m_releaseShots.push_back(id);
	++m_texVersion;
	m_hasPendingReleases.store(true, std::memory_order_release);
}

void Renderer::ReleaseAllShots() {
	std::lock_guard<std::mutex> lk(m_texMutex);
	m_releaseAllShots = true;
	m_releaseShots.clear();
	++m_texVersion;
	m_hasPendingReleases.store(true, std::memory_order_release);
}

RendererStats Renderer::Stats() const {
	std::lock_guard<std::mutex> lk(m_statsMutex);
	RendererStats out = m_stats;
	out.calls = m_calls.load(std::memory_order_relaxed);
	return out;
}

// ----------------------------------------------------------------------------------- render thread

Renderer::Impl* Renderer::Get() {
	if (!m_impl) m_impl = new Impl();
	return m_impl;
}

void Renderer::EndDevice() {
	std::lock_guard<std::mutex> lk(m_renderMutex);
	if (m_impl && m_impl->device) {
		MvmDebugLog_LinefAlways("nativeui.render", "renderer released (device %p ending)", (void*)m_impl->device);
		m_impl->ReleaseAll();
		m_hasBackdrop.store(false, std::memory_order_relaxed);
		++m_shotEpoch;
		++m_deviceEpoch;
	}
}

void Renderer::Render(ID3D11Device* device, IDXGISwapChain* swapChain) {
	m_calls.fetch_add(1, std::memory_order_relaxed);
	if (!device || !swapChain) { g_skip.Skip(kSkipNoDevice); return; }
	if (m_fresh.load(std::memory_order_acquire)) {
		std::lock_guard<std::mutex> lk(m_swapMutex);
		if (m_fresh.load(std::memory_order_relaxed)) {
			std::swap(m_read, m_ready);
			m_fresh.store(false, std::memory_order_relaxed);
		}
	}
	const DrawSnapshot& s = m_buf[m_read];
	if (s.cmds.empty() || s.vertices.empty() || s.indices.empty() || s.displayW < 1.0f || s.displayH < 1.0f) {
		// Reclaim backdrop & released shot textures immediately when the UI closes/hides.
		if (m_hasBackdrop.load(std::memory_order_relaxed) || m_hasPendingReleases.load(std::memory_order_acquire)) {
			std::lock_guard<std::mutex> renderLock(m_renderMutex);
			if (m_impl) {
				if (m_impl->blurTex[0] || m_impl->copyTex) {
					m_impl->ReleaseBackdrop();
					m_hasBackdrop.store(false, std::memory_order_relaxed);
					std::lock_guard<std::mutex> slk(m_statsMutex);
					m_stats.backdropW = m_stats.backdropH = 0;
				}
				if (m_hasPendingReleases.load(std::memory_order_acquire)) {
					std::lock_guard<std::mutex> tlk(m_texMutex);
					if (m_releaseAllShots) {
						for (auto& kv : m_impl->shots) kv.second.Release();
						m_impl->shots.clear();
						m_releaseAllShots = false;
						m_releaseShots.clear();
					} else {
						for (uint64_t id : m_releaseShots) {
							auto it = m_impl->shots.find(id);
							if (it != m_impl->shots.end()) { it->second.Release(); m_impl->shots.erase(it); }
						}
						m_releaseShots.clear();
					}
					m_hasPendingReleases.store(false, std::memory_order_relaxed);
				}
			}
		}
		g_skip.Skip(kSkipEmpty);
		return;
	}
	// The main thread stopped building frames (a level load): do not leave the last one on screen.
	if (GetTickCount64() - s.publishedMs > 2000ull) { g_skip.Skip(kSkipStale); return; }

	std::lock_guard<std::mutex> renderLock(m_renderMutex);
	Impl& r = *Get();
	if (r.device != device) {
		if (r.device) {
			MvmDebugLog_LinefAlways("nativeui.render", "device changed %p -> %p: recreating", (void*)r.device, (void*)device);
			r.ReleaseAll();
			m_hasBackdrop.store(false, std::memory_order_relaxed);
			++m_shotEpoch;
			++m_deviceEpoch;
		}
		r.device = device;
		r.device->AddRef();
		r.device->GetImmediateContext(&r.ctx);
	}
	if (!r.ctx || !r.EnsurePipeline()) {
		g_skip.Skip(kSkipPipeline);
		std::lock_guard<std::mutex> lk(m_statsMutex);
		m_stats.shadersFailed = r.pipelineFailed;
		return;
	}

	// Textures the main thread handed over since the last frame.
	{
		std::lock_guard<std::mutex> lk(m_texMutex);
		if (m_texVersion != r.texVersion) {
			if (m_releaseAllShots) {
				for (auto& kv : r.shots) kv.second.Release();
				r.shots.clear();
				m_releaseAllShots = false;
				m_releaseShots.clear();
			} else if (!m_releaseShots.empty()) {
				for (uint64_t id : m_releaseShots) {
					auto it = r.shots.find(id);
					if (it != r.shots.end()) { it->second.Release(); r.shots.erase(it); }
				}
				m_releaseShots.clear();
			}
			m_hasPendingReleases.store(false, std::memory_order_relaxed);

			if (m_font.version != r.fontVersion && !m_font.alpha.empty()) {
				SafeRelease(r.font);
				r.font = r.MakeTexture(m_font.alpha.data(), m_font.w, m_font.h, DXGI_FORMAT_R8_UNORM, 1);
				r.fontVersion = m_font.version;
				if (r.font) std::vector<unsigned char>().swap(m_font.alpha); // free duplicate CPU atlas
				if (MvmDebugLog_Active())
					MvmDebugLog_Linef("nativeui.render", "font atlas uploaded %dx%d (%s)", m_font.w, m_font.h, r.font ? "ok" : "FAILED");
			}
			for (auto it = m_images.begin(); it != m_images.end();) {
				if (it->second.remove) {
					auto rit = r.images.find(it->first);
					if (rit != r.images.end()) { SafeRelease(rit->second.srv); r.images.erase(rit); }
					it = m_images.erase(it);
					continue;
				}
				Impl::Image& img = r.images[it->first];
				if (img.version != it->second.version && !it->second.rgba.empty()) {
					SafeRelease(img.srv);
					img.srv = r.MakeTexture(it->second.rgba.data(), it->second.w, it->second.h, DXGI_FORMAT_R8G8B8A8_UNORM, 4);
					img.version = it->second.version;
				}
				// CPU RGBA copy is no longer needed once uploaded to GPU SRV (DeviceEpoch reloads on reset).
				it = m_images.erase(it);
			}
			r.texVersion = m_texVersion;
		}
	}

	ID3D11Texture2D* backBuffer = nullptr;
	if (FAILED(swapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&backBuffer)) || !backBuffer) {
		g_skip.Skip(kSkipBackBuffer);
		return;
	}
	D3D11_TEXTURE2D_DESC bb = {};
	backBuffer->GetDesc(&bb);
	if (bb.Width != r.loggedW || bb.Height != r.loggedH || bb.Format != r.loggedFormat) {
		MvmDebugLog_LinefAlways("nativeui.render", "back buffer %ux%u format %d samples %u (display %.0fx%.0f)",
			bb.Width, bb.Height, (int)bb.Format, bb.SampleDesc.Count, s.displayW, s.displayH);
		r.loggedW = bb.Width; r.loggedH = bb.Height; r.loggedFormat = bb.Format;
	}

	// A view on the back buffer for this frame only: holding one across frames would keep
	// ResizeBuffers from succeeding when the window changes size.
	ID3D11RenderTargetView* rtv = nullptr;
	{
		D3D11_RENDER_TARGET_VIEW_DESC v = {};
		v.Format = TypedFormat(bb.Format);
		v.ViewDimension = bb.SampleDesc.Count > 1 ? D3D11_RTV_DIMENSION_TEXTURE2DMS : D3D11_RTV_DIMENSION_TEXTURE2D;
		if (FAILED(device->CreateRenderTargetView(backBuffer, &v, &rtv)) || !rtv) {
			backBuffer->Release();
			g_skip.Skip(kSkipRtv);
			return;
		}
	}

	ID3D11DeviceContext* ctx = r.ctx;
	r.backup.Save(ctx);
	ctx->GSSetShader(nullptr, nullptr, 0);
	ctx->HSSetShader(nullptr, nullptr, 0);
	ctx->DSSetShader(nullptr, nullptr, 0);
	ctx->RSSetState(r.raster);
	ctx->OMSetDepthStencilState(r.depthOff, 0);

	ID3D11ShaderResourceView* backdrop = s.backdrop ? r.BuildBackdrop(backBuffer, bb, s) : nullptr;
	if (backdrop) m_hasBackdrop.store(true, std::memory_order_relaxed);
	else if (!s.backdrop && (r.blurTex[0] || r.copyTex)) {
		r.ReleaseBackdrop(); // closed or hidden: give the memory back
		m_hasBackdrop.store(false, std::memory_order_relaxed);
	}
	// Every glass fill samples the backdrop: without it they draw nothing this frame (a panel flash).
	if (s.backdrop && !backdrop) g_skip.Skip(kSkipNoBackdrop);
	if (backdrop && s.shot.serial && s.shot.serial != r.lastShot && r.TakeShot(s.shot, s)) {
		r.lastShot = s.shot.serial;
		m_shotDone.store(s.shot.serial);
	}

	bool drew = false;
	if (r.EnsureBuffers((int)s.vertices.size(), (int)s.indices.size())) {
		D3D11_MAPPED_SUBRESOURCE vm = {}, im = {};
		const bool mappedV = SUCCEEDED(ctx->Map(r.vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &vm));
		const bool mappedI = SUCCEEDED(ctx->Map(r.ib, 0, D3D11_MAP_WRITE_DISCARD, 0, &im));
		if (mappedV) {
			memcpy(vm.pData, s.vertices.data(), s.vertices.size() * sizeof(ImDrawVert));
			ctx->Unmap(r.vb, 0);
		}
		if (mappedI) {
			memcpy(im.pData, s.indices.data(), s.indices.size() * sizeof(ImDrawIdx));
			ctx->Unmap(r.ib, 0);
		}
		if (mappedV && mappedI) {
			Constants c = {};
			const float L = 0.0f, R = s.displayW, T = 0.0f, B = s.displayH;
			const float proj[4][4] = {
				{ 2.0f / (R - L), 0.0f, 0.0f, 0.0f },
				{ 0.0f, 2.0f / (T - B), 0.0f, 0.0f },
				{ 0.0f, 0.0f, 0.5f, 0.0f },
				{ (R + L) / (L - R), (T + B) / (B - T), 0.5f, 1.0f },
			};
			memcpy(c.proj, proj, sizeof(proj));
			if (backdrop && r.blurAllocW > 0 && r.blurAllocH > 0) {
				c.p0[0] = (float)r.blurW / (float)r.blurAllocW;
				c.p0[1] = (float)r.blurH / (float)r.blurAllocH;
				c.p2[0] = 0.5f / (float)r.blurAllocW;
				c.p2[1] = 0.5f / (float)r.blurAllocH;
				c.p2[2] = ((float)r.blurW - 0.5f) / (float)r.blurAllocW;
				c.p2[3] = ((float)r.blurH - 0.5f) / (float)r.blurAllocH;
			} else {
				c.p0[0] = c.p0[1] = 1.0f;
				c.p2[0] = c.p2[1] = 0.0f; c.p2[2] = c.p2[3] = 1.0f;
			}
			r.WriteConstants(c);

			ctx->OMSetRenderTargets(1, &rtv, nullptr);
			D3D11_VIEWPORT vp = {};
			vp.Width = (float)bb.Width; vp.Height = (float)bb.Height; vp.MaxDepth = 1.0f;
			ctx->RSSetViewports(1, &vp);
			const UINT stride = sizeof(ImDrawVert), offset = 0;
			ctx->IASetInputLayout(r.layout);
			ctx->IASetVertexBuffers(0, 1, &r.vb, &stride, &offset);
			ctx->IASetIndexBuffer(r.ib, DXGI_FORMAT_R32_UINT, 0);
			ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			ctx->VSSetShader(r.vsUi, nullptr, 0);
			ctx->VSSetConstantBuffers(0, 1, &r.cb);
			ctx->PSSetConstantBuffers(0, 1, &r.cb);
			ctx->PSSetSamplers(0, 1, &r.sampler);
			const float factor[4] = { 0, 0, 0, 0 };
			ctx->OMSetBlendState(r.blend, factor, 0xffffffffu);

			const float sx = (float)bb.Width / s.displayW, sy = (float)bb.Height / s.displayH;
			ID3D11PixelShader* boundPs = nullptr;
			ID3D11ShaderResourceView* boundSrv = nullptr;
			bool srvBound = false;
			for (const DrawSnapshot::Cmd& cmd : s.cmds) {
				ID3D11ShaderResourceView* srv = nullptr;
				ID3D11PixelShader* ps = r.psRgba;
				if (cmd.texture == kTexFont) { srv = r.font; ps = r.psAlpha; }
				else if (cmd.texture == kTexBackdrop) { srv = backdrop; ps = r.psBackdrop; }
				else if (cmd.texture == kTexNone) srv = r.white;
				else if (cmd.texture >= kTexFirstShot) {
					auto it = r.shots.find(cmd.texture);
					srv = it != r.shots.end() ? it->second.srv : nullptr;
				} else {
					auto it = r.images.find(cmd.texture);
					srv = it != r.images.end() ? it->second.srv : nullptr;
				}
				if (!srv) continue; // a texture that is not there (yet) draws nothing rather than garbage
				D3D11_RECT sc = {
					(LONG)std::max(0.0f, std::floor(cmd.clip[0] * sx)), (LONG)std::max(0.0f, std::floor(cmd.clip[1] * sy)),
					(LONG)std::min((float)bb.Width, std::ceil(cmd.clip[2] * sx)), (LONG)std::min((float)bb.Height, std::ceil(cmd.clip[3] * sy)) };
				if (sc.right <= sc.left || sc.bottom <= sc.top) continue;
				if (ps != boundPs) { ctx->PSSetShader(ps, nullptr, 0); boundPs = ps; }
				if (!srvBound || srv != boundSrv) { ctx->PSSetShaderResources(0, 1, &srv); boundSrv = srv; srvBound = true; }
				ctx->RSSetScissorRects(1, &sc);
				ctx->DrawIndexed(cmd.indexCount, cmd.indexOffset, (INT)cmd.vertexOffset);
			}
			drew = true;
		}
	}

	r.backup.Restore(ctx);
	rtv->Release();
	backBuffer->Release();

	if (drew) g_skip.Drew();
	else g_skip.Skip(kSkipBuffers);
	std::lock_guard<std::mutex> lk(m_statsMutex);
	if (drew) ++m_stats.frames;
	m_stats.lastVertices = (uint32_t)s.vertices.size();
	m_stats.lastIndices = (uint32_t)s.indices.size();
	m_stats.lastCmds = (uint32_t)s.cmds.size();
	m_stats.backBufferW = bb.Width;
	m_stats.backBufferH = bb.Height;
	m_stats.backBufferFormat = (int)bb.Format;
	m_stats.shadersReady = r.pipelineReady;
	m_stats.shadersFailed = r.pipelineFailed;
	m_stats.backdropW = backdrop ? r.blurW : 0;
	m_stats.backdropH = backdrop ? r.blurH : 0;
}

Renderer& RendererRef() {
	static Renderer s;
	return s;
}

} // namespace Ui
} // namespace Filmmaker
