#include "RenderHdrCapture.h"

#include "../Platform/ExrWriter.h"
#include "../Debug/MvmDebugLog.h"
#include "../../../Shared/AfxConsole.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace Filmmaker {

namespace {

// Several HDR-format MSAA targets exist (scene colour, reflection/utility buffers at other
// sizes). Entries hold COM-safe strong references (deduplicated per (Width, Height) and evicted
// on device mismatch) inside an immortal registry
// so static teardown never calls Release() under loader lock and no COM resurrection race can occur.
struct Candidate {
	ID3D11Texture2D* tex = nullptr; // strong ref (AddRef'd)
	ID3D11Device* device = nullptr; // non-owning identity for device-reset eviction
	D3D11_TEXTURE2D_DESC desc = {};
};

constexpr size_t kMaxCandidates = 8;

// Immortal on purpose: avoids invoking COM Release() during DLL static destruction / loader lock.
struct CandidateRegistry {
	std::mutex mutex;
	Candidate candidates[kMaxCandidates] = {};
	size_t count = 0;
};

CandidateRegistry& Candidates() {
	static CandidateRegistry* s_reg = new CandidateRegistry();
	return *s_reg;
}

std::atomic<size_t> s_candidateCountAtomic{ 0 };

std::mutex s_stateMutex;
std::atomic<bool> s_grabPending{ false };
std::wstring s_grabPath; // guarded by s_stateMutex

// EXR sequence mode (armed by the render job driver).
std::atomic<bool> s_seqActive{ false };
std::atomic<uint64_t> s_seqEpoch{ 0 };
std::wstring s_seqDir;                    // guarded by s_stateMutex
std::atomic<unsigned> s_seqQueued{ 0 };   // render thread increments on enqueue
std::atomic<unsigned> s_seqWritten{ 0 };  // writer thread writes; engine thread reads at end
std::atomic<unsigned> s_seqFailed{ 0 };

// Deferred ring + render-thread resource teardown handshake.
constexpr size_t kRingSlots = 4;
struct RingSlot {
	ID3D11Texture2D* staging = nullptr;
	std::wstring path;
	UINT w = 0, h = 0;
	uint64_t epoch = 0;
	bool inFlight = false;
};

// Render-thread only D3D11 objects. Never touched from the main/writer thread.
ID3D11Device* s_cacheDevice = nullptr; // non-owning identity check for device reset
ID3D11Texture2D* s_cacheResolved = nullptr;
ID3D11RenderTargetView* s_cacheRtv = nullptr;
UINT s_cacheW = 0, s_cacheH = 0;
RingSlot s_ring[kRingSlots];
size_t s_ringHead = 0;
size_t s_ringTail = 0;
size_t s_ringCount = 0;
HdrEnvironmentPass s_environmentPass = nullptr;
std::atomic<HdrExternalSourceFn> s_externalSourceFn{ nullptr };
ID3D11Texture2D* s_externalLinearHdr = nullptr; // strong ref guarded by s_stateMutex; cleared before teardown

std::atomic<size_t> s_ringPendingAtomic{ 0 };
std::atomic<bool> s_drainRequested{ false };
std::atomic<bool> s_discardRequested{ false };
std::atomic<bool> s_releaseCachePending{ false };
std::mutex s_drainMutex;
std::condition_variable s_drainCv;

// Background EXR writer thread with bounded buffer recycling (zero per-frame heap allocs).
struct ExrWriteJob {
	std::wstring path;
	std::vector<uint8_t> pixels;
	int width = 0;
	int height = 0;
	int rowPitch = 0;
	uint64_t epoch = 0;
};

constexpr size_t kWriterMaxBudgetBytes = 192u << 20;
std::mutex s_writerMutex;
std::condition_variable s_writerCv;
std::condition_variable s_writerFreeCv;
std::deque<ExrWriteJob> s_writerQueue;
std::vector<std::vector<uint8_t>> s_freeBuffers;
std::thread s_writerThread;
bool s_writerRunning = false;
bool s_writerStop = false;
bool s_writerDiscard = false;
size_t s_writerInFlight = 0;

size_t MaxQueuedFramesFor(size_t frameBytes) {
	if (frameBytes == 0) return 4;
	const size_t byBudget = kWriterMaxBudgetBytes / frameBytes;
	return std::clamp<size_t>(byBudget, 2, 6);
}

void WriterThreadMain() {
	ExrWriterScratch scratch;
	for (;;) {
		ExrWriteJob job;
		{
			std::unique_lock<std::mutex> lock(s_writerMutex);
			s_writerCv.wait(lock, []() {
				return !s_writerQueue.empty() || s_writerStop || s_writerDiscard;
			});
			if (s_writerDiscard) {
				if (!s_writerQueue.empty()) {
					s_writerInFlight -= s_writerQueue.size();
					s_writerQueue.clear();
				}
				s_freeBuffers.clear();
				s_writerFreeCv.notify_all();
				if (s_writerStop) break;
				continue;
			}
			if (s_writerQueue.empty()) {
				if (s_writerStop) break;
				continue;
			}
			job = std::move(s_writerQueue.front());
			s_writerQueue.pop_front();
		}

		if (job.epoch == s_seqEpoch.load(std::memory_order_acquire)) {
			const bool ok = ExrWriteHalfRgbaWithScratch(
				job.path.c_str(),
				reinterpret_cast<const uint16_t*>(job.pixels.data()),
				job.width, job.height, job.rowPitch, scratch);
			if (ok) s_seqWritten.fetch_add(1, std::memory_order_relaxed);
			else s_seqFailed.fetch_add(1, std::memory_order_relaxed);
		}

		{
			std::lock_guard<std::mutex> lock(s_writerMutex);
			if (!s_writerStop && !s_writerDiscard && s_freeBuffers.size() < 6)
				s_freeBuffers.push_back(std::move(job.pixels));
			if (s_writerInFlight > 0) --s_writerInFlight;
			s_writerFreeCv.notify_all();
		}
	}
	{
		std::lock_guard<std::mutex> lock(s_writerMutex);
		std::vector<std::vector<uint8_t>>().swap(s_freeBuffers);
		s_writerRunning = false;
		s_writerFreeCv.notify_all();
	}
}

void EnsureWriterStarted() {
	std::thread toJoin;
	{
		std::lock_guard<std::mutex> lock(s_writerMutex);
		if (s_writerRunning) return;
		if (s_writerThread.joinable()) toJoin = std::move(s_writerThread);
		s_writerStop = false;
		s_writerDiscard = false;
		s_writerRunning = true;
		s_writerThread = std::thread(WriterThreadMain);
	}
	if (toJoin.joinable()) toJoin.join();
}

void StopAndJoinWriter(bool discard) {
	std::thread toJoin;
	{
		std::lock_guard<std::mutex> lock(s_writerMutex);
		if (discard) s_writerDiscard = true;
		s_writerStop = true;
		s_writerCv.notify_all();
		s_writerFreeCv.notify_all();
		if (s_writerThread.joinable()) toJoin = std::move(s_writerThread);
	}
	if (toJoin.joinable()) toJoin.join();
	{
		std::lock_guard<std::mutex> lock(s_writerMutex);
		s_writerQueue.clear();
		std::vector<std::vector<uint8_t>>().swap(s_freeBuffers);
		s_writerInFlight = 0;
		s_writerStop = false;
		s_writerDiscard = false;
		s_writerRunning = false;
	}
}

// Render thread only.
void ReleaseCache() {
	if (s_cacheRtv) { s_cacheRtv->Release(); s_cacheRtv = nullptr; }
	if (s_cacheResolved) { s_cacheResolved->Release(); s_cacheResolved = nullptr; }
	for (RingSlot& slot : s_ring) {
		if (slot.staging) { slot.staging->Release(); slot.staging = nullptr; }
		slot.path.clear();
		slot.w = slot.h = 0;
		slot.inFlight = false;
	}
	s_ringHead = s_ringTail = s_ringCount = 0;
	s_ringPendingAtomic.store(0, std::memory_order_release);
	s_cacheW = s_cacheH = 0;
	s_cacheDevice = nullptr;
}

bool EnsureSequenceCache(ID3D11Device* dev, const D3D11_TEXTURE2D_DESC& desc) {
	if (s_cacheDevice == dev && s_cacheW == desc.Width && s_cacheH == desc.Height
		&& s_cacheResolved && s_cacheRtv && s_ring[0].staging)
		return true;
	ReleaseCache();
	D3D11_TEXTURE2D_DESC rd = desc;
	rd.SampleDesc.Count = 1;
	rd.SampleDesc.Quality = 0;
	rd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
	rd.BindFlags = D3D11_BIND_RENDER_TARGET;
	rd.MipLevels = 1;
	rd.MiscFlags = 0;
	rd.Usage = D3D11_USAGE_DEFAULT;
	rd.CPUAccessFlags = 0;
	if (FAILED(dev->CreateTexture2D(&rd, nullptr, &s_cacheResolved)) || !s_cacheResolved) {
		ReleaseCache();
		return false;
	}
	if (FAILED(dev->CreateRenderTargetView(s_cacheResolved, nullptr, &s_cacheRtv)) || !s_cacheRtv) {
		ReleaseCache();
		return false;
	}
	D3D11_TEXTURE2D_DESC sd = rd;
	sd.BindFlags = 0;
	sd.Usage = D3D11_USAGE_STAGING;
	sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	for (size_t i = 0; i < kRingSlots; ++i) {
		if (FAILED(dev->CreateTexture2D(&sd, nullptr, &s_ring[i].staging)) || !s_ring[i].staging) {
			ReleaseCache();
			return false;
		}
	}
	s_cacheDevice = dev;
	s_cacheW = desc.Width;
	s_cacheH = desc.Height;
	return true;
}

// Drains completed slots from the head of the staging ring into the background writer queue.
// When `maxDrain > 0`, stops after draining that many slots. Render thread only.
void DrainRing(ID3D11DeviceContext* ctx, bool blocking, bool discard, size_t maxDrain = kRingSlots) {
	const uint64_t activeEpoch = s_seqEpoch.load(std::memory_order_acquire);
	size_t drained = 0;
	while (s_ringCount > 0 && drained < maxDrain) {
		RingSlot& slot = s_ring[s_ringHead];
		if (!slot.inFlight || !slot.staging || discard || slot.epoch != activeEpoch) {
			slot.inFlight = false;
			slot.epoch = 0;
			slot.path.clear();
			s_ringHead = (s_ringHead + 1) % kRingSlots;
			--s_ringCount;
			++drained;
			continue;
		}

		D3D11_MAPPED_SUBRESOURCE map = {};
		const UINT flags = blocking ? 0u : D3D11_MAP_FLAG_DO_NOT_WAIT;
		const HRESULT hr = ctx->Map(slot.staging, 0, D3D11_MAP_READ, flags, &map);
		if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
			break;

		if (FAILED(hr) || !map.pData) {
			s_seqFailed.fetch_add(1, std::memory_order_relaxed);
		} else {
			const size_t rowBytes = (size_t)slot.w * 8u;
			const size_t frameBytes = rowBytes * (size_t)slot.h;
			const size_t maxQueued = MaxQueuedFramesFor(frameBytes);

			std::vector<uint8_t> pixels;
			bool cancelled = false;
			{
				std::unique_lock<std::mutex> lock(s_writerMutex);
				s_writerFreeCv.wait(lock, [maxQueued]() {
					return s_writerQueue.size() < maxQueued || s_writerStop || s_writerDiscard;
				});
				if (s_writerStop || s_writerDiscard) {
					cancelled = true;
				} else if (!s_freeBuffers.empty()) {
					pixels = std::move(s_freeBuffers.back());
					s_freeBuffers.pop_back();
				}
			}

			if (!cancelled) {
				if (pixels.size() != frameBytes) pixels.resize(frameBytes);
				const uint8_t* src = static_cast<const uint8_t*>(map.pData);
				if (map.RowPitch == rowBytes) {
					std::memcpy(pixels.data(), src, frameBytes);
				} else {
					uint8_t* dst = pixels.data();
					for (UINT y = 0; y < slot.h; ++y) {
						std::memcpy(dst, src, rowBytes);
						dst += rowBytes;
						src += map.RowPitch;
					}
				}
			}

			ctx->Unmap(slot.staging, 0);

			if (!cancelled) {
				ExrWriteJob job;
				job.path = std::move(slot.path);
				job.pixels = std::move(pixels);
				job.width = (int)slot.w;
				job.height = (int)slot.h;
				job.rowPitch = (int)rowBytes;
				job.epoch = slot.epoch;
				{
					std::lock_guard<std::mutex> lock(s_writerMutex);
					if (!s_writerStop && !s_writerDiscard) {
						s_writerQueue.push_back(std::move(job));
						++s_writerInFlight;
						s_writerCv.notify_one();
					}
				}
			}
		}

		slot.inFlight = false;
		slot.epoch = 0;
		slot.path.clear();
		s_ringHead = (s_ringHead + 1) % kRingSlots;
		--s_ringCount;
		++drained;
	}
	s_ringPendingAtomic.store(s_ringCount, std::memory_order_release);
}

bool IsHdrColorFormat(DXGI_FORMAT f) {
	return f == DXGI_FORMAT_R16G16B16A16_TYPELESS || f == DXGI_FORMAT_R16G16B16A16_FLOAT;
}

float HalfToFloat(uint16_t h) {
	const uint32_t sign = (uint32_t)(h >> 15) << 31;
	uint32_t exp = (h >> 10) & 0x1F;
	uint32_t man = h & 0x3FF;
	uint32_t bits;
	if (exp == 0) {
		if (man == 0) {
			bits = sign;
		} else { // subnormal
			exp = 127 - 15 + 1;
			while (0 == (man & 0x400)) { man <<= 1; --exp; }
			man &= 0x3FF;
			bits = sign | (exp << 23) | (man << 13);
		}
	} else if (exp == 0x1F) {
		bits = sign | 0x7F800000u | (man << 13);
	} else {
		bits = sign | ((exp - 15 + 127) << 23) | (man << 13);
	}
	float out;
	memcpy(&out, &bits, sizeof(out));
	return out;
}

} // namespace

