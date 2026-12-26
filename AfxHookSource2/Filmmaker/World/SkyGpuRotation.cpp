#include "SkyGpuRotation.h"

#include "SkyOrient.h"
#include "SkyGpuProbe.h"
#include "SunRotationMath.h"
#include "LightFx.h"
#include "SunFx.h"
#include "../Debug/MvmDebugLog.h"

#include <d3d11.h>

#include <algorithm>
#include <cmath>
#include <atomic>
#include <cctype>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <memory>
#include <vector>

unsigned long long RenderCompletedPresents(); // RenderSystemDX11Hooks.cpp

namespace Filmmaker {

namespace {

constexpr unsigned kSkyUploadBytes = 4096;
// The stock sky shader declares SkyWsToOs as a material matrix. Its D3D11 constant-buffer slot
// is permutation-dependent, so cache all small dynamic constant buffers and identify that matrix
// from the sky draw before applying the orientation override.

struct CachedUpload {
	ID3D11Resource* resource = nullptr;
	unsigned bytesUsed = 0;
	unsigned char bytes[kSkyUploadBytes] = {};
};

struct ActiveMap {
	ID3D11Resource* resource = nullptr;
	const unsigned char* data = nullptr;
	unsigned byteWidth = 0;
};

// Last upload per small dynamic buffer. A 64-slot ring used to hold these, but CS2 rewrites
// hundreds of constant buffers a frame, so the effect's colour boost was usually evicted before
// its draw and every small effects quad fell back to a GPU readback (~2 ms a frame with the sun
// rotated). One slot per buffer, reused on each upload; cleared wholesale if it ever grows past
// the cap (level changes free and reallocate buffers).
std::mutex s_uploadsMutex;
std::unordered_map<ID3D11Resource*, std::unique_ptr<CachedUpload>> s_uploads;
std::atomic<bool> s_uploadsHeld{ false };
constexpr size_t kMaxCachedUploads = 4096;
thread_local ActiveMap s_activeMap;
std::mutex s_rotatedConstantsMutex;
ID3D11Buffer* s_rotatedConstants = nullptr;
ID3D11Device* s_rotatedConstantsDevice = nullptr; // AddRef'd while s_rotatedConstants != nullptr
std::atomic<bool> s_rotatedConstantsHeld{ false };
bool s_loggedSkyBuffers = false;

enum class SunDrawKind { None, Disc, LargeGlow };

struct SunDrawAnchor {
	bool valid = false;
	// Midpoint of the high-boost disc pair (Mirage submits two separate triangles). Glow pairing
	// and bloom scaling both use this shared point so the pieces cannot drift apart.
	SunRotationMath::Vec3 authoredCenter{};
	float camera[3] = {};
	SunRotationMath::Vec3 pairAccum{};
	int pairCount = 0;
	SunRotationMath::Vec3 stableCenter{};
	bool hasStableCenter = false;
};

thread_local SunDrawAnchor s_sunDrawAnchor;

float Distance3(SunRotationMath::Vec3 a, SunRotationMath::Vec3 b) {
	const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
	return std::sqrt(dx * dx + dy * dy + dz * dz);
}

float AabbDiagonal(SunRotationMath::Vec3 minimum, SunRotationMath::Vec3 maximum) {
	return Distance3(minimum, maximum);
}

bool NearDiscAnchor(SunRotationMath::Vec3 point, SunRotationMath::Vec3 minimum,
	SunRotationMath::Vec3 maximum, SunRotationMath::Vec3 anchor) {
	// Runtime evidence 2026-08-05: AABB BoundsContain failed for the companion glow because the
	// disc is two triangle centroids, neither of which sits inside the glow AABB, while their
	// shared midpoint does. Accept anything whose centroid is within the glow's own span of that
	// shared anchor (with a small floor so tiny draws still pair).
	const float span = AabbDiagonal(minimum, maximum);
	const float limit = (std::max)(span * 0.75f, 200.0f);
	return Distance3(point, anchor) <= limit;
}

struct SunVertexCache {
	ID3D11Buffer* source = nullptr;
	ID3D11Buffer* clone = nullptr;
	unsigned bytes = 0;
	unsigned stride = 0;
	std::vector<unsigned char> original;
	float yaw = 0.0f;
	float pitch = 0.0f;
	float glowSize = 1.0f;
	bool mirror = false;
	bool transformed = false;
	float camera[3] = {};
	SunRotationMath::Vec3 lastReference{};
	SunRotationMath::Vec3 lastScaleCenter{};
};

std::mutex s_sunCacheMutex;
SunVertexCache s_sunVertexCaches[64] = {};
ID3D11Device* s_sunCacheDevice = nullptr; // AddRef'd while caches are held
std::atomic<bool> s_sunCacheHeld{ false };

void ReleaseSunVertexCaches_NoLock() {
	for (SunVertexCache& cache : s_sunVertexCaches) {
		if (cache.source) cache.source->Release();
		if (cache.clone) cache.clone->Release();
		cache = {};
	}
	if (s_sunCacheDevice) {
		s_sunCacheDevice->Release();
		s_sunCacheDevice = nullptr;
	}
	s_sunCacheHeld.store(false, std::memory_order_relaxed);
}

void ReleaseSunVertexCachesIfHeld() {
	if (!s_sunCacheHeld.load(std::memory_order_relaxed)) return;
	std::lock_guard<std::mutex> lock(s_sunCacheMutex);
	ReleaseSunVertexCaches_NoLock();
	s_sunDrawAnchor = {};
}

void ReleaseUploadsIfHeld() {
	if (!s_uploadsHeld.load(std::memory_order_relaxed)) return;
	std::lock_guard<std::mutex> lock(s_uploadsMutex);
	s_uploads.clear();
	s_uploadsHeld.store(false, std::memory_order_relaxed);
}

void ReleaseRotatedConstants_NoLock() {
	if (s_rotatedConstants) {
		s_rotatedConstants->Release();
		s_rotatedConstants = nullptr;
	}
	if (s_rotatedConstantsDevice) {
		s_rotatedConstantsDevice->Release();
		s_rotatedConstantsDevice = nullptr;
	}
	s_rotatedConstantsHeld.store(false, std::memory_order_relaxed);
}

void ReleaseRotatedConstantsIfHeld() {
	if (!s_rotatedConstantsHeld.load(std::memory_order_relaxed)) return;
	std::lock_guard<std::mutex> lock(s_rotatedConstantsMutex);
	ReleaseRotatedConstants_NoLock();
}

bool HasSkyOrientationOverride() {
	return SkyOrient_SkyEnabled() && (std::fabs(SkyOrient_Yaw()) > 0.001f
		|| std::fabs(SkyOrient_Pitch()) > 0.001f
		|| SkyOrient_Mirror());
}

bool HasSunOrientationOverride() {
	return std::fabs(LightFx_SunYaw()) > 0.001f
		|| std::fabs(LightFx_SunPitch()) > 0.001f
		|| std::fabs(SunFx_GlowSize() - 1.0f) > 0.001f;
}

bool ShaderNameContains(ID3D11DeviceChild* shader, const char* needle) {
	char name[256] = {};
	unsigned size = sizeof(name) - 1;
	if (!shader || FAILED(shader->GetPrivateData(WKPDID_D3DDebugObjectName, &size, name)))
		return false;
	name[size < sizeof(name) ? size : sizeof(name) - 1] = '\0';
	if (!needle || !*needle) return false;
	for (char* p = name; *p; ++p) {
		const char* n = needle;
		char* q = p;
		while (*q && *n && tolower((unsigned char)*q) == tolower((unsigned char)*n)) {
			++q;
			++n;
		}
		if (!*n) return true;
	}
	return false;
}

// Which of the names this file looks for a shader carries. Reading a debug name is a
// GetPrivateData lookup inside the D3D runtime, and every draw asked four times (sky + effects,
// VS + PS) while a sky or sun rotation was set. A shader's name never changes, so each one is read
// once per frame: the per-thread table is keyed by shader pointer and expires with the frame, so a
// pointer the engine frees and reuses cannot keep an old shader's tags past that frame.
enum : unsigned char { kTagSky = 1, kTagEffects = 2 };
unsigned char ShaderTags(ID3D11DeviceChild* shader) {
	if (!shader) return 0;
	struct Slot { ID3D11DeviceChild* key; unsigned long long frame; unsigned char tags; };
	thread_local Slot s_slots[512] = {};
	const unsigned long long frame = RenderCompletedPresents() + 1; // 0 marks an empty slot
	Slot& slot = s_slots[(reinterpret_cast<uintptr_t>(shader) >> 4) & 511];
	if (slot.key == shader && slot.frame == frame) return slot.tags;
	unsigned char tags = 0;
	if (ShaderNameContains(shader, "sky")) tags |= kTagSky;
	if (ShaderNameContains(shader, "effects")) tags |= kTagEffects;
	slot = { shader, frame, tags };
	return tags;
}

// The tags of the shaders bound right now. Both stages are read on every call: nothing hooks
// VSSetShader, so a cached answer could not notice a vertex-shader change.
unsigned char BoundShaderTags(ID3D11DeviceContext* context) {
	ID3D11VertexShader* vs = nullptr;
	ID3D11PixelShader* ps = nullptr;
	context->VSGetShader(&vs, nullptr, nullptr);
	context->PSGetShader(&ps, nullptr, nullptr);
	const unsigned char tags = ShaderTags(vs) | ShaderTags(ps);
	if (vs) vs->Release();
	if (ps) ps->Release();
	return tags;
}

bool IsSunSpriteCandidate(ID3D11DeviceContext* context, ID3D11Buffer** outVertexBuffer,
	unsigned* outStride, unsigned* outOffset, bool tagAlreadyVerified = false) {
	if (!context) return false;
	if (!tagAlreadyVerified && !(BoundShaderTags(context) & kTagEffects)) return false;
	ID3D11Buffer* vb = nullptr;
	UINT stride = 0, offset = 0;
	context->IAGetVertexBuffers(0, 1, &vb, &stride, &offset);
	ID3D11Buffer* ib = nullptr;
	DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
	UINT indexOffset = 0;
	context->IAGetIndexBuffer(&ib, &format, &indexOffset);
	D3D11_BUFFER_DESC vbDesc = {}, ibDesc = {};
	if (vb) vb->GetDesc(&vbDesc);
	if (ib) ib->GetDesc(&ibDesc);
	if (ib) ib->Release();
	const unsigned vertexCount = stride ? vbDesc.ByteWidth / stride : 0;
	// The shipped disc is a quad and its broad halo is two triangle draws. Material and measured
	// geometry classification happens after the original vertices have been cached.
	const bool result = vb && stride >= 12 && stride <= 64
		&& vbDesc.ByteWidth % stride == 0 && vertexCount >= 3 && vertexCount <= 6
		&& ibDesc.ByteWidth <= 64 && format != DXGI_FORMAT_UNKNOWN;
	if (!result) {
		if (vb) vb->Release();
		return false;
	}
	if (outVertexBuffer) *outVertexBuffer = vb;
	else vb->Release();
	if (outStride) *outStride = stride;
	if (outOffset) *outOffset = offset;
	return true;
}

bool FindUpload(ID3D11Resource* resource, CachedUpload& out) {
	if (!resource) return false;
	std::lock_guard<std::mutex> lock(s_uploadsMutex);
	const auto it = s_uploads.find(resource);
	if (it == s_uploads.end()) return false;
	out = *it->second;
	return true;
}

// g_matSkyWsToOs is already Z-up: the engine's own matrix is a pure rotation about its third axis
// (the map's authored sky yaw; logged on Inferno as [-0.42 -0.91 0][0.91 -0.42 0][0 0 1]). The yaw
// therefore composes about that same axis, so Rotate SPINS the sky about world up and the horizon
// stays level. A fixed "consumer basis" conjugation (X->Z, Y->X, Z->Y) used to sit here: it moved
// the yaw onto a horizontal axis, so the Yaw slider tumbled the sky instead of spinning it.
SunRotationMath::Quat SkyGpuDelta() {
	return SunRotationMath::FromYawPitch(SkyOrient_Yaw(), SkyOrient_Pitch());
}

void RotateSkyMatrix(unsigned char* bytes, unsigned matrixOffset,
	SunRotationMath::Quat delta, bool mirror) {
	float* matrix = reinterpret_cast<float*>(bytes + matrixOffset);
	float r[9] = {};
	SunRotationMath::ToMatrix3(delta, r);

	// Post-multiply the world-to-object axes as row vectors.  Translation stays untouched.  The
	// transpose-looking indexing is intentional: ToMatrix3 is the conventional column-vector
	// form, while this constant buffer is consumed by a row-vector shader path.
	for (unsigned row = 0; row < 3; ++row) {
		const float x = matrix[row * 4 + 0] * (mirror ? -1.0f : 1.0f);
		const float y = matrix[row * 4 + 1];
		const float z = matrix[row * 4 + 2];
		matrix[row * 4 + 0] = x * r[0] + y * r[3] + z * r[6];
		matrix[row * 4 + 1] = x * r[1] + y * r[4] + z * r[7];
		matrix[row * 4 + 2] = x * r[2] + y * r[5] + z * r[8];
	}
}

ID3D11Buffer* AcquireRotatedConstants(ID3D11DeviceContext* context) {
	ID3D11Device* device = nullptr;
	context->GetDevice(&device);
	if (!device) return nullptr;
	std::lock_guard<std::mutex> lock(s_rotatedConstantsMutex);
	if (s_rotatedConstants && s_rotatedConstantsDevice == device) {
		s_rotatedConstants->AddRef();
		ID3D11Buffer* out = s_rotatedConstants;
		device->Release();
		return out;
	}
	ReleaseRotatedConstants_NoLock();
	D3D11_BUFFER_DESC desc = {};
	desc.ByteWidth = 128;
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	const HRESULT result = device->CreateBuffer(&desc, nullptr, &s_rotatedConstants);
	if (SUCCEEDED(result) && s_rotatedConstants) {
		s_rotatedConstantsDevice = device; // transfers GetDevice ref
		s_rotatedConstantsHeld.store(true, std::memory_order_relaxed);
		s_rotatedConstants->AddRef();
		return s_rotatedConstants;
	}
	device->Release();
	return nullptr;
}

bool ReadCameraPosition(ID3D11DeviceContext* context, float out[3]) {
	if (!context || !out) return false;
	ID3D11Buffer* buffer = nullptr;
	context->VSGetConstantBuffers(1, 1, &buffer);
	CachedUpload upload{};
	const bool haveUpload = FindUpload(buffer, upload);
	if (buffer) buffer->Release();
	if (!haveUpload || upload.bytesUsed < 428) return false;
	const float* values = reinterpret_cast<const float*>(upload.bytes + 416);
	if (!std::isfinite(values[0]) || !std::isfinite(values[1]) || !std::isfinite(values[2])) return false;
	out[0] = values[0]; out[1] = values[1]; out[2] = values[2];
	return true;
}

bool ReadBufferToCpu(ID3D11DeviceContext* context, ID3D11Buffer* source,
	std::vector<unsigned char>& out, unsigned bytes) {
	if (!context || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE
		|| !source || bytes == 0 || bytes > 1024u * 1024u)
		return false;
	ID3D11Device* device = nullptr;
	context->GetDevice(&device);
	if (!device) return false;
	D3D11_BUFFER_DESC stagingDesc = {};
	stagingDesc.ByteWidth = bytes;
	stagingDesc.Usage = D3D11_USAGE_STAGING;
	stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	ID3D11Buffer* staging = nullptr;
	const HRESULT createResult = device->CreateBuffer(&stagingDesc, nullptr, &staging);
	device->Release();
	if (FAILED(createResult) || !staging) return false;
	context->CopyResource(staging, source);
	D3D11_MAPPED_SUBRESOURCE mapped = {};
	const HRESULT mapResult = context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped);
	bool result = false;
	if (SUCCEEDED(mapResult) && mapped.pData) {
		out.resize(bytes);
		std::memcpy(out.data(), mapped.pData, bytes);
		context->Unmap(staging, 0);
		result = true;
	}
	staging->Release();
	return result;
}

// The effect material's constants are not a dynamic upload the Map hook sees, and reading them
// back synchronously stalled the CPU on the GPU for ~0.5 ms per small effects quad (several per
// frame) whenever the sun was rotated. Instead each buffer gets its own staging copy, read with
// DO_NOT_WAIT a frame or more later and refreshed every 30 frames: the sun's material constants
// are static, so the value is at most a frame late when the sun first comes into view.
struct BoostProbe {
	ID3D11Buffer* staging = nullptr;
	unsigned bytes = 0;
	bool pending = false;
	float value = NAN;
	unsigned long long issued = 0;
};
std::unordered_map<ID3D11Buffer*, BoostProbe> s_boostProbes;
std::mutex s_boostMutex;
ID3D11Device* s_boostDevice = nullptr;          // owns a reference while probes exist, so its address cannot be reused
std::atomic<bool> s_boostProbesHeld{ false };   // anything to release; read without the lock

void ReleaseBoostProbes_NoLock() {
	for (auto& entry : s_boostProbes) if (entry.second.staging) entry.second.staging->Release();
	s_boostProbes.clear();
	if (s_boostDevice) s_boostDevice->Release();
	s_boostDevice = nullptr;
	s_boostProbesHeld.store(false, std::memory_order_relaxed);
}

// The staging copies are only for a rotated sun: once it is back to normal they are released, so
// they hold no VRAM or device reference while the feature is off.
void ReleaseBoostProbesIfHeld() {
	if (!s_boostProbesHeld.load(std::memory_order_relaxed)) return;
	std::lock_guard<std::mutex> lock(s_boostMutex);
	ReleaseBoostProbes_NoLock();
}

float AsyncColorBoost(ID3D11DeviceContext* context, ID3D11Buffer* source, unsigned bytes) {
	if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return NAN;
	ID3D11Device* device = nullptr;
	context->GetDevice(&device);
	if (!device) return NAN;
	std::lock_guard<std::mutex> lock(s_boostMutex);
	// A new device (or too many buffers seen): every staging copy belongs to the old set.
	if (device != s_boostDevice || (s_boostProbes.size() >= 512 && !s_boostProbes.count(source)))
		ReleaseBoostProbes_NoLock();
	if (!s_boostDevice) {
		s_boostDevice = device;
		device->AddRef();
		s_boostProbesHeld.store(true, std::memory_order_relaxed);
	}
	BoostProbe& probe = s_boostProbes[source];
	if (probe.staging && probe.bytes != bytes) { // a freed buffer's address reused at another size
		probe.staging->Release();
		probe = {};
	}
	if (!probe.staging) {
		D3D11_BUFFER_DESC sd = {};
		sd.ByteWidth = bytes;
		sd.Usage = D3D11_USAGE_STAGING;
		sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		if (FAILED(device->CreateBuffer(&sd, nullptr, &probe.staging))) {
			probe.staging = nullptr;
			device->Release();
			return NAN;
		}
		probe.bytes = bytes;
	}
	device->Release(); // GetDevice's reference; s_boostDevice holds its own
	if (probe.pending) {
		D3D11_MAPPED_SUBRESOURCE mapped = {};
		if (context->Map(probe.staging, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped) == S_OK) {
			if (mapped.pData) probe.value = *reinterpret_cast<const float*>(static_cast<const unsigned char*>(mapped.pData) + 108);
			context->Unmap(probe.staging, 0);
			probe.pending = false;
		}
	}
	const unsigned long long frame = RenderCompletedPresents() + 1;
	if (!probe.pending && (probe.issued == 0 || frame - probe.issued >= 30)) {
		context->CopyResource(probe.staging, source);
		probe.pending = true;
		probe.issued = frame;
	}
	return probe.value;
}

float ReadEffectColorBoost(ID3D11DeviceContext* context) {
	if (!context) return NAN;
	ID3D11Buffer* pixelConstants = nullptr;
	context->PSGetConstantBuffers(0, 1, &pixelConstants);
	if (!pixelConstants) return NAN;

	D3D11_BUFFER_DESC desc = {};
	pixelConstants->GetDesc(&desc);
	float colorBoost = NAN;
	CachedUpload cached{};
	if (desc.ByteWidth >= 112 && FindUpload(pixelConstants, cached) && cached.bytesUsed >= 112) {
		colorBoost = *reinterpret_cast<const float*>(cached.bytes + 108); // no GPU readback
	} else if (desc.ByteWidth >= 112 && desc.ByteWidth <= 4096) {
		// Measured from csgo_effects.vfx_ps: g_flColorBoost is float offset 108. The compact
		// disc uses a very high value; the broad companion glow deliberately uses the normal 1.0
		// value and is therefore identified from its bounds relative to that disc below.
		colorBoost = AsyncColorBoost(context, pixelConstants, desc.ByteWidth);
	}
	pixelConstants->Release();
	return colorBoost;
}

SunVertexCache* GetSunVertexCache_NoLock(ID3D11DeviceContext* context, ID3D11Buffer* source,
	unsigned bytes, unsigned stride) {
	ID3D11Device* device = nullptr;
	context->GetDevice(&device);
	if (!device) return nullptr;
	if (s_sunCacheDevice && s_sunCacheDevice != device)
		ReleaseSunVertexCaches_NoLock();
	for (SunVertexCache& cache : s_sunVertexCaches) {
		if (cache.source == source) {
			device->Release();
			return &cache;
		}
	}
	SunVertexCache* selected = nullptr;
	for (SunVertexCache& cache : s_sunVertexCaches) {
		if (!cache.source) { selected = &cache; break; }
	}
	if (!selected) selected = &s_sunVertexCaches[0];
	if (selected->source) selected->source->Release();
	if (selected->clone) selected->clone->Release();
	*selected = {};
	source->AddRef();
	selected->source = source;
	selected->bytes = bytes;
	selected->stride = stride;
	if (!ReadBufferToCpu(context, source, selected->original, bytes)) {
		selected->source->Release();
		selected->source = nullptr;
		device->Release();
		return nullptr;
	}
	D3D11_BUFFER_DESC desc = {};
	desc.ByteWidth = bytes;
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
	D3D11_SUBRESOURCE_DATA initial = {};
	initial.pSysMem = selected->original.data();
	const HRESULT result = device->CreateBuffer(&desc, &initial, &selected->clone);
	if (SUCCEEDED(result) && selected->clone) {
		if (!s_sunCacheDevice) {
			s_sunCacheDevice = device;
			device->AddRef();
		}
		s_sunCacheHeld.store(true, std::memory_order_relaxed);
	}
	device->Release();
	if (FAILED(result) || !selected->clone) {
		selected->source->Release();
		selected->source = nullptr;
		selected->original.clear();
		return nullptr;
	}
	return selected;
}

bool ApplySunVertexRotation(ID3D11DeviceContext* context, SkyGpuRotationScope& scope,
	ID3D11Buffer* source, unsigned stride, unsigned offset) {
	if (!context || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE
		|| !source || stride < 12)
		return false;
	D3D11_BUFFER_DESC sourceDesc = {};
	source->GetDesc(&sourceDesc);
	// Reject before touching vertex data. Every small effects quad reaches this point, and reading
	// its vertices can mean a GPU readback; the colour boost and the camera come from CPU copies.
	// Only the disc (high boost) or a normal-boost quad drawn after the disc from the same camera
	// can be the sun.
	const float colorBoost = ReadEffectColorBoost(context);
	const bool boostDisc = std::isfinite(colorBoost) && colorBoost > 4.0f;
	const bool boostGlowBand = std::isfinite(colorBoost) && colorBoost >= 0.5f && colorBoost <= 2.0f;
	float camera[3] = {};
	if (!ReadCameraPosition(context, camera)) return false;
	const bool camMatch = s_sunDrawAnchor.valid
		&& s_sunDrawAnchor.camera[0] == camera[0]
		&& s_sunDrawAnchor.camera[1] == camera[1]
		&& s_sunDrawAnchor.camera[2] == camera[2];
	if (!boostDisc && !(boostGlowBand && camMatch)) return false;
	std::lock_guard<std::mutex> sunLock(s_sunCacheMutex);
	SunVertexCache* cache = GetSunVertexCache_NoLock(context, source, sourceDesc.ByteWidth, stride);
	if (!cache || !cache->clone) return false;
	// Always refresh from the live VB. Never write transformed verts back into source: a prior
	// cull-proxy experiment did that and turned the sun into sky-sized white triangles.
	// The live contents, without stalling on the GPU where possible: an immutable buffer cannot
	// have changed since the clone read it; a dynamic one was captured on its last Unmap. Only a
	// default-usage buffer (or a dynamic one not yet seen) still needs the synchronous readback.
	CachedUpload cachedVertices{};
	static unsigned s_served[4] = {}; // immutable, dynamic copy, readback (dynamic), readback (other)
	static ULONGLONG s_servedLog = 0;
	bool sourceChanged = false;
	if (sourceDesc.Usage == D3D11_USAGE_IMMUTABLE && cache->original.size() >= sourceDesc.ByteWidth) {
		++s_served[0];
	} else if (sourceDesc.Usage == D3D11_USAGE_DYNAMIC && FindUpload(source, cachedVertices)
		&& cachedVertices.bytesUsed >= sourceDesc.ByteWidth) {
		++s_served[1];
		if (cache->original.size() != sourceDesc.ByteWidth
			|| std::memcmp(cache->original.data(), cachedVertices.bytes, sourceDesc.ByteWidth) != 0) {
			cache->original.assign(cachedVertices.bytes, cachedVertices.bytes + sourceDesc.ByteWidth);
			sourceChanged = true;
		}
	} else {
		++s_served[sourceDesc.Usage == D3D11_USAGE_DYNAMIC ? 2 : 3];
		std::vector<unsigned char> fresh;
		if (!ReadBufferToCpu(context, source, fresh, sourceDesc.ByteWidth)
			|| fresh.size() < sourceDesc.ByteWidth) return false;
		if (cache->original.size() != fresh.size()
			|| std::memcmp(cache->original.data(), fresh.data(), fresh.size()) != 0) {
			cache->original = std::move(fresh);
			sourceChanged = true;
		}
	}
	if (MvmDebugLog_Active() && GetTickCount64() - s_servedLog > 2000) {
		s_servedLog = GetTickCount64();
		MvmDebugLog_LinefAlways("world.skygpu.sun", "vertex reads: immutable=%u cached=%u readbackDynamic=%u readbackDefault=%u boost=%.2f",
			s_served[0], s_served[1], s_served[2], s_served[3], colorBoost);
	}
	const float yaw = LightFx_SunYaw();
	const float pitch = LightFx_SunPitch();
	// The sliders turn about the map's own sun (LightFx.h); before it is known, about this disc.
	float referenceSun[3] = {};
	const bool haveReference = LightFx_SunReference(referenceSun);
	const float glowSize = SunFx_GlowSize();
	const bool mirror = false;
	const unsigned count = sourceDesc.ByteWidth / stride;
	SunRotationMath::Vec3 center{};
	SunRotationMath::Vec3 minimum{ INFINITY, INFINITY, INFINITY };
	SunRotationMath::Vec3 maximum{ -INFINITY, -INFINITY, -INFINITY };
	for (unsigned i = 0; i < count; ++i) {
		const float* position = reinterpret_cast<const float*>(cache->original.data() + i * stride);
		center.x += position[0]; center.y += position[1]; center.z += position[2];
		minimum.x = (std::min)(minimum.x, position[0]);
		minimum.y = (std::min)(minimum.y, position[1]);
		minimum.z = (std::min)(minimum.z, position[2]);
		maximum.x = (std::max)(maximum.x, position[0]);
		maximum.y = (std::max)(maximum.y, position[1]);
		maximum.z = (std::max)(maximum.z, position[2]);
	}
	const float invCount = 1.0f / (float)count;
	center.x *= invCount; center.y *= invCount; center.z *= invCount;
	SunDrawKind kind = SunDrawKind::None;
	const SunRotationMath::Vec3 pairAnchor = s_sunDrawAnchor.hasStableCenter
		? s_sunDrawAnchor.stableCenter
		: s_sunDrawAnchor.authoredCenter;
	const bool nearOk = s_sunDrawAnchor.valid
		&& NearDiscAnchor(center, minimum, maximum, pairAnchor);
	if (boostDisc) {
		kind = SunDrawKind::Disc;
		// Mirage submits two high-boost triangles per frame. Reset after each completed pair so the
		// shared midpoint tracks the current frame instead of averaging forever.
		if (!camMatch || s_sunDrawAnchor.pairCount >= 2) {
			s_sunDrawAnchor.pairAccum = center;
			s_sunDrawAnchor.pairCount = 1;
		} else {
			s_sunDrawAnchor.pairAccum.x += center.x;
			s_sunDrawAnchor.pairAccum.y += center.y;
			s_sunDrawAnchor.pairAccum.z += center.z;
			s_sunDrawAnchor.pairCount += 1;
		}
		const float invPair = 1.0f / (float)s_sunDrawAnchor.pairCount;
		s_sunDrawAnchor.authoredCenter = {
			s_sunDrawAnchor.pairAccum.x * invPair,
			s_sunDrawAnchor.pairAccum.y * invPair,
			s_sunDrawAnchor.pairAccum.z * invPair };
		if (s_sunDrawAnchor.pairCount >= 2) {
			s_sunDrawAnchor.stableCenter = s_sunDrawAnchor.authoredCenter;
			s_sunDrawAnchor.hasStableCenter = true;
		}
		s_sunDrawAnchor.valid = true;
		s_sunDrawAnchor.camera[0] = camera[0];
		s_sunDrawAnchor.camera[1] = camera[1];
		s_sunDrawAnchor.camera[2] = camera[2];
	} else if (boostGlowBand && s_sunDrawAnchor.valid && camMatch && nearOk) {
		kind = SunDrawKind::LargeGlow;
	}
	if (kind == SunDrawKind::None) return false;
	// Bloom size must scale both disc triangles around their shared midpoint. Scaling each about
	// its own centroid pulled them apart and read as "two triangles".
	const SunRotationMath::Vec3 scaleCenter = s_sunDrawAnchor.hasStableCenter
		? s_sunDrawAnchor.stableCenter
		: (kind == SunDrawKind::Disc ? s_sunDrawAnchor.authoredCenter : pairAnchor);
	const SunRotationMath::Vec3 reference = haveReference
		? SunRotationMath::Vec3{ referenceSun[0], referenceSun[1], referenceSun[2] }
		: SunRotationMath::Vec3{ center.x - camera[0], center.y - camera[1], center.z - camera[2] };
	const bool paramsChanged = !cache->transformed || cache->yaw != yaw || cache->pitch != pitch
		|| cache->glowSize != glowSize || cache->mirror != mirror
		|| cache->camera[0] != camera[0] || cache->camera[1] != camera[1]
		|| cache->camera[2] != camera[2]
		|| cache->lastReference.x != reference.x || cache->lastReference.y != reference.y || cache->lastReference.z != reference.z
		|| cache->lastScaleCenter.x != scaleCenter.x || cache->lastScaleCenter.y != scaleCenter.y || cache->lastScaleCenter.z != scaleCenter.z;
	if (sourceChanged || paramsChanged) {
		unsigned char stackBuf[1024];
		std::vector<unsigned char> heapBuf;
		unsigned char* transformedPtr = nullptr;
		if (sourceDesc.ByteWidth <= sizeof(stackBuf)) {
			std::memcpy(stackBuf, cache->original.data(), sourceDesc.ByteWidth);
			transformedPtr = stackBuf;
		} else {
			heapBuf = cache->original;
			transformedPtr = heapBuf.data();
		}
		for (unsigned i = 0; i < count; ++i) {
			float* position = reinterpret_cast<float*>(transformedPtr + i * stride);
			// Disc pair + companion glow scale around the shared disc midpoint, then every vertex is
			// rigidly rotated around the camera from the engine's fresh view-aligned snapshot.
			const SunRotationMath::Vec3 scaled{
				scaleCenter.x + (position[0] - scaleCenter.x) * glowSize,
				scaleCenter.y + (position[1] - scaleCenter.y) * glowSize,
				scaleCenter.z + (position[2] - scaleCenter.z) * glowSize };
			const SunRotationMath::Vec3 rotated = SunRotationMath::RotateAroundPoint(scaled,
				{ camera[0], camera[1], camera[2] }, yaw, pitch, reference);
			position[0] = rotated.x;
			position[1] = rotated.y;
			position[2] = rotated.z;
		}
		context->UpdateSubresource(cache->clone, 0, nullptr, transformedPtr, 0, 0);
	}
	const bool loggedChange = paramsChanged;
	cache->yaw = yaw;
	cache->pitch = pitch;
	cache->glowSize = glowSize;
	cache->mirror = mirror;
	cache->camera[0] = camera[0]; cache->camera[1] = camera[1]; cache->camera[2] = camera[2];
	cache->lastReference = reference;
	cache->lastScaleCenter = scaleCenter;
	cache->transformed = true;
	if (loggedChange && MvmDebugLog_Active()) {
		const SunRotationMath::Vec3 movedCenter = SunRotationMath::RotateAroundPoint(center,
			{ camera[0], camera[1], camera[2] }, yaw, pitch, reference);
		MvmDebugLog_LinefAlways("world.skygpu.rotation",
			"sun billboard transform kind=%s source=%p clone=%p boost=%.3f yaw=%.3f pitch=%.3f size=%.3f source=scene-lights camera=(%.1f %.1f %.1f) center=(%.1f %.1f %.1f)->(%.1f %.1f %.1f) scaleAnchor=(%.1f %.1f %.1f)",
			kind == SunDrawKind::Disc ? "disc" : "large-glow",
			(void*)source, (void*)cache->clone, colorBoost, yaw, pitch, glowSize,
			camera[0], camera[1], camera[2], center.x, center.y, center.z,
			movedCenter.x, movedCenter.y, movedCenter.z,
			scaleCenter.x, scaleCenter.y, scaleCenter.z);
	}
	UINT strides = stride, offsets = offset;
	context->IASetVertexBuffers(0, 1, &cache->clone, &strides, &offsets);
	scope.originalSunVertexBuffer = source;
	scope.sunVertexStride = stride;
	scope.sunVertexOffset = offset;
	return true;
}

} // namespace

