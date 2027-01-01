// Fills Ui::SceneKeysModel from the scene keys track: which properties are armed, their keys and the
// selection (SceneKeys_Data), the catalog's groups in the order CameraEditorSceneKeysJs.h listed them,
// the placed cameras and lights with their properties, the value of every row at the playhead, and the
// history and save state. Main thread.

#include "UiModelFill.h"

#include "../../Movie/CameraPath.h"
#include "../../Movie/EditOrderMath.h"
#include "../../Movie/GraphExpHost.h"
#include "../../Movie/GraphExpModel.h"
#include "../../Movie/SceneKeyframeCatalog.h"
#include "../../Movie/SceneKeys.h"
#include "../../Movie/SceneRig.h"
#include "../../Movie/TimelinePlayhead.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {

namespace {

// What CONFIG itself shows is listed by default; the rest (values CONFIG keeps off its panels) sits
// under "More settings". The same list the Panorama inspector kept (skCommon).
bool IsCommon(const std::string& id) {
	static const std::string common =
		" exposure lightColor lightAmount lightDirection.yaw lightDirection.pitch sunGlowSize sunVisible"
		" sky skyDirection.yaw skyDirection.pitch skyMirror skyColor cloudColor cloudDensity cloudSize cloudDrift cloudBrightness"
		" worldColors.world worldStrength smokeColors.T smokeColors.CT"
		" env.exposure env.saturation env.contrast env.tint env.bloom env.vignette env.grain env.chromatic"
		" env.sky env.timeOfDay env.sunPath env.sunHeight env.sunAzimuth env.sunElevation env.sunPower env.haze env.stars env.sunColor"
		" env.moon env.moonPhase env.moonSize env.moonColor"
		" env.clouds env.hideMapClouds env.coverage env.density env.cloudBase env.windSpeed env.cloudRain"
		" env.mapLightPower env.ambient env.playerFill env.bounce env.sunAngle env.lampAngle env.shadowSoftness env.exposureBias"
		" env.fogDensity env.fogStart env.fogHeight env.fogNoise env.fogColor env.lightShafts"
		" env.groundFog env.groundFogCoverage env.groundFogHeight env.groundFogSoftness env.groundFogWisps env.groundFogWispSize"
		" env.groundFogStreak env.groundFogDetail env.groundFogBillowSize env.groundFogColor env.groundFogSun env.groundFogShade"
		" env.groundFogShadows env.groundFogShadeColor env.groundFogFlow env.groundFogPushSize env.groundFogRecovery"
		" env.groundFogSwirl env.groundFogWind env.groundFogWindAngle env.groundFogChurn"
		" env.weather.type env.weather.count env.weather.speed env.weather.windSpeed env.weather.windDirection env.gusts env.foliageWind"
		" env.wet env.puddles env.snow env.snowDepth env.sand env.sandDepth env.sandHarmonize env.sandColor env.tumbleweeds env.storm"
		" env.stormStrength env.stormInterval env.stormRadius"
		" lens.dof.focus lens.dof.fstop lens.dof.focalLength lens.flare.intensity lens.flare.halo lens.flare.streak lens.flare.dirt ";
	return common.find(" " + id + " ") != std::string::npos;
}

// The order Look's cards come in (CONFIG's rail order); anything else follows.
int LookRank(const std::string& gid) {
	static const char* const order[] = { "environment.looks", "environment.sky", "effects.sky", "effects.lighting", "environment.lighting",
		"environment.fog", "environment.weather", "environment.ground", "environment.lightning" };
	for (int i = 0; i < (int)(sizeof(order) / sizeof(order[0])); ++i)
		if (gid == order[i]) return i;
	return 999;
}

SceneKeysModel::Property PropertyOf(const SceneKeys::ChannelSpec& s, int channel) {
	using Kind = SceneKeysModel::Kind;
	SceneKeysModel::Property p;
	p.id = s.id;
	p.label = s.label;
	p.channel = channel;
	p.components = std::clamp(s.components, 1, 4);
	p.min = s.min;
	p.max = s.max;
	switch (s.type) {
	case SceneKeys::ChannelType::Angle: p.kind = Kind::Angle; break;
	case SceneKeys::ChannelType::Colour: p.kind = Kind::Colour; break;
	case SceneKeys::ChannelType::Bool: p.kind = Kind::Toggle; break;
	case SceneKeys::ChannelType::Enum:
	case SceneKeys::ChannelType::SkyId: p.kind = Kind::Choice; break;
	default: p.kind = Kind::Number; break;
	}
	return p;
}

// Which row of its object a channel sits in: X Y Z share one, so do the angles and the colour.
int PartOf(int c) {
	if (c <= Rig::Z) return 0;
	if (c <= Rig::Roll) return 1;
	return c >= Rig::Red ? 100 : c;
}

// The groups of the catalog, as the Camera / Look / Effects sections of the Panorama tab built them.
void BuildStructure(SceneKeysModel& out) {
	out.props.clear();
	out.groups.clear();
	out.objects.clear();
	const auto& catalog = SceneKeys::Catalog();
	std::map<std::string, int> propOf; // property id -> index in out.props
	for (const auto& s : catalog) {
		SceneKeysModel::Property p = PropertyOf(s, (int)out.props.size());
		p.common = IsCommon(s.id);
		propOf[s.id] = (int)out.props.size();
		out.props.push_back(p);
	}
	const auto gidOf = [](const SceneKeys::ChannelSpec& s) { return s.family + "." + (s.groupId.empty() ? s.group : s.groupId); };
	const auto sectionOf = [](const SceneKeys::ChannelSpec& s) -> int {
		if (s.family == "camera") return 0;
		if (s.family == "environment" || (s.family == "effects" && s.groupId != "atmosphere")) return 1;
		if (s.family == "effects" && s.groupId == "atmosphere") return 2;
		return -1;
	};
	for (int section = 0; section < 3; ++section) {
		std::vector<SceneKeysModel::Group> groups;
		for (const auto& s : catalog) {
			if (sectionOf(s) != section) continue;
			const std::string gid = gidOf(s);
			auto it = std::find_if(groups.begin(), groups.end(), [&](const SceneKeysModel::Group& g) { return g.id == gid; });
			if (it == groups.end()) {
				SceneKeysModel::Group g;
				g.id = gid;
				g.title = s.group;
				g.family = section;
				groups.push_back(g);
				it = groups.end() - 1;
			}
			it->props.push_back(propOf[s.id]);
		}
		if (section == 1)
			std::stable_sort(groups.begin(), groups.end(), [](const SceneKeysModel::Group& a, const SceneKeysModel::Group& b) {
				return LookRank(a.id) < LookRank(b.id);
			});
		for (auto& g : groups) out.groups.push_back(std::move(g));
	}
}

// The placed cameras and lights: their properties follow the catalog's in out.props. True when the list
// changed (an object placed, removed or renamed).
bool SyncObjects(SceneKeysModel& out) {
	const size_t catalog = SceneKeys::Catalog().size();
	const std::vector<int> ids = SceneKeys_TimelineObjects();
	bool same = ids.size() == out.objects.size();
	for (size_t i = 0; same && i < ids.size(); ++i)
		same = out.objects[i].id == ids[i] && out.objects[i].name == SceneRig_ObjectName(ids[i])
			&& out.objects[i].count == (int)SceneRig_DockChannels(ids[i]).size();
	if (same) return false;
	out.props.resize(catalog);
	out.objects.clear();
	for (int id : ids) {
		SceneKeysModel::Object o;
		o.id = id;
		o.name = SceneRig_ObjectName(id);
		o.first = (int)out.props.size();
		for (int c : SceneRig_DockChannels(id)) {
			const SceneKeys::ChannelSpec* s = SceneKeys::ObjectSpec(id, c);
			if (!s) continue;
			SceneKeysModel::Property p = PropertyOf(*s, Rig::ChannelIndex(id, c));
			p.object = id;
			p.part = PartOf(c);
			if (c == Rig::Fov) o.camera = true;
			out.props.push_back(p);
			++o.count;
		}
		out.objects.push_back(o);
	}
	return true;
}

void CopyHandle(const SceneKeys::ControlPoint& h, SceneKeysModel::Handle& out) {
	out.active = h.active;
	out.autoTan = h.autoTan;
	out.tx = h.tx;
	out.dv = h.dv;
}

// What each row's value cell shows: the animated properties and every object's, at the playhead. Reading
// what CONFIG holds costs a capture of the world look, so it runs when the playhead or the keys moved,
// and otherwise eight times a second (a slider in CONFIG changes an unkeyed value).
void FillValues(SceneKeysModel& out, bool changed) {
	static double lastTick = -1.0;
	static int frames = 0;
	const double tick = TimelinePlayhead_Tick();
	if (!changed && tick == lastTick && ++frames < 8) return;
	lastTick = tick;
	frames = 0;
	static std::vector<const SceneKeys::ChannelSpec*> specs;
	static std::vector<int> at;
	static std::vector<SceneKeys::Value> values;
	specs.clear();
	at.clear();
	for (size_t i = 0; i < out.props.size(); ++i) {
		const SceneKeysModel::Property& p = out.props[i];
		if (!p.on && p.object < 0) continue;
		if (const SceneKeys::ChannelSpec* s = SceneKeys::FindCatalogSpec(p.id)) { specs.push_back(s); at.push_back((int)i); }
	}
	if (specs.empty()) return;
	SceneKeys_EditableValues(specs, tick, values);
	for (size_t i = 0; i < at.size(); ++i) {
		SceneKeysModel::Property& p = out.props[(size_t)at[i]];
		const SceneKeys::Value& v = values[i];
		for (size_t c = 0; c < 4; ++c) p.value[c] = c < v.numbers.size() ? v.numbers[c] : 0.0;
		if (p.kind != SceneKeysModel::Kind::Choice) continue;
		p.choice = v.numbers.empty() ? (v.asset.empty() ? "default" : v.asset) : std::to_string((int)v.numbers[0]);
		if (!p.options.empty()) continue;
		for (const auto& o : SceneKeys_Options(*specs[i])) p.options.push_back({ o.first, o.second });
	}
}

} // namespace