void RenderHdrCapture_SetEnvironmentPass(HdrEnvironmentPass pass) { s_environmentPass = pass; }

void RenderHdrCapture_SetExternalLinearHdrSource(ID3D11Texture2D* tex) {
	ID3D11Texture2D* prev = nullptr;
	if (tex) tex->AddRef();
	{
		std::lock_guard<std::mutex> lock(s_stateMutex);
		prev = s_externalLinearHdr;
		s_externalLinearHdr = tex;
	}
	if (prev) prev->Release();
}

void RenderHdrCapture_SetExternalSource(HdrExternalSourceFn fn) {
	s_externalSourceFn.store(fn, std::memory_order_release);
}

bool RenderHdrCapture_HasPendingGrab() {
	return s_grabPending.load(std::memory_order_acquire);
}

void RenderHdrCapture_OnCreateTexture2D(const D3D11_TEXTURE2D_DESC& desc, ID3D11Texture2D* tex) {
	if (!tex) return;
	if (!IsHdrColorFormat(desc.Format)) return;
	if (desc.SampleDesc.Count < 2) return;
	if (0 == (desc.BindFlags & D3D11_BIND_RENDER_TARGET)) return;
	if (desc.Width < 640 || desc.Height < 480) return;

	// Non-owning device identity (immediately released) for cross-device eviction on reset.
	ID3D11Device* dev = nullptr;
	tex->GetDevice(&dev);
	if (dev) dev->Release();

	ID3D11Texture2D* toRelease[kMaxCandidates] = {};
	size_t releaseCount = 0;
	size_t newCount = 0;
	{
		CandidateRegistry& reg = Candidates();
		std::lock_guard<std::mutex> lock(reg.mutex);
		// Evict entries from any previous device and deduplicate same-(Width, Height) targets
		// (SelectSceneTarget/AcquireSceneTargetSized only ever pick the newest match).
		size_t kept = 0;
		for (size_t i = 0; i < reg.count; ++i) {
			const Candidate& c = reg.candidates[i];
			const bool evict = (dev && c.device != dev)
				|| c.tex == tex
				|| (c.desc.Width == desc.Width && c.desc.Height == desc.Height);
			if (evict) {
				if (c.tex && releaseCount < kMaxCandidates)
					toRelease[releaseCount++] = c.tex;
			} else {
				reg.candidates[kept++] = c;
			}
		}
		for (size_t i = kept; i < reg.count; ++i) reg.candidates[i] = {};
		reg.count = kept;

		if (reg.count == kMaxCandidates) {
			if (reg.candidates[kMaxCandidates - 1].tex && releaseCount < kMaxCandidates)
				toRelease[releaseCount++] = reg.candidates[kMaxCandidates - 1].tex;
			--reg.count;
		}
		for (size_t i = reg.count; i > 0; --i)
			reg.candidates[i] = reg.candidates[i - 1];
		tex->AddRef();
		reg.candidates[0].tex = tex;
		reg.candidates[0].device = dev;
		reg.candidates[0].desc = desc;
		++reg.count;
		newCount = reg.count;
		s_candidateCountAtomic.store(newCount, std::memory_order_release);
	}

	for (size_t i = 0; i < releaseCount; ++i)
		toRelease[i]->Release();

	if (MvmDebugLog_Active())
		MvmDebugLog_LinefAlways("render.hdr", "tracking HDR target candidate %ux%u fmt=%d samples=%u (n=%zu)",
			desc.Width, desc.Height, (int)desc.Format, desc.SampleDesc.Count, newCount);
}

