#define NOMINMAX
#include "SceneKeys.h"
#include "SceneKeyframeCatalog.h"
#include "SceneRig.h"
#include "SceneRigMath.h"
#include "TimelinePlayhead.h"
#include "CameraPath.h"
#include "CamPathShake.h"
#include "../Filmmaker.h"
#include "../Demo/DemoProjectStore.h"
#include "../Environment/EnvironmentScene.h"
#include "../Lens/LensFx.h"
#include "../Props/Props.h"
#include "../RtLighting/RtLightingPipeline.h"
#include "../RtLighting/RtTimelineKeys.h"
#include "../World/WorldTransient.h"
#include "../World/SkyboxLibrary.h"
#include "../World/CloudFx.h"
#include "../World/SunFx.h"
#include "../World/SkyOrient.h"
#include "../World/NightMode.h"
#include "../World/WorldModulation.h"
#include "../Debug/MvmDebugLog.h"
#include "../../SceneSystem.h"
#include "../../../Shared/AfxConsole.h"
#include "../../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"

extern SOURCESDK::CS2::ISource2EngineToClient* g_pEngineToClient;
#include <Windows.h>
#include <iomanip>

namespace Filmmaker {
namespace {
using namespace SceneKeys;
SceneKeyframeTrack g_track;
std::wstring g_demo;
std::string g_map, g_error;
bool g_loaded = false, g_dirty = false, g_failed = false, g_gesture = false, g_reassert = false;
bool g_stormPending = false; // keyed Lightning is waiting for a rendered camera to place its cell
uint64_t g_stormGeneration = 0; // the Environment scene the storm cell was last checked against
ULONGLONG g_saveAt = 0;
double g_captureTick = -1, g_appliedTick = 0;
bool g_hasApplied = false, g_appliedHadEffects = false;
int g_appliedRevision = -1;
uint64_t g_appliedSceneGen = 0;
std::map<std::wstring, TrackData> g_unsaved;
std::map<std::string, std::string> g_preparedSkies;
std::string g_lastValidSky;
bool g_haveValidSky = false;
int g_selectedEvent = -1, g_activeChannel = -1;
SceneKeyframeTrack::Clip g_clip; // copied keys; kept across demos, so a look can be carried over

// Lazy baseline reader: avoids allocating a ~192-entry std::map and eliminates the 32x50=1,600
// temporary "lens." string allocations per call. Captures each backend (world, env, lens, wind)
// at most once and only when a queried channel actually belongs to that backend.
struct BaselineReader {
    Environment::WorldLook world;
    std::map<std::string, std::vector<double>> env;
    Lens::Values lens;
    double wind = 0.0;
    RtLighting::RtHdriSettings rtSky;
    RtLighting::RtLightTuning rtLight;
    bool haveWorld = false, haveEnv = false, haveLens = false, haveWind = false, haveRt = false;