void SkyGpuRotation_EndDevice() {
	ReleaseBoostProbesIfHeld();
	ReleaseSunVertexCachesIfHeld();
	ReleaseUploadsIfHeld();
	ReleaseRotatedConstantsIfHeld();
}

void SkyGpuRotation_NoteMap(ID3D11Resource* resource, void* data) {
	if ((!HasSkyOrientationOverride() && !HasSunOrientationOverride()) || !resource || !data) return;
	ID3D11Buffer* buffer = nullptr;
	if (FAILED(resource->QueryInterface(__uuidof(ID3D11Buffer), (void**)&buffer)) || !buffer) return;
	D3D11_BUFFER_DESC desc = {};
	buffer->GetDesc(&desc);
	buffer->Release();
	// Small dynamic constant buffers (the sky matrix, the effect's colour boost) and, while the sun
	// is overridden, small dynamic vertex buffers (the sun sprite's quad): the CPU copy is what the
	// draw-time code reads instead of a GPU readback.
	const bool constants = (desc.BindFlags & D3D11_BIND_CONSTANT_BUFFER) != 0;
	const bool sunVertices = (desc.BindFlags & D3D11_BIND_VERTEX_BUFFER) != 0 && desc.ByteWidth <= 1024
		&& HasSunOrientationOverride();
	if (desc.ByteWidth == 0 || desc.ByteWidth > kSkyUploadBytes || desc.Usage != D3D11_USAGE_DYNAMIC
		|| !(constants || sunVertices)) return;
	s_activeMap = { resource, static_cast<const unsigned char*>(data), desc.ByteWidth };
}