void RenderHdrCapture_RequestGrab(const wchar_t* path) {
	{
		std::lock_guard<std::mutex> lock(s_stateMutex);
		s_grabPath = path ? path : L"";
	}
	s_grabPending.store(true, std::memory_order_release);
}

namespace {

// The scene-sized HDR candidate: the one matching the currently BOUND render target's dimensions
// (the LDR target the recorder captures is scene-sized by definition). AddRef'd, or null.
ID3D11Texture2D* SelectSceneTarget(ID3D11DeviceContext* ctx, D3D11_TEXTURE2D_DESC* outDesc, size_t* outCandidates,
	UINT* outWantW, UINT* outWantH) {
	UINT wantW = 0, wantH = 0;
	{
		ID3D11RenderTargetView* rtv = nullptr;
		ctx->OMGetRenderTargets(1, &rtv, nullptr);
		if (rtv) {
			ID3D11Resource* res = nullptr;
			rtv->GetResource(&res);
			if (res) {
				ID3D11Texture2D* t = nullptr;
				if (SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t)) && t) {
					D3D11_TEXTURE2D_DESC d = {};
					t->GetDesc(&d);
					wantW = d.Width;
					wantH = d.Height;
					t->Release();
				}
				res->Release();
			}
			rtv->Release();
		}
	}

	ID3D11Texture2D* src = nullptr;
	CandidateRegistry& reg = Candidates();
	std::lock_guard<std::mutex> lock(reg.mutex);
	if (outCandidates) *outCandidates = reg.count;
	if (outWantW) *outWantW = wantW;
	if (outWantH) *outWantH = wantH;
	for (size_t i = 0; i < reg.count; ++i) {
		if (wantW && (reg.candidates[i].desc.Width != wantW || reg.candidates[i].desc.Height != wantH))
			continue;
		src = reg.candidates[i].tex;
		src->AddRef();
		if (outDesc) *outDesc = reg.candidates[i].desc;
		break;
	}
	return src;
}

