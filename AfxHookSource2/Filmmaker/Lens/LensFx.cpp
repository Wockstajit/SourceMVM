#define NOMINMAX
#include "LensFx.h"
#include "../Debug/GpuPassProfiler.h"
#include "LensFxShaders.h"
#include "LensSunLocator.h"
#include "LensRain.h"
#include "../Render/OwnShaderCreationScope.h"
#include "../Render/PostPassShared.h"
#include "../Render/RenderPrivateTextureScope.h"
#include "../Render/WorldDepthExtentMath.h"

#include "../Environment/EnvironmentShaderCompiler.h"
#include "../Environment/EnvironmentMath.h"
#include "../Environment/EnvironmentMaterialMath.h" // LoadMaterialImage: the WIC decoder for custom iris / dirt images
#include "../Debug/MvmDebugLog.h"
#include "../World/WorldTransient.h" // lens.<key>: values keyed in Scene Keys
#include "../../../Shared/AfxConsole.h"

#include <d3dcompiler.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <initializer_list>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace Filmmaker {

using Microsoft::WRL::ComPtr;
using namespace Lens;

namespace {

// ================================================================================================
// Settings (main thread writes, render thread reads a copy)
// ================================================================================================

struct MaskImage {
	unsigned width = 0, height = 0;
	std::vector<unsigned char> pixels; // one byte per texel, 255 = light passes
	unsigned serial = 0;
	std::string label;
};

std::mutex g_mutex;
Values g_values;
bool g_rainPreview = false;

// Lock-free mirrors of the hot idle-check switches, kept in step under g_mutex.
std::atomic<bool> g_dofOn{false};
std::atomic<bool> g_flareOn{false};
std::atomic<bool> g_rainOn{false};
std::atomic<int> g_preview{static_cast<int>(LensPreview::Picture)};
// Render-thread callback for LensFx_Active() seeing both effects off: it frees the idle lens VRAM.
std::atomic<void (*)()> g_idleReleaseHook{nullptr};

void SyncAtomicsLocked() {
	const bool dof = g_values[DofOn] > 0.5f;
	const bool flare = g_values[FlareOn] > 0.5f;
	const bool rain = g_values[RainOn] > 0.5f;
	LensPreview preview = LensPreview::Picture;
	if (g_rainPreview) preview = LensPreview::Rain;
	else if (flare && g_values[FlareDebug] > 0) preview = LensPreview::Flare;
	else if (dof && g_values[DofDebug] > 0) preview = LensPreview::Dof;
	g_dofOn.store(dof, std::memory_order_release);
	g_flareOn.store(flare, std::memory_order_release);
	g_rainOn.store(rain, std::memory_order_release);
	g_preview.store(static_cast<int>(preview), std::memory_order_release);
}

void LensFx_SetIdleReleaseHook(void (*fn)()) {
	g_idleReleaseHook.store(fn, std::memory_order_release);
}

// CONFIG's values with Scene Keys' keyed ones over them (`lens.<key>`, Movie/SceneKeyframeCatalog.cpp).
// Only a copy changes: CONFIG, presets and `lens` reads keep the authored values.
Values Keyed(Values v) {
	if (!WorldTransient::detail::hasAnyFields.load(std::memory_order_acquire)) return v;
	const auto state = WorldTransient::Read();
	if (state->fields.empty()) return v;
	static const std::string kPrefix = "lens.";
	for (auto it = state->fields.lower_bound(kPrefix); it != state->fields.end(); ++it) {
		if (it->first.compare(0, kPrefix.size(), kPrefix) != 0) break;
		if (it->first.size() == kPrefix.size() || it->second.empty()) continue;
		const int p = FindParam(it->first.c_str() + kPrefix.size());
		if (p >= 0) v[p] = ClampParam(p, it->second[0]);
	}
	return v;
}
MaskImage g_iris;
MaskImage g_dirt;
std::string g_status = "Off";
void LensFx_SetRenderStatus(const char* status) {
	const char* s = status ? status : "";
	std::lock_guard<std::mutex> lock(g_mutex);
	if (g_status == s) return;
	g_status = s;
}
std::atomic<unsigned long long> g_frames{0};
// The last frame's view and the focal length the depth of field used with it (render thread writes,
// the panel reads): with dof.followFov on, this is the only place the panel learns the lens it gets.
std::atomic<float> g_liveHfov{0.0f};
std::atomic<float> g_liveFocalMm{0.0f};

const int kBuiltInMaskSize = 128;

MaskImage BuildBuiltInMask(int id) {
	MaskImage m;
	m.width = m.height = kBuiltInMaskSize;
	m.pixels.resize((size_t)kBuiltInMaskSize * kBuiltInMaskSize);
	for (int y = 0; y < kBuiltInMaskSize; ++y)
		for (int x = 0; x < kBuiltInMaskSize; ++x) {
			const float fx = ((x + 0.5f) / kBuiltInMaskSize) * 2.0f - 1.0f;
			const float fy = 1.0f - ((y + 0.5f) / kBuiltInMaskSize) * 2.0f;
			m.pixels[(size_t)y * kBuiltInMaskSize + x] = IrisMaskCoverage(id, fx, fy) > 0.5f ? 255 : 0;
		}
	m.label = IrisMaskName(id);
	return m;
}

// Box-downsample anything larger than 512 on a side so a 4k image cannot cost 16 MB of GPU memory
// for a mask the gather samples a few dozen times.
MaskImage MaskFromRgba(const Environment::MaterialImage& img, const std::string& label) {
	unsigned step = 1;
	while (img.width / step > 512 || img.height / step > 512) ++step;
	MaskImage m;
	m.width = img.width / step; m.height = img.height / step;
	m.pixels.resize((size_t)m.width * m.height);
	for (unsigned y = 0; y < m.height; ++y)
		for (unsigned x = 0; x < m.width; ++x) {
			unsigned sum = 0, n = 0;
			for (unsigned dy = 0; dy < step; ++dy)
				for (unsigned dx = 0; dx < step; ++dx) {
					const unsigned char* p = &img.rgba[((size_t)(y * step + dy) * img.width + (x * step + dx)) * 4];
					// Luminance times alpha: a white shape on transparent black and a white shape on
					// opaque black both mean the same thing.
					sum += (unsigned)(((p[0] * 54 + p[1] * 183 + p[2] * 19) >> 8) * p[3] / 255);
					++n;
				}
			m.pixels[(size_t)y * m.width + x] = (unsigned char)(sum / std::max(n, 1u));
		}
	m.label = label;
	return m;
}

struct Once {
	Once() {
		g_iris = BuildBuiltInMask(MaskDiamond);
		g_iris.serial = 1;
	}
} s_once;

const char* const kShapeNames[IrisShapeCount] = { "circle", "polygon", "star", "heart", "ring", "custom" };

// ================================================================================================
// GPU
// ================================================================================================

// Must match LensConstants in LensFxShaders.h, member for member.
struct F4 { float x = 0, y = 0, z = 0, w = 0; };
struct Constants {
	float inverseViewProjection[16];
	F4 dims, depthInfo, frame, dofA, dofB, dofC, irisA, irisB;
	F4 flareA, flareB, flareC, flareTint, streakTint;
	F4 lowRes, tileInfo, passInfo, modes;
	F4 dofBand, smokeInfo, cameraPos;
	F4 smokeSpheres[8]; // kLensMaxSmokes; the shader's cbuffer spells the 8 out
	F4 sunInfo;
};
static_assert(kLensMaxSmokes == 8, "LensConstants.smokeSpheres holds 8 spheres");
static_assert(sizeof(Constants) % 16 == 0, "D3D constant buffers are 16-byte aligned");

struct PreparedShader {
	std::string entry;
	int depthMs = 0, colorMs = 0;
	ComPtr<ID3DBlob> code;
};

const std::string& ShaderSource() {
	static const std::string source = std::string(kShaderCommon) + kShaderDof + kShaderFlare + kShaderComposite;
	return source;
}

struct Request { const char* entry; const char* profile; int dms, cms; };
std::vector<Request> ShaderRequests() {
	std::vector<Request> r{ { "VS", "vs_5_0", 0, 0 } };
	for (int ms = 0; ms < 2; ++ms) {
		r.push_back({ "FocusPS", "ps_5_0", ms, 0 });
		r.push_back({ "CocPS", "ps_5_0", ms, 0 });
		r.push_back({ "SunPS", "ps_5_0", ms, 0 });
	}
	for (const char* e : { "MipPS", "TilePS", "DilateHPS", "DilateVPS", "GatherPS", "DenoisePS",
		"BrightPS", "Down13PS", "SourcePS", "SourceHPS", "ApertureBlurPS", "GhostPS", "StreakPS", "GlowHPS", "GlowVPS",
		"BrightAreaPS", "CompositeDualPS" })
		r.push_back({ e, "ps_5_0", 0, 0 });
	for (int cm = 0; cm < 2; ++cm) r.push_back({ "CompositePS", "ps_5_0", 0, cm });
	return r;
}

bool CompileOne(const Request& req, PreparedShader& out) {
	D3D_SHADER_MACRO macros[] = { { "DEPTH_MS", req.dms ? "1" : "0" }, { "COLOR_MS", req.cms ? "1" : "0" }, { nullptr, nullptr } };
	const std::string& src = ShaderSource();
	ComPtr<ID3DBlob> errors;
	bool cached = false;
	const HRESULT hr = Environment::CompileEnvironmentShader(src.data(), src.size(), "LensShaders", macros, req.entry,
		req.profile, D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, &out.code, &errors, &cached);
	if (FAILED(hr)) {
		MvmDebugLog_LinefAlways("lens.shader", "FAILED entry=%s hr=%08x %s", req.entry, (unsigned)hr,
			errors ? (const char*)errors->GetBufferPointer() : "");
		return false;
	}
	out.entry = req.entry; out.depthMs = req.dms; out.colorMs = req.cms;
	return true;
}

std::vector<PreparedShader> PrepareShaders() {
	const auto requests = ShaderRequests();
	std::vector<PreparedShader> result(requests.size());
	std::atomic<size_t> next{ 0 };
	std::atomic<bool> failed{ false };
	const ULONGLONG started = GetTickCount64();
	const unsigned workers = std::min(4u, std::max(1u, std::thread::hardware_concurrency()));
	std::vector<std::future<void>> jobs;
	for (unsigned w = 0; w < workers; ++w)
		jobs.push_back(std::async(std::launch::async, [&] {
			for (;;) {
				const size_t i = next.fetch_add(1);
				if (i >= requests.size()) break;
				if (!CompileOne(requests[i], result[i])) failed = true;
			}
		}));
	for (auto& j : jobs) j.get();
	MvmDebugLog_LinefAlways("lens.shader", "batch ready count=%zu failed=%d ms=%llu", requests.size(), (int)failed.load(),
		GetTickCount64() - started);
	if (failed) throw std::runtime_error("lens shader compilation failed");
	return result;
}

struct Gpu {
	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> ctx; // deferred
	bool ready = false;

