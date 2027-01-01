#define NOMINMAX
#include "WorldWarpRender.h"
#include "WorldWarp.h"
#include "WorldWarpDxbcMath.h"
#include "WorldWarpShader.h"

#include "../Debug/MvmDebugLog.h"
#include "../Environment/EnvironmentShaderCompiler.h"
#include "../Render/OwnShaderCreationScope.h"
#include "../Render/RenderPrivateTextureScope.h"
#include "../Render/WorldDepthExtentMath.h"

#include <d3d11_1.h>
#include <d3d11shader.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace Filmmaker::WorldWarp {
using Microsoft::WRL::ComPtr;
namespace Dx = WorldWarpDxbc;
namespace {

constexpr UINT kViewSlot = Dx::kSnippetNativeViewSlot; // b12 of the hull and domain shader
constexpr UINT kWarpSlot = Dx::kWarpConstantSlot;      // b13
constexpr float kRelaxedPull = 3e-7f;
constexpr int kWarmPerFrame = 8;       // new hull/domain pairs the driver may see in one frame
constexpr int kMaxWarmFrames = 600;    // past this the bend is shown whatever is still missing

// ---- what is known about CS2's vertex shaders ------------------------------------------------------

struct Layout { // one pair serves every vertex shader with the same output signature
	ComPtr<ID3D11HullShader> hull;
	ComPtr<ID3D11DomainShader> domain;
	ID3D11PixelShader* picture = nullptr; // debug picture, owned by g_pictures
	bool warm = false; // render thread: the driver has seen it in a draw
};

enum class State : uint8_t { New, Queued, Ready, Unusable };
enum class Strip : uint8_t { None, Queued, Done };

struct Program { // one per distinct bytecode; CS2 creates several shader objects from the same one
	std::vector<uint8_t> code;
	std::atomic<State> state{ State::New };
	std::atomic<bool> urgent{ false };       // a draw is waiting for it
	unsigned viewSlot = 0;                   // written before state becomes Ready
	Layout* layout = nullptr;                // owned by g_layouts; null: no pair, strip path only
	std::atomic<Strip> stripState{ Strip::None };
	ID3D11VertexShader* strip = nullptr;     // owned by g_strips, written before stripState becomes Done
};

// {5A83C1D9-2B0E-4E61-9C4F-7E3B1D60A2F4}
const GUID kProgramGuid = { 0x5a83c1d9, 0x2b0e, 0x4e61, { 0x9c, 0x4f, 0x7e, 0x3b, 0x1d, 0x60, 0xa2, 0xf4 } };

// Attached to the game's shader object as private data. Holds no D3D object, so releasing it inside
// D3D11's own destruction path is safe.
struct TrackedVs final : public IUnknown {
	std::atomic<ULONG> refs{ 1 };
	std::shared_ptr<Program> program;
	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
		if (!ppv) return E_POINTER;
		*ppv = nullptr;
		if (riid != __uuidof(IUnknown)) return E_NOINTERFACE;
		*ppv = static_cast<IUnknown*>(this);
		AddRef();
		return S_OK;
	}
	ULONG STDMETHODCALLTYPE AddRef() override { return refs.fetch_add(1, std::memory_order_relaxed) + 1; }
	ULONG STDMETHODCALLTYPE Release() override {
		const ULONG left = refs.fetch_sub(1, std::memory_order_acq_rel) - 1;
		if (left == 0) delete this;
		return left;
	}
};

std::mutex g_programLock;
std::unordered_map<std::string, std::weak_ptr<Program>> g_programs; // by the DXBC digest and size
thread_local bool g_creatingShader = false;

bool HasBytes(const void* data, size_t size, const char* needle) {
	const char* first = static_cast<const char*>(data);
	const size_t length = std::strlen(needle);
	return size >= length && std::search(first, first + size, needle, needle + length) != first + size;
}

// ---- the background worker -------------------------------------------------------------------------

struct Job { std::shared_ptr<Program> program; bool strip = false; };

std::mutex g_jobLock;
std::condition_variable g_jobSignal;
std::deque<Job> g_urgentJobs, g_jobs;
bool g_stopWorker = false;            // under g_jobLock
std::mutex g_workerLock;              // start and stop
std::thread g_worker;
std::atomic<bool> g_workerRunning{ false };
std::atomic<bool> g_bendFailed{ false };

// Worker thread only, cleared after it has stopped.
std::unordered_map<std::string, std::unique_ptr<Layout>> g_layouts; // by the output signature
std::vector<ComPtr<ID3D11VertexShader>> g_strips;

std::atomic<uint32_t> g_countReady{ 0 }, g_countUnusable{ 0 }, g_countLayouts{ 0 }, g_countNoPair{ 0 }, g_countStrips{ 0 };

struct Templates {
	ComPtr<ID3DBlob> hull, domain, picture;
	Dx::WarpSnippet snippet;
};

ComPtr<ID3D11Device> g_device; // set in BeginDevice, cleared in EndDevice

ComPtr<ID3D11PixelShader> g_pictures[32]; // debug picture by position register, worker only