ID3D11Texture2D* AcquireSceneTargetSized(unsigned width, unsigned height) {
	CandidateRegistry& reg = Candidates();
	std::lock_guard<std::mutex> lock(reg.mutex);
	for (size_t i = 0; i < reg.count; ++i) {
		if (reg.candidates[i].desc.Width == width && reg.candidates[i].desc.Height == height) {
			reg.candidates[i].tex->AddRef();
			return reg.candidates[i].tex;
		}
	}
	return nullptr;
}

// Returns an AddRef'd external linear-HDR Texture2D (RT pre-tonemap shared output) if set and
// valid on `ctx`'s current D3D11 device; otherwise nullptr so callers fall back to native MSAA.
ID3D11Texture2D* AcquireExternalLinearHdr(ID3D11DeviceContext* ctx, D3D11_TEXTURE2D_DESC* outDesc) {
	if (!ctx) return nullptr;
	ID3D11Texture2D* tex = nullptr;
	if (const HdrExternalSourceFn fn = s_externalSourceFn.load(std::memory_order_acquire)) {
		if (ID3D11Texture2D* pulled = fn(ctx)) {
			pulled->AddRef();
			tex = pulled;
		}
	}
	if (!tex) {
		std::lock_guard<std::mutex> lock(s_stateMutex);
		if (s_externalLinearHdr) {
			s_externalLinearHdr->AddRef();
			tex = s_externalLinearHdr;
		}
	}
	if (!tex) return nullptr;

	ID3D11Device* ctxDev = nullptr;
	ID3D11Device* texDev = nullptr;
	ctx->GetDevice(&ctxDev);
	tex->GetDevice(&texDev);
	const bool sameDevice = (ctxDev != nullptr && ctxDev == texDev);
	if (ctxDev) ctxDev->Release();
	if (texDev) texDev->Release();
	if (!sameDevice) {
		tex->Release();
		return nullptr;
	}

	D3D11_TEXTURE2D_DESC d = {};
	tex->GetDesc(&d);
	if (!IsHdrColorFormat(d.Format) || d.Width == 0 || d.Height == 0) {
		tex->Release();
		return nullptr;
	}
	if (outDesc) *outDesc = d;
	return tex;
}

