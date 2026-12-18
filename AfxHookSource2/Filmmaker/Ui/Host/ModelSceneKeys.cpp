// Fills Ui::SceneKeysModel from the scene keys track: which properties are armed and where their keys
// are (SceneKeys_Data), the catalog's groups in the order CameraEditorSceneKeysJs.h listed them, and the
// history and save state SceneKeys_StateJson reports. Main thread.

#include "UiModelFill.h"

#include "../../Movie/SceneKeyframeCatalog.h"
#include "../../Movie/SceneKeys.h"
#include "../../Platform/JsonParser.h"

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

// The groups of the catalog, as the Camera / Look / Effects sections of the Panorama tab built them.
void BuildStructure(SceneKeysModel& out) {
	out.props.clear();
	out.groups.clear();
	const auto& catalog = SceneKeys::Catalog();
	std::map<std::string, int> propOf; // property id -> index in out.props
	for (const auto& s : catalog) {
		SceneKeysModel::Property p;
		p.id = s.id;
		p.label = s.label;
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

} // namespace

void FillSceneKeysModel(SceneKeysModel& out) {
	if (out.props.size() != SceneKeys::Catalog().size() || out.groups.empty()) BuildStructure(out);

	const SceneKeys::TrackData& data = SceneKeys_Data();
	for (auto& p : out.props) {
		p.on = data.armed.count(p.id) != 0;
		p.keys.clear();
		const auto f = data.fields.find(p.id);
		if (f != data.fields.end())
			for (const auto& k : f->second) p.keys.push_back((int)std::lround(k.tick));
	}

	// History and save state: read from the state JSON, again when the track changes and every so often
	// for the save to finish (the JSON also resolves every property's value, so it is not read each frame).
	static int lastRevision = -1, frames = 0;
	static bool canUndo = false, canRedo = false;
	static SceneKeysModel::Save save = SceneKeysModel::Save::Saved;
	static std::string error;
	const int revision = SceneKeys_Revision();
	if (revision != lastRevision || ++frames >= 20) {
		lastRevision = revision;
		frames = 0;
		JsonValue root;
		if (JsonParse(SceneKeys_StateJson(false), root) && root.type == JsonValue::Type::Object) {
			const JsonValue* v = root.Find("canUndo");
			canUndo = v && v->AsBool();
			v = root.Find("canRedo");
			canRedo = v && v->AsBool();
			v = root.Find("save");
			const std::string s = v ? v->AsString() : std::string();
			save = s == "failed" ? SceneKeysModel::Save::Failed : s == "saving" ? SceneKeysModel::Save::Saving : SceneKeysModel::Save::Saved;
			v = root.Find("error");
			error = v ? v->AsString() : std::string();
		}
	}
	out.canUndo = canUndo;
	out.canRedo = canRedo;
	out.save = save;
	out.error = error;
}

} // namespace Ui
} // namespace Filmmaker