	ComPtr<ID3D11VertexShader> vs;
	ComPtr<ID3D11PixelShader> focusPS[2], cocPS[2], compositePS[2], sunPS[2];
	ComPtr<ID3D11PixelShader> mipPS, tilePS, dilateH, dilateV, gatherPS, denoisePS;
	ComPtr<ID3D11PixelShader> brightPS, down13PS, sourcePS, sourceHPS, apertureBlurPS, ghostPS, streakPS, glowH, glowV;
	ComPtr<ID3D11PixelShader> brightAreaPS, compositeDualPS;
	ComPtr<ID3D11Buffer> cb;
	ComPtr<ID3D11SamplerState> linear;
	ComPtr<ID3D11RasterizerState> raster;
	ComPtr<ID3D11DepthStencilState> noDepth;
	ComPtr<ID3D11BlendState> opaque, dualBlend;

	struct Tex {
		ComPtr<ID3D11Texture2D> tex;
		ComPtr<ID3D11ShaderResourceView> srv;
		ComPtr<ID3D11RenderTargetView> rtv;
		UINT w = 0, h = 0;
	};
	// Sized to the target; rebuilt selectively per enabled effect (DOF / Flare / non-UNORM MSAA).
	UINT dofW = 0, dofH = 0;
	UINT flareW = 0, flareH = 0;
	UINT msaaW = 0, msaaH = 0, msaaSamples = 0, msaaQuality = 0;
	DXGI_FORMAT msaaFormat = DXGI_FORMAT_UNKNOWN;
	UINT dw = 0, dh = 0, dSamples = 0, dQuality = 0;
	DXGI_FORMAT dFormat = DXGI_FORMAT_UNKNOWN;
	bool dofTargetsReady = false;
	bool flareTargetsReady = false;
	Tex msaaCopy, soft, gather;
	Tex tile[2];
	// Aliased flare chain:
	// - halfBright is reused as streakOut after Down13PS(half -> quarter)
	// - quarterBright is reused as ghostSrc after SourcePS
	// - eighthBright is reused as glowB after BrightAreaPS + SourcePS
	Tex halfBright, quarterBright, eighthBright, sourceQ, sourceE, sourceH, ghostOut, glowA;
	Tex brightArea; // 1x1: precomputed BrightArea() for CompositeAffine
	ComPtr<ID3D11Texture2D> coc;
	ComPtr<ID3D11ShaderResourceView> cocAll, cocMip[kCocMipLevels];
	ComPtr<ID3D11RenderTargetView> cocRtv[kCocMipLevels];
	// 1 world, 0 the sharp first-person weapon, with the same mips: the gather weights every tap by it
	// (see CocOut in LensFxShaders.h).
	ComPtr<ID3D11Texture2D> worldMask;
	ComPtr<ID3D11ShaderResourceView> worldAll, worldMip[kCocMipLevels];
	ComPtr<ID3D11RenderTargetView> worldRtv[kCocMipLevels];
	int cocLevels = 1; // mip levels this target size can hold (at most kCocMipLevels)
	Tex focus[2];
	Tex sunVis; // 1x1: how much of the sun's disc is open sky (SunPS)
	int focusCur = 0;
	bool focusValid = false;
	ComPtr<ID3D11Texture2D> focusStaging;

	Tex irisTex, dirtTex;
	unsigned irisUploaded = 0, dirtUploaded = 0;
	bool irisLoaded = false, dirtLoaded = false;