// One-shot diagnostic grab (`mirv_filmmaker render hdrgrab`): synchronous with stats readout,
// immediately releasing temporary textures afterwards when no EXR sequence is running.
bool CaptureHdrGrabSync(ID3D11DeviceContext* ctx, const wchar_t* path) {
	D3D11_TEXTURE2D_DESC desc = {};
	size_t nCandidates = 0;
	UINT wantW = 0, wantH = 0;
	bool fromExternal = false;
	ID3D11Texture2D* src = AcquireExternalLinearHdr(ctx, &desc);
	if (src) {
		fromExternal = true;
	} else {
		src = SelectSceneTarget(ctx, &desc, &nCandidates, &wantW, &wantH);
	}
	if (!src) {
		advancedfx::Warning("render hdrgrab: no scene-sized HDR target among %zu tracked "
			"candidate(s) (bound target is %ux%u).\n", nCandidates, wantW, wantH);
		return false;
	}

	ID3D11Device* dev = nullptr;
	ctx->GetDevice(&dev);
	ID3D11Texture2D* resolved = nullptr;
	ID3D11RenderTargetView* rtv = nullptr;
	ID3D11Texture2D* staging = nullptr;
	bool ok = false;
	do {
		if (!dev) break;
		D3D11_TEXTURE2D_DESC rd = desc;
		rd.SampleDesc.Count = 1;
		rd.SampleDesc.Quality = 0;
		rd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
		rd.BindFlags = D3D11_BIND_RENDER_TARGET;
		rd.MipLevels = 1;
		rd.ArraySize = 1;
		rd.MiscFlags = 0;
		rd.Usage = D3D11_USAGE_DEFAULT;
		rd.CPUAccessFlags = 0;

		D3D11_TEXTURE2D_DESC sd = rd;
		sd.BindFlags = 0;
		sd.Usage = D3D11_USAGE_STAGING;
		sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		if (FAILED(dev->CreateTexture2D(&sd, nullptr, &staging)) || !staging) break;

		if (fromExternal && desc.SampleDesc.Count == 1) {
			// Direct GPU copy from RT's 1x pre-tonemap SHARED_NTHANDLE linear-HDR surface.
			ctx->CopyResource(staging, src);
		} else {
			if (FAILED(dev->CreateTexture2D(&rd, nullptr, &resolved)) || !resolved) break;
			if (FAILED(dev->CreateRenderTargetView(resolved, nullptr, &rtv)) || !rtv) break;
			if (desc.SampleDesc.Count > 1) {
				ctx->ResolveSubresource(resolved, 0, src, 0, DXGI_FORMAT_R16G16B16A16_FLOAT);
			} else {
				ctx->CopyResource(resolved, src);
			}
			if (!fromExternal && s_environmentPass) s_environmentPass(ctx, rtv, src);
			ctx->CopyResource(staging, resolved);
		}

		D3D11_MAPPED_SUBRESOURCE map = {};
		if (FAILED(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &map))) break;

		double sum = 0.0, mx = 0.0, mn = 1e30;
		unsigned long long over1 = 0, count = 0;
		for (UINT y = 0; y < desc.Height; ++y) {
			const uint16_t* row = (const uint16_t*)((const uint8_t*)map.pData + (size_t)y * map.RowPitch);
			for (UINT x = 0; x < desc.Width; ++x) {
				for (int c = 0; c < 3; ++c) {
					const float v = HalfToFloat(row[x * 4 + c]);
					if (!std::isfinite(v)) continue;
					sum += v;
					if (v > mx) mx = v;
					if (v < mn) mn = v;
					if (v > 1.0f) ++over1;
					++count;
				}
			}
		}
		ok = ExrWriteHalfRgba(path, (const uint16_t*)map.pData,
			(int)desc.Width, (int)desc.Height, (int)map.RowPitch);
		advancedfx::Message("render hdrgrab: %s %ux%u srcFmt=%d source=%s | min=%.4f max=%.4f mean=%.4f "
			">1.0: %.2f%% of samples%s\n",
			ok ? "wrote" : "FAILED writing", desc.Width, desc.Height, (int)desc.Format,
			fromExternal ? "rt_external" : "cs2_msaa",
			mn, mx, count ? sum / (double)count : 0.0,
			count ? 100.0 * (double)over1 / (double)count : 0.0,
			ok ? "" : " (file I/O error)");
		if (MvmDebugLog_Active())
			MvmDebugLog_LinefAlways("render.hdr",
				"grab ok=%d source=%s min=%.4f max=%.4f over1=%.2f%%", ok ? 1 : 0,
				fromExternal ? "rt_external" : "cs2_msaa", mn, mx,
				count ? 100.0 * (double)over1 / (double)count : 0.0);
		ctx->Unmap(staging, 0);
	} while (false);

	if (staging) staging->Release();
	if (rtv) rtv->Release();
	if (resolved) resolved->Release();
	if (dev) dev->Release();
	src->Release();
	return ok;
}