void SkyGpuRotation_NoteUnmap(ID3D11Resource* resource) {
	if (!resource || s_activeMap.resource != resource || !s_activeMap.data) return;
	const unsigned byteWidth = s_activeMap.byteWidth;
	if (byteWidth == 0 || byteWidth > kSkyUploadBytes) {
		s_activeMap = {};
		return;
	}
	{
		std::lock_guard<std::mutex> lock(s_uploadsMutex);
		if (s_uploads.size() >= kMaxCachedUploads && !s_uploads.count(resource)) s_uploads.clear();
		std::unique_ptr<CachedUpload>& slot = s_uploads[resource];
		if (!slot) slot = std::make_unique<CachedUpload>();
		CachedUpload& upload = *slot;
		upload.resource = resource;
		upload.bytesUsed = byteWidth;
		std::memcpy(upload.bytes, s_activeMap.data, byteWidth);
		s_uploadsHeld.store(true, std::memory_order_relaxed);
	}
	s_activeMap = {};
}

SkyGpuRotationScope SkyGpuRotation_BeginDraw(ID3D11DeviceContext* context) {
	SkyGpuRotationScope scope;
	if (!context) return scope;
	const bool isImmediate = (context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE);
	const bool skyOverride = HasSkyOrientationOverride();
	const bool sunOverride = HasSunOrientationOverride();
	if (!sunOverride && isImmediate) {
		ReleaseBoostProbesIfHeld();
		ReleaseSunVertexCachesIfHeld();
	}
	if (!skyOverride && !sunOverride) {
		if (isImmediate) {
			ReleaseUploadsIfHeld();
			ReleaseRotatedConstantsIfHeld();
		}
		return scope;
	}
	const unsigned char tags = BoundShaderTags(context);
	if (!(tags & kTagSky)) {
		// Neither the sky nor a possible sun sprite (the common case), or a sky-only rotation: the
		// sun path reads buffers back from the GPU, so it runs only on the immediate context when
		// the sun itself is changed.
		if (!isImmediate || !(tags & kTagEffects) || !sunOverride) return scope;
		ID3D11Buffer* sunVertexBuffer = nullptr;
		unsigned sunStride = 0, sunOffset = 0;
		if (IsSunSpriteCandidate(context, &sunVertexBuffer, &sunStride, &sunOffset, true)) {
			if (!ApplySunVertexRotation(context, scope, sunVertexBuffer, sunStride, sunOffset))
				sunVertexBuffer->Release();
		}
		return scope;
	}
	if (!skyOverride) return scope;

	ID3D11Buffer* originalVs = nullptr;
	context->VSGetConstantBuffers(0, 1, &originalVs);
	CachedUpload vsUpload{};
	const bool haveVsUpload = FindUpload(originalVs, vsUpload);
	if (!s_loggedSkyBuffers && MvmDebugLog_Active()) {
		s_loggedSkyBuffers = true;
		ID3D11VertexShader* shaderVs = nullptr;
		ID3D11PixelShader* shaderPs = nullptr;
		context->VSGetShader(&shaderVs, nullptr, nullptr);
		context->PSGetShader(&shaderPs, nullptr, nullptr);
		SkyGpuProbe_LogShaderReflection(shaderVs, "VS");
		SkyGpuProbe_LogShaderReflection(shaderPs, "PS");
		if (shaderVs) shaderVs->Release();
		if (shaderPs) shaderPs->Release();
		ID3D11Buffer* buffers[D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT] = {};
		for (unsigned stage = 0; stage < 2; ++stage) {
			if (stage == 0) context->VSGetConstantBuffers(0, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, buffers);
			else context->PSGetConstantBuffers(0, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, buffers);
			for (unsigned slot = 0; slot < D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT; ++slot) {
				if (!buffers[slot]) continue;
				CachedUpload upload{};
				const bool haveSlotUpload = FindUpload(buffers[slot], upload);
				D3D11_BUFFER_DESC desc = {};
				buffers[slot]->GetDesc(&desc);
				MvmDebugLog_LinefAlways("world.skygpu.rotation", "candidate stage=%s slot=%u buffer=%p bytes=%u cached=%d",
					stage == 0 ? "VS" : "PS", slot, (void*)buffers[slot], desc.ByteWidth, haveSlotUpload ? 1 : 0);
				if (haveSlotUpload && upload.bytesUsed >= 64) {
					const unsigned matrixCount = (upload.bytesUsed / 64) < 16 ? upload.bytesUsed / 64 : 16;
					for (unsigned matrix = 0; matrix < matrixCount; ++matrix) {
						const float* m = reinterpret_cast<const float*>(upload.bytes + matrix * 64);
						MvmDebugLog_LinefAlways("world.skygpu.rotation", "candidate stage=%s slot=%u matrix=%u [%.7g %.7g %.7g %.7g] [%.7g %.7g %.7g %.7g] [%.7g %.7g %.7g %.7g] [%.7g %.7g %.7g %.7g]",
							stage == 0 ? "VS" : "PS", slot, matrix,
							m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7],
							m[8], m[9], m[10], m[11], m[12], m[13], m[14], m[15]);
					}
				}
				buffers[slot]->Release();
			}
		}
	}
	if (!originalVs || !haveVsUpload || vsUpload.bytesUsed < 64) {
		if (originalVs) originalVs->Release();
		return scope;
	}
	ID3D11Buffer* rotatedCb = AcquireRotatedConstants(context);
	if (!rotatedCb) {
		if (originalVs) originalVs->Release();
		return scope;
	}

	unsigned char rotated[128] = {};
	std::memcpy(rotated, vsUpload.bytes, sizeof(rotated));
	// sky_pc_50_vs declares g_matSkyWsToOs in $Globals at cb0 offset 0. Compose the requested
	// orientation into that matrix while leaving PerViewConstantBuffer_t (cb1) untouched, so the
	// sky cube remains full-screen and only the cubemap lookup direction moves.
	RotateSkyMatrix(rotated, 0, SkyGpuDelta(), SkyOrient_Mirror());
	context->UpdateSubresource(rotatedCb, 0, nullptr, rotated, 0, 0);
	context->VSSetConstantBuffers(0, 1, &rotatedCb);
	scope.originalVsSlot0 = originalVs;
	originalVs = nullptr;
	if (originalVs) originalVs->Release();
	// This hook runs once per sky draw, not once per frame.  Keep the probe useful without
	// flushing an identical line for every draw call (mvm_debug is intentionally an evidence
	// channel, not a frame logger).
	static bool s_loggedApplied = false;
	static float s_lastYaw = 0.0f, s_lastPitch = 0.0f;
	static bool s_lastMirror = false;
	if (MvmDebugLog_Active()) {
		const float yaw = SkyOrient_Yaw();
		const float pitch = SkyOrient_Pitch();
		const bool mirror = SkyOrient_Mirror();
		if (!s_loggedApplied || yaw != s_lastYaw || pitch != s_lastPitch || mirror != s_lastMirror) {
			const SunRotationMath::Quat q = SkyGpuDelta();
			MvmDebugLog_Linef("world.skygpu.rotation",
				"applied yaw=%.3f pitch=%.3f mirror=%d gpuQuat=(%.5f %.5f %.5f %.5f) vsSource=%p vsClone=%p target=VS.cb0.g_matSkyWsToOs",
				yaw, pitch, mirror ? 1 : 0,
				q.x, q.y, q.z, q.w,
				(void*)scope.originalVsSlot0, (void*)rotatedCb);
			s_lastYaw = yaw;
			s_lastPitch = pitch;
			s_lastMirror = mirror;
			s_loggedApplied = true;
		}
	} else {
		s_loggedApplied = false;
	}
	rotatedCb->Release();
	return scope;
}

void SkyGpuRotation_EndDraw(ID3D11DeviceContext* context, SkyGpuRotationScope& scope) {
	if (!context) return;
	if (scope.originalSunVertexBuffer) {
		UINT stride = scope.sunVertexStride, offset = scope.sunVertexOffset;
		context->IASetVertexBuffers(0, 1, &scope.originalSunVertexBuffer, &stride, &offset);
		scope.originalSunVertexBuffer->Release();
		scope.originalSunVertexBuffer = nullptr;
	}
	if (scope.originalVsSlot0) {
		context->VSSetConstantBuffers(0, 1, &scope.originalVsSlot0);
		scope.originalVsSlot0->Release();
		scope.originalVsSlot0 = nullptr;
	}
}

} // namespace Filmmaker
