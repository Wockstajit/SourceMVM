// Fills Ui::TimelineModel: the reads the old Panorama TIMELINE dock's state made (GraphEditorExperimentHud
// and CameraTimelineHud; the graph model now lives in Movie/GraphExpHost.h): the live camera, the shared timeline cursor, AUTO, the scrub cache, the
// dock's view and snap settings, the resolved render range, the playback loop, the path's camera
// shake keys and style table, the cues, and the graph's curves (the graph model while it runs, otherwise the
// camera keys and their handles).
//
// Direct reads only, no state JSON: the per-frame cost is proportional to the number of camera keys.
// The vectors keep their capacity between frames.

#include "UiModelFill.h"

#include "../../Config/FilmmakerSettingsStore.h"
#include "../../Movie/CamMarkers.h"
#include "../../Movie/CamPathShake.h"
#include "../../Movie/CamPathShakeRampMath.h"
#include "../../Movie/CameraBridge.h"
#include "../../Movie/CameraPath.h"
#include "../../Movie/DemoScrub.h"
#include "../../Movie/GraphExpHost.h"
#include "../../Movie/GraphExpModel.h"
#include "../../Movie/PlaybackLoop.h"
#include "../../Movie/RageShake.h"
#include "../../Movie/SceneKeyframeCatalog.h"
#include "../../Movie/SceneKeys.h"
#include "../../Movie/ScrubFrameCache.h"
#include "../../Movie/TimelineCues.h"
#include "../../Movie/TimelinePlayhead.h"
#include "../../Render/RenderCommand.h"
#include "../../Render/RenderRange.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {

namespace {

void CopyHandle(const GraphCurve::Handle& h, TimelineModel::Handle& out) {
	out.active = h.active;
	out.autoTan = h.autoTan;
	out.tx = h.tx;
	out.dv = h.dv;
}

void CopyPoint(const GraphExpModel::ControlPoint& h, TimelineModel::Handle& out) {
	out.active = h.active;
	out.autoTan = h.autoTan;
	out.tx = h.tx;
	out.dv = h.dv;
}

double MarkerChannel(const CamMarker& m, int ch) {
	switch (ch) {
	case 0: return m.x;
	case 1: return m.y;
	case 2: return m.z;
	case 3: return m.pitch;
	case 4: return m.yaw;
	case 5: return m.roll;
	default: return m.fov;
	}
}

// The style table never changes while the game runs: filled once (again only if its size changes).
void FillShakeTable(TimelineModel& out) {
	const int styles = RageShake_StyleCount();
	if ((int)out.shakeLabels.size() != styles) {
		out.shakeLabels.resize((size_t)styles);
		for (int i = 0; i < styles; ++i) {
			const char* l = RageShake_StyleLabel(i);
			out.shakeLabels[(size_t)i] = l ? l : "";
		}
	}
	const int menu = RageShake_MenuCount();
	if ((int)out.shakeMenu.size() != menu) {
		out.shakeMenu.resize((size_t)menu);
		for (int i = 0; i < menu; ++i) out.shakeMenu[(size_t)i] = RageShake_MenuStyle(i);
	}
	out.shakeEssentials = RageShake_RockstarEditorCount();
}

void Push(TimelineModel::Curve& c, double tick, double value) {
	c.sampleTick.push_back(tick);
	c.sampleValue.push_back(value);
}

// The path shake's Intensity (param 0) or Speed (1) as playback runs it (Movie/CamPathShakeRampMath.h):
// eased from key to key inside a run of one style, flat up to a key of another style, nothing after a
// Stop, and nothing past the path's last camera key (the path's shake plays only while the path drives).
void ShakeCurve(const std::vector<TimelineModel::Shake>& shakes, int lastPathTick, int param, TimelineModel::Curve& c) {
	c.id = param == 0 ? "shake.intensity" : "shake.speed";
	c.label = param == 0 ? "Shake intensity" : "Shake speed";
	c.group = "Camera shake";
	c.part.clear();
	c.lo = param == 0 ? 1.0 : 10.0;
	c.hi = param == 0 ? 10.0 : 100.0;
	const double nan = std::numeric_limits<double>::quiet_NaN();
	auto val = [&](const TimelineModel::Shake& s) { return (double)(param == 0 ? s.intensity : s.speed); };
	for (size_t i = 0; i < shakes.size(); ++i) {
		const TimelineModel::Shake& a = shakes[i];
		if (a.style == TimelineModel::kShakeStop) continue;
		c.keyTick.push_back(a.tick);
		c.keyValue.push_back(val(a));
		const TimelineModel::Shake* b = i + 1 < shakes.size() ? &shakes[i + 1] : nullptr;
		const double end = b ? (double)b->tick : (double)std::max(lastPathTick, a.tick);
		if (b && b->style == a.style) {
			for (int q = 0; q < 16; ++q)
				Push(c, a.tick + (end - a.tick) * q / 16.0, ShakeRamp::Value(val(a), val(*b), q / 16.0));
		} else {
			Push(c, a.tick, val(a));
			Push(c, end, val(a));
			if (!b || b->style == TimelineModel::kShakeStop) Push(c, end, nan);
		}
	}
}

// One component of a keyed scene property, sampled the way playback evaluates it (SceneKeys::Sample):
// a held or stepped segment as a step, every other one at 24 points. Before the first key and after
// the last the property is not driven (a gap), unless it holds its ends (scene object poses).
void SceneCurve(const SceneKeys::ChannelSpec& s, const std::vector<SceneKeys::Key>& keys, int comp, TimelineModel::Curve& c) {
	static const char* const kParts[] = { "Red", "Green", "Blue", "Alpha" };
	c.id = s.components > 1 ? s.id + "." + std::to_string(comp) : s.id;
	c.label = s.label;
	c.group = s.group;
	c.part = s.type == SceneKeys::ChannelType::Colour && comp < 4 ? kParts[comp] : (s.components > 1 ? std::to_string(comp + 1) : std::string());
	c.lo = s.min;
	c.hi = s.max;
	auto at = [&](const SceneKeys::Value& v) { return (size_t)comp < v.numbers.size() ? v.numbers[(size_t)comp] : 0.0; };
	for (const SceneKeys::Key& k : keys) {
		c.keyTick.push_back(k.tick);
		c.keyValue.push_back(at(k.value));
	}
	for (size_t i = 0; i + 1 < keys.size(); ++i) {
		const SceneKeys::Key& a = keys[i];
		const SceneKeys::Key& b = keys[i + 1];
		if (s.Stepped() || a.hold || b.tick <= a.tick) {
			Push(c, a.tick, at(a.value));
			Push(c, b.tick, at(a.value));
			continue;
		}
		for (int q = 0; q < 24; ++q) {
			const double t = a.tick + (b.tick - a.tick) * q / 24.0;
			Push(c, t, at(SceneKeys::Sample(s, keys, t, s.initial)));
		}
	}
	if (!keys.empty()) Push(c, keys.back().tick, at(keys.back().value));
}

// The graph's other curves, rebuilt only when the scene keys, the path shake or the path's end change.
void FillCurves(TimelineModel& out, int lastPathTick) {
	static int sceneRev = -1, lastTick = -1;
	static uint64_t shakeHash = 0;
	const int sr = SceneKeys_Revision();
	// The shake keys themselves: CamPathShake_Revision() stays 0 while the shake is off.
	uint64_t kh = 0xcbf29ce484222325ull;
	auto mix = [&kh](int v) { kh = (kh ^ (uint64_t)(uint32_t)v) * 0x100000001b3ull; };
	for (const TimelineModel::Shake& sh : out.shakes) { mix(sh.tick); mix(sh.style); mix(sh.intensity); mix(sh.speed); }
	if (sr == sceneRev && kh == shakeHash && lastTick == lastPathTick && !out.curves.empty()) return;
	sceneRev = sr;
	shakeHash = kh;
	lastTick = lastPathTick;

	size_t n = 0;
	auto next = [&]() -> TimelineModel::Curve& {
		if (n == out.curves.size()) out.curves.emplace_back();
		TimelineModel::Curve& c = out.curves[n++];
		c.keyTick.clear();
		c.keyValue.clear();
		c.sampleTick.clear();
		c.sampleValue.clear();
		return c;
	};
	// The shake's two curves are always listed (empty until a key carries a shake).
	ShakeCurve(out.shakes, lastPathTick, 0, next());
	ShakeCurve(out.shakes, lastPathTick, 1, next());
	const SceneKeys::TrackData& data = SceneKeys_Data();
	const std::vector<SceneKeys::ChannelSpec>& catalog = SceneKeys::Catalog();
	for (const auto& f : data.fields) {
		if (f.second.empty()) continue;
		const SceneKeys::ChannelSpec* s = SceneKeys::FindSpec(catalog, f.first);
		if (!s || s->type == SceneKeys::ChannelType::SkyId) continue; // a sky is a name, not a value
		for (int comp = 0; comp < std::max(1, s->components); ++comp) SceneCurve(*s, f.second, comp, next());
	}
	out.curves.resize(n);
}

} // namespace