// Periodically evicts candidates of a device that is gone. Never by size: below 100% render scale the
// scene target is smaller than the target bound here, and a candidate is only registered when the
// engine creates it, so one dropped for its size is lost until the next resize.
void PruneStaleCandidates(ID3D11DeviceContext* ctx) {
	if (s_candidateCountAtomic.load(std::memory_order_acquire) == 0) return;
	ID3D11Device* curDev = nullptr;
	ctx->GetDevice(&curDev);

	ID3D11Texture2D* toRelease[kMaxCandidates] = {};
	size_t releaseCount = 0;
	{
		CandidateRegistry& reg = Candidates();
		std::lock_guard<std::mutex> lock(reg.mutex);
		size_t kept = 0;
		for (size_t i = 0; i < reg.count; ++i) {
			Candidate& c = reg.candidates[i];
			if (curDev && c.device != curDev) {
				if (c.tex && releaseCount < kMaxCandidates)
					toRelease[releaseCount++] = c.tex;
			} else {
				reg.candidates[kept++] = c;
			}
		}
		for (size_t i = kept; i < reg.count; ++i) reg.candidates[i] = {};
		reg.count = kept;
		s_candidateCountAtomic.store(kept, std::memory_order_release);
	}
	if (curDev) curDev->Release();
	for (size_t i = 0; i < releaseCount; ++i)
		toRelease[i]->Release();
}