void FillSceneKeysModel(SceneKeysModel& out) {
	const size_t catalog = SceneKeys::Catalog().size();
	const bool rebuilt = out.props.size() < catalog || out.groups.empty();
	if (rebuilt) BuildStructure(out);
	const bool objects = SyncObjects(out);

	static int lastRevision = -1;
	static const SceneKeysModel* lastOut = nullptr;
	const int revision = SceneKeys_Revision();
	const bool changed = rebuilt || objects || revision != lastRevision || lastOut != &out;
	if (changed) {
		lastRevision = revision;
		lastOut = &out;
		const SceneKeys::TrackData& data = SceneKeys_Data();
		const std::set<int>& selected = SceneKeys_Selected();
		out.selCount = 0;
		for (auto& p : out.props) {
			p.muted = data.muted.count(p.id) != 0;
			p.keys.clear();
			const auto f = data.fields.find(p.id);
			if (f != data.fields.end())
				for (const auto& k : f->second) {
					SceneKeysModel::Key key;
					key.id = k.id;
					key.tick = (int)std::lround(k.tick);
					key.value = k.value.numbers.empty() ? 0.0 : k.value.numbers[0];
					key.sel = selected.count(k.id) != 0;
					key.hold = k.hold;
					CopyHandle(k.left, key.in);
					CopyHandle(k.right, key.out);
					if (key.sel) ++out.selCount;
					p.keys.push_back(key);
				}
			// An object's property animates once it has keys, whether or not its switch is on.
			p.on = data.armed.count(p.id) != 0 || (p.object >= 0 && !p.keys.empty());
		}
	}
	FillValues(out, changed);

	out.canUndo = SceneKeys_UndoStamp() != 0;
	out.canRedo = SceneKeys_RedoStamp() != 0;
	out.canPaste = SceneKeys_CanPaste();
	// Whose edit Ctrl+Z takes: the graph model's history stands for the path's while it runs.
	{
		const GraphExpHost& graph = GraphExpHostRef();
		const CameraPath& path = CameraPathRef();
		const bool live = graph.ModelRunning();
		const uint64_t cu = live ? graph.Model().UndoStamp() : path.CurveUndoStamp();
		const uint64_t cr = live ? graph.Model().RedoStamp() : path.CurveRedoStamp();
		const EditOrder::History undo = EditOrder::NextUndo(cu, SceneKeys_UndoStamp());
		const EditOrder::History redo = EditOrder::NextRedo(cr, SceneKeys_RedoStamp(), cu, SceneKeys_UndoStamp());
		out.undoNext = undo == EditOrder::History::Scene;
		out.redoNext = redo == EditOrder::History::Scene;
		out.undoShared = undo == EditOrder::History::Both;
		out.redoShared = redo == EditOrder::History::Both;
	}
	static std::string error;
	out.save = (SceneKeysModel::Save)SceneKeys_SaveState(error);
	if (out.error != error) out.error = error;
}

} // namespace Ui
} // namespace Filmmaker
