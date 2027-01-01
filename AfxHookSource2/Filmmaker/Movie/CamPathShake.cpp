#include "CamPathShake.h"

#include "CameraPath.h"
#include "../Render/RenderCommand.h"
#include "RageShake.h"
#include "CamPathShakeRampMath.h" // eased intensity/speed ramps and the integrated shake clock
#include "../Filmmaker.h"            // PlayingDemoPath()
#include "../Demo/DemoProjectStore.h"
#include "../../MirvTime.h"          // interval_per_tick_get: the tick->seconds rate
#include "../Platform/JsonBuilder.h"
#include "../Platform/JsonParser.h"
#include "../Platform/TextEncoding.h"
#include "../Debug/MvmDebugLog.h" // MvmDebugLog_*
#include "SceneKeys.h"              // SceneKeys_AppliedTick: a looked-through camera object's tick

#include "../../../Shared/AfxConsole.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <atomic>
#include <mutex>
#include <sstream>
#include <vector>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

namespace Filmmaker {

namespace {

// An outgoing keyframe's shake keeps running for this long past the next keyframe's tick, fading
// out while the incoming style's own attack envelope fades in. Without it, swapping styles mid
// path cuts one loop dead on a single frame, which reads as a hitch rather than a transition.
constexpr double kHandoverSec = 0.35;

// UI scales -> RageShake_Eval arguments.
//
// INTENSITY is QUADRATIC, not linear: shakeAmplitude = a*I*I + b*I. The coefficients are ours,
// chosen so 1 is a hint, 5 is the authored strength, 10 is roughly triple it. A linear ramp -- which this used
// before -- makes the bottom half of the dial feel dead and the top half feel like nothing
// changes, which is exactly the "intensity isn't working" symptom.
double AmplitudeFor(double intensity) {
	const double I = intensity;
	return 0.024 * I * I + 0.076 * I; // I=1 -> 0.10, I=5 -> 0.98, I=10 -> 3.16
}

// SPEED is a TIME SCALE FACTOR, not a frequency multiplier: it scales the shaker's whole
// timestep so envelopes stretch with the oscillation. 50 = authored speed, 10 = fifth, 100 = double.
// It is applied by integrating it into the run's shake clock (ShakeRamp::ClockSeconds), so a
// speed that ramps between keys bends the clock instead of sweeping the oscillator.

int ClampInt(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

struct Store {
	// The camera path's track: keyframe tick -> setting. Tick, not index: see the header.
	std::map<int, CamPathShakeSetting> byTick;
	// Camera objects' tracks: object id -> tick -> setting. Free ticks, not tied to any marker.
	std::map<int, std::map<int, CamPathShakeSetting>> objects;
	std::wstring demoPath;
	std::vector<int> lastTicks; // previous frame's keyframe ticks, for retime detection
	bool dirty = false;
	ULONGLONG saveAt = 0;
	bool enabled = true;
	bool loaded = false;
	uint64_t storeRev = 1;
	uint64_t markersRev = 1;
	uint64_t lastPubStoreRev = 0;
	uint64_t lastPubMarkersRev = 0;
	double lastPubSpt = 0.0;
};

Store& S() {
	static Store s;
	return s;
}

void MarkDirty(Store& s) {
	s.dirty = true;
	s.saveAt = GetTickCount64() + 300;
	++s.storeRev;
}

void Save() {
	Store& s = S();
	if (s.demoPath.empty()) return;

	JsonBuilder jb;
	jb.BeginObject();
	jb.IntField("version", 1);
	jb.BoolField("enabled", s.enabled);
	// The style is written by NAME, not index. An index would silently re-point at a different
	// shake if the style table ever gains or reorders an entry. A stop key is "STOP".
	auto writeTrack = [&jb](const std::map<int, CamPathShakeSetting>& track) {
		jb.BeginArray();
		for (const auto& kv : track) {
			if (!kv.second.IsKey()) continue;
			jb.BeginObject();
			jb.IntField("tick", kv.first);
			jb.StringField("style", kv.second.Stop() ? "STOP" : RageShake_StyleName(kv.second.style));
			jb.IntField("intensity", kv.second.intensity);
			jb.IntField("speed", kv.second.speed);
			jb.EndObject();
		}
		jb.EndArray();
	};
	jb.Key("keys");
	writeTrack(s.byTick);
	// Camera objects' tracks (scene-object-rigs.md), by object id.
	jb.Key("objects");
	jb.BeginObject();
	for (const auto& o : s.objects) {
		if (o.second.empty()) continue;
		jb.Key(std::to_string(o.first).c_str());
		writeTrack(o.second);
	}
	jb.EndObject();
	jb.EndObject();

	// Its OWN section, deliberately not folded into the campath payload: the camera
	// path data is the graph's, and this data must never travel inside it.
	if (!DemoProjectStore_WriteSection(ProjectGame::Cs2, s.demoPath,
		ProjectSection::Camshake, jb.Str()))
		advancedfx::Warning("[pathshake] could not write project.mvm for %s\n",
			WideToUtf8(s.demoPath).c_str());
}

void Load() {
	Store& s = S();
	s.byTick.clear();
	if (s.demoPath.empty()) return;

	std::string text;
	if (!DemoProjectStore_ReadSection(ProjectGame::Cs2, s.demoPath,
		ProjectSection::Camshake, text))
		return; // no camshake section yet

	JsonValue root;
	if (!JsonParse(text, root) || root.type != JsonValue::Type::Object) {
		advancedfx::Warning("[pathshake] bad camshake section for %s\n", WideToUtf8(s.demoPath).c_str());
		return;
	}
	if (const JsonValue* v = root.Find("enabled")) s.enabled = v->AsBool(true);

	int skipped = 0;
	auto readTrack = [&skipped](const JsonValue* arr, std::map<int, CamPathShakeSetting>& into) {
		if (!arr || arr->type != JsonValue::Type::Array) return;
		for (const JsonValue& ko : arr->arr) {
			if (ko.type != JsonValue::Type::Object) continue;
			const JsonValue* tk = ko.Find("tick");
			const JsonValue* st = ko.Find("style");
			if (!tk || !st) continue;
			const std::string name = st->AsString("");
			const int styleIdx = name == "STOP" ? kCamPathShakeStop : RageShake_FindStyle(name.c_str());
			if (styleIdx == -1) { ++skipped; continue; } // unknown style name: drop, don't guess
			CamPathShakeSetting cfg;
			cfg.style = styleIdx;
			const JsonValue* iv = ko.Find("intensity");
			const JsonValue* pv = ko.Find("speed");
			cfg.intensity = ClampInt(iv ? iv->AsInt(5) : 5, 1, 10);
			cfg.speed = ClampInt(pv ? pv->AsInt(50) : 50, 10, 100);
			into[tk->AsInt(0)] = cfg;
		}
	};
	readTrack(root.Find("keys"), s.byTick);
	s.objects.clear();
	if (const JsonValue* objs = root.Find("objects")) {
		if (objs->type == JsonValue::Type::Object) {
			for (const auto& kv : objs->obj) {
				const int id = atoi(kv.first.c_str());
				if (id > 0) readTrack(&kv.second, s.objects[id]);
			}
		}
	}
	if (!s.byTick.empty() || !s.objects.empty() || skipped)
		advancedfx::Message("[pathshake] loaded %d path shake keys and %d camera object tracks%s.\n",
			(int)s.byTick.size(), (int)s.objects.size(), skipped ? " (some styles unknown, dropped)" : "");
	++s.storeRev;
}

// Marker index -> tick, and back. Both go through the live marker list so they can never
// disagree with what the timeline is drawing.
int TickForIndex(int markerIndex) {
	const std::vector<CamMarker>& mk = CameraPathRef().Markers();
	if (markerIndex < 0 || markerIndex >= (int)mk.size()) return INT32_MIN;
	return mk[(size_t)markerIndex].tick;
}

// The shake clock's tick -> seconds rate. DELIBERATELY NOT the markers' recorded `time` fields:
// those go stale (CamPlayback evaluates Live playback by TICK for exactly that reason -- see its
// "marker.time can go STALE after retiming" note, and graph rebakes replace the whole marker
// vector), and a stale time would silently run a shake at the wrong speed for one segment. Ticks
// are the one axis every editor surface agrees on, so seconds are derived from them directly --
// the same `tick * interval_per_tick` mapping CameraPath::MoveKey itself uses.
double SecondsPerTick() {
	const float ipt = g_MirvTime.interval_per_tick_get();
	// No demo / engine not resolved: fall back to CS2's 64-tick rate rather than a zero rate
	// (which would freeze every shake at its t=0 pose and look exactly like "not working").
	return (ipt > 0.0f) ? (double)ipt : (1.0 / 64.0);
}

// Follow retimes and prune orphans. Runs against the live keyframe tick list, so it is correct
// whoever moved the key -- the timeline's "Tick->Here", a graph drag, or an undo.
void SyncToMarkers() {
	Store& s = S();
	const std::vector<CamMarker>& mk = CameraPathRef().Markers();

	// Fast zero-allocation equality check before touching any vector.
	if (mk.size() == s.lastTicks.size()) {
		bool same = true;
		for (size_t i = 0; i < mk.size(); ++i) {
			if (mk[i].tick != s.lastTicks[i]) { same = false; break; }
		}
		if (same) return;
	}

	std::vector<int> ticks;
	ticks.reserve(mk.size());
	for (const CamMarker& m : mk) ticks.push_back(m.tick);

	// An EMPTY keyframe list means "there is nothing to sync against", never "delete everything".
	// Without this the prune below would wipe a freshly loaded sidecar and save the empty result
	// on any frame the path happens to be empty -- a demo opening before its campath sidecar
	// lands, a Clear that is later undone, a graph rebake passing through zero. Data loss with no
	// symptom until the user reopens the demo.
	if (ticks.empty()) {
		s.lastTicks.clear();
		++s.markersRev;
		return;
	}

	// Same keyframe COUNT with ticks that moved = a retime. Migrate index-wise: the list stays
	// tick-ordered, so position i is still the same keyframe.
	if (!s.byTick.empty() && ticks.size() == s.lastTicks.size()) {
		std::map<int, CamPathShakeSetting> moved;
		for (size_t i = 0; i < ticks.size(); ++i) {
			auto it = s.byTick.find(s.lastTicks[i]);
			if (it != s.byTick.end())
				moved[ticks[i]] = it->second;
		}
		if (moved != s.byTick) {
			s.byTick.swap(moved);
			MarkDirty(s);
		}
	} else if (!s.byTick.empty()) {
		// Count changed (insert / delete / graph rebake): keep only settings whose keyframe is
		// still there. A stray entry would otherwise fire a shake with no diamond to turn it off.
		std::map<int, CamPathShakeSetting> kept;
		for (int t : ticks) {
			auto it = s.byTick.find(t);
			if (it != s.byTick.end()) kept[t] = it->second;
		}
		if (kept.size() != s.byTick.size()) {
			s.byTick.swap(kept);
			MarkDirty(s);
		}
	}

	s.lastTicks.swap(ticks);
	++s.markersRev;
}

// ---------------------------------------------------------------------------------------------
// THE PUBLISHED SNAPSHOT -- and why it has to exist.
//
// The shake is applied from the view-setup trampoline, and that trampoline is NOT guaranteed to
// be the main thread (main.cpp keeps its per-call state in a `thread_local` precisely because it
// can be entered from more than one). Everything this module owns on the main thread is a
// container: `Store::byTick` is a std::map, and the keyframes it is keyed against live in
// CameraPath's std::vector.
//
// Reading those from the view thread crashed the game on demo load, and the sequence is exact:
// CameraPath::RunFrame sees the new demo, calls m_data.DeleteAll() and Load(), which REALLOCATES
// the marker vector -- while the view thread is part-way through walking it. Stale sidecar data
// was never involved; the same crash happens with an empty one.
//
// So the main thread publishes a flat, self-contained snapshot once per frame and the view thread
// reads ONLY that. It carries every marker tick (not just the shaken ones) because the run-start
// walk and the segment search need the full ordered list.
//
// The lock is held for a copy and nothing else -- never across the evaluation, never across file
// IO -- so the view thread's worst case is one memcpy of a few hundred bytes.
struct SnapKey {
	int tick = 0;
	int style = -1;   // kCamPathShakeStop = a stop key
	int intensity = 5;
	int speed = 50;
	bool Active() const { return style >= 0 && intensity > 0; }
};

struct PreparedTrack {
	std::vector<SnapKey> keys;               // only active or STOP keys, sorted by tick
	std::vector<ShakeRamp::ClockKey> clock;  // precomputed phase-clock descriptors (1:1 with keys)
	std::vector<int> runStart;               // precomputed run start index per key
};

PreparedTrack BuildPreparedTrack(std::vector<SnapKey>&& activeKeys) {
	PreparedTrack pt;
	pt.keys = std::move(activeKeys);
	const int m = (int)pt.keys.size();
	pt.clock.resize((size_t)m);
	pt.runStart.resize((size_t)m);
	for (int j = 0; j < m; ++j) {
		const SnapKey& k = pt.keys[(size_t)j];
		const bool oneShot = k.Active() && RageShake_Finished(RageShake_Style(k.style), 1.0e6, 1.0);
		pt.clock[(size_t)j].tick = (double)k.tick;
		pt.clock[(size_t)j].speed = (double)k.speed;
		pt.clock[(size_t)j].rampsToNext = k.Active() && j + 1 < m && pt.keys[(size_t)j + 1].style == k.style && !oneShot;
		pt.runStart[(size_t)j] = (j > 0 && pt.clock[(size_t)j - 1].rampsToNext) ? pt.runStart[(size_t)j - 1] : j;
	}
	return pt;
}

std::mutex g_snapMutex;
PreparedTrack g_snapPath;                             // guarded by g_snapMutex; the path's prepared track
std::map<int, PreparedTrack> g_snapObjects;           // guarded: camera objects' prepared tracks
double g_snapSecondsPerTick = 1.0 / 64.0;             // guarded
bool g_snapEnabled = false;                           // guarded
bool g_snapAnyShake = false;                          // guarded: at least one key is Active()
std::atomic<bool> g_snapActiveAtomic{ false };        // lock-free fast-path for ApplyToView
std::atomic<uint64_t> g_snapSeq{ 1 };                 // bumped on publish so view thread skips mutex when steady
uint64_t g_snapRevision = 0;                          // main thread only: hash of what the view applies

// Main thread, once per frame from CamPathShake_RunFrame.
void PublishSnapshot() {
	Store& s = S();
	const double secondsPerTick = SecondsPerTick();

	// Skip rebuilding/locking completely when nothing changed since last publish.
	if (s.storeRev == s.lastPubStoreRev && s.markersRev == s.lastPubMarkersRev && secondsPerTick == s.lastPubSpt)
		return;
	s.lastPubStoreRev = s.storeRev;
	s.lastPubMarkersRev = s.markersRev;
	s.lastPubSpt = secondsPerTick;

	if (s.byTick.empty() && s.objects.empty()) {
		g_snapRevision = 0;
		if (!g_snapActiveAtomic.load(std::memory_order_relaxed) && !g_snapAnyShake)
			return;
		std::lock_guard<std::mutex> lock(g_snapMutex);
		g_snapPath = PreparedTrack{};
		g_snapObjects.clear();
		g_snapSecondsPerTick = secondsPerTick;
		g_snapEnabled = s.enabled;
		g_snapAnyShake = false;
		g_snapActiveAtomic.store(false, std::memory_order_release);
		g_snapSeq.fetch_add(1, std::memory_order_release);
		return;
	}

	const std::vector<CamMarker>& mk = CameraPathRef().Markers();

	// Only the shake keys: a key runs to the next key of its track, so camera keys without a shake
	// play no part (they used to end a shake, which is why one stopped at the path's second key).
	bool any = false;
	auto snapTrack = [&any](const std::map<int, CamPathShakeSetting>& track, const std::vector<CamMarker>* onMarkers) {
		std::vector<SnapKey> out;
		out.reserve(track.size());
		for (const auto& kv : track) {
			if (!kv.second.IsKey()) continue;
			if (onMarkers) {
				bool there = false;
				for (const CamMarker& m : *onMarkers) if (m.tick == kv.first) { there = true; break; }
				if (!there) continue;
			}
			SnapKey k;
			k.tick = kv.first; k.style = kv.second.style; k.intensity = kv.second.intensity; k.speed = kv.second.speed;
			if (k.Active()) any = true;
			out.push_back(k);
		}
		return BuildPreparedTrack(std::move(out));
	};
	PreparedTrack nextPath = snapTrack(s.byTick, &mk);
	std::map<int, PreparedTrack> nextObjects;
	for (const auto& o : s.objects) {
		PreparedTrack t = snapTrack(o.second, nullptr);
		if (!t.keys.empty()) nextObjects[o.first] = std::move(t);
	}

	// The scrub frame cache keeps frames with the shake they were rendered with, and its pose check
	// compares the unshaken path, so any change to the applied shake must change this revision.
	uint64_t rev = 0;
	if (s.enabled && any) {
		rev = 0xcbf29ce484222325ull;
		auto mix = [&rev](uint64_t v) { rev = (rev ^ v) * 0x100000001b3ull; };
		uint64_t spt = 0;
		std::memcpy(&spt, &secondsPerTick, sizeof(spt));
		mix(spt);
		auto mixTrack = [&mix](const std::vector<SnapKey>& track) {
			for (const SnapKey& k : track) {
				mix((uint64_t)(uint32_t)k.tick);
				mix((uint64_t)(int64_t)k.style);
				mix((uint64_t)(int64_t)k.intensity);
				mix((uint64_t)(int64_t)k.speed);
			}
		};
		mixTrack(nextPath.keys);
		for (const auto& o : nextObjects) { mix((uint64_t)(uint32_t)o.first); mixTrack(o.second.keys); }
	}
	g_snapRevision = rev;

	{
		std::lock_guard<std::mutex> lock(g_snapMutex);
		g_snapPath = std::move(nextPath);
		g_snapObjects.swap(nextObjects);
		g_snapSecondsPerTick = secondsPerTick;
		g_snapEnabled = s.enabled;
		g_snapAnyShake = any;
		g_snapActiveAtomic.store(s.enabled && any, std::memory_order_release);
		g_snapSeq.fetch_add(1, std::memory_order_release);
	}
}

// Any thread. Copies one prepared track (owner 0 = the path) into `out` (reusing its capacity, so the
// steady state does not allocate). Returns false when there is nothing to apply.
bool ReadSnapshot(int owner, PreparedTrack& out, double& outSecondsPerTick) {
	if (!g_snapActiveAtomic.load(std::memory_order_acquire))
		return false;
	std::lock_guard<std::mutex> lock(g_snapMutex);
	if (!g_snapEnabled || !g_snapAnyShake)
		return false;
	const PreparedTrack* track = &g_snapPath;
	if (owner) {
		const auto f = g_snapObjects.find(owner);
		if (f == g_snapObjects.end()) return false;
		track = &f->second;
	}
	if (track->keys.empty()) return false;
	out.keys.assign(track->keys.begin(), track->keys.end());
	out.clock.assign(track->clock.begin(), track->clock.end());
	out.runStart.assign(track->runStart.begin(), track->runStart.end());
	outSecondsPerTick = g_snapSecondsPerTick;
	return true;
}

// Evaluate a style at `clockSec` on its run's own shake clock (ShakeRamp::ClockSeconds, which
// already carries the speed), at an already-ramped intensity.
RageShakePose EvalStyle(int style, double intensity, double clockSec) {
	if (style < 0 || intensity <= 0.0 || clockSec < 0.0) return RageShakePose();
	const RageShakeDef& def = RageShake_Style(style);
	return RageShake_Eval(def, clockSec, AmplitudeFor(intensity), 1.0);
}

} // namespace

bool CamPathShake_Enabled() { return S().enabled; }

uint64_t CamPathShake_Revision() { return g_snapRevision; }

void CamPathShake_SetEnabled(bool on) {
	Store& s = S();
	if (s.enabled == on) return;
	s.enabled = on;
	MarkDirty(s);
}

void CamPathShake_Flush() {
	Store& s = S();
	if (s.dirty && !s.demoPath.empty()) {
		Save();
		s.dirty = false;
		s.saveAt = 0;
	}
}

void CamPathShake_RunFrame() {
	Store& s = S();

	// Follow the demo the ENGINE is playing, matching CameraPath::RunFrame, so the shakes and the
	// keyframes they belong to are always loaded from the same .dem.
	std::wstring cur = PlayingDemoPath();
	if (cur != s.demoPath || !s.loaded) {
		if (s.dirty && !s.demoPath.empty()) { Save(); s.dirty = false; s.saveAt = 0; }
		s.demoPath = cur;
		s.lastTicks.clear();
		++s.markersRev;
		Load();
		s.loaded = true;
	}

	SyncToMarkers();

	// Hand the view thread an immutable copy of what it needs. Must come AFTER the sync so the
	// snapshot matches the keyframes as they are this frame.
	PublishSnapshot();

	// Debounced persistence (300 ms): avoids synchronous project.mvm writes on every slider tick.
	if (s.dirty && GetTickCount64() >= s.saveAt) {
		Save();
		s.dirty = false;
		s.saveAt = 0;
	}
}

namespace {
std::map<int, CamPathShakeSetting>* TrackOf(int owner, bool create) {
	Store& s = S();
	if (!owner) return &s.byTick;
	if (owner < 0) return nullptr;
	auto f = s.objects.find(owner);
	if (f != s.objects.end()) return &f->second;
	return create ? &s.objects[owner] : nullptr;
}
} // namespace

CamPathShakeSetting CamPathShake_GetAt(int owner, int tick) {
	const auto* track = TrackOf(owner, false);
	if (!track) return CamPathShakeSetting();
	auto it = track->find(tick);
	return it == track->end() ? CamPathShakeSetting() : it->second;
}

bool CamPathShake_SetAt(int owner, int tick, const CamPathShakeSetting& in) {
	if (tick < 0) return false;
	// The path's keys sit on its camera keys: anywhere else there is no diamond to turn it off.
	if (!owner) {
		bool onMarker = false;
		for (const CamMarker& m : CameraPathRef().Markers()) if (m.tick == tick) { onMarker = true; break; }
		if (!onMarker) return false;
	}
	CamPathShakeSetting cfg = in;
	if (!(cfg.style >= 0 && cfg.style < RageShake_StyleCount()) && cfg.style != kCamPathShakeStop) cfg.style = -1;
	cfg.intensity = ClampInt(cfg.intensity, 1, 10);
	cfg.speed = ClampInt(cfg.speed, 10, 100);
	auto* track = TrackOf(owner, cfg.style != -1);
	if (!track) return true; // removing a key from a track that does not exist
	const auto had = track->find(tick);
	if (had == track->end() ? cfg.style == -1 : had->second == cfg) return true; // nothing changes
	if (!owner) CameraPathRef().PushShakeUndo();
	if (cfg.style == -1) track->erase(tick);
	else (*track)[tick] = cfg;
	if (owner && track->empty()) S().objects.erase(owner);
	MarkDirty(S());
	return true;
}

void CamPathShake_ClearTrack(int owner) {
	Store& s = S();
	if (!owner) { if (s.byTick.empty()) return; CameraPathRef().PushShakeUndo(); s.byTick.clear(); }
	else if (!s.objects.erase(owner)) return;
	MarkDirty(s);
}

const CamPathShakeTrack& CamPathShake_PathTrack() { return S().byTick; }

void CamPathShake_RestorePathTrack(const CamPathShakeTrack& track) {
	Store& s = S();
	// The restored keys are the ones SyncToMarkers compares with next, or it would take the change for a
	// retime and move the shakes once more.
	s.lastTicks.clear();
	for (const CamMarker& m : CameraPathRef().Markers()) s.lastTicks.push_back(m.tick);
	++s.markersRev;
	if (s.byTick == track) return;
	s.byTick = track;
	MarkDirty(s);
}

int CamPathShake_TrackKeys(int owner) {
	const auto* track = TrackOf(owner, false);
	return track ? (int)track->size() : 0;
}

CamPathShakeSetting CamPathShake_Get(int markerIndex) {
	const int tick = TickForIndex(markerIndex);
	return tick == INT32_MIN ? CamPathShakeSetting() : CamPathShake_GetAt(0, tick);
}

void CamPathShake_Set(int markerIndex, const CamPathShakeSetting& in) {
	const int tick = TickForIndex(markerIndex);
	if (tick != INT32_MIN) CamPathShake_SetAt(0, tick, in);
}

void CamPathShake_Clear(int markerIndex) {
	const int tick = TickForIndex(markerIndex);
	if (tick != INT32_MIN) CamPathShake_SetAt(0, tick, CamPathShakeSetting());
}

void CamPathShake_ClearAll() { CamPathShake_ClearTrack(0); }

int CamPathShake_Count() { return (int)S().byTick.size(); }

int CamPathShake_ApplyToAll(int fromMarkerIndex) {
	const CamPathShakeSetting src = CamPathShake_Get(fromMarkerIndex);
	if (!src.Active())
		return 0;
	Store& s = S();
	const std::vector<CamMarker>& mk = CameraPathRef().Markers();
	int written = 0;
	for (const CamMarker& m : mk) {
		auto it = s.byTick.find(m.tick);
		if (it != s.byTick.end() && it->second == src) continue; // already identical
		if (!written) CameraPathRef().PushShakeUndo();
		s.byTick[m.tick] = src;
		++written;
	}
	// Every keyframe now carries the same style, so the whole path is ONE continuous run: the
	// run-start walk in Apply() will not restart the oscillator at each key, and looping styles
	// hold across the entire shot instead of re-attacking on every diamond.
	if (written > 0) MarkDirty(s);
	return written;
}

// The evaluator. Works ONLY on a precomputed PreparedTrack snapshot, so it performs zero heap
// allocations and O(log M) binary search on any thread.
bool CamPathShake_EvalSnapshot(const PreparedTrack& pt, double secondsPerTick,
	double lookupTick,
	double& x, double& y, double& z,
	double& pitch, double& yaw, double& roll, double& fov) {
	const int m = (int)pt.keys.size();
	if (m == 0) return false;
	if (lookupTick < pt.clock[0].tick)
		return false; // before the first shake key: nothing has been triggered yet

	const double spt = secondsPerTick;
	const auto& keys = pt.keys;
	const auto& clock = pt.clock;
	const auto& runStart = pt.runStart;
	auto endOf = [&](int idx) { return idx + 1 < m ? clock[(size_t)idx + 1].tick : 1.0e300; };

	// The last shake key at or before the lookup: O(log M) upper_bound.
	auto it = std::upper_bound(clock.begin(), clock.end(), lookupTick,
		[](double t, const ShakeRamp::ClockKey& ck) { return t < ck.tick; });
	const int j = (int)(it - clock.begin()) - 1;
	if (j < 0) return false;

	RageShakePose sum;
	const SnapKey& cur = keys[(size_t)j];
	const bool ramps = clock[(size_t)j].rampsToNext;
	const double curEnd = ramps ? 1.0e300 : endOf(j);
	if (cur.Active() && lookupTick < curEnd) {
		double intensity = (double)cur.intensity;
		if (ramps) {
			const double span = clock[(size_t)j + 1].tick - clock[(size_t)j].tick;
			const double u = (span > 0.0) ? (lookupTick - clock[(size_t)j].tick) / span : 0.0;
			intensity = ShakeRamp::Value(intensity, (double)keys[(size_t)j + 1].intensity, u);
		}
		const double clockSec = ShakeRamp::ClockSeconds(clock.data(), m, runStart[(size_t)j], lookupTick, spt);
		sum.AddScaled(EvalStyle(cur.style, intensity, clockSec), 1.0);
		if (MvmDebugLog_Active()) {
			static std::atomic<unsigned> s_n{ 0 };
			if ((s_n.fetch_add(1, std::memory_order_relaxed) % 30) == 0)
				MvmDebugLog_Linef("pathshake.ramp",
					"tick=%.1f key=%d runFrom=%d style=%d ramps=%d intensity=%.3f speedNow=%.2f clock=%.4fs",
					lookupTick, j, runStart[(size_t)j], cur.style, ramps ? 1 : 0, intensity,
					ramps ? ShakeRamp::Value(clock[(size_t)j].speed, clock[(size_t)j + 1].speed,
						(lookupTick - clock[(size_t)j].tick) / (clock[(size_t)j + 1].tick - clock[(size_t)j].tick)) : clock[(size_t)j].speed,
					clockSec);
		}
	}

	// A run that ended keeps decaying through the handover window, so the end of a shake, or a
	// change of style, is a transition rather than a cut: this key's own run once it is over, or
	// the previous key's run when this key starts a different one.
	for (int p = j; p >= 0 && p >= j - 1; --p) {
		if (clock[(size_t)p].rampsToNext) continue;   // its run carries on: not ended
		const SnapKey& pk = keys[(size_t)p];
		if (!pk.Active()) continue;                    // a stop has nothing to fade
		const double since = (lookupTick - endOf(p)) * spt;
		if (since < 0.0 || since >= kHandoverSec) continue;
		sum.AddScaled(EvalStyle(pk.style, (double)pk.intensity,
			ShakeRamp::ClockSeconds(clock.data(), m, runStart[(size_t)p], lookupTick, spt)), 1.0 - since / kHandoverSec);
	}

	if (!sum.Any())
		return false;

	// Camera-basis offsets -> world, using the pose's OWN yaw/pitch (the authored orientation),
	// so "up" means up relative to the shot, not relative to the world.
	if (sum.right != 0.0 || sum.fwd != 0.0 || sum.up != 0.0) {
		const double kDeg2Rad = 0.017453292519943295;
		const double cy = std::cos(yaw * kDeg2Rad), sy = std::sin(yaw * kDeg2Rad);
		const double cp = std::cos(pitch * kDeg2Rad), sp = std::sin(pitch * kDeg2Rad);
		// Source AngleVectors with roll = 0:
		//   forward = ( cp*cy,  cp*sy, -sp)
		//   right   = (    sy,    -cy,   0)
		//   up      = ( sp*cy,  sp*sy,  cp)
		const double fx = cp * cy, fy = cp * sy, fz = -sp;
		const double rx = sy, ry = -cy, rz = 0.0;
		const double ux = sp * cy, uy = sp * sy, uz = cp;
		x += sum.fwd * fx + sum.right * rx + sum.up * ux;
		y += sum.fwd * fy + sum.right * ry + sum.up * uy;
		z += sum.fwd * fz + sum.right * rz + sum.up * uz;
	}
	x += sum.worldX; y += sum.worldY; z += sum.worldZ;
	pitch += sum.pitch;
	yaw += sum.yaw;
	roll += sum.roll;
	fov += sum.fov;
	return true;
}

bool CamPathShake_Apply(double lookupTick,
	double& x, double& y, double& z,
	double& pitch, double& yaw, double& roll, double& fov) {
	PreparedTrack track;
	double spt = 1.0 / 64.0;
	if (!ReadSnapshot(0, track, spt))
		return false;
	return CamPathShake_EvalSnapshot(track, spt, lookupTick, x, y, z, pitch, yaw, roll, fov);
}

bool CamPathShake_ApplyToView(
	float& x, float& y, float& z,
	float& pitch, float& yaw, float& roll, float& fov, int sceneCamera) {
	if (!g_snapActiveAtomic.load(std::memory_order_acquire))
		return false;
	double lookupTick = 0.0;
	// A looked-through camera object outranks the path (scene-object-rigs.md): its own track shakes
	// it at the scene keys' tick -- the tick its pose keys use, so scrubbing and rendering agree --
	// and the path's shake never reaches it.
	const int owner = sceneCamera > 0 ? sceneCamera : 0;
	if (owner) lookupTick = SceneKeys_AppliedTick();
	// During a Camera Path render the job drives the path itself and the editor is not playing,
	// so CurrentPathTick() is false there: take the tick the render is evaluating instead.
	else if (!CameraPathRef().CurrentPathTick(lookupTick) && !Render_PathCameraTick(lookupTick))
		return false;

	// Reused per-thread cache refreshed only when g_snapSeq or owner changes -> zero mutex lock
	// and zero heap allocations in steady-state playback/scrubbing.
	static thread_local PreparedTrack s_track;
	static thread_local uint64_t s_cachedSeq = 0;
	static thread_local int s_cachedOwner = -1;
	static thread_local double s_cachedSpt = 1.0 / 64.0;
	static thread_local bool s_cachedOk = false;
	const uint64_t seq = g_snapSeq.load(std::memory_order_acquire);
	if (seq != s_cachedSeq || owner != s_cachedOwner) {
		s_cachedOk = ReadSnapshot(owner, s_track, s_cachedSpt);
		s_cachedSeq = seq;
		s_cachedOwner = owner;
	}
	if (!s_cachedOk)
		return false;

	double dx = x, dy = y, dz = z;
	double dPitch = pitch, dYaw = yaw, dRoll = roll, dFov = fov;
	if (!CamPathShake_EvalSnapshot(s_track, s_cachedSpt, lookupTick, dx, dy, dz, dPitch, dYaw, dRoll, dFov))
		return false;

	if (MvmDebugLog_Active()) {
		static std::atomic<unsigned> s_n{ 0 };
		if ((s_n.fetch_add(1, std::memory_order_relaxed) % 30) == 0)
			MvmDebugLog_Linef("pathshake.view",
				"owner=%d tick=%.1f keys=%d dPos=(%.2f %.2f %.2f) dAng=(%.3f %.3f %.3f) dFov=%.3f",
				owner, lookupTick, (int)s_track.keys.size(),
				dx - (double)x, dy - (double)y, dz - (double)z,
				dPitch - (double)pitch, dYaw - (double)yaw, dRoll - (double)roll,
				dFov - (double)fov);
	}

	x = (float)dx; y = (float)dy; z = (float)dz;
	pitch = (float)dPitch; yaw = (float)dYaw; roll = (float)dRoll; fov = (float)dFov;
	return true;
}

void CamPathShake_AppendDockJson(std::ostringstream& o) {
	Store& s = S();
	const std::vector<CamMarker>& mk = CameraPathRef().Markers();
	auto key = [&o](int tick, const CamPathShakeSetting& k) {
		o << "\"t\":" << tick << ",\"s\":" << k.style << ",\"l\":\"" << (k.Stop() ? "Stop" : RageShake_StyleLabel(k.style))
			<< "\",\"n\":" << k.intensity << ",\"p\":" << k.speed
			<< ",\"o\":" << (k.Active() && RageShake_Finished(RageShake_Style(k.style), 1.0e6, 1.0) ? 1 : 0) << "}";
	};
	// The camera path's keys (marker ticks, in order: a marker's index is what `pathshake` takes)
	// and the shake keys on them, for the CAMERA PATH layer's "Camera shake" row.
	o << ",\"pathKeys\":[";
	for (size_t i = 0; i < mk.size(); ++i) { if (i) o << ","; o << mk[i].tick; }
	o << "],\"shakes\":[";
	bool first = true;
	for (int i = 0; i < (int)mk.size(); ++i) {
		const auto it = s.byTick.find(mk[(size_t)i].tick);
		if (it == s.byTick.end() || !it->second.IsKey()) continue;
		o << (first ? "" : ",") << "{\"i\":" << i << ",";
		first = false;
		key(it->first, it->second);
	}
	// Each camera object's track, for its OBJECTS layer's "Camera shake" row.
	o << "],\"objShakes\":{";
	bool firstObj = true;
	for (const auto& t : s.objects) {
		o << (firstObj ? "" : ",") << "\"" << t.first << "\":[";
		firstObj = false;
		bool firstKey = true;
		for (const auto& kv : t.second) {
			if (!kv.second.IsKey()) continue;
			o << (firstKey ? "{" : ",{");
			firstKey = false;
			key(kv.first, kv.second);
		}
		o << "]";
	}
	o << "}";
	// The shake menu's list: [style index, label] in menu order, the first shakeEssentials being
	// the Rockstar Editor set. Static, but small enough to ride along every frame.
	o << ",\"shakeEssentials\":" << RageShake_RockstarEditorCount() << ",\"shakeStyles\":[";
	for (int m = 0; m < RageShake_MenuCount(); ++m) {
		const int si = RageShake_MenuStyle(m);
		o << (m ? "," : "") << "[" << si << ",\"" << RageShake_StyleLabel(si) << "\"]";
	}
	o << "]";
}

std::string CamPathShake_StateJsonArray() {
	Store& s = S();
	const std::vector<CamMarker>& mk = CameraPathRef().Markers();
	std::ostringstream o;
	o << "[";
	bool first = true;
	for (int i = 0; i < (int)mk.size(); ++i) {
		auto it = s.byTick.find(mk[(size_t)i].tick);
		if (it == s.byTick.end() || !it->second.Active()) continue;
		if (!first) o << ",";
		first = false;
		o << "{\"i\":" << i
			<< ",\"s\":" << it->second.style
			<< ",\"n\":" << it->second.intensity
			<< ",\"p\":" << it->second.speed << "}";
	}
	o << "]";
	return o.str();
}

} // namespace Filmmaker