	std::chrono::steady_clock::time_point lastFrame;
	bool haveLastFrame = false;
	unsigned probeCounter = 0;
	float probedFocus = 0.0f;   // the last autofocus distance read back for mvm_debug (lens.coc)
	const char* lastStatus = nullptr;
} g;

std::vector<PreparedShader> g_prepared;
std::future<std::vector<PreparedShader>> g_pending;
bool g_devicePending = false;
bool g_prepFailed = false;
std::atomic<DWORD> g_renderThreadId{ 0 };
std::atomic<bool> g_hasAllocatedTargets{ false };

void SetStatusCached(const char* status) {
	if (g.lastStatus == status) return;
	g.lastStatus = status;
	LensFx_SetRenderStatus(status);
}

void UpdateAllocatedFlag() {
	g_hasAllocatedTargets.store(g.dofTargetsReady || g.flareTargetsReady || g.msaaCopy.tex != nullptr, std::memory_order_release);
}

void ReleaseDofTargets() {
	if (!g.dofTargetsReady && !g.coc && !g.gather.tex && !g.focusStaging) return;
	g.dofTargetsReady = false;
	g.dofW = g.dofH = 0;
	g.soft = g.gather = Gpu::Tex{};
	g.tile[0] = g.tile[1] = Gpu::Tex{};
	g.coc.Reset(); g.cocAll.Reset(); g.worldMask.Reset(); g.worldAll.Reset();
	for (int i = 0; i < kCocMipLevels; ++i) { g.cocMip[i].Reset(); g.cocRtv[i].Reset(); g.worldMip[i].Reset(); g.worldRtv[i].Reset(); }
	g.focus[0] = g.focus[1] = Gpu::Tex{};
	g.focusStaging.Reset();
	g.focusValid = false;
	UpdateAllocatedFlag();
}

void ReleaseFlareTargets() {
	if (!g.flareTargetsReady && !g.halfBright.tex && !g.sunVis.tex) return;
	g.flareTargetsReady = false;
	g.flareW = g.flareH = 0;
	g.halfBright = g.quarterBright = g.eighthBright = Gpu::Tex{};
	g.sourceQ = g.sourceE = g.sourceH = g.ghostOut = g.glowA = Gpu::Tex{};
	g.brightArea = g.sunVis = Gpu::Tex{};
	UpdateAllocatedFlag();
}

void ReleaseMsaaCopy() {
	if (!g.msaaCopy.tex) return;
	g.msaaCopy = Gpu::Tex{};
	g.msaaW = g.msaaH = g.msaaSamples = g.msaaQuality = 0;
	g.msaaFormat = DXGI_FORMAT_UNKNOWN;
	UpdateAllocatedFlag();
}

void ReleaseAllTargets() {
	ReleaseDofTargets();
	ReleaseFlareTargets();
	ReleaseMsaaCopy();
}

void OnIdleCheck() {
	if (!g_hasAllocatedTargets.load(std::memory_order_acquire)) return;
	if (GetCurrentThreadId() != g_renderThreadId.load(std::memory_order_relaxed)) return;
	ReleaseAllTargets();
	SetStatusCached("Off");
}

const PreparedShader* Find(const char* entry, int dms, int cms) {
	for (const auto& p : g_prepared)
		if (p.entry == entry && p.depthMs == dms && p.colorMs == cms) return &p;
	return nullptr;
}
template <class T>
bool MakePs(const char* entry, int dms, int cms, ComPtr<T>& out) {
	const PreparedShader* p = Find(entry, dms, cms);
	return p && SUCCEEDED(g.device->CreatePixelShader(p->code->GetBufferPointer(), p->code->GetBufferSize(), nullptr, &out));
}

bool CreateObjects() {
	Filmmaker::Render::ScopedOwnShaderCreation ownShaderScope;
	const PreparedShader* vs = Find("VS", 0, 0);
	if (!vs || FAILED(g.device->CreateVertexShader(vs->code->GetBufferPointer(), vs->code->GetBufferSize(), nullptr, &g.vs)))
		return false;
	for (int ms = 0; ms < 2; ++ms) {
		if (!MakePs("FocusPS", ms, 0, g.focusPS[ms]) || !MakePs("CocPS", ms, 0, g.cocPS[ms]) || !MakePs("SunPS", ms, 0, g.sunPS[ms])) return false;
		if (!MakePs("CompositePS", 0, ms, g.compositePS[ms])) return false;
	}
	if (!MakePs("MipPS", 0, 0, g.mipPS) || !MakePs("TilePS", 0, 0, g.tilePS) || !MakePs("DilateHPS", 0, 0, g.dilateH) ||
		!MakePs("DilateVPS", 0, 0, g.dilateV) || !MakePs("GatherPS", 0, 0, g.gatherPS) ||
		!MakePs("DenoisePS", 0, 0, g.denoisePS) ||
		!MakePs("BrightPS", 0, 0, g.brightPS) || !MakePs("Down13PS", 0, 0, g.down13PS) || !MakePs("SourcePS", 0, 0, g.sourcePS) || !MakePs("SourceHPS", 0, 0, g.sourceHPS) ||
		!MakePs("ApertureBlurPS", 0, 0, g.apertureBlurPS) || !MakePs("GhostPS", 0, 0, g.ghostPS) ||
		!MakePs("StreakPS", 0, 0, g.streakPS) || !MakePs("GlowHPS", 0, 0, g.glowH) || !MakePs("GlowVPS", 0, 0, g.glowV) ||
		!MakePs("BrightAreaPS", 0, 0, g.brightAreaPS) || !MakePs("CompositeDualPS", 0, 0, g.compositeDualPS))
		return false;

	D3D11_BUFFER_DESC bd{};
	bd.ByteWidth = sizeof(Constants);
	bd.Usage = D3D11_USAGE_DEFAULT;
	bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	if (FAILED(g.device->CreateBuffer(&bd, nullptr, &g.cb))) return false;

	D3D11_SAMPLER_DESC sd{};
	sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	sd.ComparisonFunc = D3D11_COMPARISON_ALWAYS;
	sd.MaxLOD = D3D11_FLOAT32_MAX;
	if (FAILED(g.device->CreateSamplerState(&sd, &g.linear))) return false;

	D3D11_RASTERIZER_DESC rd{};
	rd.FillMode = D3D11_FILL_SOLID;
	rd.CullMode = D3D11_CULL_NONE;
	rd.DepthClipEnable = TRUE;
	rd.MultisampleEnable = TRUE;
	if (FAILED(g.device->CreateRasterizerState(&rd, &g.raster))) return false;

	D3D11_DEPTH_STENCIL_DESC dd{};
	dd.DepthEnable = FALSE;
	dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
	if (FAILED(g.device->CreateDepthStencilState(&dd, &g.noDepth))) return false;

	D3D11_BLEND_DESC bl{};
	bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
	if (FAILED(g.device->CreateBlendState(&bl, &g.opaque))) return false;

	D3D11_BLEND_DESC dbl{};
	auto& drt = dbl.RenderTarget[0];
	drt.BlendEnable = TRUE;
	drt.SrcBlend = D3D11_BLEND_ONE;
	drt.DestBlend = D3D11_BLEND_SRC1_COLOR;
	drt.BlendOp = D3D11_BLEND_OP_ADD;
	drt.SrcBlendAlpha = D3D11_BLEND_ZERO;
	drt.DestBlendAlpha = D3D11_BLEND_ONE;
	drt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
	drt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
	if (FAILED(g.device->CreateBlendState(&dbl, &g.dualBlend))) return false;

	if (FAILED(g.device->CreateDeferredContext(0, &g.ctx))) return false;
	return true;
}

bool IsUnormTarget(DXGI_FORMAT fmt) {
	switch (fmt) {
	case DXGI_FORMAT_R8G8B8A8_UNORM:
	case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
	case DXGI_FORMAT_B8G8R8A8_UNORM:
	case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
	case DXGI_FORMAT_B8G8R8X8_UNORM:
	case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
	case DXGI_FORMAT_R10G10B10A2_UNORM:
		return true;
	default:
		return false;
	}
}

bool MakeTarget(Gpu::Tex& t, UINT w, UINT h, DXGI_FORMAT fmt, bool renderTarget = true, bool mipmapped = false) {
	RenderPrivateTextureScope priv;
	t = Gpu::Tex{};
	t.w = std::max(w, 1u);
	t.h = std::max(h, 1u);
	D3D11_TEXTURE2D_DESC d{};
	d.Width = t.w; d.Height = t.h; d.MipLevels = mipmapped ? 0 : 1; d.ArraySize = 1;
	d.Format = fmt;
	d.SampleDesc.Count = 1;
	d.Usage = D3D11_USAGE_DEFAULT;
	d.BindFlags = D3D11_BIND_SHADER_RESOURCE | (renderTarget ? D3D11_BIND_RENDER_TARGET : 0);
	d.MiscFlags = mipmapped ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0;
	if (FAILED(g.device->CreateTexture2D(&d, nullptr, &t.tex)) || FAILED(g.device->CreateShaderResourceView(t.tex.Get(), nullptr, &t.srv)))
		return false;
	if (renderTarget && FAILED(g.device->CreateRenderTargetView(t.tex.Get(), nullptr, &t.rtv))) return false;
	return true;
}

bool UploadMask(Gpu::Tex& t, const MaskImage& m) {
	RenderPrivateTextureScope priv;
	t = Gpu::Tex{};
	if (m.pixels.empty() || m.width == 0 || m.height == 0) return false;
	D3D11_TEXTURE2D_DESC d{};
	d.Width = m.width; d.Height = m.height; d.MipLevels = 1; d.ArraySize = 1;
	d.Format = DXGI_FORMAT_R8_UNORM;
	d.SampleDesc.Count = 1;
	d.Usage = D3D11_USAGE_IMMUTABLE;
	d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	D3D11_SUBRESOURCE_DATA init{ m.pixels.data(), m.width, 0 };
	if (FAILED(g.device->CreateTexture2D(&d, &init, &t.tex)) || FAILED(g.device->CreateShaderResourceView(t.tex.Get(), nullptr, &t.srv)))
		return false;
	t.w = m.width; t.h = m.height;
	return true;
}

bool EnsureDofTargets(UINT w, UINT h) {
	if (g.dofTargetsReady && g.dofW == w && g.dofH == h) return true;
	ReleaseDofTargets();
	const DXGI_FORMAT hdr = DXGI_FORMAT_R16G16B16A16_FLOAT;
	// The blur radius / linear-colour image carries a mip chain (up to kCocMipLevels) the wide gather
	// reads from; a small target cannot hold all of them.
	{
		RenderPrivateTextureScope priv;
		int levels = 1;
		while (levels < kCocMipLevels && ((std::min)(w, h) >> levels) >= 1) ++levels;
		g.cocLevels = levels;
		auto chain = [&](DXGI_FORMAT format, ComPtr<ID3D11Texture2D>& tex, ComPtr<ID3D11ShaderResourceView>& all,
			ComPtr<ID3D11ShaderResourceView>* mips, ComPtr<ID3D11RenderTargetView>* rtvs) {
			D3D11_TEXTURE2D_DESC d{};
			d.Width = w; d.Height = h; d.MipLevels = (UINT)levels; d.ArraySize = 1; d.Format = format;
			d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT;
			d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
			if (FAILED(g.device->CreateTexture2D(&d, nullptr, &tex)) ||
				FAILED(g.device->CreateShaderResourceView(tex.Get(), nullptr, &all)))
				return false;
			for (int m = 0; m < levels; ++m) {
				D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
				sv.Format = format; sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
				sv.Texture2D.MostDetailedMip = m; sv.Texture2D.MipLevels = 1;
				D3D11_RENDER_TARGET_VIEW_DESC rv{};
				rv.Format = format; rv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D; rv.Texture2D.MipSlice = m;
				if (FAILED(g.device->CreateShaderResourceView(tex.Get(), &sv, &mips[m])) ||
					FAILED(g.device->CreateRenderTargetView(tex.Get(), &rv, &rtvs[m])))
					return false;
			}
			return true;
		};
		if (!chain(hdr, g.coc, g.cocAll, g.cocMip, g.cocRtv) ||
			!chain(DXGI_FORMAT_R16_FLOAT, g.worldMask, g.worldAll, g.worldMip, g.worldRtv)) {
			ReleaseDofTargets();
			return false;
		}
	}
	const UINT gw = (w + 15) / 16, gh = (h + 15) / 16;
	if (!MakeTarget(g.tile[0], gw, gh, DXGI_FORMAT_R16_FLOAT) || !MakeTarget(g.tile[1], gw, gh, DXGI_FORMAT_R16_FLOAT) ||
		!MakeTarget(g.gather, w, h, hdr) || !MakeTarget(g.soft, w, h, hdr) ||
		!MakeTarget(g.focus[0], 1, 1, DXGI_FORMAT_R32_FLOAT) || !MakeTarget(g.focus[1], 1, 1, DXGI_FORMAT_R32_FLOAT)) {
		ReleaseDofTargets();
		return false;
	}
	g.dofW = w; g.dofH = h; g.dofTargetsReady = true;
	UpdateAllocatedFlag();
	return true;
}

bool EnsureFlareTargets(UINT w, UINT h) {
	if (g.flareTargetsReady && g.flareW == w && g.flareH == h) return true;
	ReleaseFlareTargets();
	const DXGI_FORMAT hdr = DXGI_FORMAT_R16G16B16A16_FLOAT;
	if (!MakeTarget(g.halfBright, (w + 1) / 2, (h + 1) / 2, hdr) ||
		!MakeTarget(g.quarterBright, (w + 3) / 4, (h + 3) / 4, hdr) ||
		!MakeTarget(g.eighthBright, (w + 7) / 8, (h + 7) / 8, hdr) ||
		!MakeTarget(g.sourceQ, (w + 3) / 4, (h + 3) / 4, hdr) || !MakeTarget(g.sourceE, (w + 7) / 8, (h + 7) / 8, hdr, true, true) ||
		!MakeTarget(g.sourceH, (w + 7) / 8, (h + 1) / 2, hdr) ||
		!MakeTarget(g.ghostOut, (w + 3) / 4, (h + 3) / 4, hdr) ||
		!MakeTarget(g.glowA, (w + 7) / 8, (h + 7) / 8, hdr) ||
		!MakeTarget(g.brightArea, 1, 1, DXGI_FORMAT_R16_FLOAT) ||
		!MakeTarget(g.sunVis, 1, 1, DXGI_FORMAT_R16_FLOAT)) {
		ReleaseFlareTargets();
		return false;
	}
	g.flareW = w; g.flareH = h; g.flareTargetsReady = true;
	UpdateAllocatedFlag();
	return true;
}

bool EnsureMsaaCopy(const D3D11_TEXTURE2D_DESC& td, DXGI_FORMAT fmt) {
	if (g.msaaCopy.tex && g.msaaW == td.Width && g.msaaH == td.Height &&
		g.msaaSamples == td.SampleDesc.Count && g.msaaQuality == td.SampleDesc.Quality && g.msaaFormat == fmt)
		return true;
	ReleaseMsaaCopy();
	RenderPrivateTextureScope priv;
	D3D11_TEXTURE2D_DESC d = td;
	d.Format = fmt; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	d.CPUAccessFlags = 0; d.MiscFlags = 0; d.MipLevels = 1; d.ArraySize = 1;
	D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
	sv.Format = fmt; sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
	if (FAILED(g.device->CreateTexture2D(&d, nullptr, &g.msaaCopy.tex)) ||
		FAILED(g.device->CreateShaderResourceView(g.msaaCopy.tex.Get(), &sv, &g.msaaCopy.srv))) {
		ReleaseMsaaCopy();
		return false;
	}
	g.msaaW = td.Width; g.msaaH = td.Height; g.msaaSamples = td.SampleDesc.Count;
	g.msaaQuality = td.SampleDesc.Quality; g.msaaFormat = fmt;
	UpdateAllocatedFlag();
	return true;
}

bool PumpDevice() {
	if (g.ready) return true;
	if (g_devicePending && g_pending.valid() && g_pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
		g_devicePending = false;
		try {
			g_prepared = g_pending.get();
			if (g.device && CreateObjects()) {
				g.ready = true;
				SetStatusCached("Ready");
				MvmDebugLog_LinefAlways("lens.shader", "device ready");
			} else {
				g_prepFailed = true;
				SetStatusCached("Could not create lens render objects");
			}
		} catch (const std::exception& e) {
			g_prepFailed = true;
			SetStatusCached("Lens shader preparation failed; see mvm_debug");
			MvmDebugLog_LinefAlways("lens.shader", "background preparation failed: %s", e.what());
		}
	}
	return g.ready;
}

std::string JsonSafe(const std::string& s) {
	std::string r;
	for (char c : s) {
		if (c == '\\') r += '/';
		else if (c == '"' || (unsigned char)c < 32) r += ' ';
		else r += c;
	}
	return r;
}

std::wstring Widen(const std::string& s) {
	if (s.empty()) return L"";
	const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
	std::wstring w((size_t)std::max(n, 1), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
	w.resize((size_t)std::max(n - 1, 0));
	return w;
}

int ShapeFromName(const char* s) {
	if (!s) return -1;
	for (int i = 0; i < IrisShapeCount; ++i)
		if (0 == _stricmp(kShapeNames[i], s)) return i;
	char* end = nullptr;
	const long v = std::strtol(s, &end, 10);
	return (end && !*end && v >= 0 && v < IrisShapeCount) ? (int)v : -1;
}

} // namespace

// ================================================================================================
// Main-thread API
// ================================================================================================

Values LensFx_Get() {
	std::lock_guard<std::mutex> lock(g_mutex);
	return g_values;
}

bool LensFx_Set(const char* key, double value) {
	const int p = FindParam(key);
	if (p < 0) return false;
	std::lock_guard<std::mutex> lock(g_mutex);
	g_values[p] = ClampParam(p, value);
	if ((p == FlareDebug || p == DofDebug) && g_values[p] > 0) {
		g_values[p == FlareDebug ? DofDebug : FlareDebug] = 0;
		g_rainPreview = false;
	}
	SyncAtomicsLocked();
	return true;
}

void LensFx_ResetGroup(Group group) {
	std::lock_guard<std::mutex> lock(g_mutex);
	ResetGroup(g_values, group);
	g_values[GroupSwitch(group)] = 0;
	if (group == Group::Rain) g_rainPreview = false;
	SyncAtomicsLocked();
}

bool LensFx_Preset(Group group, const char* name) {
	std::lock_guard<std::mutex> lock(g_mutex);
	const float dofPreview = g_values[DofDebug];
	const float flarePreview = g_values[FlareDebug];
	const bool applied = group == Group::Dof ? ApplyDofPreset(g_values, name)
		: group == Group::Flare ? ApplyFlarePreset(g_values, name) : ApplyRainPreset(g_values, name);
	g_values[DofDebug] = dofPreview;
	g_values[FlareDebug] = flarePreview;
	SyncAtomicsLocked();
	return applied;
}

Values LensFx_GetKeyed() {
	std::lock_guard<std::mutex> lock(g_mutex);
	return Keyed(g_values);
}

bool LensFx_RainOn() { return g_rainOn.load(std::memory_order_acquire); }

bool LensFx_Active() {
	const bool active = g_dofOn.load(std::memory_order_acquire) || g_flareOn.load(std::memory_order_acquire);
	if (!active) {
		if (auto fn = g_idleReleaseHook.load(std::memory_order_acquire)) fn();
	}
	return active;
}

LensPreview LensFx_GetPreview() {
	return static_cast<LensPreview>(g_preview.load(std::memory_order_acquire));
}

bool LensFx_DofOn() { return g_dofOn.load(std::memory_order_acquire); }

bool LensFx_FlareOn() { return g_flareOn.load(std::memory_order_acquire); }

bool LensFx_SunFlares() {
	if (!g_flareOn.load(std::memory_order_acquire)) return false;
	std::lock_guard<std::mutex> lock(g_mutex);
	return g_values[FlareOn] > 0.5f && Keyed(g_values)[FlareSun] > 0.0f;
}

bool LensFx_SetBuiltInIris(const char* name) {
	const int id = IrisMaskFromName(name);
	if (id < 0) return false;
	std::lock_guard<std::mutex> lock(g_mutex);
	const unsigned serial = g_iris.serial + 1;
	g_iris = BuildBuiltInMask(id);
	g_iris.serial = serial;
	g_values[DofShape] = (float)IrisCustom;
	SyncAtomicsLocked();
	return true;
}

bool LensFx_LoadIrisFile(const char* path, std::string* error) {
	Environment::MaterialImage img;
	std::string err;
	if (!Environment::LoadMaterialImage(Widen(path ? path : ""), img, err)) {
		if (error) *error = err;
		return false;
	}
	MaskImage m = MaskFromRgba(img, "file");
	std::lock_guard<std::mutex> lock(g_mutex);
	m.serial = g_iris.serial + 1;
	g_iris = std::move(m);
	g_values[DofShape] = (float)IrisCustom;
	SyncAtomicsLocked();
	return true;
}

static bool LoadDirtFile(const char* path, std::string* error) {
	Environment::MaterialImage img;
	std::string err;
	if (!Environment::LoadMaterialImage(Widen(path ? path : ""), img, err)) {
		if (error) *error = err;
		return false;
	}
	MaskImage m = MaskFromRgba(img, "file");
	std::lock_guard<std::mutex> lock(g_mutex);
	m.serial = g_dirt.serial + 1;
	g_dirt = std::move(m);
	return true;
}
static void ClearDirt() {
	std::lock_guard<std::mutex> lock(g_mutex);
	const unsigned serial = g_dirt.serial + 1;
	g_dirt = MaskImage{};
	g_dirt.serial = serial;
}

void LensFx_AppendStateJson(std::ostringstream& out, bool liveCounters) {
	std::lock_guard<std::mutex> lock(g_mutex);
	out << ",\"lens\":{";
	for (int i = 0; i < ParamCount; ++i) {
		if (i) out << ",";
		out << "\"" << Specs()[i].key << "\":" << g_values[i];
	}
	// "At defaults" per group, including the off switch, so a card's Reset can dim itself.
	for (Group grp : { Group::Dof, Group::Flare, Group::Rain }) {
		bool atDefault = grp != Group::Rain || !g_rainPreview;
		for (int i = 0; i < ParamCount; ++i)
			if (InGroup(i, grp) && g_values[i] != Specs()[i].def) atDefault = false;
		out << ",\"" << GroupName(grp) << "Default\":" << (atDefault ? "true" : "false");
	}
	out << ",\"rainPreview\":" << (g_rainPreview ? "true" : "false")
		<< ",\"irisMask\":\"" << JsonSafe(g_iris.label) << "\""
		<< ",\"dirtLoaded\":" << (g_dirt.pixels.empty() ? "false" : "true")
		<< ",\"status\":\"" << JsonSafe(g_status) << "\""
		<< (liveCounters ? ",\"frames\":" + std::to_string(g_frames.load()) : std::string());
	// The view and focal length of the last lens frame (0 before the first); with dof.followFov on the
	// focal length is the camera's own, so the panel shows this instead of the setting.
	char lensNow[96];
	std::snprintf(lensNow, sizeof(lensNow), ",\"hfov\":%.2f,\"focalNow\":%.1f", g_liveHfov.load(), g_liveFocalMm.load());
	out << lensNow << "}";
}

void LensFx_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd) {
	auto arg = [&](int i) -> const char* { return i < argc ? args->ArgV(i) : ""; };
	auto quiet = [&]() { for (int i = 2; i < argc; ++i) if (0 == _stricmp(arg(i), "quiet")) return true; return false; };
	auto state = [&]() {
		std::ostringstream o;
		LensFx_AppendStateJson(o, true);
		std::string s = o.str();
		advancedfx::Message("[lens][state] {%s}\n", s.size() > 1 ? s.c_str() + 1 : "");
	};
	const char* sub = arg(2);

	if (!*sub || 0 == _stricmp(sub, "help")) {
		advancedfx::Message(
			"%s lens - depth of field, bokeh, lens flare and lens rain, a post pass over the finished world frame.\n"
			"  lens dof|flare|rain on|off|toggle  switch one effect\n"
			"  lens set <key> <value>             set any parameter (keys below); values are clamped to range\n"
			"  lens <key> <value>                 same, e.g. lens dof.focus 350\n"
			"  lens reset [dof|flare|rain|all]    back to defaults and switches the group off\n"
			"  lens preset dof cinematic|anamorphic|portrait|miniature|hearts|stars\n"
			"  lens preset flare cinematic|anamorphic|classic|star|dreamy\n"
			"  lens preset rain drizzle|rain|storm|windscreen\n"
			"  lens rain clear                    wipe the drops off the lens\n"
			"  lens rain preview on|off|toggle    show refracting water against black\n"
			"  lens iris shape circle|polygon|star|heart|ring|custom\n"
			"  lens iris mask diamond|cross|crescent|clover|smile   built-in custom shape\n"
			"  lens iris file <path>              your own black-and-white image as the iris\n"
			"  lens dirt <path>|off               your own lens-dirt image for the flare\n"
			"  lens focus <units>|auto            fixed focus distance, or focus on the middle of the screen\n"
			"  lens flare.tint <name>|<0..7>      flare colour: warm white gold cool teal rose violet ember\n"
			"  lens flare.streakTint <name>|<0..5>  streak colour: blue cyan white amber red magenta\n"
			"  lens state                         every value as JSON\n"
			"Parameters:", cmd);
		for (int i = 0; i < ParamCount; ++i)
			advancedfx::Message("%s%s [%g..%g]", (i % 4) ? "  " : "\n    ", Specs()[i].key, Specs()[i].min, Specs()[i].max);
		advancedfx::Message("\n");
		return;
	}
	if (0 == _stricmp(sub, "state")) { state(); return; }

	if (0 == _stricmp(sub, "rain") && 0 == _stricmp(arg(3), "clear")) {
		LensRain_Clear();
		if (!quiet()) advancedfx::Message("lens: rain wiped off the lens.\n");
		return;
	}
	if (0 == _stricmp(sub, "rain") && 0 == _stricmp(arg(3), "preview")) {
		const char* action = arg(4);
		const bool toggle = !*action || 0 == _stricmp(action, "toggle") || 0 == _stricmp(action, "quiet");
		const bool on = 0 == _stricmp(action, "on");
		if (!toggle && !on && 0 != _stricmp(action, "off")) {
			advancedfx::Warning("usage: %s lens rain preview [on|off|toggle]\n", cmd);
			return;
		}
		bool show;
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			show = g_rainPreview = toggle ? !g_rainPreview : on;
			if (show) g_values[DofDebug] = g_values[FlareDebug] = 0;
			SyncAtomicsLocked();
		}
		if (!quiet()) advancedfx::Message("lens: rain only %s.\n", show ? "ON" : "off");
		return;
	}
	if (0 == _stricmp(sub, "dof") || 0 == _stricmp(sub, "flare") || 0 == _stricmp(sub, "rain")) {
		const int p = 0 == _stricmp(sub, "dof") ? DofOn : 0 == _stricmp(sub, "flare") ? FlareOn : RainOn;
		const char* a = arg(3);
		const bool cur = LensFx_Get()[p] > 0.5f;
		const bool on = (0 == _stricmp(a, "toggle") || !*a) ? !cur : (0 == _stricmp(a, "on") || 0 == _stricmp(a, "1"));
		LensFx_Set(Specs()[p].key, on ? 1 : 0);
		if (!quiet()) advancedfx::Message("lens: %s %s.\n", sub, on ? "ON" : "off");
		return;
	}
	if (0 == _stricmp(sub, "set") || FindParam(sub) >= 0) {
		const bool viaSet = 0 == _stricmp(sub, "set");
		const char* key = viaSet ? arg(3) : sub;
		const char* val = viaSet ? arg(4) : arg(3);
		if (FindParam(key) < 0) { advancedfx::Message("lens: unknown parameter '%s' (run `lens help`).\n", key); return; }
		if (!*val) { advancedfx::Message("lens: %s = %g\n", key, LensFx_Get()[FindParam(key)]); return; }
		// The two flare colours are palette indices; their names are accepted too.
		int named = -1;
		if (0 == _stricmp(key, "flare.tint")) named = FlareTintFromName(val);
		else if (0 == _stricmp(key, "flare.streakTint")) named = StreakTintFromName(val);
		LensFx_Set(key, named >= 0 ? (double)named : atof(val));
		if (!quiet()) advancedfx::Message("lens: %s = %g\n", key, LensFx_Get()[FindParam(key)]);
		return;
	}
	if (0 == _stricmp(sub, "reset")) {
		const char* w = arg(3);
		if (!*w || 0 == _stricmp(w, "all") || 0 == _stricmp(w, "quiet")) { LensFx_ResetGroup(Group::Dof); LensFx_ResetGroup(Group::Flare); LensFx_ResetGroup(Group::Rain); }
		else if (0 == _stricmp(w, "dof")) LensFx_ResetGroup(Group::Dof);
		else if (0 == _stricmp(w, "flare")) LensFx_ResetGroup(Group::Flare);
		else if (0 == _stricmp(w, "rain")) LensFx_ResetGroup(Group::Rain);
		if (!quiet()) advancedfx::Message("lens: reset.\n");
		return;
	}
	if (0 == _stricmp(sub, "preset")) {
		const Group grp = 0 == _stricmp(arg(3), "dof") ? Group::Dof : 0 == _stricmp(arg(3), "flare") ? Group::Flare : Group::Rain;
		if (grp == Group::Rain && 0 != _stricmp(arg(3), "rain")) { advancedfx::Message("lens: preset dof|flare|rain <name>\n"); return; }
		if (!LensFx_Preset(grp, arg(4))) advancedfx::Message("lens: unknown %s preset '%s'.\n", arg(3), arg(4));
		else if (!quiet()) advancedfx::Message("lens: %s preset %s applied.\n", arg(3), arg(4));
		return;
	}
	if (0 == _stricmp(sub, "iris")) {
		const char* what = arg(3);
		if (0 == _stricmp(what, "shape")) {
			const int s = ShapeFromName(arg(4));
			if (s < 0) { advancedfx::Message("lens: iris shape circle|polygon|star|heart|ring|custom\n"); return; }
			LensFx_Set("dof.shape", s);
			if (!quiet()) advancedfx::Message("lens: iris shape %s.\n", kShapeNames[s]);
		} else if (0 == _stricmp(what, "mask")) {
			if (!LensFx_SetBuiltInIris(arg(4))) advancedfx::Message("lens: masks are diamond|cross|crescent|clover|smile\n");
			else if (!quiet()) advancedfx::Message("lens: iris mask %s.\n", arg(4));
		} else if (0 == _stricmp(what, "file")) {
			std::string path;
			for (int i = 4; i < argc; ++i) { if (0 == _stricmp(arg(i), "quiet")) continue; if (!path.empty()) path += ' '; path += arg(i); }
			std::string err;
			if (!LensFx_LoadIrisFile(path.c_str(), &err)) advancedfx::Message("lens: could not load '%s': %s\n", path.c_str(), err.c_str());
			else if (!quiet()) advancedfx::Message("lens: iris image loaded.\n");
		} else {
			advancedfx::Message("lens iris shape <name> | mask <name> | file <path>\n");
		}
		return;
	}
	if (0 == _stricmp(sub, "dirt")) {
		if (0 == _stricmp(arg(3), "off")) { ClearDirt(); if (!quiet()) advancedfx::Message("lens: dirt image cleared.\n"); return; }
		std::string path;
		for (int i = 3; i < argc; ++i) { if (0 == _stricmp(arg(i), "quiet")) continue; if (!path.empty()) path += ' '; path += arg(i); }
		std::string err;
		if (!LoadDirtFile(path.c_str(), &err)) advancedfx::Message("lens: could not load '%s': %s\n", path.c_str(), err.c_str());
		else if (!quiet()) advancedfx::Message("lens: dirt image loaded.\n");
		return;
	}
	if (0 == _stricmp(sub, "focus")) {
		if (0 == _stricmp(arg(3), "auto")) LensFx_Set("dof.auto", 1);
		else if (*arg(3)) { LensFx_Set("dof.auto", 0); LensFx_Set("dof.focus", atof(arg(3))); }
		if (!quiet()) advancedfx::Message("lens: focus %s.\n", LensFx_Get()[DofAuto] > 0.5f ? "auto" : arg(3));
		return;
	}
	advancedfx::Message("%s lens: unknown subcommand '%s' (run `%s lens help`).\n", cmd, sub, cmd);
}

