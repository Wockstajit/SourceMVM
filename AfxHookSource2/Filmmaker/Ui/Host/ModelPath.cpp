// Fills Ui::CameraPathModel: the reads the Panorama Camera Editor's state JSON made for its Path part
// (CameraEditorHud::BuildStateJson): the keys, the whole-path curve, speed and timing, playback, the
// cameras and cuts (CameraTracks) and the last dolly zoom (MarkerCommand.cpp ReportDollyZoom).

#include "UiModelFill.h"
#include "NativeUiHost.h"

#include "../../Movie/CamMarkers.h"
#include "../../Movie/CameraPath.h"
#include "../../Movie/CameraTracks.h"
#include "../../Platform/JsonParser.h"

#include <mutex>
#include <string>

namespace Filmmaker {

namespace {

std::mutex g_dollyMutex;
Ui::CameraPathModel::Dolly g_dolly;

// CameraTracks keeps its slot names to itself; its state JSON is the read the old panel made. Parsed
// only when it changes.
std::string g_tracksJson;

} // namespace

void NativeUi_NoteDollyResult(int count, int firstTick, int lastTick, bool fallback, const char* reason) {
	std::lock_guard<std::mutex> lk(g_dollyMutex);
	++g_dolly.seq;
	g_dolly.count = count;
	g_dolly.firstTick = firstTick;
	g_dolly.lastTick = lastTick;
	g_dolly.fallback = fallback;
	g_dolly.reason = reason ? reason : "";
}

namespace Ui {

void FillPathModel(CameraPathModel& out) {
	CameraPath& cp = CameraPathRef();
	const std::vector<CamMarker>& mk = cp.Markers();
	out.keys.resize(mk.size());
	for (size_t i = 0; i < mk.size(); ++i) {
		CameraPathModel::Key& k = out.keys[i];
		k.tick = mk[i].tick;
		k.fov = (float)mk[i].fov;
		k.roll = (float)mk[i].roll;
		k.ease = (CameraPathModel::Ease)(int)mk[i].ease;
		k.speedMul = mk[i].speedMul;
	}
	const int sel = cp.Selected();
	out.selected = (sel >= 0 && sel < (int)mk.size()) ? sel : -1;

	out.smooth = cp.GetInterp() == CameraPath::Interp::Bezier;
	switch (cp.GetSpeedMode()) {
	case CameraPath::SpeedMode::Constant: out.speed = CameraPathModel::Speed::Constant; break;
	case CameraPath::SpeedMode::PerSegment: out.speed = CameraPathModel::Speed::PerSegment; break;
	default: out.speed = CameraPathModel::Speed::Manual; break;
	}
	out.constSpeed = cp.ConstSpeed();
	out.freeze = cp.GetTiming() == CameraPath::Timing::Freeze;
	out.playing = cp.IsPlaying() || cp.PlaybackPending();
	out.live = out.playing || cp.GetMode() == CameraPath::Mode::PreviewPlaying;
	out.pauseAfterCapture = CameraPath_PauseAfterCapture();
	out.interpDegraded = cp.InterpDegraded();
	out.canPlay = cp.CanPlayPath();
	out.repositioning = cp.GetMode() == CameraPath::Mode::Reposition;
	out.hasUndoInfo = true;
	out.canUndo = cp.CurveUndoStamp() != 0;
	out.canRedo = cp.CurveRedoStamp() != 0;

	// Cameras and cuts.
	const std::string json = CameraTracks_StateJson();
	if (json != g_tracksJson || out.tracks.empty()) {
		g_tracksJson = json;
		JsonValue root;
		if (JsonParse(json, root)) {
			out.activeTrack = root.Find("active") ? root.Find("active")->AsInt(0) : 0;
			out.followCuts = root.Find("follow") ? root.Find("follow")->AsBool(false) : false;
			out.program = root.Find("program") ? root.Find("program")->AsBool(false) : false;
			out.programFirst = root.Find("first") ? root.Find("first")->AsInt(0) : 0;
			out.programLast = root.Find("last") ? root.Find("last")->AsInt(0) : 0;
			out.tracks.clear();
			if (const JsonValue* list = root.Find("list"))
				for (const JsonValue& t : list->arr) {
					CameraPathModel::Track track;
					if (const JsonValue* name = t.Find("name")) track.name = name->AsString("");
					if (const JsonValue* keys = t.Find("keys")) track.keys = keys->AsInt(0);
					if (const JsonValue* first = t.Find("first")) track.firstTick = first->AsInt(0);
					if (const JsonValue* last = t.Find("last")) track.lastTick = last->AsInt(0);
					out.tracks.push_back(std::move(track));
				}
			out.cuts.clear();
			if (const JsonValue* cuts = root.Find("cuts"))
				for (const JsonValue& c : cuts->arr) {
					CameraPathModel::Cut cut;
					if (const JsonValue* t = c.Find("tick")) cut.tick = t->AsInt(0);
					if (const JsonValue* t = c.Find("track")) cut.track = t->AsInt(0);
					out.cuts.push_back(cut);
				}
		}
	}

	{
		std::lock_guard<std::mutex> lk(g_dollyMutex);
		if (out.dolly.seq != g_dolly.seq) out.dolly = g_dolly;
	}
}

} // namespace Ui
} // namespace Filmmaker