    const Environment::WorldLook& World() {
        if (!haveWorld) { world = Environment::CaptureWorldLook(); haveWorld = true; }
        return world;
    }
    Value Get(const ChannelSpec& s) {
        if (s.family == "objects") {
            int object = 0, c = 0; double rest = 0;
            if (Rig::ParseChannelId(s.id, object, c) && SceneRig_RestChannel(object, c, rest)) return Value{{rest}, {}};
            return s.initial;
        }
        Value v = s.initial;
        if (s.type == ChannelType::SkyId) {
            v.asset = World().sky;
        } else if (s.lensParamIndex >= 0 && s.lensParamIndex < Lens::ParamCount) {
            if (!haveLens) { lens = LensFx_Get(); haveLens = true; }
            v.numbers.assign(1, double(lens[s.lensParamIndex]));
        } else if (s.source == "props.wind") {
            if (!haveWind) { wind = Props_WindStrength(); haveWind = true; }
            v.numbers.assign(1, wind);
        } else if (s.source.rfind("rt.", 0) == 0) {
            if (!haveRt) { RtLighting::RtLightingPipeline::Instance().AuthoredLook(rtSky, rtLight); haveRt = true; }
            for (const auto& k : RtLighting::kRtTimelineKeys)
                if (s.source == k.id) { v.numbers = RtLighting::RtTimelineValue(k, rtSky, rtLight); break; }
        } else if (s.family == "effects") {
            const auto& fields = World().fields;
            const auto f = fields.find(s.source);
            if (f != fields.end() && f->second.size() >= size_t(s.offset + s.components))
                v.numbers.assign(f->second.begin() + s.offset, f->second.begin() + s.offset + s.components);
        } else {
            if (!haveEnv) { env = Environment::CaptureAnimationValues(); haveEnv = true; }
            const auto f = env.find(s.source);
            if (f != env.end() && f->second.size() >= size_t(s.offset + s.components))
                v.numbers.assign(f->second.begin() + s.offset, f->second.begin() + s.offset + s.components);
        }
        return v;
    }
};
Value Resolved(const ChannelSpec& s, double tick, BaselineReader& base) {
    const Value baseline = base.Get(s);
    if (g_track.data.muted.count(s.id)) return baseline; // disabled: the keys stay, nothing applies
    auto f = g_track.data.fields.find(s.id);
    return f == g_track.data.fields.end() ? baseline : Sample(s, f->second, tick, baseline);
}
Value Editable(const ChannelSpec& s, double tick, BaselineReader& base) {
    auto f = g_track.data.fields.find(s.id);
    if (f != g_track.data.fields.end()) for (const auto& k : f->second) if (k.tick == std::round(tick)) return k.value;
    Value v = Resolved(s, tick, base);
    // A key must be a value the channel can hold. Baselines can carry a mode sentinel (CONFIG
    // exposure "auto" = -1) that is outside the keyable range; key the channel's neutral instead.
    if (s.type != ChannelType::SkyId && !ValidValue(s, v)) v = s.initial;
    return v;
}
void MarkDirty() { g_dirty = true; g_failed = false; g_saveAt = GetTickCount64() + 500; }
bool SaveData(const std::wstring& demo, const TrackData& data) {
    if (demo.empty()) return false;
    try {
        // The store's write is already atomic (temp file + flush + rename inside the
        // project folder), so this module only hands it the encoded section payload.
        const std::string text = Encode(data) + "\n";
        if (!DemoProjectStore_WriteSection(ProjectGame::Cs2, demo, ProjectSection::SceneKeys, text))
            throw std::runtime_error("Cannot write the scenekeys section of project.mvm");
        return true;
    } catch (const std::exception& e) { g_error = e.what(); return false; }
}
void Flush() {
    if (g_dirty && !g_demo.empty()) {
        if (SaveData(g_demo, g_track.data)) { g_dirty = false; g_failed = false; g_unsaved.erase(g_demo); }
        else { g_failed = true; g_unsaved[g_demo] = g_track.data; }
    }
    g_saveAt = GetTickCount64() + 2000;
}
void PrepareAssets() {
    // Only at load/map change/asset edit, never on the capture sample path.
    g_hasApplied = false;
    g_preparedSkies.clear(); g_preparedSkies[""] = "";
    const auto f = g_track.data.fields.find("sky"); if (f == g_track.data.fields.end()) return;
    SkyboxLibrary_Refresh();
    for (const auto& k : f->second) {
        const auto& id = k.value.asset;
        if (g_preparedSkies.count(id)) continue;
        bool found = false;
        for (const auto& entry : SkyboxLibrary_Entries()) if (entry.name == id) {
            if (SceneSystem_ResolveMaterial(entry.material.c_str())) { g_preparedSkies[id] = entry.material; found = true; }
            break;
        }
        if (!found) { g_error = "Missing sky: " + id + ". Keeping the previous valid sky."; MvmDebugLog_Linef("scenekeys.asset", "%s", g_error.c_str()); }
    }
}
void Load() {
    g_track.Reset(); g_dirty = false; g_failed = false; g_error.clear(); g_gesture = false;
    g_hasApplied = false;
    g_selectedEvent = -1; g_activeChannel = -1; g_haveValidSky = false; g_preparedSkies.clear(); g_preparedSkies[""] = "";
    auto cached = g_unsaved.find(g_demo);
    if (cached != g_unsaved.end()) { g_track.data = cached->second; g_dirty = true; g_failed = true; g_saveAt = GetTickCount64() + 500; }
    else if (!g_demo.empty()) try {
        std::string text;
        if (!DemoProjectStore_ReadSection(ProjectGame::Cs2, g_demo, ProjectSection::SceneKeys, text)) return;
        if (text.size() > 16 * 1024 * 1024) throw std::runtime_error("Scene key section exceeds 16 MiB");
        TrackData pending;
        if (!Decode(text, Catalog(), pending, g_error)) { g_failed = true; return; }
        g_track.data = std::move(pending);
    } catch (const std::exception& e) { g_error = e.what(); g_failed = true; }
    PrepareAssets();
    SceneRig_Reset(); // another demo: no held poses or looked-through camera carry over
}
// The dock's channel number: the catalog's index, or a scene object's pose channel above it.
const ChannelSpec* Channel(int ch) {
    int object = 0, c = 0;
    if (Rig::ParseChannelIndex(ch, object, c)) return ObjectSpec(object, c);
    return ch >= 0 && ch < int(Catalog().size()) ? &Catalog()[ch] : nullptr;
}
// The scene objects with pose channels in the track (keyed, armed or disabled).
std::set<int> TrackObjects() {
    std::set<int> out; int object = 0, c = 0;
    for (const auto& f : g_track.data.fields) if (Rig::ParseChannelId(f.first, object, c)) out.insert(object);
    for (const auto& id : g_track.data.armed) if (Rig::ParseChannelId(id, object, c)) out.insert(object);
    for (const auto& id : g_track.data.muted) if (Rig::ParseChannelId(id, object, c)) out.insert(object);
    return out;
}
// Every property a group / layer target names: "all", a catalog group ("environment.fog"), a
// scene object's layer ("objects.<id>"), or one property id.
std::vector<const ChannelSpec*> SpecsFor(const std::string& target) {
    std::vector<const ChannelSpec*> out;
    for (const auto& s : Catalog()) if (target == "all" || s.family + "." + s.groupId == target || s.id == target) out.push_back(&s);
    int object = 0, c = 0;
    if (target == "all") { for (int id : TrackObjects()) for (int k = 0; k < Rig::kObjectChannels; ++k) out.push_back(ObjectSpec(id, k)); }
    else if (target.rfind("objects.", 0) == 0 && Rig::ParseObjectId(target.substr(8), object)) { for (int k = 0; k < Rig::kObjectChannels; ++k) out.push_back(ObjectSpec(object, k)); }
    else if (const auto* s = ObjectSpecById(target)) out.push_back(s);
    return out;
}
// Smooth keys follow their neighbours (AE's Auto Bezier): re-solved after every edit, so a moved,
// added or deleted key reshapes the Smooth keys around it the same frame.
void RefreshAuto() { for(auto& f:g_track.data.fields){const auto* s=FindCatalogSpec(f.first);if(s&&RefreshAutoTangents(*s,f.second))++g_track.revision;} }
double Number(const char* text, double fallback = 0) {
    if (!text || !*text) return fallback;
    char* end = nullptr; const double n = std::strtod(text, &end);
    return end && *end == 0 && std::isfinite(n) ? n : std::numeric_limits<double>::quiet_NaN();
}
Value ParseValue(const ChannelSpec& s, int argc, advancedfx::ICommandArgs* args, int start) {
    Value v;
    if (s.type == ChannelType::SkyId) v.asset = start < argc && std::string(args->ArgV(start)) != "default" ? args->ArgV(start) : "";
    else for (int i = start; i < argc; ++i) v.numbers.push_back(Number(args->ArgV(i)));
    return v;
}
void Apply(double tick) {
    const auto previous = WorldTransient::Read();
    // No keys, nothing published and nothing to re-assert: capturing the world look would be wasted.
    if (g_track.data.fields.empty() && !g_reassert && previous->fields.empty() && !previous->hasSky) {
        g_appliedTick = tick; g_hasApplied = false; return;
    }
    const uint64_t sceneGen = Environment::SceneGeneration();
    // Skip re-sampling and WorldTransient allocation when paused at the exact same tick/revision
    // and no active multi-component effects channel needs sibling world fields refreshed.
    if (!g_reassert && g_hasApplied && !g_appliedHadEffects &&
        tick == g_appliedTick && g_track.revision == g_appliedRevision && sceneGen == g_appliedSceneGen) {
        return;
    }
    WorldTransient::State state;
    Environment::WorldLook world;
    bool haveWorld = false;
    bool anyEffects = false;
    // Iterate ONLY keyed fields (not all ~192 catalog entries). When Sample reports active==true,
    // it never reads baseline, so no Baselines() capture is needed here at all.
    for (const auto& f : g_track.data.fields) {
        if (f.second.empty()) continue;
        if (g_track.data.muted.count(f.first)) continue; // disabled from the graph's right-click menu
        const ChannelSpec* sp = FindCatalogSpec(f.first);
        if (!sp || sp->family == "objects") continue;
        const ChannelSpec& s = *sp;
        bool active = false;
        auto value = Sample(s, f.second, tick, s.initial, &active);
        if (!active) continue;
        if (s.type == ChannelType::SkyId) {
            auto prepared = g_preparedSkies.find(value.asset);
            if (prepared != g_preparedSkies.end()) { g_lastValidSky = prepared->second; g_haveValidSky = true; }
            if (g_haveValidSky) { state.hasSky = true; state.skyMaterial = g_lastValidSky; }
        } else {
            auto& target = state.fields[s.source];
            if (target.empty() && s.family == "effects") {
                anyEffects = true;
                if (!haveWorld) { world = Environment::CaptureWorldLook(); haveWorld = true; }
                auto w = world.fields.find(s.source);
                if (w != world.fields.end()) target = w->second;
            }
            if (target.size() < size_t(s.offset + s.components)) target.resize(s.offset + s.components);
            for (int i = 0; i < s.components; ++i) target[s.offset + i] = value.numbers[i];
        }
    }
    g_appliedTick = tick;
    g_hasApplied = true;
    g_appliedHadEffects = anyEffects;
    g_appliedRevision = g_track.revision;
    g_appliedSceneGen = sceneGen;
    const bool changed = WorldTransient::Publish(state);
    if (!changed && !g_reassert) return;
    auto dirty = [&](const char* id) {
        auto a = previous->fields.find(id); auto b = state.fields.find(id);
        return (g_reassert && (a != previous->fields.end() || b != state.fields.end())) ||
            (a == previous->fields.end()) != (b == state.fields.end()) ||
            (a != previous->fields.end() && b != state.fields.end() && a->second != b->second);
    };
    if (dirty("exposure")) NightMode_RunFrame();
    if (dirty("cloudDensity") || dirty("cloudBrightness") || dirty("cloudSize") || dirty("cloudDrift")) CloudFx_Apply();
    if (dirty("sunPosition") || dirty("sunPositionOverride") || dirty("sunSize") || dirty("sunBrightness") || dirty("sunGlow") || dirty("sunVisible") || dirty("lightColor") || dirty("lightAmount") || dirty("lightUniform") || dirty("lightDirection")) SunFx_Apply();
    if (dirty("skyDirection") || dirty("skyMirror") || dirty("skyTargets")) SkyOrient_RunFrame();
    if (dirty("worldTint") || dirty("worldColors") || dirty("worldStrength")) WorldModulation_RefreshTransient();
    if (dirty("skyTint") || dirty("skyColor") || dirty("cloudTint") || dirty("cloudColor") || previous->hasSky != state.hasSky || previous->skyMaterial != state.skyMaterial || (g_reassert && state.hasSky)) SceneSystem_RefreshTransientSky();
    g_reassert = false;
    if (MvmDebugLog_Active()) { static ULONGLONG last = 0; if (GetTickCount64() - last > 500) { last = GetTickCount64(); MvmDebugLog_Linef("scenekeys.sample", "tick=%.3f fields=%zu rev=%d baselineUnchanged=1", tick, state.fields.size(), g_track.revision); } }
}
void EventsJson(JsonBuilder& j) {
    j.Key("events"); j.BeginArray();
    for (const auto& ev : Events(g_track.data)) { j.BeginObject(); j.DoubleField("tick",ev.tick); j.Key("fields"); j.BeginArray();
        for (const auto& id : ev.fields) { j.BeginObject(); j.StringField("id",id); j.EndObject(); } j.EndArray(); j.EndObject();
    } j.EndArray();
}
// The named values of a property that has them, for the inspector and the TIMELINE dock's value
// menu (an enum cannot be dragged, so picking a name is how its key changes).
void OptionsJson(JsonBuilder& j, const ChannelSpec& s) {
    if (s.id != "env.weather.type" && s.type != ChannelType::SkyId) return;
    j.Key("options"); j.BeginArray();
    for (const auto& o : SceneKeys_Options(s)) {
        j.BeginObject();
        if (s.type == ChannelType::SkyId) j.StringField("value",o.first); else j.IntField("value",atoi(o.first.c_str()));
        j.StringField("label",o.second); j.EndObject();
    }
    j.EndArray();
}
void CatalogJson(JsonBuilder& j) {
    j.BeginArray();
    for (const auto& s : Catalog()) {
        j.BeginObject(); j.StringField("id",s.id); j.StringField("label",s.label); j.StringField("family",s.family); j.StringField("group",s.group); j.StringField("groupId",s.groupId);
        j.StringField("type",TypeName(s.type)); j.IntField("components",s.components); j.DoubleField("min",s.min); j.DoubleField("max",s.max);
        OptionsJson(j, s);
        j.EndObject();
    }
    j.EndArray();
}

// A depth-of-field or flare property armed while that effect is off would change nothing: the lens
// pass only runs while DEPTH OF FIELD or LENS FLARE is on. Turns the effect on. Run after every
// scenekeys edit and when a demo's saved track loads, so a saved focus pull plays on reopen.
// Keys play whether or not their strip is armed (Apply reads every unmuted field), so both count.
std::set<std::string> LiveProperties() {
    std::set<std::string> live=g_track.data.armed;
    for(const auto& f:g_track.data.fields)
        if(!f.second.empty()&&!g_track.data.muted.count(f.first))live.insert(f.first);
    return live;
}
// Keyed Lightning needs a storm cell to strike in: one never placed through CONFIG sits at the
// world origin, so it is dropped at the camera, as CONFIG's Lightning switch does. Checked again
// whenever the Environment scene changes (SceneKeys_RunFrame): a scene carried onto a new map by
// Keep between demos is restored or unbound after this runs, and can leave the cell unplaced.
void PlaceKeyedStorm(const std::set<std::string>& live,const char* why) {
    g_stormPending=false;
    g_stormGeneration=Environment::SceneGeneration();
    if(!g_pEngineToClient||!live.count("env.storm")||Environment::StormCentreSet())return;
    Environment::Matrix clip;Environment::Vec3 eye;
    if(!Environment::RenderedCamera(clip,eye)){g_stormPending=true;return;}
    g_pEngineToClient->ExecuteClientCmd(0,"mirv_filmmaker environment storm-center",true);
    MvmDebugLog_LinefAlways("scenekeys","%s placed the storm cell at the camera for env.storm",why);
}
void EnableKeyedEffects(const char* why) {
    if(!g_pEngineToClient)return;
    const auto live=LiveProperties();
    PlaceKeyedStorm(live,why);
    for(const char* effect:{"dof","flare","rain"}){
        const std::string e(effect);
        const bool on=e=="dof"?LensFx_DofOn():e=="flare"?LensFx_FlareOn():LensFx_RainOn();
        if(on)continue;
        const std::string prefix=std::string("lens.")+effect+".";
        for(const auto& id:live)
            if(id.rfind(prefix,0)==0){
                g_pEngineToClient->ExecuteClientCmd(0,(std::string("mirv_filmmaker lens set ")+effect+".on 1 quiet").c_str(),true);
                MvmDebugLog_LinefAlways("scenekeys","%s turned %s on for %s",why,effect,id.c_str());
                break;
            }
    }
}
} // namespace

void SceneKeys_Flush() {
    g_track.EndEdit(); Flush();
    for (auto it = g_unsaved.begin(); it != g_unsaved.end();) { if (SaveData(it->first,it->second)) it=g_unsaved.erase(it); else ++it; }
    // Also flush sibling debounced project.mvm writers on shutdown (Filmmaker::Shutdown calls SceneKeys_Flush).
    CameraPathRef().Flush();
    CamPathShake_Flush();
}
void SceneKeys_Reassert() { g_reassert = true; }
void SceneKeys_ApplyCaptureTick(double tick) { g_captureTick = tick; }
void SceneKeys_RunFrame() {
    // Keyed like CameraPath and the other project.mvm sections: a keyframed or repaired copy
    // maps back to the original demo, so its scene keys live in the original's project.
    const auto demo = PlayingDemoPath();
    const auto map = Environment::CurrentMapName();
    if (!g_loaded || demo != g_demo) { g_track.EndEdit(); Flush(); g_demo = demo; g_loaded = true; Load(); EnableKeyedEffects("load"); g_reassert = true; }
    if (g_stormPending || Environment::SceneGeneration() != g_stormGeneration) PlaceKeyedStorm(LiveProperties(), "scene");
    if (map != g_map) { g_map = map; PrepareAssets(); g_reassert = true; }
    if (g_dirty && GetTickCount64() >= g_saveAt && !g_gesture) Flush();
    Apply(g_captureTick >= 0 ? g_captureTick : TimelinePlayhead_Tick()); g_captureTick = -1;
}
int SceneKeys_Revision() { return g_track.revision; }
const std::set<int>& SceneKeys_Selected() { return g_track.selected; }
uint64_t SceneKeys_UndoStamp() { return g_track.UndoStamp(); }
uint64_t SceneKeys_RedoStamp() { return g_track.RedoStamp(); }
bool SceneKeys_CanPaste() { return !g_clip.empty(); }
int SceneKeys_SaveState(std::string& error) { error = g_error; return g_failed ? 2 : g_dirty ? 1 : 0; }
std::vector<int> SceneKeys_TimelineObjects() {
    // Every camera and light, and any other object with keys. A removed object's rows go with it (its
    // keys stay for an undo of the removal).
    std::set<int> objects = TrackObjects();
    for (int id : SceneRig_TimelineObjects()) objects.insert(id);
    std::vector<int> out;
    for (int id : objects) if (SceneRig_ObjectExists(id)) out.push_back(id);
    return out;
}
std::vector<std::pair<std::string, std::string>> SceneKeys_Options(const ChannelSpec& s) {
    std::vector<std::pair<std::string, std::string>> out;
    if (s.type == ChannelType::SkyId) {
        out.emplace_back("default", "Map default");
        for (const auto& e : SkyboxLibrary_Entries()) out.emplace_back(e.name, e.label);
    } else if (s.id == "env.weather.type") {
        const char* names[] = {"Clear","Rain","Snow","Ash","Embers","Motes","Smoke","Sand"};
        for (int i = 0; i < 8; ++i) out.emplace_back(std::to_string(i), names[i]);
    }
    return out;
}
void SceneKeys_EditableValues(const std::vector<const ChannelSpec*>& specs, double tick, std::vector<Value>& out) {
    BaselineReader base;
    out.clear();
    for (const ChannelSpec* s : specs) out.push_back(s ? Editable(*s, tick, base) : Value{});
}
int SceneKeys_ArmedCount() { return (int)g_track.data.armed.size(); }
int SceneKeys_KeyCount() { int n = 0; for (const auto& f : g_track.data.fields) n += (int)f.second.size(); return n; }
std::string SceneKeys_CatalogJson() {
    JsonBuilder j; CatalogJson(j); return j.Str();
}

std::string SceneKeys_StateJson(bool withCatalog) {
    JsonBuilder j; j.BeginObject(); BaselineReader base; const double tick = TimelinePlayhead_Tick();
    if (withCatalog) { j.Key("catalog"); CatalogJson(j); }
    j.Key("armed"); j.BeginObject(); for (const auto& id : g_track.data.armed) j.BoolField(id.c_str(),true); j.EndObject();
    j.Key("resolved"); j.BeginObject(); for (const auto& s : Catalog()) { j.Key(s.id.c_str()); WriteValue(j,Resolved(s,tick,base),s.type==ChannelType::SkyId); } j.EndObject();
    j.Key("byField"); j.BeginObject();
    for (const auto& f : g_track.data.fields) { const auto* s = FindCatalogSpec(f.first); if (!s) continue;
        j.Key(f.first.c_str()); j.BeginArray(); for (const auto& k : f.second) { j.BeginObject(); j.IntField("id",k.id); j.DoubleField("tick",k.tick); j.Key("value"); WriteValue(j,k.value,s->type==ChannelType::SkyId); j.EndObject(); } j.EndArray();
    } j.EndObject();
    EventsJson(j);
    j.IntField("selectedEvent",g_selectedEvent); j.IntField("rev",g_track.revision); j.BoolField("canUndo",g_track.CanUndo()); j.BoolField("canRedo",g_track.CanRedo());
    j.StringField("save",g_failed ? "failed" : g_dirty ? "saving" : "saved"); j.StringField("error",g_error); j.EndObject(); return j.Str();
}
// The camera timeline consumes only event markers and their selection. The property catalog,
// sampled lighting values and editable channel data belong to the inspector/graph consumers.
std::string SceneKeys_MarkerStateJson() {
    JsonBuilder j; j.BeginObject(); EventsJson(j);
    j.IntField("selectedEvent", g_selectedEvent); j.EndObject(); return j.Str();
}
std::string SceneKeys_ChannelsJson() {
    JsonBuilder j; j.BeginArray(); BaselineReader base;
    bool solo = false; for (const auto& c : g_track.solo) if (c.second) solo = true;
    const char* colors[] = {"#e4ba69","#8fd29c","#87bafa","#d8a0dd","#a8a3e8","#73cbd0"};
    static const std::vector<SceneKeys::Key> kNoKeys;
    auto channel = [&](int ch, const ChannelSpec& s, const std::string& group, bool fit, bool always) {
        auto f = g_track.data.fields.find(s.id);
        const bool keyed = f != g_track.data.fields.end() && !f->second.empty();
        const bool live = keyed || g_track.data.armed.count(s.id) != 0;
        // An ARMED property gets its strip before it has a single key -- that empty strip is where
        // you click to create the first one. Without it, turning a property on in the inspector
        // would show nothing anywhere and there would be no way to key it. A scene camera's or
        // light's rows are there `always`: not animated (`live` false) until a key or its switch.
        if (!live && !always) return;
        const auto& keys = keyed ? f->second : kNoKeys; bool edit = !solo || g_track.solo[s.id];
        // The strip's value axis is EXACTLY the property's coded range. It used to expand over the
        // keyed span and then pad 8% past that, which pushed Exposure (min 0) to a -1.88 floor and
        // made it look like a lighting value could go negative. The keyed curve and the typeable
        // number are bounded by the same min/max.
        double lo=s.min, hi=s.max;
        if (s.type == ChannelType::Colour || s.type == ChannelType::SkyId) { lo=0; hi=1; }
        // A scene object's position and field of view are world units with a range of +-32768: on
        // that axis a key 100 units away is a flat line. Those strips fit what they hold (the
        // keys and the rest value, padded), still inside the coded range.
        if (fit) {
            const double rest = base.Get(s).numbers[0];
            double a = rest, b = rest;
            for (const auto& k : keys) { a = (std::min)(a, k.value.numbers[0]); b = (std::max)(b, k.value.numbers[0]); }
            const double pad = (std::max)((b - a) * .15, s.id.size() > 4 && s.id.compare(s.id.size() - 4, 4, ".fov") == 0 ? 5.0 : 16.0);
            lo = (std::max)(s.min, a - pad); hi = (std::min)(s.max, b + pad);
        }
        j.BeginObject(); j.IntField("ch",ch); j.StringField("fieldId",s.id); j.StringField("name",s.label); j.StringField("family",s.family); j.StringField("group",group);
        j.StringField("type",TypeName(s.type)); j.StringField("color",colors[ch%6]); j.BoolField("vis",!g_track.hidden[s.id] && edit); j.BoolField("solo",g_track.solo[s.id]); j.BoolField("edit",edit);
        j.StringField("groupId",(s.family+"."+s.groupId).c_str()); j.BoolField("muted",g_track.data.muted.count(s.id)!=0); j.BoolField("live",live);
        j.DoubleField("min",lo); j.DoubleField("max",hi); j.Key("value"); WriteValue(j,Editable(s,TimelinePlayhead_Tick(),base),s.type==ChannelType::SkyId);
        // The coded range a typed number is held to; min/max above only frames the strip.
        j.DoubleField("vmin",s.min); j.DoubleField("vmax",s.max);
        OptionsJson(j, s);
        j.Key("keys"); j.BeginArray();
        for (size_t i=0; i<keys.size(); ++i) { const auto& k=keys[i]; j.BeginObject(); j.IntField("id",k.id); j.DoubleField("t",k.tick);
            const double scale = 1.0 / std::max(size_t(1),keys.size()-1);
            j.DoubleField("v",s.type==ChannelType::Colour || s.type==ChannelType::SkyId ? i*scale : k.value.numbers[0]);
            j.BoolField("sel",g_track.selected.count(k.id)!=0); j.IntField("direction",int(k.direction));
            auto left=k.left, right=k.right; if(s.type==ChannelType::Colour){left.dv*=scale;right.dv*=scale;}
            WriteHandle(j,"cl",left); WriteHandle(j,"cr",right);
            // Hold: this key steps out (hold), or the key before it stepped into this one (hin).
            if(k.hold&&!s.Stepped()) j.BoolField("hold",true);
            if(i>0&&keys[i-1].hold&&!s.Stepped()) j.BoolField("hin",true);
            if(s.type==ChannelType::Colour) { std::ostringstream sw; sw << '#' << std::hex << std::setfill('0'); for(int c=0;c<3;++c)sw<<std::setw(2)<<int(std::round(k.value.numbers[c])); j.StringField("swatch",sw.str()); }
            j.EndObject();
        } j.EndArray(); j.EndObject();
    };
    for (int ch=0; ch<int(Catalog().size()); ++ch) channel(ch, Catalog()[ch], Catalog()[ch].group, false, false);
    // Scene object rigs: one layer per object, named as the Outliner names it -- every camera and
    // light, and any other object with keys -- with the rows its kind has (Rig::ChannelsFor).
    // A removed object's layer goes with it (its keys stay for an undo of the removal).
    for (int object : SceneKeys_TimelineObjects()) {
        const std::string name = SceneRig_ObjectName(object);
        for (int c : SceneRig_DockChannels(object)) {
            const ChannelSpec* s = ObjectSpec(object, c);
            channel(Rig::ChannelIndex(object, c), *s, name, c <= Rig::Z || c == Rig::Fov, true);
        }
    }
    j.EndArray(); return j.Str();
}
// The SCENE half of the TIMELINE dock's state, published under "scene" next to the camera channels:
// its own revision, selection and history (the scene track keeps its own undo), and every armed or
// keyed property. The visible window belongs to the dock; SceneKeys_KeySpan only feeds the single
// suggested window it seeds from (GraphEditorExperimentHud::BuildStateJson), so moving the playhead
// never recentres, pans or zooms what you are looking at.
void SceneKeys_AppendTimelineState(std::ostringstream& out) {
    out << ",\"scene\":{\"rev\":" << g_track.revision
        << ",\"selCount\":" << g_track.selected.size() << ",\"selCh\":" << g_activeChannel
        << ",\"canUndo\":" << (g_track.CanUndo()?"true":"false") << ",\"canRedo\":" << (g_track.CanRedo()?"true":"false")
        << ",\"channels\":" << SceneKeys_ChannelsJson() << "}";
}

const SceneKeys::TrackData& SceneKeys_Data() { return g_track.data; }
double SceneKeys_AppliedTick() { return g_appliedTick; }
void SceneKeys_Edit(const std::function<void(SceneKeys::SceneKeyframeTrack&)>& edit) {
    g_track.BeginEdit();
    edit(g_track);
    RefreshAuto();
    ++g_track.revision;
    if (!g_gesture && g_track.EndEdit()) MarkDirty();
}
void SceneKeys_BeginGesture() { g_track.BeginEdit(); g_gesture = true; }
void SceneKeys_EndGesture(bool keep) {
    if (!g_gesture) return;
    g_gesture = false;
    if (!keep) { g_track.CancelEdit(); return; }
    if (g_track.EndEdit()) MarkDirty();
}

bool SceneKeys_KeySpan(double& lo, double& hi) {
    const auto events = Events(g_track.data);
    if (events.empty()) return false;
    lo = events.front().tick; hi = events.back().tick;
    return true;
}

void SceneKeys_RunCommand(int argc, advancedfx::ICommandArgs* args, const char*) {
    if(argc<3)return;
    const std::string op=args->ArgV(2); const double tick=std::round(TimelinePlayhead_Tick());
    auto arg=[&](int i)->const char* { return i<argc?args->ArgV(i):""; };
    // Read-only report for automation and triage: every armed or keyed property, its keys, the value
    // resolved at the playhead, and what Apply actually published to the world this frame.
    if(op=="status") {
        BaselineReader base;
        auto fmt=[](const Value& v){std::ostringstream s;if(v.numbers.empty())s<<'"'<<v.asset<<'"';else for(size_t i=0;i<v.numbers.size();++i)s<<(i?" ":"")<<v.numbers[i];return s.str();};
        const auto published=WorldTransient::Read();
        advancedfx::Message("scenekeys: tick=%.0f rev=%d save=%s undo=%d redo=%d events=%zu error='%s'\n",tick,g_track.revision,
            g_failed?"failed":g_dirty?"saving":"saved",g_track.CanUndo()?1:0,g_track.CanRedo()?1:0,Events(g_track.data).size(),g_error.c_str());
        for(const auto& s:Catalog()){auto f=g_track.data.fields.find(s.id);const bool armed=g_track.data.armed.count(s.id)!=0;
            if(!armed&&f==g_track.data.fields.end())continue;
            std::ostringstream keys;if(f!=g_track.data.fields.end())for(const auto& k:f->second)keys<<' '<<k.tick<<'='<<fmt(k.value);
            std::ostringstream pub;auto p=published->fields.find(s.source);
            if(s.type!=ChannelType::SkyId&&p!=published->fields.end()&&p->second.size()>=size_t(s.offset+s.components))for(int i=0;i<s.components;++i)pub<<(i?" ":"")<<p->second[s.offset+i];else pub<<'-';
            advancedfx::Message("  %s armed=%d keys=[%s ] resolved=%s published=%s\n",s.id.c_str(),armed?1:0,keys.str().c_str(),fmt(Resolved(s,tick,base)).c_str(),pub.str().c_str());}
        return;
    }
    if(op=="undo"||op=="redo") { if(op=="undo"?g_track.Undo():g_track.Redo()){MarkDirty();PrepareAssets();}g_gesture=false;return; }
    if(op=="editbegin") { g_track.BeginEdit();g_gesture=true;return; }
    if(op=="editend") { if(g_track.EndEdit())MarkDirty();g_gesture=false;return; }
    // Esc during a drag: everything since editbegin goes back, with no undo step.
    if(op=="editcancel") { SceneKeys_EndGesture(false);PrepareAssets();return; }
    if(op=="select") { auto ev=Events(g_track.data);int n=atoi(arg(3));g_track.selected.clear();g_selectedEvent=n;
        if(n>=0&&n<int(ev.size()))for(const auto& f:g_track.data.fields)for(const auto& k:f.second)if(k.tick==ev[n].tick)g_track.selected.insert(k.id);
        ++g_track.revision;return;
    }
    if(op=="graph") {
        // The playhead is not a scene verb: both graph modes drive it with `grapheditor playhead`,
        // which also drags the demo world (DemoScrub). A scene-only copy moved the cursor alone, so
        // the world stood still under a SCENE GRAPH ruler drag.
        const std::string action=arg(3); const auto* spec=Channel(atoi(arg(4))); const int kid=atoi(arg(5));
        if(action=="undo"||action=="redo") {if(action=="undo"?g_track.Undo():g_track.Redo()){MarkDirty();PrepareAssets();}g_gesture=false;return;}
        if(action=="editbegin"){g_track.BeginEdit();g_gesture=true;return;}
        if(action=="editend"){if(g_track.EndEdit())MarkDirty();g_gesture=false;return;}
        if(action=="editcancel"){SceneKeys_EndGesture(false);PrepareAssets();return;}
        if(action=="copy"){if(!g_track.selected.empty())g_clip=g_track.CopySelected();return;}
        if(action=="chan"&&spec){std::string how=arg(5);if(how=="solo"||how=="unsolo")g_track.solo[spec->id]=how=="solo";else g_track.hidden[spec->id]=how=="hide";g_activeChannel=atoi(arg(4));++g_track.revision;return;}
        // seladd / selrem <ch> <id>...: the keys join or leave the selection (Shift, Ctrl, a long list).
        if(action=="seladd"||action=="selrem") {
            for(int i=4;i+1<argc;i+=2){auto s=Channel(atoi(arg(i)));const int id=atoi(arg(i+1));if(!s||!g_track.Find(s->id,id))continue;
                if(action=="seladd")g_track.selected.insert(id);else g_track.selected.erase(id);}
            g_selectedEvent=-1;++g_track.revision;return;
        }
        if(action=="selclear"||action=="selall"||action=="select"||action=="selset") {
            if(action!="select"||std::string(arg(6))!="add")g_track.selected.clear();
            if(action=="selall")for(const auto& f:g_track.data.fields)for(const auto& k:f.second)g_track.selected.insert(k.id);
            if(action=="select"&&spec&&g_track.Find(spec->id,kid)){g_track.selected.insert(kid);g_activeChannel=atoi(arg(4));}
            if(action=="selset")for(int i=4;i+1<argc;i+=2){auto s=Channel(atoi(arg(i)));if(s&&g_track.Find(s->id,atoi(arg(i+1))))g_track.selected.insert(atoi(arg(i+1)));}
            g_selectedEvent=-1;++g_track.revision;return;
        }
        g_track.BeginEdit();
        if(action=="delsel")g_track.DeleteSelected();
        // paste [tick]: the copied keys, the first one at the tick (the playhead without one). A pasted
        // property is switched on, so its keys have a row.
        else if(action=="paste"){const double at=argc>4?std::round(Number(arg(4))):tick;
            for(const auto& f:g_clip)if(FindCatalogSpec(f.first))g_track.data.armed.insert(f.first);
            if(g_track.Paste(Catalog(),g_clip,at)>0)PrepareAssets();}
        // scalesel <pivot tick> <factor>: the spacing of the selected keys, from where editbegin found them.
        else if(action=="scalesel")g_track.ScaleSelected(Number(arg(4)),Number(arg(5)));
        else if(action=="movesel"){g_track.MoveSelected(Catalog(),Number(arg(4)),Number(arg(5)));
            if(MvmDebugLog_Active()){static unsigned n=0;if((n++%8)==0)MvmDebugLog_Linef("scenekeys.move","dt=%s dv=%s gesture=%d selected=%zu rev=%d",arg(4),arg(5),g_gesture?1:0,g_track.selected.size(),g_track.revision);}}
        else if(action=="addkey"&&spec&&!spec->Stepped()&&spec->type!=ChannelType::Colour){Value v{{Number(arg(6))},{}};int id=g_track.Put(*spec,Number(arg(5)),v);if(id)g_track.selected={id};}
        else if(action=="handle"&&spec&&!spec->Stepped()) {
            auto k=g_track.Find(spec->id,kid); double tx=Number(arg(7)),dv=Number(arg(8));
            if(k&&std::isfinite(tx)&&std::isfinite(dv)&&std::fabs(dv)<=1e9){
                if(spec->type==ChannelType::Colour)dv*=std::max(size_t(1),g_track.data.fields[spec->id].size()-1);
                // A handle never reaches past the property's range. The sampled value is clamped to
                // that range anyway, so a handle beyond it only bought a flat clipped plateau -- and
                // it put the handle itself off the graph, where it could not be grabbed back.
                else dv=std::max(spec->min,std::min(spec->max,k->value.numbers[0]+dv))-k->value.numbers[0];
                auto& h=std::string(arg(6))=="left"?k->left:k->right;h={true,Clamp01(tx),dv};
                // A handle shapes a curve, so the segment it belongs to no longer holds: the right
                // handle's is this key's own, the left handle's is the key before it.
                if(std::string(arg(6))!="left")k->hold=false;
                else{auto& ks=g_track.data.fields[spec->id];for(size_t i=1;i<ks.size();++i)if(ks[i].id==kid)ks[i-1].hold=false;}
                ++g_track.revision;}
        } else if(action=="hold") {
            // Hold: the segment leaving each selected key is a step (every key when none is selected).
            for(auto& f:g_track.data.fields){auto s=FindCatalogSpec(f.first);if(!s||s->Stepped())continue;
                for(auto& k:f.second)if(g_track.selected.empty()||g_track.selected.count(k.id))k.hold=true;}
            ++g_track.revision;
        } else if(action=="smooth"||action=="linear"||action=="ease"||action=="direction") {
            for(auto& f:g_track.data.fields){auto s=FindCatalogSpec(f.first);if(!s||s->Stepped())continue;
                for(size_t i=0;i<f.second.size();++i){auto& k=f.second[i];if(!g_track.selected.empty()&&!g_track.selected.count(k.id))continue;
                    if(action=="direction"){int dir=atoi(arg(4));if(dir>=0&&dir<=2)k.direction=AngleDir(dir);continue;}
                    // Smooth = Auto Bezier (RefreshAuto solves it below); an ease is a flat Bezier on
                    // the side it names: IN is the incoming (left) side, OUT the outgoing one, as in AE
                    // and the camera graph.
                    const bool active=action!="linear",smooth=action=="smooth";k.left={active,1.0/3,0,smooth};k.right={active,1.0/3,0,smooth};
                    const std::string how=action=="ease"?arg(4):"inout";
                    if(action=="ease"){if(how=="in")k.right.active=false;if(how=="out")k.left.active=false;}
                    // A held segment becomes this curve: the outgoing side is this key's hold, the
                    // incoming side is the hold of the key before it.
                    if(how!="in")k.hold=false;
                    if(how!="out"&&i>0)f.second[i-1].hold=false;
                }
            }++g_track.revision;
        } else if(action=="align") {
            double at=tick;if(spec){auto k=g_track.Find(spec->id,kid);if(k)at=k->tick;}
            // Refuse same-property collisions rather than dropping a selected key.
            bool valid=true;for(const auto& f:g_track.data.fields){int atCount=0;for(const auto& k:f.second)if(g_track.selected.count(k.id)||k.tick==at)++atCount;if(atCount>1)valid=false;}
            if(valid){for(auto& f:g_track.data.fields){for(auto& k:f.second)if(g_track.selected.count(k.id))k.tick=at;std::sort(f.second.begin(),f.second.end(),[](auto&a,auto&b){return a.tick<b.tick;});}++g_track.revision;}
        }
        RefreshAuto();
        if(!g_gesture&&g_track.EndEdit())MarkDirty();return;
    }
    g_track.BeginEdit();
    if(op=="arm"||op=="strip") {const auto* s=FindCatalogSpec(arg(3));if(s){bool on=std::string(arg(4))=="on"||(std::string(arg(4))!="off"&&!g_track.data.armed.count(s->id));if(on)g_track.data.armed.insert(s->id);else g_track.data.armed.erase(s->id);}}
    // mute <family.groupId | fieldId> [on|off]: disable (keys kept, nothing applied) or re-enable a
    // property or a whole group. With no on/off a group flips together: all on unless all are on.
    else if(op=="mute"){std::vector<std::string> ids;bool all=true;for(const auto* s:SpecsFor(arg(3))){ids.push_back(s->id);if(!g_track.data.muted.count(s->id))all=false;}
        const std::string how=arg(4);const bool on=how=="on"||(how!="off"&&!all);for(const auto& id:ids){if(on)g_track.data.muted.insert(id);else g_track.data.muted.erase(id);}}
    else if(op=="group"){std::vector<std::string> ids;bool all=true;for(const auto* s:SpecsFor(arg(3))){ids.push_back(s->id);if(!g_track.data.armed.count(s->id))all=false;}for(const auto& id:ids){if(all)g_track.data.armed.erase(id);else g_track.data.armed.insert(id);}}
    else if(op=="add"){BaselineReader base;g_track.selected.clear();for(const auto& id:g_track.data.armed){const auto* s=FindCatalogSpec(id);if(s){int k=g_track.Put(*s,tick,Editable(*s,tick,base));if(k)g_track.selected.insert(k);}}}
    else if(op=="set"||op=="graphadd"){const auto* s=FindCatalogSpec(arg(3));
        // A scene object's row (listed before it is animated) keys on its first value edit: dragging
        // or typing its number arms that row and keys it at the playhead, like the camera's rows.
        int editObject=0,editChannel=0;if(s&&Rig::ParseChannelId(s->id,editObject,editChannel))g_track.data.armed.insert(s->id);
        if(s&&(g_track.data.armed.count(s->id)||op=="graphadd")){BaselineReader base;Value v=op=="set"?ParseValue(*s,argc,args,4):Editable(*s,Number(arg(4)),base);const double at=op=="set"?tick:std::round(Number(arg(4)));const int before=g_track.data.nextId;int k=g_track.Put(*s,at,v);
        // A value edit re-keys the key under the playhead; it only makes a NEW key when the playhead
        // is on a tick without one. Logged per edit so "it made a second key next to mine" shows
        // which tick the playhead actually held (TimelinePlayhead.h keeps it on a jumped-to key).
        if(MvmDebugLog_Active()){static unsigned n=0;const bool added=g_track.data.nextId!=before;if(added||(n++%8)==0)MvmDebugLog_Linef("scenekeys.set","%s %s tick=%.0f key=%d %s playhead=%.2f scrubbing=%d",op.c_str(),s->id.c_str(),at,k,added?"new":"rekey",TimelinePlayhead_Tick(),TimelinePlayhead_Scrubbing()?1:0);}
        if(k){g_track.selected={k};g_error.clear();if(s->type==ChannelType::SkyId)PrepareAssets();}else g_error="Invalid value for "+s->label;}}
    else if(op=="delsel")g_track.DeleteSelected();
    // clear <all | family.groupId | fieldId>. It DISARMS as well as deleting the keys, because the
    // Scene Keys inspector is an on/off selector: a property left armed with its keys gone would
    // still hold a strip in the graph while its row reads "off".
    else if(op=="clear"){const std::string target=arg(3);
        for(const auto* s:SpecsFor(target)){g_track.data.fields.erase(s->id);g_track.data.armed.erase(s->id);g_track.data.muted.erase(s->id);}
        g_track.selected.clear();++g_track.revision;}
    else if(op=="macro") {
        const std::string name=arg(3);const std::vector<std::string> names={"dawn","day","golden","dusk","night","moonlit"};
        auto n=std::find(names.begin(),names.end(),name);if(n!=names.end()){size_t i=n-names.begin();
            const double exposure[]={.65,1,.8,.45,.12,.25}, elevation[]={8,40,12,2,-20,-8}, yaw[]={70,135,240,270,300,320};
            const double hours[]={6.5,12,17,17.9,22,0};
            const double fog[]={.3,.05,.2,.35,.45,.3};const std::vector<double> colors[]={{255,180,140},{255,245,230},{255,185,95},{185,150,220},{90,115,190},{155,190,255}};
            const std::map<std::string,Value> values={{"exposure",{{exposure[i]}, {}}},{"lightColor",{colors[i],{}}},{"lightAmount",{{.8},{}}},
                {"sunPositionOverride",{{1},{}}},{"sunPosition.yaw",{{yaw[i]}, {}}},{"sunPosition.pitch",{{elevation[i]}, {}}},
                {"rt.time",{{hours[i]}, {}}},{"env.fogDensity",{{fog[i]}, {}}},
                {"skyTint",{{1},{}}},{"skyColor",{{colors[i][0],colors[i][1],colors[i][2],255},{}}},{"env.saturation",{{i<3?1.05:.8},{}}}};
            g_track.selected.clear();for(const auto& v:values){auto s=FindCatalogSpec(v.first);if(s){g_track.data.armed.insert(s->id);int k=g_track.Put(*s,tick,v.second);if(k)g_track.selected.insert(k);}}
        }
    }
    RefreshAuto();
    if(!g_gesture&&g_track.EndEdit())MarkDirty();
    // A property switched on here has to show. The env.* channels (sun, fog, clouds, grading...) only
    // render while the Environment scene is on, so turning one on turns the Environment on with it;
    // a time-of-day look keyed with the Environment off used to change nothing on screen.
    if(op!="status"&&!Environment::SceneEnabled())
        for(const auto& id:g_track.data.armed)
            // Foliage wind is CONFIG > EFFECTS' props wind (props.wind), not an Environment pass.
            if(id.rfind("env.",0)==0&&id!="env.enabled"&&id!="env.foliageWind"){
                if(g_pEngineToClient)g_pEngineToClient->ExecuteClientCmd(0,"mirv_filmmaker environment on",true);
                MvmDebugLog_LinefAlways("scenekeys","%s turned the Environment on for %s",op.c_str(),id.c_str());
                break;
            }
    // The same for the lens: a depth-of-field or flare property keyed with that effect off changed nothing.
    if(op!="status")EnableKeyedEffects(op.c_str());
}
} // namespace Filmmaker