// ================================================================================================
// Render thread
// ================================================================================================

void LensFx_BeginDevice(ID3D11Device* device) {
	g_renderThreadId.store(GetCurrentThreadId(), std::memory_order_relaxed);
	if (device && g.device.Get() == device && (g.ready || g_devicePending)) {
		LensFx_SetIdleReleaseHook(&OnIdleCheck);
		return;
	}
	LensFx_EndDevice();
	if (!device) return;
	g.device = device;
	g_renderThreadId.store(GetCurrentThreadId(), std::memory_order_relaxed);
	LensFx_SetIdleReleaseHook(&OnIdleCheck);
	if (g_prepared.empty()) {
		if (g_prepFailed) return;
		g_devicePending = true;
		if (!g_pending.valid()) g_pending = std::async(std::launch::async, PrepareShaders);
		SetStatusCached("Preparing lens shaders in the background");
		return;
	}
	if (CreateObjects()) { g.ready = true; SetStatusCached("Ready"); }
	else SetStatusCached("Could not create lens render objects");
}

void LensFx_EndDevice() {
	LensFx_SetIdleReleaseHook(nullptr);
	LensSunLocator_EndDevice();
	g_hasAllocatedTargets.store(false, std::memory_order_relaxed);
	g = Gpu{};
	g_devicePending = false;
}