ComPtr<ID3DBlob> Compile(const char* source, size_t size, const char* entry, const char* profile) {
	ComPtr<ID3DBlob> code, errors;
	const HRESULT hr = Environment::CompileEnvironmentShader(source, size, "WorldWarp", nullptr, entry, profile,
		D3DCOMPILE_OPTIMIZATION_LEVEL3, &code, &errors);
	if (FAILED(hr) || !code) {
		MvmDebugLog_LinefAlways("worldwarp", "compile %s failed: 0x%08x %s", entry, unsigned(hr),
			errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
		return {};
	}
	return code;
}

// True when the shader really transforms with CS2's view: other shaders only declare the buffer (a
// full-screen smoke, blur or fire pass) and must stay where they are.
bool TransformsWithView(const Program& p, unsigned& slot) {
	using Reflect = HRESULT(WINAPI*)(LPCVOID, SIZE_T, REFIID, void**);
	static const Reflect reflect = []() -> Reflect {
		HMODULE compiler = Environment::EnvironmentShaderCompiler();
		return compiler ? reinterpret_cast<Reflect>(GetProcAddress(compiler, "D3DReflect")) : nullptr;
	}();
	// The sky dome is placed by its own matrix; the smoke and ambient-occlusion proxies cover boxes in
	// screen space and rebuild the world from depth.
	if (!reflect || HasBytes(p.code.data(), p.code.size(), "g_matSkyWsToOs") || HasBytes(p.code.data(), p.code.size(), "g_vMinBounds"))
		return false;
	ComPtr<ID3D11ShaderReflection> r;
	if (FAILED(reflect(p.code.data(), p.code.size(), __uuidof(ID3D11ShaderReflection), &r)) || !r) return false;
	const char* const name = "PerViewConstantBuffer_t";
	D3D11_SHADER_INPUT_BIND_DESC bind{};
	if (FAILED(r->GetResourceBindingDescByName(name, &bind)) || bind.Type != D3D_SIT_CBUFFER || bind.BindPoint >= kViewSlot) return false;
	auto* cb = r->GetConstantBufferByName(name);
	D3D11_SHADER_VARIABLE_DESC matrix{}, offset{};
	if (!cb || FAILED(cb->GetVariableByName("g_matWorldToProjection")->GetDesc(&matrix))
		|| matrix.StartOffset != 0 || matrix.Size != 64 || !(matrix.uFlags & D3D_SVF_USED)) return false;
	D3D11_SHADER_TYPE_DESC type{};
	if (FAILED(cb->GetVariableByName("g_matWorldToProjection")->GetType()->GetDesc(&type)) || type.Class != D3D_SVC_MATRIX_COLUMNS) return false;
	if (SUCCEEDED(cb->GetVariableByName("g_vWorldToCameraOffset")->GetDesc(&offset)) && offset.StartOffset != 24 * 16) return false;
	slot = bind.BindPoint;
	return true;
}

void Analyze(ID3D11Device* device, const Templates& t, Program& p) {
	unsigned slot = 0, position = 0;
	std::vector<uint8_t> signature;
	std::vector<Dx::SignatureElement> elements;
	if (!TransformsWithView(p, slot)) {
		g_countUnusable.fetch_add(1, std::memory_order_relaxed);
		p.state.store(State::Unusable, std::memory_order_release);
		return;
	}
	p.viewSlot = slot;
	if (Dx::ReadOutputSignature(p.code.data(), p.code.size(), signature, elements, position)) {
		auto& entry = g_layouts[std::string(signature.begin(), signature.end())];
		if (!entry) {
			entry = std::make_unique<Layout>();
			std::vector<uint8_t> hull, domain;
			Filmmaker::Render::ScopedOwnShaderCreation ownShaderScope;
			if (Dx::BuildTessellationDxbc(t.hull->GetBufferPointer(), t.hull->GetBufferSize(), t.domain->GetBufferPointer(),
					t.domain->GetBufferSize(), signature, elements, position, hull, domain)
				&& SUCCEEDED(device->CreateHullShader(hull.data(), hull.size(), nullptr, &entry->hull))
				&& SUCCEEDED(device->CreateDomainShader(domain.data(), domain.size(), nullptr, &entry->domain))) {
				g_countLayouts.fetch_add(1, std::memory_order_relaxed);
				auto& picture = g_pictures[position & 31];
				std::vector<uint8_t> pixel;
				if (!picture && t.picture && Dx::RetargetPixelPosition(t.picture->GetBufferPointer(), t.picture->GetBufferSize(), position, pixel))
					device->CreatePixelShader(pixel.data(), pixel.size(), nullptr, &picture);
				entry->picture = picture.Get();
			} else {
				entry->hull.Reset();
				MvmDebugLog_LinefAlways("worldwarp", "no hull/domain pair for a signature of %zu elements", elements.size());
			}
		}
		if (entry->hull) p.layout = entry.get();
	}
	if (!p.layout) g_countNoPair.fetch_add(1, std::memory_order_relaxed);
	g_countReady.fetch_add(1, std::memory_order_relaxed);
	p.state.store(State::Ready, std::memory_order_release);
}

void BuildStrip(ID3D11Device* device, const Templates& t, Program& p) {
	std::vector<uint8_t> code;
	ComPtr<ID3D11VertexShader> vs;
	if (t.snippet.valid && Dx::PatchVertexShaderDxbc(p.code.data(), p.code.size(), p.viewSlot, t.snippet, code)) {
		g_creatingShader = true;
		HRESULT hr = E_FAIL;
		{
			Filmmaker::Render::ScopedOwnShaderCreation ownShaderScope;
			hr = device->CreateVertexShader(code.data(), code.size(), nullptr, &vs);
		}
		g_creatingShader = false;
		if (SUCCEEDED(hr) && vs) {
			g_strips.push_back(vs);
			p.strip = vs.Get();
			g_countStrips.fetch_add(1, std::memory_order_relaxed);
		}
	}
	p.stripState.store(Strip::Done, std::memory_order_release);
}

void WorkerMain(ComPtr<ID3D11Device> device) {
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
	const ULONGLONG started = GetTickCount64();
	RenderPrivateTextureScope priv;
	Templates t;
	t.hull = Compile(kWarpHlsl, sizeof(kWarpHlsl) - 1, "WarpHS", "hs_5_0");
	t.domain = Compile(kWarpHlsl, sizeof(kWarpHlsl) - 1, "WarpDS", "ds_5_0");
	const auto snippet = Compile(kWarpHlsl, sizeof(kWarpHlsl) - 1, "WarpSnippetVS", "vs_5_0");
	if (!snippet || !Dx::ExtractWarpSnippet(snippet->GetBufferPointer(), snippet->GetBufferSize(), t.snippet))
		MvmDebugLog_LinefAlways("worldwarp", "no vertex-shader bend for strips");
	if (!t.hull || !t.domain) {
		g_bendFailed.store(true, std::memory_order_release);
		g_workerRunning.store(false, std::memory_order_release);
		return;
	}
	t.picture = Compile(kWarpHlsl, sizeof(kWarpHlsl) - 1, "WarpPicturePS", "ps_5_0");
	MvmDebugLog_LinefAlways("worldwarp", "shaders ready after %llu ms", GetTickCount64() - started);
	bool wasBusy = true;
	for (;;) {
		Job job;
		{
			std::unique_lock<std::mutex> lock(g_jobLock);
			if (wasBusy && !g_stopWorker && g_urgentJobs.empty() && g_jobs.empty()) {
				wasBusy = false;
				MvmDebugLog_LinefAlways("worldwarp", "vertex shaders examined after %llu ms: %u bend, %u stay, %u signatures, %u without a pair",
					GetTickCount64() - started, g_countReady.load(), g_countUnusable.load(), g_countLayouts.load(), g_countNoPair.load());
			}
			g_jobSignal.wait(lock, [] { return g_stopWorker || !g_urgentJobs.empty() || !g_jobs.empty(); });
			if (g_stopWorker) return;
			auto& queue = g_urgentJobs.empty() ? g_jobs : g_urgentJobs;
			job = std::move(queue.front());
			queue.pop_front();
		}
		if (job.strip) BuildStrip(device.Get(), t, *job.program);
		else if (job.program->state.load(std::memory_order_acquire) == State::Queued) Analyze(device.Get(), t, *job.program);
	}
}

void Queue(const std::shared_ptr<Program>& program, bool strip, bool urgent) {
	{
		std::lock_guard<std::mutex> lock(g_jobLock);
		(urgent ? g_urgentJobs : g_jobs).push_back({ program, strip });
	}
	g_jobSignal.notify_one();
}

// ---- render thread ---------------------------------------------------------------------------------

struct Counters {
	uint32_t world = 0, sky = 0, strips = 0; // bent draws
	uint32_t pending = 0;                    // draws whose shader was not ready
	uint32_t dropped = 0;                    // pending draws left out while the bend is shown
	uint32_t untracked = 0, unusable = 0, foreignSize = 0, noDepth = 0, deferred = 0, patches = 0;
};

FrameInput g_frame;
std::atomic<bool> g_bendActive{ false };
bool g_showing = false;   // the scene is ready and bent; until then pairs are warmed with an identity bend
int g_warmFrames = 0, g_warmedThisFrame = 0;
Counters g_count;
std::atomic<uint32_t> g_deferredDraws{ 0 };

std::mutex g_reportLock;
Counters g_lastCount;
bool g_lastShowing = false;
WarpConstants g_lastWorld;

enum Cb { kCbWorld, kCbPulled, kCbSky, kCbIdentity, kCbCount };

template <class Desc, class Object> struct StateCache {
	std::vector<std::pair<Desc, ComPtr<Object>>> items;
	Object* Find(const Desc& d) const {
		for (const auto& i : items) if (std::memcmp(&i.first, &d, sizeof(d)) == 0) return i.second.Get();
		return nullptr;
	}
	Object* Add(const Desc& d, ComPtr<Object> object) {
		if (items.size() >= 256) items.clear();
		items.emplace_back(d, std::move(object));
		return items.back().second.Get();
	}
};

struct Gpu {
	ComPtr<ID3D11Buffer> warp[kCbCount];
	StateCache<D3D11_DEPTH_STENCIL_DESC, ID3D11DepthStencilState> depth;
	StateCache<D3D11_RASTERIZER_DESC, ID3D11RasterizerState> raster;
} g_gpu;

bool UploadWarp(const FrameInput& f) {
	if (!g_device) return false;
	for (auto& cb : g_gpu.warp) {
		if (cb) continue;
		RenderPrivateTextureScope priv;
		const D3D11_BUFFER_DESC d{ sizeof(WarpConstants), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
		if (FAILED(g_device->CreateBuffer(&d, nullptr, &cb))) return false;
	}
	ComPtr<ID3D11DeviceContext> ctx;
	g_device->GetImmediateContext(&ctx);
	WarpConstants world = f.world, sky = f.sky;
	world.viewWidth = sky.viewWidth = g_worldViewport.width;
	world.viewHeight = sky.viewHeight = g_worldViewport.height;
	if (f.flags & kFlagStraight) world.mode = sky.mode = 0.0f;
	WarpConstants pulled = world, identity = world;
	pulled.depthPull = kRelaxedPull;
	identity.mode = 0.0f;
	const WarpConstants* const source[kCbCount] = { &world, &pulled, &sky, &identity };
	for (int i = 0; i < kCbCount; ++i) ctx->UpdateSubresource(g_gpu.warp[i].Get(), 0, nullptr, source[i], 0, 0);
	return true;
}

// The viewport of a world pass, or of one of the half and quarter size passes (particles) that belong
// to it. The panels of the HUD and menus render models at sizes of their own.
bool IsSceneSize(const D3D11_VIEWPORT& vp) {
	const DepthExtent scene = g_worldViewport;
	if (scene.width < 256.0f || scene.height < 256.0f) return vp.Width >= 256.0f && vp.Height >= 256.0f;
	for (float d : { 1.0f, 2.0f, 4.0f })
		if (std::fabs(vp.Width * d - scene.width) <= d && std::fabs(vp.Height * d - scene.height) <= d) return true;
	return false;
}

ID3D11DepthStencilState* DepthVariant(D3D11_DEPTH_STENCIL_DESC d, bool write) {
	d.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
	if (write) d.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
	if (auto* known = g_gpu.depth.Find(d)) return known;
	RenderPrivateTextureScope priv;
	ComPtr<ID3D11DepthStencilState> state;
	if (FAILED(g_device->CreateDepthStencilState(&d, &state))) return nullptr;
	return g_gpu.depth.Add(d, state);
}

ID3D11RasterizerState* TwoSided(D3D11_RASTERIZER_DESC d) {
	d.CullMode = D3D11_CULL_NONE;
	if (auto* known = g_gpu.raster.Find(d)) return known;
	RenderPrivateTextureScope priv;
	ComPtr<ID3D11RasterizerState> state;
	if (FAILED(g_device->CreateRasterizerState(&d, &state))) return nullptr;
	return g_gpu.raster.Add(d, state);
}

// The hull and domain shader read the same per-view constants the vertex shader was given, sub-range
// included.
void BindView(ID3D11DeviceContext* ctx, unsigned slot, ID3D11Buffer* warp) {
	ComPtr<ID3D11Buffer> view;
	UINT first = 0, count = 0;
	ComPtr<ID3D11DeviceContext1> ctx1;
	if (SUCCEEDED(ctx->QueryInterface(IID_PPV_ARGS(&ctx1)))) ctx1->VSGetConstantBuffers1(slot, 1, &view, &first, &count);
	else ctx->VSGetConstantBuffers(slot, 1, &view);
	if (ctx1 && first != 0) {
		ctx1->HSSetConstantBuffers1(kViewSlot, 1, view.GetAddressOf(), &first, &count);
		ctx1->DSSetConstantBuffers1(kViewSlot, 1, view.GetAddressOf(), &first, &count);
		ctx->HSSetConstantBuffers(kWarpSlot, 1, &warp);
		ctx->DSSetConstantBuffers(kWarpSlot, 1, &warp);
		return;
	}
	static_assert(kWarpSlot == kViewSlot + 1, "bound as one range");
	ID3D11Buffer* const both[2] = { view.Get(), warp };
	ctx->HSSetConstantBuffers(kViewSlot, 2, both);
	ctx->DSSetConstantBuffers(kViewSlot, 2, both);
}

// ---- the probe: what the card really holds in a draw's per-view constants --------------------------

struct ProbeSample {
	ComPtr<ID3D11Buffer> copy;
	ID3D11Buffer* view = nullptr; // identity only
	UINT first = 0, count = 0;
	D3D11_VIEWPORT vp{};
	WarpConstants warp;
	float worldToClip[16] = {};
	char shader[96] = {};
	uint32_t draws = 0;
};
constexpr size_t kProbeSamples = 12;
std::atomic<bool> g_probeRequested{ false };
bool g_probing = false;
int g_probeAge = 0;
std::vector<ProbeSample> g_probe;

void ProbeDraw(ID3D11DeviceContext* ctx, ID3D11VertexShader* vs, unsigned slot, const D3D11_VIEWPORT& vp, bool sky) {
	ComPtr<ID3D11Buffer> view;
	UINT first = 0, count = 0;
	ComPtr<ID3D11DeviceContext1> ctx1;
	if (SUCCEEDED(ctx->QueryInterface(IID_PPV_ARGS(&ctx1)))) ctx1->VSGetConstantBuffers1(slot, 1, &view, &first, &count);
	else ctx->VSGetConstantBuffers(slot, 1, &view);
	if (!view) return;
	for (auto& s : g_probe)
		if (s.view == view.Get() && s.first == first && s.vp.MinDepth == vp.MinDepth && s.vp.Width == vp.Width) { ++s.draws; return; }
	if (g_probe.size() >= kProbeSamples) return;
	ProbeSample s;
	D3D11_BUFFER_DESC d{};
	view->GetDesc(&d);
	d.Usage = D3D11_USAGE_STAGING;
	d.BindFlags = d.MiscFlags = d.StructureByteStride = 0;
	d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	RenderPrivateTextureScope priv;
	if (FAILED(g_device->CreateBuffer(&d, nullptr, &s.copy))) return;
	ctx->CopyResource(s.copy.Get(), view.Get());
	s.view = view.Get();
	s.first = first;
	s.count = count;
	s.vp = vp;
	s.warp = sky ? g_frame.sky : g_frame.world;
	std::memcpy(s.worldToClip, g_frame.worldToClip, sizeof(s.worldToClip));
	UINT size = sizeof(s.shader) - 1;
	if (FAILED(vs->GetPrivateData(WKPDID_D3DDebugObjectName, &size, s.shader))) size = 0;
	s.shader[(std::min)(size, UINT(sizeof(s.shader) - 1))] = 0;
	s.draws = 1;
	g_probe.push_back(std::move(s));
}

void ReportProbe(ID3D11DeviceContext* ctx) {
	MvmDebugLog_LinefAlways("worldwarp.probe", "%zu different per-view buffers in one frame of bent draws", g_probe.size());
	for (const auto& s : g_probe) {
		D3D11_MAPPED_SUBRESOURCE m{};
		D3D11_BUFFER_DESC d{};
		s.copy->GetDesc(&d);
		if (d.ByteWidth < (s.first + 25) * 16 || FAILED(ctx->Map(s.copy.Get(), 0, D3D11_MAP_READ, 0, &m))) {
			MvmDebugLog_LinefAlways("worldwarp.probe", "  buffer of %u bytes, first %u: not readable", d.ByteWidth, s.first);
			continue;
		}
		float r[25][4];
		std::memcpy(r, static_cast<const char*>(m.pData) + size_t(s.first) * 16, sizeof(r));
		ctx->Unmap(s.copy.Get(), 0);
		// The game's own formula, once with the registers as columns and once as rows.
		float columns[16], rows[16];
		for (int i = 0; i < 4; ++i)
			for (int j = 0; j < 4; ++j) { columns[i * 4 + j] = r[j][i]; rows[i * 4 + j] = r[i][j]; }
		double eyeColumns[3] = {}, eyeRows[3] = {};
		const bool haveColumns = CameraFromWorldToClip(columns, eyeColumns), haveRows = CameraFromWorldToClip(rows, eyeRows);
		for (int i = 0; i < 3; ++i) { eyeColumns[i] -= r[24][i]; eyeRows[i] -= r[24][i]; }
		// A point 512 units ahead: its place on screen by the draw's constants and by the engine's matrix.
		const float* e = s.worldToClip;
		const float length = std::sqrt(e[12] * e[12] + e[13] * e[13] + e[14] * e[14]);
		const float k = length > 1e-6f ? 512.0f / length : 0.0f;
		const float p[3] = { s.warp.camera[0] + e[12] * k + 40.0f, s.warp.camera[1] + e[13] * k, s.warp.camera[2] + e[14] * k + 20.0f };
		const auto screen = [&](const float* a, const float* offset, float out[2]) {
			float c[4];
			for (int i = 0; i < 4; ++i)
				c[i] = a[i * 4] * (p[0] + offset[0]) + a[i * 4 + 1] * (p[1] + offset[1]) + a[i * 4 + 2] * (p[2] + offset[2]) + a[i * 4 + 3];
			out[0] = (c[0] / c[3] * 0.5f + 0.5f) * s.vp.Width;
			out[1] = (0.5f - c[1] / c[3] * 0.5f) * s.vp.Height;
		};
		const float none[3] = {};
		float byDraw[2], byEngine[2];
		screen(columns, r[24], byDraw);
		screen(e, none, byEngine);
		MvmDebugLog_LinefAlways("worldwarp.probe",
			"  draws=%u depth=%.2f-%.2f size=%.0fx%.0f first=%u count=%u bytes=%u skyScale=%.0f | engine eye (%.1f %.1f %.1f), by columns%s (%.1f %.1f %.1f), by rows%s (%.1f %.1f %.1f)"
			" | point (%.0f %.0f %.0f) at pixel %.1f %.1f, engine %.1f %.1f | offset (%.1f %.1f %.1f %.1f) | %s",
			s.draws, s.vp.MinDepth, s.vp.MaxDepth, s.vp.Width, s.vp.Height, s.first, s.count, d.ByteWidth, s.warp.skyScale,
			s.warp.camera[0], s.warp.camera[1], s.warp.camera[2], haveColumns ? "" : " none", eyeColumns[0], eyeColumns[1], eyeColumns[2],
			haveRows ? "" : " none", eyeRows[0], eyeRows[1], eyeRows[2], p[0], p[1], p[2], byDraw[0], byDraw[1], byEngine[0], byEngine[1],
			r[24][0], r[24][1], r[24][2], r[24][3], s.shader[0] ? s.shader : "unnamed");
	}
}

} // namespace

// ---- shaders ---------------------------------------------------------------------------------------

bool CreatingShader() { return g_creatingShader; }

void EnsureWorker() {
	std::lock_guard<std::mutex> lock(g_workerLock);
	if (g_worker.joinable() || !g_device) return;
	if (g_device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED) {
		MvmDebugLog_LinefAlways("worldwarp", "single-threaded D3D11 device: no background shader work, World Effects stay off");
		return;
	}
	g_worker = std::thread(WorkerMain, g_device);
	g_workerRunning.store(true, std::memory_order_release);
	std::vector<std::shared_ptr<Program>> known;
	{
		std::lock_guard<std::mutex> programs(g_programLock);
		for (const auto& entry : g_programs)
			if (auto p = entry.second.lock()) known.push_back(std::move(p));
	}
	for (const auto& p : known) {
		State expected = State::New;
		if (p->state.compare_exchange_strong(expected, State::Queued)) Queue(p, false, false);
	}
}

void NoteVertexShader(ID3D11VertexShader* shader, const void* bytecode, size_t bytes) {
	if (!shader || !bytecode || bytes < 64 || g_creatingShader) return;
	if (!HasBytes(bytecode, bytes, "PerViewConstantBuffer_t") || !HasBytes(bytecode, bytes, "g_matWorldToProjection")) return;
	const auto* raw = static_cast<const uint8_t*>(bytecode);
	std::string key(reinterpret_cast<const char*>(raw + 4), 16); // the container's digest
	key.append(reinterpret_cast<const char*>(&bytes), sizeof(bytes));
	std::shared_ptr<Program> program;
	{
		std::lock_guard<std::mutex> lock(g_programLock);
		auto& entry = g_programs[key];
		program = entry.lock();
		if (!program) {
			program = std::make_shared<Program>();
			program->code.assign(raw, raw + bytes);
			entry = program;
		}
	}
	auto* tracked = new TrackedVs();
	tracked->program = program;
	shader->SetPrivateDataInterface(kProgramGuid, tracked);
	tracked->Release();
	State expected = State::New;
	if (g_workerRunning.load(std::memory_order_acquire) && program->state.compare_exchange_strong(expected, State::Queued))
		Queue(program, false, false);
}

void BeginDevice(ID3D11Device* device) {
	EndDevice();
	{
		std::lock_guard<std::mutex> lock(g_workerLock);
		g_device = device;
	}
	if (WorldWarp_Active()) EnsureWorker();
}

void EndDevice() {
	{
		std::lock_guard<std::mutex> lock(g_workerLock);
		{
			std::lock_guard<std::mutex> jobs(g_jobLock);
			g_stopWorker = true;
			g_urgentJobs.clear();
			g_jobs.clear();
		}
		g_jobSignal.notify_all();
		g_workerRunning.store(false, std::memory_order_release);
		if (g_worker.joinable()) g_worker.join();
		g_stopWorker = false;
		g_device.Reset();
	}
	g_bendActive.store(false, std::memory_order_release);
	g_showing = false;
	g_frame = {};
	{
		std::lock_guard<std::mutex> lock(g_programLock);
		for (auto it = g_programs.begin(); it != g_programs.end();) {
			auto p = it->second.lock();
			if (!p) { it = g_programs.erase(it); continue; }
			p->state.store(State::New);
			p->urgent.store(false);
			p->stripState.store(Strip::None);
			p->layout = nullptr;
			p->strip = nullptr;
			++it;
		}
	}
	g_layouts.clear();
	g_strips.clear();
	g_probe.clear();
	g_probing = false;
	for (auto& picture : g_pictures) picture.Reset();
	g_gpu = {};
	for (auto* c : { &g_countReady, &g_countUnusable, &g_countLayouts, &g_countNoPair, &g_countStrips }) c->store(0);
	g_bendFailed.store(false);
}

// ---- frame -----------------------------------------------------------------------------------------

bool HasFrame() noexcept { return g_bendActive.load(std::memory_order_relaxed); }

void SetFrame(const FrameInput& frame) {
	const bool wasBent = g_frame.bend;
	g_count.deferred = g_deferredDraws.exchange(0, std::memory_order_relaxed);
	const Counters last = g_count;
	g_count = {};
	g_warmedThisFrame = 0;
	g_frame = frame;
	if (!frame.bend || !wasBent) {
		g_showing = false;
		g_warmFrames = 0;
	} else if (!g_showing) {
		++g_warmFrames;
		if ((last.world > 0 && last.pending == 0) || g_warmFrames > kMaxWarmFrames) {
			g_showing = true;
			MvmDebugLog_LinefAlways("worldwarp", "bend shown after %d frames (%u draws, %u still pending)", g_warmFrames, last.world, last.pending);
		}
	}
	const bool active = frame.bend && !g_bendFailed.load(std::memory_order_acquire) && UploadWarp(frame);
	g_bendActive.store(active, std::memory_order_relaxed);
	if (!g_probe.empty() && ++g_probeAge >= 4 && g_device) {
		ComPtr<ID3D11DeviceContext> ctx;
		g_device->GetImmediateContext(&ctx);
		ReportProbe(ctx.Get());
		g_probe.clear();
	}
	g_probing = active && g_showing && g_probe.empty() && g_probeRequested.exchange(false, std::memory_order_relaxed);
	if (g_probing) g_probeAge = 0;
	{
		std::lock_guard<std::mutex> lock(g_reportLock);
		g_lastCount = last;
		g_lastShowing = g_showing;
		g_lastWorld = frame.world;
	}
	if (MvmDebugLog_Active() && frame.bend) {
		static ULONGLONG s_last = 0;
		const ULONGLONG now = GetTickCount64();
		if (now - s_last >= 2000) {
			s_last = now;
			MvmDebugLog_Linef("worldwarp", "%s", DescribeRenderer().c_str());
		}
	}
}

void RequestProbe() { g_probeRequested.store(true, std::memory_order_relaxed); }

std::string DescribeRenderer() {
	Counters c;
	bool showing;
	WarpConstants w;
	{
		std::lock_guard<std::mutex> lock(g_reportLock);
		c = g_lastCount;
		showing = g_lastShowing;
		w = g_lastWorld;
	}
	char text[1024];
	std::snprintf(text, sizeof(text),
		"shown=%d world=%u sky=%u strips=%u patches=%u | pending=%u dropped=%u untracked=%u stay=%u otherSize=%u noDepth=%u deferred=%u"
		" | shaders bend=%u stay=%u signatures=%u noPair=%u strips=%u failed=%d | scene=%.0fx%.0f mode=%.0f ride=%.0f camera=(%.1f %.1f %.1f) anchor=(%.1f %.1f %.1f)",
		showing ? 1 : 0, c.world, c.sky, c.strips, c.patches, c.pending, c.dropped, c.untracked, c.unusable, c.foreignSize, c.noDepth, c.deferred,
		g_countReady.load(), g_countUnusable.load(), g_countLayouts.load(), g_countNoPair.load(), g_countStrips.load(),
		g_bendFailed.load() ? 1 : 0, g_worldViewport.width, g_worldViewport.height,
		w.mode, w.ride, w.camera[0], w.camera[1], w.camera[2], w.anchor[0], w.anchor[1], w.anchor[2]);
	return text;
}

// ---- the bend, draw by draw ------------------------------------------------------------------------

void DrawScope::Enter(ID3D11DeviceContext* ctx) noexcept {
	if (!ctx) return;
	if (ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
		g_deferredDraws.fetch_add(1, std::memory_order_relaxed);
		return;
	}
	if (g_showing && g_frame.world.mode < 0.5f) return; // a bend of zero

	// The world and the 3D skybox have depth ranges of their own; the arms and weapon, shadow maps and
	// the interface are outside both.
	D3D11_VIEWPORT vp{};
	UINT count = 1;
	ctx->RSGetViewports(&count, &vp);
	if (count == 0) return;
	const bool sky = vp.MinDepth >= 0.9f;
	if (!sky && !IsWorldDepthBand(vp.MinDepth, vp.MaxDepth)) return;
	if (sky && !g_frame.skyFollows) return;

	ComPtr<ID3D11VertexShader> vs;
	ctx->VSGetShader(&vs, nullptr, nullptr);
	if (!vs) return;
	IUnknown* tag = nullptr;
	UINT size = sizeof(tag);
	if (FAILED(vs->GetPrivateData(kProgramGuid, &size, &tag)) || !tag) { ++g_count.untracked; return; }
	const std::shared_ptr<Program> program = static_cast<TrackedVs*>(tag)->program;
	tag->Release();
	Program& p = *program;
	const State state = p.state.load(std::memory_order_acquire);
	if (state == State::Unusable) { ++g_count.unusable; return; }

	if (!IsSceneSize(vp)) { ++g_count.foreignSize; return; }
	ComPtr<ID3D11RenderTargetView> target;
	ComPtr<ID3D11DepthStencilView> depthView;
	ctx->OMGetRenderTargets(1, &target, &depthView);
	if (!depthView) { ++g_count.noDepth; return; }

	// Not ready yet. Before the bend is shown the draw stays as it is and the bend waits for it; after,
	// one object missing for a moment is better than one standing where the world no longer is.
	const auto pending = [&] {
		++g_count.pending;
		if (g_showing) { ++g_count.dropped; m_skip = true; }
	};
	if (state != State::Ready) {
		if (!p.urgent.exchange(true)) {
			State expected = State::New;
			p.state.compare_exchange_strong(expected, State::Queued);
			Queue(program, false, true);
		}
		pending();
		return;
	}

	D3D11_DEPTH_STENCIL_DESC depth{};
	ComPtr<ID3D11DepthStencilState> depthState;
	UINT stencilRef = 0;
	const uint32_t flags = g_frame.flags;
	const bool plainDepth = (flags & kFlagPrepass) && (flags & kFlagExactDepth);
	if (g_showing && !plainDepth) {
		ctx->OMGetDepthStencilState(&depthState, &stencilRef);
		if (depthState) depthState->GetDesc(&depth);
		if (!(flags & kFlagPrepass) && !target && depth.DepthEnable && depth.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ALL) {
			m_skip = true;
			return;
		}
	}

	ComPtr<ID3D11HullShader> hull;
	ComPtr<ID3D11DomainShader> domain;
	ComPtr<ID3D11GeometryShader> geometry;
	ctx->HSGetShader(&hull, nullptr, nullptr);
	ctx->DSGetShader(&domain, nullptr, nullptr);
	ctx->GSGetShader(&geometry, nullptr, nullptr);
	if (hull || domain || geometry) { ++g_count.unusable; return; }

	D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
	ctx->IAGetPrimitiveTopology(&topology);
	const bool tessellate = topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST && p.layout && (flags & kFlagTessellate);
	if (tessellate) {
		if (!p.layout->warm) {
			if (!g_showing) {
				++g_count.pending;
				if (g_warmedThisFrame >= kWarmPerFrame) return;
				++g_warmedThisFrame;
			}
			p.layout->warm = true;
		}
	} else {
		const Strip strip = p.stripState.load(std::memory_order_acquire);
		if (strip != Strip::Done) {
			if (strip == Strip::None) {
				p.stripState.store(Strip::Queued, std::memory_order_relaxed);
				Queue(program, true, true);
			}
			pending();
			return;
		}
		if (!p.strip) { ++g_count.unusable; return; }
	}

	const bool equal = depthState && depth.DepthEnable && depth.DepthFunc == D3D11_COMPARISON_EQUAL;
	ID3D11Buffer* const warp = g_gpu.warp[!g_showing ? kCbIdentity : sky ? kCbSky : equal ? kCbPulled : kCbWorld].Get();
	if (g_probing) ProbeDraw(ctx, vs.Get(), p.viewSlot, vp, sky);
	m_ctx = ctx;
	m_tessellated = tessellate;
	if ((flags & kFlagPicture) && g_showing && target && p.layout && p.layout->picture) {
		ctx->PSGetShader(&m_ps, nullptr, nullptr);
		ctx->PSGetConstantBuffers(kViewSlot, 2, m_psCb);
		ComPtr<ID3D11Buffer> view;
		ctx->VSGetConstantBuffers(p.viewSlot, 1, &view); // the whole buffer: right only for first == 0, see the probe
		ID3D11Buffer* const both[2] = { view.Get(), warp };
		ctx->PSSetConstantBuffers(kViewSlot, 2, both);
		ctx->PSSetShader(p.layout->picture, nullptr, 0);
		m_painted = true;
	}
	if (tessellate) {
		m_topology = topology;
		BindView(ctx, p.viewSlot, warp);
		ctx->HSSetShader(p.layout->hull.Get(), nullptr, 0);
		ctx->DSSetShader(p.layout->domain.Get(), nullptr, 0);
		ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST);
		++g_count.patches;
	} else {
		ctx->VSGetConstantBuffers(kWarpSlot, 1, &m_vsCb);
		ctx->VSSetConstantBuffers(kWarpSlot, 1, &warp);
		ctx->VSSetShader(p.strip, nullptr, 0);
		m_vs = vs.Detach();
		++g_count.strips;
	}
	if (equal) {
		if (auto* relaxed = DepthVariant(depth, !(flags & kFlagPrepass))) {
			ctx->OMSetDepthStencilState(relaxed, stencilRef);
			m_depth = depthState.Detach();
			m_stencilRef = stencilRef;
			m_depthSwapped = true;
		}
	}
	if (g_showing && (flags & kFlagBackfaces)) {
		ComPtr<ID3D11RasterizerState> raster;
		ctx->RSGetState(&raster);
		D3D11_RASTERIZER_DESC d{ D3D11_FILL_SOLID, D3D11_CULL_BACK, FALSE, 0, 0.0f, 0.0f, TRUE, FALSE, FALSE, FALSE };
		if (raster) raster->GetDesc(&d);
		if (d.CullMode != D3D11_CULL_NONE) {
			if (auto* both = TwoSided(d)) {
				ctx->RSSetState(both);
				m_raster = raster.Detach();
				m_rasterSwapped = true;
			}
		}
	}
	++(sky ? g_count.sky : g_count.world);
}