// Sequence frame: queues GPU resolve + copy into the deferred staging ring with zero GPU stall
// on the newly copied frame; older completed ring slots are mapped and handed to the writer thread.
bool EnqueueSequenceFrame(ID3D11DeviceContext* ctx, std::wstring path, uint64_t epoch) {
	D3D11_TEXTURE2D_DESC desc = {};
	bool fromExternal = false;
	ID3D11Texture2D* src = AcquireExternalLinearHdr(ctx, &desc);
	if (src) {
		fromExternal = true;
	} else {
		src = SelectSceneTarget(ctx, &desc, nullptr, nullptr, nullptr);
	}
	if (!src) return false;

	ID3D11Device* dev = nullptr;
	ctx->GetDevice(&dev);
	bool queued = false;
	do {
		if (!dev) break;
		if (s_cacheDevice != dev || s_cacheW != desc.Width || s_cacheH != desc.Height) {
			if (s_ringCount > 0) DrainRing(ctx, true, false);
			if (!EnsureSequenceCache(dev, desc)) break;
		} else if (!s_cacheResolved || !s_cacheRtv || !s_ring[0].staging) {
			if (!EnsureSequenceCache(dev, desc)) break;
		}

		// Non-blocking poll of any already-completed slots; only block on the single oldest slot
		// if all kRingSlots staging textures are currently in flight.
		DrainRing(ctx, false, false);
		if (s_ringCount >= kRingSlots)
			DrainRing(ctx, true, false, 1);

		RingSlot& slot = s_ring[s_ringTail];
		if (fromExternal && desc.SampleDesc.Count == 1) {
			// Direct GPU copy from RT's 1x pre-tonemap SHARED_NTHANDLE linear-HDR surface
			// (skips MSAA resolve and legacy s_environmentPass).
			ctx->CopyResource(slot.staging, src);
		} else {
			if (desc.SampleDesc.Count > 1) {
				ctx->ResolveSubresource(s_cacheResolved, 0, src, 0, DXGI_FORMAT_R16G16B16A16_FLOAT);
			} else {
				ctx->CopyResource(s_cacheResolved, src);
			}
			if (!fromExternal && s_environmentPass) s_environmentPass(ctx, s_cacheRtv, src);
			ctx->CopyResource(slot.staging, s_cacheResolved);
		}
		slot.path = std::move(path);
		slot.w = desc.Width;
		slot.h = desc.Height;
		slot.epoch = epoch;
		slot.inFlight = true;
		s_ringTail = (s_ringTail + 1) % kRingSlots;
		++s_ringCount;
		s_ringPendingAtomic.store(s_ringCount, std::memory_order_release);
		queued = true;
	} while (false);

	if (dev) dev->Release();
	src->Release();
	return queued;
}

} // namespace

ID3D11Texture2D* RenderHdrCapture_AcquireSceneTarget(ID3D11DeviceContext* ctx, D3D11_TEXTURE2D_DESC* outDesc) {
	return ctx ? SelectSceneTarget(ctx, outDesc, nullptr, nullptr, nullptr) : nullptr;
}

ID3D11Texture2D* RenderHdrCapture_AcquireSceneTargetSized(unsigned width, unsigned height) {
	return AcquireSceneTargetSized(width, height);
}

void RenderHdrCapture_RenderThread_Tick(ID3D11DeviceContext* ctx) {
	if (!ctx) return;

	static unsigned s_pruneTick = 0;
	if (++s_pruneTick >= 30) {
		s_pruneTick = 0;
		PruneStaleCandidates(ctx);
	}

	if (s_drainRequested.load(std::memory_order_acquire)) {
		const bool discard = s_discardRequested.load(std::memory_order_acquire);
		DrainRing(ctx, true, discard);
		if (s_releaseCachePending.exchange(false, std::memory_order_acq_rel))
			ReleaseCache();
		{
			std::lock_guard<std::mutex> lock(s_drainMutex);
			s_drainRequested.store(false, std::memory_order_release);
		}
		s_drainCv.notify_all();
	} else {
		if (s_ringCount > 0)
			DrainRing(ctx, false, false);
		if (s_ringCount == 0 && s_releaseCachePending.exchange(false, std::memory_order_acq_rel))
			ReleaseCache();
	}

	if (!s_grabPending.load(std::memory_order_acquire))
		return;
	s_grabPending.store(false, std::memory_order_relaxed);
	std::wstring path;
	{
		std::lock_guard<std::mutex> lock(s_stateMutex);
		path = s_grabPath;
	}
	CaptureHdrGrabSync(ctx, path.c_str());
}