bool LensFx_Render(ID3D11DeviceContext* immediate, ID3D11RenderTargetView* target, ID3D11DepthStencilView* depth,
	const float* worldToClip, float depthMin, float depthMax, const LensSmoke& smoke, const LensSun& sun,
	bool keyPass, bool holdFocus, LensPreview preview) {
	g_renderThreadId.store(GetCurrentThreadId(), std::memory_order_relaxed);
	Values L;
	MaskImage irisPending, dirtPending;
	bool irisChanged = false, dirtChanged = false;
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		L = Keyed(g_values);
		if (g_iris.serial != g.irisUploaded) { irisPending = g_iris; irisChanged = true; }
		if (g_dirt.serial != g.dirtUploaded) { dirtPending = g_dirt; dirtChanged = true; }
	}
	if (preview != LensPreview::Dof) L[DofDebug] = 0;
	if (preview != LensPreview::Flare) L[FlareDebug] = 0;
	bool dofOn = L[DofOn] > 0.5f && preview != LensPreview::Flare;
	const bool flareWanted = L[FlareOn] > 0.5f && preview != LensPreview::Dof;
	// A key (green screen) frame keeps its chroma clean: the flare is additive light over the
	// whole picture, so it would tint the background and the subject's edges (seen as a green
	// halo around a scoped rifle, 2026-10-20). It comes back on the next non-key frame.
	bool flareOn = flareWanted && !keyPass;
	if (flareWanted && keyPass && MvmDebugLog_Active()) {
		static unsigned s_held = 0;
		if ((s_held++ % 120) == 0)
			MvmDebugLog_LinefAlways("lens.flare", "held back: key (green screen) pass, dof=%d frames=%u", (int)dofOn, s_held);
	}
	if (!dofOn) ReleaseDofTargets();
	if (!flareWanted) ReleaseFlareTargets();
	if (!dofOn && !flareOn) {
		g.focusValid = false;
		if (!flareWanted) ReleaseMsaaCopy();
		SetStatusCached(flareWanted ? "Flare held back on the green screen pass" : "Off");
		return false;
	}
	if (!immediate || !target) return false;
	if (!PumpDevice()) return false;

	ComPtr<ID3D11Texture2D> targetTex;
	D3D11_TEXTURE2D_DESC td{};
	DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
	if (!PostPassShared::ResolveTargetInfo(target, &targetTex, td, fmt) || !targetTex) return false;
	if (td.ArraySize != 1 || td.Width < 16 || td.Height < 16) return false;

	// Depth: without a valid world depth the blur has nothing to follow, so DOF sits out the frame
	// (the flare only needs colour).
	ComPtr<ID3D11Texture2D> depthTex;
	D3D11_TEXTURE2D_DESC dd{};
	Environment::Matrix w2c{}, inv{};
	bool haveDepth = false;
	if (depth && worldToClip && depthMax > depthMin && depthMin >= 0 && depthMax <= 1) {
		ComPtr<ID3D11Resource> dr;
		depth->GetResource(&dr);
		if (dr && SUCCEEDED(dr.As(&depthTex))) {
			depthTex->GetDesc(&dd);
			for (int i = 0; i < 16; ++i) w2c[i] = worldToClip[i];
			haveDepth = dd.ArraySize == 1 && Environment::Inverse(w2c, inv);
		}
	}
	if (dofOn && !haveDepth) {
		dofOn = false; // the surfaces and the eased autofocus stay: one frame without depth is no reset
		SetStatusCached("Waiting for world depth");
		if (!flareOn) return false;
	}

	const bool msaa = td.SampleDesc.Count > 1;
	const bool useDualBlend = IsUnormTarget(fmt);
	if (dofOn && !EnsureDofTargets(td.Width, td.Height)) {
		SetStatusCached("Could not allocate lens surfaces");
		return false;
	}
	if (flareOn && !EnsureFlareTargets(td.Width, td.Height)) {
		SetStatusCached("Could not allocate lens surfaces");
		return false;
	}
	if (msaa && !useDualBlend) {
		if (!EnsureMsaaCopy(td, fmt)) {
			SetStatusCached("Could not allocate lens surfaces");
			return false;
		}
	} else {
		ReleaseMsaaCopy();
	}
	const DXGI_FORMAT dFmt = haveDepth ? dd.Format : DXGI_FORMAT_UNKNOWN;
	const UINT dSamples = haveDepth ? dd.SampleDesc.Count : 0;
	const UINT dQuality = haveDepth ? dd.SampleDesc.Quality : 0;
	const UINT dWidth = haveDepth ? dd.Width : 0;
	const UINT dHeight = haveDepth ? dd.Height : 0;
	if (g.dw != dWidth || g.dh != dHeight || g.dFormat != dFmt || g.dSamples != dSamples || g.dQuality != dQuality) {
		g.dw = dWidth; g.dh = dHeight; g.dFormat = dFmt; g.dSamples = dSamples; g.dQuality = dQuality;
		g.focusValid = false;
	}

	if (irisChanged) {
		g.irisLoaded = UploadMask(g.irisTex, irisPending);
		g.irisUploaded = irisPending.serial;
	}
	if (dirtChanged) {
		g.dirtLoaded = UploadMask(g.dirtTex, dirtPending);
		g.dirtUploaded = dirtPending.serial;
	}

	const float W = (float)td.Width, H = (float)td.Height;
	const bool autoFocus = dofOn && L[DofAuto] > 0.5f;
	if (!autoFocus) g.focusValid = false;
	// A held render reads the focus the Main render settled on; with none yet it finds its own.
	const bool advanceFocus = autoFocus && !(holdFocus && g.focusValid);

	const auto now = std::chrono::steady_clock::now();
	float dt = g.haveLastFrame ? std::chrono::duration<float>(now - g.lastFrame).count() : 0.0f;
	if (!holdFocus || advanceFocus) { g.lastFrame = now; g.haveLastFrame = true; }
	dt = std::min(std::max(dt, 0.0f), 0.25f);
	const float rad = (float)(kPi / 180.0);
	const UINT hw = g.halfBright.w, hh = g.halfBright.h, qw = g.quarterBright.w, qh = g.quarterBright.h;
	const UINT ew = g.eighthBright.w, eh = g.eighthBright.h;

	Constants k{};
	for (int i = 0; i < 16; ++i) k.inverseViewProjection[i] = inv[i];
	const DepthExtent used = UsedDepthExtent(dd.Width, dd.Height, g_worldViewport);
	k.dims = { W, H, used.width, used.height };
	if (MvmDebugLog_Active()) {
		static unsigned s_extentLog = 0;
		if ((s_extentLog++ % 120) == 0)
			MvmDebugLog_Linef("lens.depth", "color=%ux%u depth=%ux%u fmt=%d samples=%u viewport=%.0fx%.0f used=%.0fx%.0f range=%.3f..%.3f",
				td.Width, td.Height, dd.Width, dd.Height, (int)dd.Format, dd.SampleDesc.Count,
				g_worldViewport.width, g_worldViewport.height, used.width, used.height, depthMin, depthMax);
	}
	k.depthInfo = { depthMin, depthMax, 0, 0 };
	k.frame = { dt, L[DofFocusSpeed], 0, g.focusValid ? 0.f : 1.f };
	k.dofA = { L[DofMode], L[DofFocus], L[DofFstop], autoFocus ? 1.f : 0.f };
	k.dofB = { L[DofNearStart], L[DofNearEnd], L[DofFarStart], L[DofFarEnd] };
	const float maxPx = L[DofMaxBlur] * H / kReferenceHeightPx;
	k.dofC = { maxPx, L[DofGamma], L[DofWeapon], L[DofDebug] };
	k.irisA = { L[DofShape], L[DofBlades], L[DofRotation] * rad, L[DofRoundness] };
	k.irisB = { L[DofSqueeze], L[DofEdge], (float)TapCount(L), (g.irisLoaded && (int)L[DofShape] == IrisCustom) ? 1.f : 0.f };
	const FlareConstants fc = MakeFlareConstants(L, g.dirtLoaded);
	k.flareA = { fc.a[0], fc.a[1], fc.a[2], fc.a[3] };
	k.flareB = { fc.b[0], fc.b[1], fc.b[2], fc.b[3] };
	k.flareC = { fc.c[0], fc.c[1], fc.c[2], fc.c[3] };
	k.flareTint = { fc.tint[0], fc.tint[1], fc.tint[2], fc.tint[3] };
	k.streakTint = { fc.streakTint[0], fc.streakTint[1], fc.streakTint[2], fc.streakTint[3] };
	// From the frame size, not the surfaces: an effect that is off has none.
	k.lowRes = { (float)((td.Width + 3) / 4), (float)((td.Height + 3) / 4), (float)((td.Width + 7) / 8), (float)((td.Height + 7) / 8) };
	k.tileInfo = { (float)((td.Width + 15) / 16), (float)((td.Height + 15) / 16), std::ceil(maxPx / 16.0f) + 1.0f, 0 };
	k.modes = { dofOn ? 1.f : 0.f, flareOn ? 1.f : 0.f, W / H, 1.0f }; // w: BrightArea() precomputed into the 1x1 brightArea (slot t3)
	const UINT gw = dofOn ? g.tile[0].w : 1u, gh = dofOn ? g.tile[0].h : 1u;
	// The lens: the view actually drawn (CS2's 4:3 fov already widened to this frame) gives the focal
	// length with dof.followFov on; the foreground scale goes to the shader as a fraction.
	const float hFov = HorizontalFovDegrees(worldToClip);
	const float focalMm = LensFocalLength(L, hFov);
	g_liveHfov.store(hFov, std::memory_order_relaxed);
	g_liveFocalMm.store(focalMm, std::memory_order_relaxed);
	k.dofBand = { L[DofRange], focalMm, L[DofForeground] * 0.01f, 0 };
    if (dofOn) {
        const bool blurWeapon = L[DofWeapon] > 0.5f;
        k.tileInfo.w = blurWeapon ? 2.0f : 1.0f;
        if (!blurWeapon) {
            // Conservative exact tap reach (including iris shape, anamorphic squeeze, and mip-5 footprint)
            // so GatherPS skips worldMask reads only on tiles guaranteed to never touch a weapon pixel.
            float maxShapeR = 1.0f;
            const int shape = (int)L[DofShape];
            if (shape == IrisPolygon) {
                const float pMax = 1.0f / std::cos((float)kPi / std::max(L[DofBlades], 3.0f));
                maxShapeR = std::max(1.0f, pMax + (1.0f - pMax) * L[DofRoundness]);
            } else if (shape == IrisHeart) {
                maxShapeR = 2.4f;
            } else if (shape == IrisCustom) {
                maxShapeR = 1.0f + 1.0f / std::sqrt((float)TapCount(L));
            }
            const float sq = std::sqrt(std::max(L[DofSqueeze], 1.0f));
            k.dofBand.w = std::ceil((maxPx * (maxShapeR / sq) + 64.0f) / 16.0f) + 1.0f;
            k.cameraPos.w = std::ceil((maxPx * (maxShapeR * sq) + 64.0f) / 16.0f) + 1.0f;
        }
    }
	// Smoke: only with all three parts (coverage, where the smokes are, where the camera is).
	const int smokeCount = (smoke.absorbance && smoke.width && smoke.height && smoke.haveCamera && smoke.spheres)
		? std::min(smoke.count, kLensMaxSmokes) : 0;
	k.smokeInfo = { (float)smokeCount, smokeCount > 0 ? 1.f : 0.f, (float)smoke.width, (float)smoke.height };
	k.cameraPos.x = smoke.camera[0]; k.cameraPos.y = smoke.camera[1]; k.cameraPos.z = smoke.camera[2];
	for (int i = 0; i < smokeCount; ++i)
		k.smokeSpheres[i] = { smoke.spheres[i * 4], smoke.spheres[i * 4 + 1], smoke.spheres[i * 4 + 2], smoke.spheres[i * 4 + 3] };
	ID3D11ShaderResourceView* smokeSrv = smokeCount > 0 ? smoke.absorbance : nullptr;
	// The sun (LensFxMath.h, "where the sun is drawn"): the disc CS2 drew this frame when the locator saw
	// one, else the direction projected on screen (above the horizon). Depth tests it either way.
	float sunU = 0, sunV = 0;
	const bool sunDirection = sun.have && sun.dir[2] > -0.05f && SunScreenUv(worldToClip, sun.dir, sunU, sunV);
	ID3D11ShaderResourceView* sunLocated = sun.located ? LensSunLocator_Result() : nullptr;
	const bool sunOn = flareOn && haveDepth && L[FlareSun] > 0.0f && (sunDirection || sunLocated);
	const bool sunOnly = L[FlareSunOnly] > 0.5f;
	k.sunInfo = { sunU, sunV, sunOn ? L[FlareSun] : 0.0f, SunInfoBits(sunDirection, sunLocated != nullptr, sunOnly) };

	// 1. Acquire shared resolved colour & depth copies on the immediate context before recording/executing
	//    the deferred command list, sharing VRAM and copies with downstream post-passes.
	PostPassShared::ColorCopyView colorCopy{};
	if (!PostPassShared::AcquireColorCopyFromTexture(g.device.Get(), immediate, targetTex.Get(), td, fmt, colorCopy, /*needMips=*/false)) {
		SetStatusCached("Could not allocate lens surfaces");
		return false;
	}
	PostPassShared::DepthCopyView depthCopy{};
	if (dofOn || sunOn) {
		if (!PostPassShared::AcquireDepthCopy(g.device.Get(), immediate, depth, depthCopy)) {
			SetStatusCached("Could not allocate lens surfaces");
			return false;
		}
	}

	ID3D11DeviceContext* c = g.ctx.Get();
	c->ClearState();
	c->IASetInputLayout(nullptr);
	c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	c->VSSetShader(g.vs.Get(), nullptr, 0);
	ID3D11Buffer* cbs[] = { g.cb.Get() };
	c->PSSetConstantBuffers(0, 1, cbs);
	ID3D11SamplerState* samplers[] = { g.linear.Get() };
	c->PSSetSamplers(0, 1, samplers);
	c->RSSetState(g.raster.Get());
	c->OMSetDepthStencilState(g.noDepth.Get(), 0);
	const float blendFactor[4] = { 0, 0, 0, 0 };
	c->OMSetBlendState(g.opaque.Get(), blendFactor, 0xffffffff);

	struct Bind { UINT slot; ID3D11ShaderResourceView* srv; };
	auto pass = [&](ID3D11PixelShader* ps, ID3D11RenderTargetView* rtv, UINT w, UINT h, std::initializer_list<Bind> binds) {
		ID3D11ShaderResourceView* none[24] = {};
		c->PSSetShaderResources(0, 24, none);
		c->OMSetRenderTargets(1, &rtv, nullptr);
		const D3D11_VIEWPORT vp{ 0, 0, (float)w, (float)h, 0, 1 };
		c->RSSetViewports(1, &vp);
		c->PSSetShader(ps, nullptr, 0);
		for (const Bind& b : binds) c->PSSetShaderResources(b.slot, 1, &b.srv);
		c->Draw(3, 0);
	};
	// The same with two targets: the CoC pass and its mips also write the world mask.
	auto pass2 = [&](ID3D11PixelShader* ps, ID3D11RenderTargetView* rtv0, ID3D11RenderTargetView* rtv1, UINT w, UINT h,
		std::initializer_list<Bind> binds) {
		ID3D11ShaderResourceView* none[24] = {};
		c->PSSetShaderResources(0, 24, none);
		ID3D11RenderTargetView* rtvs[2] = { rtv0, rtv1 };
		c->OMSetRenderTargets(2, rtvs, nullptr);
		const D3D11_VIEWPORT vp{ 0, 0, (float)w, (float)h, 0, 1 };
		c->RSSetViewports(1, &vp);
		c->PSSetShader(ps, nullptr, 0);
		for (const Bind& b : binds) c->PSSetShaderResources(b.slot, 1, &b.srv);
		c->Draw(3, 0);
	};
	auto setPassSource = [&](UINT w, UINT h) {
		k.passInfo = { 1.0f / (float)w, 1.0f / (float)h, 0, 0 };
		c->UpdateSubresource(g.cb.Get(), 0, nullptr, &k, 0, 0);
	};
	c->UpdateSubresource(g.cb.Get(), 0, nullptr, &k, 0, 0);

	if (msaa && !useDualBlend) c->CopyResource(g.msaaCopy.tex.Get(), targetTex.Get());
	const int dms = (haveDepth && depthCopy.isMsaa) ? 1 : 0;

	// 2. Depth of field.
	if (dofOn) {
		const int cur = advanceFocus ? 1 - g.focusCur : g.focusCur;
		if (advanceFocus)
			pass(g.focusPS[dms].Get(), g.focus[cur].rtv.Get(), 1, 1,
				{ { 1, depthCopy.srv }, { 3, g.focus[g.focusCur].srv.Get() }, { 20, smokeSrv } });
		pass2(g.cocPS[dms].Get(), g.cocRtv[0].Get(), g.worldRtv[0].Get(), td.Width, td.Height,
			{ { 0, colorCopy.srv }, { 1, depthCopy.srv }, { 2, g.focus[cur].srv.Get() }, { 20, smokeSrv } });
		for (int m = 1; m < g.cocLevels; ++m)
			pass2(g.mipPS.Get(), g.cocRtv[m].Get(), g.worldRtv[m].Get(), std::max(td.Width >> m, 1u), std::max(td.Height >> m, 1u),
				{ { 4, g.cocMip[m - 1].Get() }, { 21, g.worldMip[m - 1].Get() } });
		pass(g.tilePS.Get(), g.tile[0].rtv.Get(), gw, gh, { { 4, g.cocAll.Get() }, { 21, g.worldAll.Get() } });
		pass(g.dilateH.Get(), g.tile[1].rtv.Get(), gw, gh, { { 5, g.tile[0].srv.Get() } });
		pass(g.dilateV.Get(), g.tile[0].rtv.Get(), gw, gh, { { 5, g.tile[1].srv.Get() } });
		pass(g.gatherPS.Get(), g.gather.rtv.Get(), td.Width, td.Height,
			{ { 4, g.cocAll.Get() }, { 5, g.tile[0].srv.Get() }, { 7, g.irisTex.srv.Get() }, { 21, g.worldAll.Get() } });
		pass(g.denoisePS.Get(), g.soft.rtv.Get(), td.Width, td.Height, { { 4, g.cocAll.Get() }, { 6, g.gather.srv.Get() } });
		if (advanceFocus) g.focusCur = cur;
		g.focusValid = autoFocus;
	}

	// 3. Lens flare, from the (possibly already blurred) frame.
	bool needGhostOrHalo = false;
	bool needStreak = false;
	bool needGlow = false;
	if (flareOn) {
		// The flare reads the SHARP frame, blurred or not: a lifted bokeh disc is a huge white shape, and a flare cast
		// from it would be a wash. Light sources flare where they are, in focus or not.
		ID3D11ShaderResourceView* flareSrc = colorCopy.srv;
		if (sunOn) {
			if (sunLocated) { c->OMSetRenderTargets(0, nullptr, nullptr); LensSunLocator_Resolve(c); }
			pass(g.sunPS[dms].Get(), g.sunVis.rtv.Get(), 1, 1, { { 1, depthCopy.srv }, { 20, smokeSrv }, { 23, sunLocated } });
		}
		pass(g.brightPS.Get(), g.halfBright.rtv.Get(), hw, hh, { { 8, flareSrc } });
		setPassSource(hw, hh);
		pass(g.down13PS.Get(), g.quarterBright.rtv.Get(), qw, qh, { { 9, g.halfBright.srv.Get() } });
		setPassSource(qw, qh);
		pass(g.down13PS.Get(), g.eighthBright.rtv.Get(), ew, eh, { { 9, g.quarterBright.srv.Get() } });
		// Precompute the 256-tap BrightArea() once into a 1x1 target (read by CompositeAffine via slot t3).
		pass(g.brightAreaPS.Get(), g.brightArea.rtv.Get(), 1, 1, { { 14, g.eighthBright.srv.Get() } });

		const bool flareVisible = L[FlareIntensity] > 0.0f;
		needGhostOrHalo = flareVisible && (L[FlareGhosts] > 0.5f || L[FlareHalo] > 0.0f);
		needStreak = flareVisible && (L[FlareStreak] > 0.0f || L[FlareStar] > 0.0f);
		needGlow = flareVisible && (L[FlareGlow] > 0.0f);
		if (needGhostOrHalo || needStreak || needGlow) {
			// The source map: the bright pass kept only where the source is small (a bright ring around it drops
			// it) and faded at the frame edge. Everything after this reads the source map, never the bright pass.
			pass(g.sourcePS.Get(), g.sourceQ.rtv.Get(), qw, qh,
				{ { 8, flareSrc }, { 9, g.quarterBright.srv.Get() }, { 14, g.eighthBright.srv.Get() }, { 22, g.sunVis.srv.Get() }, { 23, sunLocated } });
			if (needGhostOrHalo || needGlow) {
				pass(g.down13PS.Get(), g.sourceE.rtv.Get(), ew, eh, { { 9, g.sourceQ.srv.Get() } });
				if (needGhostOrHalo) {
					// Each aperture tap reads its full footprint, preventing sparse ghost dots.
					c->OMSetRenderTargets(0, nullptr, nullptr);
					c->GenerateMips(g.sourceE.srv.Get());
					// Reuse quarterBright as ghostSrc (no longer read after SourcePS).
					pass(g.apertureBlurPS.Get(), g.quarterBright.rtv.Get(), qw, qh, { { 18, g.sourceE.srv.Get() } });
					pass(g.ghostPS.Get(), g.ghostOut.rtv.Get(), qw, qh, { { 16, g.quarterBright.srv.Get() } });
				}
			}
			if (needStreak) {
				if (L[FlareStreak] > 0.0f)
					pass(g.sourceHPS.Get(), g.sourceH.rtv.Get(), ew, hh, { { 17, g.sourceQ.srv.Get() } });
				// Reuse halfBright as streakOut (no longer read after Down13PS).
				pass(g.streakPS.Get(), g.halfBright.rtv.Get(), hw, hh,
					{ { 17, g.sourceQ.srv.Get() }, { 19, L[FlareStreak] > 0.0f ? g.sourceH.srv.Get() : nullptr } });
			}
			if (needGlow) {
				// Reuse eighthBright as glowB (no longer read after BrightAreaPS + SourcePS).
				pass(g.glowH.Get(), g.eighthBright.rtv.Get(), ew, eh, { { 18, g.sourceE.srv.Get() } });
				pass(g.glowV.Get(), g.glowA.rtv.Get(), ew, eh, { { 12, g.eighthBright.srv.Get() } });
			}
		}
	}

	// 4. Composite back onto the engine's target.
	ID3D11ShaderResourceView* ghostSrv = needGhostOrHalo ? g.ghostOut.srv.Get() : nullptr;
	ID3D11ShaderResourceView* streakSrv = needStreak ? g.halfBright.srv.Get() : nullptr;
	ID3D11ShaderResourceView* glowSrv = needGlow ? g.glowA.srv.Get() : nullptr;
	if (useDualBlend) {
		c->OMSetBlendState(g.dualBlend.Get(), blendFactor, 0xffffffff);
		pass(g.compositeDualPS.Get(), target, td.Width, td.Height,
			{ { 3, flareOn ? g.brightArea.srv.Get() : nullptr },
			  { 4, dofOn ? g.cocAll.Get() : nullptr }, { 6, dofOn ? g.soft.srv.Get() : nullptr },
			  { 10, ghostSrv }, { 11, streakSrv }, { 12, glowSrv },
			  { 15, g.dirtTex.srv.Get() }, { 22, sunOn ? g.sunVis.srv.Get() : nullptr } });
	} else {
		pass(g.compositePS[msaa ? 1 : 0].Get(), target, td.Width, td.Height,
			{ { 0, colorCopy.srv }, { 3, flareOn ? g.brightArea.srv.Get() : nullptr },
			  { 4, dofOn ? g.cocAll.Get() : nullptr }, { 6, dofOn ? g.soft.srv.Get() : nullptr },
			  { 10, ghostSrv }, { 11, streakSrv }, { 12, glowSrv },
			  { 13, msaa ? g.msaaCopy.srv.Get() : nullptr }, { 15, g.dirtTex.srv.Get() },
			  { 22, sunOn ? g.sunVis.srv.Get() : nullptr } });
	}
	c->ClearState();
	// The disc found for this render is used up: the next render finds its own.
	if (sun.located) LensSunLocator_Clear(c);

	ComPtr<ID3D11CommandList> list;
	if (FAILED(c->FinishCommandList(FALSE, &list))) {
		SetStatusCached("Could not submit lens frame");
		return false;
	}
	{ GPU_PASS_SCOPE(immediate, "lens: depth of field, flare"); immediate->ExecuteCommandList(list.Get(), TRUE); }
	PostPassShared::InvalidateSceneColor();
	g_frames.fetch_add(1, std::memory_order_relaxed);

	// Diagnostics: while mvm_debug runs, read back where autofocus is sitting and say what was drawn.
	if (MvmDebugLog_Active()) {
		if (autoFocus && !g.focusStaging) {
			RenderPrivateTextureScope priv;
			D3D11_TEXTURE2D_DESC d{};
			d.Width = d.Height = 1; d.MipLevels = d.ArraySize = 1; d.Format = DXGI_FORMAT_R32_FLOAT;
			d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			g.device->CreateTexture2D(&d, nullptr, &g.focusStaging);
		}
		if (autoFocus && g.focusStaging) {
			D3D11_MAPPED_SUBRESOURCE map{};
			if (g.probeCounter > 0 && SUCCEEDED(immediate->Map(g.focusStaging.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &map))) {
				g.probedFocus = *(const float*)map.pData;
				MvmDebugLog_Linef("lens.focus", "autofocus distance=%.2f units", g.probedFocus);
				immediate->Unmap(g.focusStaging.Get(), 0);
			}
			immediate->CopyResource(g.focusStaging.Get(), g.focus[g.focusCur].tex.Get());
		}
		if ((g.probeCounter++ % 120) == 0) {
			MvmDebugLog_Linef("lens.frame",
				"dof=%d flare=%d target=%ux%u samples=%u fmt=%d depth=%ux%u depthSamples=%u depthFmt=%d mode=%d shape=%d "
				"depthCopy=%ux%u focus=%.1f fstop=%.2f band=%.0f maxBlurPx=%.1f taps=%d auto=%d iris=%d ghosts=%d streak=%.2f star=%.2f threshold=%.2f "
				"smoke: absorbance=%ux%u spheres=%d camera=%d used=%d sun: have=%d dir=(%.3f %.3f %.3f) on=%d uv=(%.3f %.3f)",
				(int)dofOn, (int)flareOn, td.Width, td.Height, td.SampleDesc.Count, (int)fmt, dd.Width, dd.Height,
				dd.SampleDesc.Count, (int)dd.Format, (int)L[DofMode], (int)L[DofShape], g.dw, g.dh, L[DofFocus], L[DofFstop], L[DofRange], maxPx,
				TapCount(L), (int)autoFocus, (int)g.irisLoaded, (int)L[FlareGhosts], L[FlareStreak], L[FlareStar], L[FlareThreshold],
				smoke.absorbance ? smoke.width : 0u, smoke.absorbance ? smoke.height : 0u, smoke.count, (int)smoke.haveCamera, smokeCount,
				(int)sun.have, sun.dir[0], sun.dir[1], sun.dir[2], (int)sunOn, sunU, sunV);
			// The lens the shader was handed this frame and the blur it gives (CircleOfConfusion, the C++
			// mirror of CoC) at the focus distance in use and at multiples of it, so a log shows how the
			// background grows with distance and what dof.foreground leaves of the foreground.
			if (dofOn && (int)L[DofMode] == 0) {
				const float s = (autoFocus && g.probedFocus > 0) ? g.probedFocus : L[DofFocus];
				auto coc = [&](float d) { return CircleOfConfusion(L, d, s, W, H, hFov); };
				MvmDebugLog_Linef("lens.coc",
					"hfov=%.2f deg follow=%d focal=%.1f mm (setting %.1f) fstop=%.2f foreground=%.0f%% focus=%.1f units%s "
					"px: 0.5x=%.2f 0.75x=%.2f 1x=%.2f 2x=%.2f 4x=%.2f 10x=%.2f sky=%.2f (max %.1f)",
					hFov, (int)(L[DofFollowFov] > 0.5f), focalMm, L[DofFocalLength], L[DofFstop], L[DofForeground], s,
					autoFocus ? " (auto)" : "", coc(0.5f * s), coc(0.75f * s), coc(s), coc(2.0f * s), coc(4.0f * s), coc(10.0f * s),
					coc(kFarSky), maxPx);
			}
		}
	}
	SetStatusCached("Rendering");
	return true;
}

} // namespace Filmmaker