void DrawScope::Exit() noexcept {
	if (m_tessellated) {
		ID3D11Buffer* const none[2] = {};
		m_ctx->HSSetShader(nullptr, nullptr, 0);
		m_ctx->DSSetShader(nullptr, nullptr, 0);
		m_ctx->HSSetConstantBuffers(kViewSlot, 2, none);
		m_ctx->DSSetConstantBuffers(kViewSlot, 2, none);
		m_ctx->IASetPrimitiveTopology(m_topology);
	} else {
		m_ctx->VSSetShader(m_vs, nullptr, 0);
		m_ctx->VSSetConstantBuffers(kWarpSlot, 1, &m_vsCb);
		if (m_vs) m_vs->Release();
		if (m_vsCb) m_vsCb->Release();
		m_vs = nullptr;
		m_vsCb = nullptr;
	}
	if (m_painted) {
		m_ctx->PSSetShader(m_ps, nullptr, 0);
		m_ctx->PSSetConstantBuffers(kViewSlot, 2, m_psCb);
		if (m_ps) m_ps->Release();
		for (auto& cb : m_psCb) {
			if (cb) cb->Release();
			cb = nullptr;
		}
		m_ps = nullptr;
		m_painted = false;
	}
	if (m_depthSwapped) {
		m_ctx->OMSetDepthStencilState(m_depth, m_stencilRef);
		if (m_depth) m_depth->Release();
		m_depth = nullptr;
		m_depthSwapped = false;
	}
	if (m_rasterSwapped) {
		m_ctx->RSSetState(m_raster);
		if (m_raster) m_raster->Release();
		m_raster = nullptr;
		m_rasterSwapped = false;
	}
	m_ctx = nullptr;
}

} // namespace Filmmaker::WorldWarp