void RenderHdrCapture_BeginSequence(const wchar_t* dir) {
	// Advance sequence epoch first so any unmapped ring slots from a prior cancelled sequence
	// are discarded rather than written into the cancelled take or counted toward this one.
	s_seqEpoch.fetch_add(1, std::memory_order_acq_rel);
	// Ensure any previous writer run is cleanly finished before arming a new directory.
	StopAndJoinWriter(true);
	{
		std::lock_guard<std::mutex> lock(s_stateMutex);
		s_seqDir = dir ? dir : L"";
	}
	s_seqQueued.store(0, std::memory_order_relaxed);
	s_seqWritten.store(0, std::memory_order_relaxed);
	s_seqFailed.store(0, std::memory_order_relaxed);
	s_discardRequested.store(false, std::memory_order_relaxed);
	s_drainRequested.store(false, std::memory_order_relaxed);
	s_releaseCachePending.store(false, std::memory_order_relaxed);
	const bool active = !s_seqDir.empty();
	if (active) EnsureWriterStarted();
	s_seqActive.store(active, std::memory_order_release);
	if (MvmDebugLog_Active())
		MvmDebugLog_LinefAlways("render.hdr", "EXR sequence armed");
}

void RenderHdrCapture_OnRecordedFrameBeforeUi(ID3D11DeviceContext* ctx) {
	if (!s_seqActive.load(std::memory_order_acquire) || !ctx)
		return;
	const uint64_t epoch = s_seqEpoch.load(std::memory_order_acquire);
	std::wstring dir;
	{
		std::lock_guard<std::mutex> lock(s_stateMutex);
		dir = s_seqDir;
	}
	const unsigned frameNum = s_seqQueued.fetch_add(1, std::memory_order_relaxed) + 1;
	wchar_t path[MAX_PATH * 2];
	swprintf_s(path, L"%s\\frame_%06u.exr", dir.c_str(), frameNum);
	if (!EnqueueSequenceFrame(ctx, path, epoch))
		s_seqFailed.fetch_add(1, std::memory_order_relaxed);
}

void RenderHdrCapture_RequestDrain() {
	s_seqActive.store(false, std::memory_order_release);
	s_discardRequested.store(false, std::memory_order_release);
	s_releaseCachePending.store(true, std::memory_order_release);
	s_drainRequested.store(true, std::memory_order_release);
}

bool RenderHdrCapture_HasPendingWork() {
	if (s_drainRequested.load(std::memory_order_acquire)) return true;
	if (s_ringPendingAtomic.load(std::memory_order_acquire) > 0) return true;
	std::lock_guard<std::mutex> lock(s_writerMutex);
	return s_writerInFlight > 0;
}

void RenderHdrCapture_EndSequence(unsigned* outWritten, unsigned* outFailed) {
	const bool wantCounts = (outWritten != nullptr || outFailed != nullptr);
	s_seqActive.store(false, std::memory_order_release);
	s_discardRequested.store(!wantCounts, std::memory_order_release);
	if (!wantCounts)
		s_seqEpoch.fetch_add(1, std::memory_order_acq_rel);
	const bool needDrain = s_ringPendingAtomic.load(std::memory_order_acquire) > 0
		|| s_drainRequested.load(std::memory_order_acquire);
	s_releaseCachePending.store(true, std::memory_order_release);
	if (needDrain)
		s_drainRequested.store(true, std::memory_order_release);

	if (wantCounts) {
		// Wait briefly for the render thread only if staging ring slots are still unmapped
		// (already drained during FlushingGpu in normal completion -> 0 ms wait).
		if (needDrain) {
			std::unique_lock<std::mutex> lock(s_drainMutex);
			s_drainCv.wait_for(lock, std::chrono::milliseconds(2000), []() {
				return !s_drainRequested.load(std::memory_order_acquire)
					&& s_ringPendingAtomic.load(std::memory_order_acquire) == 0;
			});
		}
		StopAndJoinWriter(false);
		s_seqEpoch.fetch_add(1, std::memory_order_acq_rel);
	} else {
		// Cancel/failure path: stop writer cleanly without waiting on the render thread; the
		// render thread discards orphaned epoch slots and releases cache on its next tick.
		StopAndJoinWriter(true);
	}

	if (outWritten) *outWritten = s_seqWritten.load(std::memory_order_acquire);
	if (outFailed) *outFailed = s_seqFailed.load(std::memory_order_acquire);
}

bool RenderHdrCapture_SequenceActive() { return s_seqActive.load(std::memory_order_acquire); }

void RenderHdrCapture_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd) {
	std::wstring path;
	if (argc >= 4) {
		// Console strings are UTF-8.
		const char* p = args->ArgV(3);
		int n = ::MultiByteToWideChar(CP_UTF8, 0, p, -1, nullptr, 0);
		if (n > 0) {
			path.resize((size_t)n - 1);
			::MultiByteToWideChar(CP_UTF8, 0, p, -1, path.data(), n);
		}
	}
	if (path.empty()) {
		wchar_t tmp[MAX_PATH] = {};
		::GetTempPathW(MAX_PATH, tmp);
		path = std::wstring(tmp) + L"mvm_hdrgrab.exr";
	}
	RenderHdrCapture_RequestGrab(path.c_str());
	advancedfx::Message("%s: HDR grab queued for the next frame.\n", cmd);
}

} // namespace Filmmaker