void FillTimelineModel(TimelineModel& out) {
	CameraPath& cp = CameraPathRef();
	const std::vector<CamMarker>& mk = cp.Markers();

	// The camera you are looking at.
	{
		double o[3] = {}, a[3] = {}, fov = 90.0;
		CameraBridge_GetCurrentCamera(o, a, fov);
		out.live[0] = o[0];
		out.live[1] = o[1];
		out.live[2] = o[2];
		out.live[3] = a[0];
		out.live[4] = a[1];
		out.live[5] = a[2];
		out.live[6] = fov;
	}

	out.scrubbing = TimelinePlayhead_Scrubbing();
	out.playhead = TimelinePlayhead_Tick();
	out.autoPath = CameraPath_AutoPath();
	out.scrubCache = ScrubFrameCache_Enabled();
	out.seekInFlight = DemoScrub_SeekInFlight();
	{
		double target = out.playhead;
		out.seekTarget = DemoScrub_Target(target) ? target : out.playhead;
	}
	out.scrubCacheHit = out.scrubCache && DemoScrub_Active() && !out.seekInFlight;

	// The dock's settings (settings ui editor.timeline.view / editor.graph.snap), synced only when
	// FilmmakerSettings_UiRevision() advances (zero per-frame map lookups or string copies).
	{
		static uint64_t s_uiRev = ~0ull;
		static const TimelineModel* s_uiOut = nullptr;
		const uint64_t rev = FilmmakerSettings_UiRevision();
		if (rev != s_uiRev || s_uiOut != &out) {
			s_uiRev = rev;
			s_uiOut = &out;
			const auto& ui = FilmmakerSettings_UiMap();
			const auto itView = ui.find("editor.timeline.view");
			out.view = (itView != ui.end() && itView->second == "graph") ? TimelineModel::View::Graph : TimelineModel::View::Keys;
			const auto itSnap = ui.find("editor.graph.snap");
			const char* snapVal = (itSnap != ui.end()) ? itSnap->second.c_str() : "off";
			if (out.snap != snapVal) out.snap = snapVal;
		}
	}

	// The render range, resolved to ticks (Round from the playhead and the demo scan's rounds).
	{
		RenderRange rr;
		out.renderRange = Render_ResolveRangeForDisplay(rr) && rr.Valid();
		out.renderIn = rr.startTick;
		out.renderOut = rr.endTickExclusive;
	}

	// The playback loop.
	{
		int in = -1, outTick = -1;
		out.loopOn = PlaybackLoop_Enabled();
		out.loopReady = PlaybackLoop_Range(in, outTick);
		out.loopIn = out.loopReady ? in : -1;
		out.loopOut = out.loopReady ? outTick : -1;
	}

	// Cues: the playing demo's named marks (Movie/TimelineCues.h); only rebuild on change (0-alloc steady state).
	{
		const std::vector<TimelineCue>& cues = TimelineCues_Get();
		bool cuesChanged = out.cues.size() != cues.size();
		for (size_t i = 0; !cuesChanged && i < cues.size(); ++i)
			if (out.cues[i].tick != cues[i].tick || out.cues[i].name != cues[i].name) cuesChanged = true;
		if (cuesChanged) {
			out.cues.resize(cues.size());
			for (size_t i = 0; i < cues.size(); ++i) {
				out.cues[i].tick = cues[i].tick;
				out.cues[i].name = cues[i].name;
			}
		}
	}

	// The path's camera shake: the keys that carry one, in key order.
	FillShakeTable(out);
	{
		static uint64_t s_shakeRev = ~0ull;
		static size_t s_mkCount = ~(size_t)0;
		static int s_mkLastTick = -1;
		static const TimelineModel* s_shakeOut = nullptr;
		const uint64_t sr = CamPathShake_Revision();
		const int lastTick = mk.empty() ? 0 : mk.back().tick;
		// 0: the shake is off or no key moves the view, so an edit does not change the revision.
		if (sr == 0 || sr != s_shakeRev || mk.size() != s_mkCount || lastTick != s_mkLastTick || s_shakeOut != &out) {
			s_shakeRev = sr;
			s_mkCount = mk.size();
			s_mkLastTick = lastTick;
			s_shakeOut = &out;
			out.shakes.clear();
			for (const CamMarker& m : mk) {
				const CamPathShakeSetting s = CamPathShake_GetAt(0, m.tick);
				if (!s.IsKey()) continue;
				TimelineModel::Shake sh;
				sh.tick = m.tick;
				sh.style = s.Stop() ? TimelineModel::kShakeStop : s.style;
				sh.intensity = s.intensity;
				sh.speed = s.speed;
				out.shakes.push_back(sh);
			}
		}
	}
	if (out.view == TimelineModel::View::Graph)
		FillCurves(out, mk.empty() ? 0 : mk.back().tick);

	// The graph: the graph model while it runs (its ids and selection), else the camera keys.
	const GraphExpHost& hud = GraphExpHostRef();
	// Running = entered and adopted the path (the dock, `grapheditor model on`, or the Graph view,
	// which the host turns on: NativeUiHost.cpp SetUiModel).
	out.graphLive = hud.ModelRunning();
	if (out.graphLive) {
		const GraphExpModel& gm = hud.Model();
		for (int ch = 0; ch < TimelineModel::kChannels; ++ch) {
			const GraphExpModel::Channel& src = gm.GetChannel(ch);
			TimelineModel::Channel& dst = out.channels[ch];
			dst.visible = src.visible;
			dst.keys.resize(src.keys.size());
			for (size_t i = 0; i < src.keys.size(); ++i) {
				const GraphExpModel::Keyframe& k = src.keys[i];
				TimelineModel::GraphKey& g = dst.keys[i];
				g.id = k.id;
				g.tick = k.tick;
				g.value = k.value;
				g.sel = gm.IsSelected(ch, k.id);
				CopyPoint(k.cpLeft, g.in);
				CopyPoint(k.cpRight, g.out);
			}
		}
		out.graphSelCount = gm.SelectionCount();
		out.graphCanUndo = gm.CanUndo();
		out.graphCanRedo = gm.CanRedo();
	} else {
		for (int ch = 0; ch < TimelineModel::kChannels; ++ch) {
			TimelineModel::Channel& dst = out.channels[ch];
			dst.visible = true;
			dst.keys.resize(mk.size());
			for (size_t i = 0; i < mk.size(); ++i) {
				TimelineModel::GraphKey& g = dst.keys[i];
				g.id = (int)i;
				g.tick = (double)mk[i].tick;
				g.value = MarkerChannel(mk[i], ch);
				g.sel = false; // the timeline keeps the camera keys' selection itself
				CopyHandle(mk[i].in[ch], g.in);
				CopyHandle(mk[i].out[ch], g.out);
			}
		}
		out.graphSelCount = 0;
		out.graphCanUndo = false;
		out.graphCanRedo = false;
	}
}

} // namespace Ui
} // namespace Filmmaker
