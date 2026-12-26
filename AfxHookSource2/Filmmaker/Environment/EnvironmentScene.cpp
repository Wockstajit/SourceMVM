#include "../World/WorldTransient.h"
#define NOMINMAX
#include "EnvironmentScene.h"
#include "EnvironmentGroundFog.h"
#include "EnvironmentGameTextures.h"
#include "EnvironmentTumbleweeds.h"
#include "EnvironmentReflectionProbes.h"
#include "EnvironmentWindFluid.h"
#include "EnvironmentWeatherCover.h"
#include "EnvironmentWeatherMath.h"
#include "MapCollisionGrid.h"
#include <unordered_map>
#include "EnvironmentGltfMath.h"
#include "EnvironmentVfxLighting.h"
#include "EnvironmentParticleShadows.h"
#include "../../SceneSystem.h"
#include "../Relight/RelightStainedGlass.h"
#include "EnvironmentPersistenceMath.h"
#include "EnvironmentCoatingMath.h"
#include "EnvironmentRender.h"
#include "EnvironmentNativeMaterial.h" // NativeExposureScale
#include "EnvironmentNativeWater.h"
#include "EnvironmentNativeRain.h"
#include "EnvironmentNativeFog.h"
#include "EnvironmentRayProbe.h"
#include "EnvironmentRaySun.h"
#include "EnvironmentGizmoMath.h"
#include "../Ui/Host/NativeUiHost.h" // NativeUi_ConfigUp
#include "EnvironmentBakedLighting.h"
#include "EnvironmentOcclusion.h"
#include "../AltEnvironment/AltEnvironment.h" // WorldMoved: the map data no longer matches the world
#include "EnvironmentSurfaceMath.h"
#include "../Config/FilmmakerSettingsStore.h"
#include "../Config/EffectsPersistence.h"
#include "../Debug/MvmDebugLog.h"
#include "../Movie/CameraBridge.h"
#include "../Movie/SceneRig.h"          // scene object rigs: attached and keyed object poses
#include "../Movie/SceneRigMath.h"      // Rig::PoseChannel
#include "../Movie/SceneRigTransient.h" // where the rig put each object this frame
#include "../Cosmetics/CosmeticEntityAccess.h" // CosmeticEntFromIndex: pawn origins for the coating actors
#include "../Movie/ModelPoseAccess.h"          // a pawn's world bones: where its feet are
#include "../Movie/RagdollBodies.h"            // ClientRagdollOf: the entity that carries a corpse's pose
#include "../../ClientEntitySystem.h"      // GetHighestEntityIndex, CEntityInstance
#include "../../SchemaSystem.h"          // g_clientDllOffsets: smoke detonation positions
#include "../Platform/JsonBuilder.h"
#include "../Platform/JsonParser.h"
#include "../Platform/AsyncDurableWriter.h"
#include "../Panorama/PanoramaPerfProbe.h"
#include "../MapData/MapExtract.h"
#include "../Relight/Relight.h"
#include "../Relight/RelightEnvironmentMath.h"
#include "../Relight/RelightLightEditor.h"
#include "../Heatmap/RoundHeatmap.h"
#include "../Relight/RelightClusterMath.h"
#include "../World/AutoExposure.h"
#include "../World/NightMode.h"
#include "../../hlaeFolder.h"
#include "../../MirvTime.h"
#include "../../RenderSystemDX11Hooks.h"
#include "../Props/SceneUndoClock.h"
bool AfxStreams_IsRcording(); // RenderSystemDX11Hooks: a recording is running
#include "../../../Shared/AfxConsole.h"
#include "../../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"
#include <cstdio>
#include <cstring>
#include <Windows.h>
#include <shellapi.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <mutex>
#include <future>
#include <chrono>
#include <memory>
#include <cstdlib>

extern SOURCESDK::CS2::ISource2EngineToClient *g_pEngineToClient;
namespace Filmmaker::Relight {
// Only the verified stained-glass family loses baked emission. Lamps and screens retain it.
namespace {
struct GlassMaterialSnapshot {float brightness;};
std::map<std::pair<CMaterial2*,std::string>,GlassMaterialSnapshot> glassMaterials;
uint64_t g_lastGlassMaterialCount = ~0ull;
bool g_lastGlassOwned = false;
int WriteGlassBrightness(float* parameter,float desired,float* original) {
    __try {if(original)*original=*parameter; if(*parameter==desired)return 0; *parameter=desired;return 1;}
    __except(EXCEPTION_EXECUTE_HANDLER){return -1;}
}
}
void UpdateStainedGlassMaterials(bool owned) {
    if(!owned&&glassMaterials.empty()){g_lastGlassOwned=false;g_lastGlassMaterialCount=~0ull;return;}
    // Discover late-loaded materials without updating GPU state when the value is unchanged.
    static ULONGLONG last=0;const auto now=GetTickCount64();
    if(owned&&g_lastGlassOwned&&now-last<500)return;
    GetMaterialsArrayResult materials{};if(!g_pCResourceSystem)return;
    g_pCResourceSystem->GetMaterials(&materials);
    if(owned&&g_lastGlassOwned&&materials.count==g_lastGlassMaterialCount){last=now;return;}
    last=now;
    for(uint64_t i=0;i<materials.count;++i){
        auto slot=materials.pArrMaterials[i];if(!slot||uintptr_t(slot)==~uintptr_t(0))continue;
        auto material=*slot;if(!material||uintptr_t(material)==~uintptr_t(0))continue;
        char name[512]{};if(!SceneSystem_MaterialName(material,name,sizeof(name)))continue;
        if(!std::strstr(name,"glass_stained"))continue;
        // Brightness is an exposure value: zero still emits. Scale zero removes emission.
        bool materialChanged=false;
        for(const char* property:{"g_flSelfIllumBrightness","g_flSelfIllumScale"}){
            float* parameter=SceneSystem_FindMaterialParam(material,property);if(!parameter)continue;
            const auto key=std::make_pair(material,std::string(name)+":"+property);auto found=glassMaterials.find(key);
            float original=0;if(!owned&&found==glassMaterials.end())continue;
            const float desired=owned?0:found->second.brightness;
            const int changed=WriteGlassBrightness(parameter,desired,found==glassMaterials.end()?&original:nullptr);
            if(changed>=0&&owned&&found==glassMaterials.end())glassMaterials.emplace(key,GlassMaterialSnapshot{original});
            if(changed>0){materialChanged=true;
                if(MvmDebugLog_Active())MvmDebugLog_LinefAlways("relight.glass.material","material=%s property=%s pointer=%p parameter=%p value=%g owned=%u",name,property,material,parameter,desired,unsigned(owned));}
        }
        if(materialChanged)SceneSystem_UpdateMaterial(material);
    }
    if(!owned){glassMaterials.clear();g_lastGlassOwned=false;g_lastGlassMaterialCount=~0ull;}
    else{g_lastGlassOwned=true;g_lastGlassMaterialCount=materials.count;}
}
void ResetStainedGlassMaterials(){UpdateStainedGlassMaterials(false);glassMaterials.clear();g_lastGlassOwned=false;g_lastGlassMaterialCount=~0ull;}
}
namespace Filmmaker::Environment {
namespace {
std::mutex g_mutex, g_statusMutex;
Scene g_scene;
WorldLook g_liveWorld=DefaultWorldLook();
LightingProof g_proof;
std::vector<Scene> g_undo;
std::vector<uint64_t> g_undoStamps; // SceneUndoClock stamp of each g_undo entry (same order)
ULONGLONG g_lastRemember = 0;
void PushUndoScene(Scene before) {
    g_undo.push_back(std::move(before));
    g_undoStamps.push_back(NextSceneUndoStamp());
    if (g_undo.size() > 32) { g_undo.erase(g_undo.begin()); g_undoStamps.erase(g_undoStamps.begin()); }
}
std::map<std::string, std::shared_ptr<const Mesh>> g_meshes;
std::vector<std::string> g_presets, g_assets, g_textures;
std::map<std::string,std::weak_ptr<const MaterialImage>> g_images;
std::string g_message = "Choose weather, or add a prop or light.", g_savedName, g_savedJson,
            g_status = "Waiting for scene";
int g_selected = 0, g_editing = 0;
GizmoDrag g_drag;
Scene g_dragBefore;
Matrix g_gizmoProjection{};
unsigned g_editRevision = 0;
SceneSaveQueue g_autosave;
std::map<std::string,SceneSaveQueue> g_unsavedMaps;
bool g_restoreAutosave = true;
SceneRestoreGate g_restoreGate;
bool g_restoreSettling = false;
uint64_t g_restoreFirstPresent = 0;
std::string g_restoreMap;
ULONGLONG g_nextAutosavePoll = 0;
// Keep between demos OFF skipped this map's restore: the periodic poll must not write the default
// scene over the map's file. It also carries the EFFECTS tab's world look, which settles on its own
// for a while after a level load, so "unchanged" cannot be judged by comparing snapshots. Only an
// actual edit (AdoptValidatedScene, QueueCommittedScene) lifts it.
bool g_autosaveQuiet = false;
bool g_autosaveEditPending = false; // coalesced edit flag observed on 250ms poll or flush
std::mutex g_autosaveErrorMutex;
std::string g_autosaveLastError;
// Saves run on the writer thread after the queue counts them as done. One that fails lands here
// (g_autosaveErrorMutex) and RequeueFailedAutosaves gives it back, unless a newer save of the same
// map has been handed over since.
struct FailedAutosave { uint64_t ticket = 0; std::string bytes; };
std::map<std::string,FailedAutosave> g_failedAutosaves;
std::map<std::string,uint64_t> g_autosaveTickets; // the newest save handed over, per map
uint64_t g_nextAutosaveTicket = 0;
std::string g_mapDataDemandMap;
std::string g_loadedOcclusionMap;
std::string g_cacheCheckMap;
bool g_cacheCheckCurrent = false;
bool g_cacheCheckValid = false;
std::string g_autosaveFileMap;
bool g_autosaveFileExists = false;
thread_local bool g_suppressMapDataDemand = false;
std::string g_stainedGlassMap;
uint64_t g_stainedGlassGen = 0;
bool g_stainedGlassActive = false;
uint64_t g_sceneGeneration = 1;
unsigned long long g_draws = 0;
bool g_scanned = false;
Vec3 g_camera, g_forward{1, 0, 0}, g_angles;
bool g_cameraValid = false;
std::filesystem::path Root() {
    return std::filesystem::path(GetHlaeRoamingAppDataFolderW()) / L"source_mvm" / L"environment";
}
std::filesystem::path RestoringMarker(const std::string& map) {
    return Root()/"autosaves"/(map+".restoring");
}
std::string CurrentMap() {
    const char *p = g_pEngineToClient ? g_pEngineToClient->GetLevelNameShort() : nullptr;
    return p ? p : "";
}
void Scan() {
    g_presets.clear();
    g_assets.clear();
    g_textures.clear();
    for (auto folder : {"presets", "meshes", "textures"}) {
        auto dir = Root() / folder;
        std::filesystem::create_directories(dir);
        for (auto &item : std::filesystem::directory_iterator(dir))
            if (item.is_regular_file()) {
                const auto stem = item.path().stem().u8string();   // UTF-8, never the ANSI code page
                const std::string name(stem.begin(), stem.end());
                auto ext = item.path().extension().string();
                if (std::string(folder) == "presets" ? ValidPresetName(name) : ValidName(name)) {
                    if (ext == ".json" && std::string(folder) == "presets")
                        g_presets.push_back(name);
                    if (ext == ".png" && std::string(folder) == "textures") g_textures.push_back(name);
                    // Your meshes: OBJ, and glTF (.glb or .gltf) with textures and animations.
                    std::string lower = ext;
                    for (char& c : lower) c = char(std::tolower(static_cast<unsigned char>(c)));
                    if ((lower == ".obj" || lower == ".glb" || lower == ".gltf") && std::string(folder) == "meshes" &&
                        std::find(g_assets.begin(), g_assets.end(), name) == g_assets.end())
                        g_assets.push_back(name);
                }
            }
    }
    std::sort(g_presets.begin(), g_presets.end());
    std::sort(g_assets.begin(), g_assets.end());
    std::sort(g_textures.begin(),g_textures.end());
    g_scanned = true;
}
bool ResolveImage(const std::string &name,std::shared_ptr<const MaterialImage> &image,std::string &error){
    image.reset();if(name.empty())return true;
    if(auto cached=g_images[name].lock()){image=cached;return true;}
    auto path=Root()/"textures"/(name+".png");
    if(!std::filesystem::exists(path)||std::filesystem::file_size(path)>16*1024*1024){error="Missing or oversized texture: "+name;return false;}
    auto loaded=std::make_shared<MaterialImage>();if(!LoadMaterialImage(path.wstring(),*loaded,error)){error=name+": "+error;return false;}
    size_t resident=loaded->rgba.size();for(auto it=g_images.begin();it!=g_images.end();)if(auto active=it->second.lock()){resident+=active->rgba.size();++it;}else it=g_images.erase(it);
    if(resident>256*1024*1024){error="Texture cache exceeds 256 MB including undo references";return false;}
    image=loaded;g_images[name]=loaded;return true;
}
bool Resolve(Scene &s, std::string &error) {
    for (auto &o : s.objects)
        if (o.IsProp()) {
            if(!ResolveImage(o.material.albedoTexture,o.material.albedoImage,error)||
               !ResolveImage(o.material.normalTexture,o.material.normalImage,error)||
               !ResolveImage(o.material.roughnessTexture,o.material.roughnessImage,error))return false;
            std::string key = o.kind == "obj" ? "obj:" + o.asset : o.kind;
            auto found = g_meshes.find(key);
            if (found != g_meshes.end()) {
                o.mesh = found->second;
                continue;
            }
            std::shared_ptr<const Mesh> mesh;
            if (o.kind == "obj") {
                // A user mesh is named without its extension: an OBJ first, then a GLB / glTF.
                auto meshes = Root() / "meshes";
                auto loaded = std::make_shared<Mesh>();
                if (std::filesystem::exists(meshes / (o.asset + ".obj"))) {
                    auto path = meshes / (o.asset + ".obj");
                    if (std::filesystem::file_size(path) > 16 * 1024 * 1024) {
                        error = "Missing or oversized mesh: " + o.asset;
                        return false;
                    }
                    std::ifstream file(path);
                    if (!file || !LoadObj(file, *loaded, error)) {
                        error = o.asset + ": " + error;
                        return false;
                    }
                } else {
                    auto path = meshes / (o.asset + ".glb");
                    if (!std::filesystem::exists(path)) path = meshes / (o.asset + ".gltf");
                    if (!std::filesystem::exists(path)) {
                        error = "Missing mesh: " + o.asset;
                        return false;
                    }
                    if (!LoadGltfMesh(path, *loaded, error)) {
                        error = o.asset + ": " + error;
                        return false;
                    }
                }
                mesh = loaded;
            } else
                mesh = Primitive(o.kind);
            if (!mesh || mesh->vertices.empty()) {
                error = "Empty mesh: " + key;
                return false;
            }
            g_meshes[key] = mesh;
            o.mesh = mesh;
        }
    return true;
}
bool AtomicReplace(const std::filesystem::path& path, const std::string& bytes, std::string& error) {
    auto temporary = path; temporary += L".tmp";
    HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) { error="Could not open scene save: "+std::to_string(GetLastError()); return false; }
    DWORD written=0;
    bool ok=bytes.size()<=MAXDWORD && WriteFile(file,bytes.data(),DWORD(bytes.size()),&written,nullptr) &&
            written==bytes.size() && FlushFileBuffers(file);
    DWORD code=ok?ERROR_SUCCESS:GetLastError();
    CloseHandle(file);
    if (ok) { ok=MoveFileExW(temporary.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=FALSE; code=GetLastError(); }
    if (!ok) error="Could not commit scene save: "+std::to_string(code);
    return ok;
}
bool AtomicSave(const std::filesystem::path &path, const std::string &bytes, std::string &error) {
    std::filesystem::create_directories(path.parent_path());
    if (std::filesystem::exists(path) && std::filesystem::file_size(path)<=1024*1024) {
        std::ifstream old(path,std::ios::binary);
        std::string previous((std::istreambuf_iterator<char>(old)),{});
        Scene validated; std::string validationError;
        // A corrupt primary must never overwrite the last valid recovery copy.
        if (!old.bad() && ParseScene(previous,validated,validationError)) {
            auto backup=path; backup+=L".bak";
            if (!AtomicReplace(backup,previous,error)) return false;
        }
    }
    return AtomicReplace(path,bytes,error);
}
Scene LiveScene() {
    Scene scene = g_scene;
    // Scene snapshots drive autosave, presets and undo. Temporary eggs are only render state.
    scene.world = CaptureWorldLook(WorldLookCapture::User);
    return scene;
}
bool IsSceneMap(const std::string& map) {
    return ValidName(map) && map.rfind("ui_", 0) != 0 && map.rfind("ui/", 0) != 0;
}
void SaveQueuedScene(SceneSaveQueue &queue,uint64_t now,bool force) {
    if(!queue.Due(now,force))return;
    const std::filesystem::path targetPath = Root()/"autosaves"/(queue.map+".json");
    std::wstring key = targetPath.wstring();
    std::string bytes = queue.pending;
    std::string mapCopy = queue.map;
    const uint64_t gen = g_sceneGeneration;
    const uint64_t ticket = ++g_nextAutosaveTicket;
    g_autosaveTickets[queue.map] = ticket;
    queue.Complete(true,now);
    AsyncDurableWriter_EnqueueRetry(std::move(key), [targetPath, bytes = std::move(bytes), mapCopy = std::move(mapCopy), gen, ticket]() {
        std::string error;
        bool saved = false;
        try { saved = AtomicSave(targetPath, bytes, error); }
        catch (const std::exception& e) { error = e.what(); }
        MvmDebugLog_LinefAlways("environment.autosave","map=%s saved=%d generation=%llu error=%s",
            mapCopy.c_str(),int(saved),gen,error.c_str());
        std::lock_guard<std::mutex> errLock(g_autosaveErrorMutex);
        if(saved) g_failedAutosaves.erase(mapCopy);
        else {
            g_autosaveLastError = "Lighting autosave failed: " + error;
            g_failedAutosaves[mapCopy] = {ticket, bytes};
        }
        return saved;
    });
}
void RequeueFailedAutosaves(uint64_t now) {
    std::map<std::string,FailedAutosave> failed;
    {
        std::lock_guard<std::mutex> errLock(g_autosaveErrorMutex);
        failed.swap(g_failedAutosaves);
    }
    for(const auto& [map,save]:failed) {
        const auto newest=g_autosaveTickets.find(map);
        if(newest==g_autosaveTickets.end() || newest->second!=save.ticket)continue;
        if(map==g_autosave.map) { g_autosave.Requeue(save.bytes,now); continue; }
        SceneSaveQueue& queue=g_unsavedMaps[map];
        if(queue.map.empty())queue.Bind(map);
        queue.Requeue(save.bytes,now);
    }
}
void ObservePendingEditLocked(uint64_t now) {
    if (!g_autosaveEditPending || g_drag.active) return;
    g_autosaveEditPending = false;
    Scene committed = LiveScene();
    if (committed.map.empty()) committed.map = CurrentMap();
    if (!IsSceneMap(committed.map)) return;
    if (g_autosave.map != committed.map) {
        for (auto it = g_unsavedMaps.begin(); it != g_unsavedMaps.end();) {
            SaveQueuedScene(it->second, now, true);
            if (!it->second.dirty) it = g_unsavedMaps.erase(it); else ++it;
        }
        SaveQueuedScene(g_autosave, now, true);
        BindSceneSaveQueue(g_autosave, g_unsavedMaps, committed.map);
    }
    g_autosave.Observe(SerializeScene(committed), now);
}
void FlushAutosave(bool force) {
    const auto now=GetTickCount64();
    RequeueFailedAutosaves(now);
    if (force) ObservePendingEditLocked(now);
    for(auto it=g_unsavedMaps.begin();it!=g_unsavedMaps.end();){
        SaveQueuedScene(it->second,now,force);
        if(!it->second.dirty)it=g_unsavedMaps.erase(it);else ++it;
    }
    SaveQueuedScene(g_autosave,now,force);
}
void BindAutosave(const std::string& map) {
    // A failed disk write must survive leaving the map, including repeated switches.
    BindSceneSaveQueue(g_autosave,g_unsavedMaps,map);
}
bool ValidateScene(Scene &s, std::string &error) {
    auto fail = [&](const std::string &msg) { error = msg; return false; };
    auto checkNum = [&](float n, float lo, float hi, const char *key) {
        if (!std::isfinite(n) || n < lo || n > hi) { error = std::string("Out of range: ") + key; return false; }
        return true;
    };
    auto checkVec = [&](const Vec3 &v, float lo, float hi, const char *key) {
        if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z) ||
            v.x < lo || v.x > hi || v.y < lo || v.y > hi || v.z < lo || v.z > hi) {
            error = std::string("Invalid vector: ") + key;
            return false;
        }
        return true;
    };
    for (int i = 0; i < ClimateCount; ++i)
        if (!ClimateValueValid(i, s.climate.values[i]))
            return fail(std::string("Invalid climate value: ") + ClimateSpecs()[i].key);
    s.climate[CL_ssr] = 0;
    s.climate[CL_gi] = 0;
    if (s.map.size() > 128) return fail("Invalid map name");
    if (!checkNum(s.exposure, .05f, 4.f, "exposure") || !checkNum(s.ambient, 0.f, 2.f, "ambient") ||
        !checkVec(s.fogColor, 0.f, 1.f, "fogColor") || !checkVec(s.tint, 0.f, 1.f, "tint"))
        return false;
    if (s.held.size() > size_t(ClimateCount) + 1) return fail("Invalid held values");
    for (const auto &h : s.held) {
        if (h.first == HeldWeatherTypeKey()) {
            if (!std::isfinite(h.second) || h.second < 0.f || h.second > 7.f || std::floor(h.second) != h.second)
                return fail("Invalid held weather type");
        } else {
            int field = -1;
            for (int i = 0; i < ClimateCount; ++i)
                if (h.first == ClimateSpecs()[i].key) { field = i; break; }
            if (!ClimateValueValid(field, h.second)) return fail("Invalid held value: " + h.first);
        }
    }
    const auto &w = s.weather;
    if (w.type < 0 || w.type > 7) return fail("Expected bounded integer: type");
    if (w.count < 0 || w.count > 6000) return fail("Expected bounded integer: count");
    if (w.seed < 0 || w.seed > 65535) return fail("Expected bounded integer: seed");
    if (!checkNum(w.radius, 64.f, 4096.f, "radius") || !checkNum(w.height, 64.f, 4096.f, "height") ||
        !checkNum(w.speed, 0.f, 1500.f, "speed") || !checkNum(w.size, .1f, 12.f, "size") ||
        !checkNum(w.windX, -1000.f, 1000.f, "windX") || !checkNum(w.windY, -1000.f, 1000.f, "windY") ||
        !checkVec(w.center, -32768.f, 32768.f, "center") || !checkVec(w.color, 0.f, 1.f, "color"))
        return false;
    if (s.objects.size() > 80) return fail("Scene exceeds object limit");
    std::set<int> ids;
    int lights = 0, props = 0, cameras = 0, shadowLights = 0;
    int nextId = 1;
    for (auto &o : s.objects) {
        if (o.id < 1 || o.id > 1000000) return fail("Expected bounded integer: id");
        if (!ids.insert(o.id).second) return fail("Duplicate object ID");
        if (o.kind != "box" && o.kind != "sphere" && o.kind != "cylinder" && o.kind != "beveledbox" && o.kind != "obj" &&
            !o.IsLight() && !o.IsCamera())
            return fail("Unknown object kind");
        if (o.kind == "obj" && !ValidName(o.asset)) return fail("Invalid mesh asset name");
        if (o.IsLight()) ++lights;
        else if (o.IsCamera()) ++cameras;
        else ++props;
        if (!checkVec(o.position, -32768.f, 32768.f, "position") ||
            !checkVec(o.angles, -360.f, 360.f, "angles") ||
            !checkVec(o.scale, .1f, 2048.f, "scale") ||
            !checkVec(o.color, 0.f, 1.f, "color") ||
            !checkNum(o.intensity, 0.f, 8.f, "intensity") ||
            !checkNum(o.range, 16.f, 4096.f, "range") ||
            !checkNum(o.cone, 5.f, 170.f, "cone"))
            return false;
        const auto &st = o.studio;
        if (!checkNum(st.width, 1.f, 1024.f, "width") || !checkNum(st.height, 1.f, 1024.f, "height") ||
            !checkNum(st.sourceRadius, 0.f, 64.f, "sourceRadius") ||
            st.pattern < 0 || st.pattern > 4 || st.profile < 0 || st.profile > 3 || st.cue < 0 || st.cue > 4 ||
            !checkNum(st.patternScale, .1f, 32.f, "patternScale") || !checkNum(st.rate, 0.f, 20.f, "rate") ||
            !checkNum(st.amount, 0.f, 1.f, "amount") || !checkNum(st.phase, 0.f, 1.f, "phase"))
            return fail("Out of range: studio light");
        if (o.kind == "point" && (st.pattern || st.profile))
            return fail("Projectors and directional profiles require a spot or area light");
        const auto &m = o.material;
        if (!checkNum(m.roughness, .05f, 1.f, "roughness") || !checkNum(m.metallic, 0.f, 1.f, "metallic") ||
            !checkNum(m.coat, 0.f, 1.f, "coat") || !checkNum(m.coatRoughness, .05f, 1.f, "coatRoughness") ||
            !checkNum(m.anisotropy, -.9f, .9f, "anisotropy") || !checkNum(m.emission, 0.f, 16.f, "emission") ||
            !checkNum(m.normalStrength, 0.f, 4.f, "normalStrength") || !checkNum(m.uvScale, .01f, 100.f, "uvScale"))
            return false;
        for (const auto *tex : {&m.albedoTexture, &m.normalTexture, &m.roughnessTexture})
            if (!tex->empty() && !ValidName(*tex)) return fail("Invalid texture asset name");
        if (!o.IsProp() && (!o.cameraVisible || m.enabled))
            return fail("Surface material and camera visibility belong to props");
        if (o.group.size() > 40) return fail("Group names are at most 40 characters");
        if (o.clip.size() > 128) return fail("Clip names are at most 128 characters");
        o.clipSpeed = std::clamp(o.clipSpeed, -4.f, 4.f);
        if (o.IsCamera() && !checkNum(o.fov, 1.f, 179.f, "fov")) return false;
        if (o.shadows && !o.IsLight()) return fail("Shadow enable belongs to lights");
        if (o.shadows) ++shadowLights;
        nextId = (std::max)(nextId, o.id + 1);
    }
    if (lights > 16 || props > 64 || cameras > 16)
        return fail("Maximum 16 lights, 64 props and 16 cameras");
    if (shadowLights > 4)
        return fail("Maximum four shadow-casting added lights; disable shadows on another light first");
    if (s.nextObjectId < 1 || s.nextObjectId > 1000001) return fail("Invalid next object ID");
    s.nextObjectId = (std::max)(s.nextObjectId, nextId);
    error.clear();
    return true;
}
bool MapCacheIsWarmLocked(const std::string &map) {
    if (g_cacheCheckValid && g_cacheCheckMap == map) return g_cacheCheckCurrent;
    g_cacheCheckMap = map;
    g_cacheCheckCurrent = MapData::CacheCurrent(MapData::CacheManifestPath(MapDataFolder(), map), map);
    g_cacheCheckValid = true;
    return g_cacheCheckCurrent;
}
bool HasSavedAutosaveLocked(const std::string &map) {
    if (g_autosaveFileMap == map) return g_autosaveFileExists;
    g_autosaveFileMap = map;
    std::error_code ec;
    const auto dir = Root() / "autosaves";
    g_autosaveFileExists = std::filesystem::exists(dir / (map + ".json"), ec) ||
                           std::filesystem::exists(dir / (map + ".json.bak"), ec);
    return g_autosaveFileExists;
}

void QueueCommittedScene() {
    if (g_drag.active) return;
    g_autosaveQuiet = false;
    g_autosaveEditPending = true;
}
void UpdateAutosave(const std::string& map) {
    {
        std::lock_guard<std::mutex> errLock(g_autosaveErrorMutex);
        if (!g_autosaveLastError.empty()) {
            g_message = std::move(g_autosaveLastError);
            g_autosaveLastError.clear();
        }
    }
    if (map != g_autosave.map) {
        FlushAutosave(true);
        BindAutosave(IsSceneMap(map) ? map : "");
        g_restoreAutosave = true;
        g_autosaveQuiet = false;
        g_restoreGate.Reset();
    }
    if (!IsSceneMap(map)) {FlushAutosave(false);return;}
    // Restore-loop guard. A saved scene that freezes the GPU (bounce steps 3 on a large map: three
    // minutes frozen, user report 2026-10-13) froze it again on every load, so the demo could not
    // be opened. <map>.restoring is written before a restore and removed once the game has drawn
    // kRestoreSettleFrames frames with it; frames, not seconds, because a frozen game still ages.
    constexpr int kRestoreSettleFrames = 600;
    const auto presents = RenderCompletedPresents();
    if (g_restoreSettling && (g_restoreMap != map ||
        (presents >= g_restoreFirstPresent && presents - g_restoreFirstPresent >= kRestoreSettleFrames))) {
        std::error_code ec;
        std::filesystem::remove(RestoringMarker(g_restoreMap), ec);
        g_restoreSettling = false;
    }
    if (g_restoreAutosave && !EffectsPersistence_Keep("effects")) {
        // Keep between demos OFF: this demo starts from the defaults (OnLevelInit emptied the scene),
        // so the map's saved scene is not applied. Its FILE stays as it is until the user edits here:
        // the queue is bound to the empty scene, which therefore never reads as an edit. Restoring
        // anyway, as this used to, made the switch do nothing, and an edit made before the restore
        // landed saved the empty scene over the map's file.
        g_restoreAutosave = false;
        ++g_sceneGeneration; SceneRig_CancelCameraRides();
        FlushAutosave(true); // a pending write from before the demo change still lands
        Scene initial = LiveScene(); initial.map = map;
        g_autosave.Bind(map, SerializeScene(initial));
        g_autosaveQuiet = true;
        MvmDebugLog_LinefAlways("environment.autosave", "restore skipped map=%s (keep between demos off)", map.c_str());
    }
    if (g_restoreAutosave) {
        // Surface objects need map geometry before they can be resolved. Never
        // overwrite edits made while waiting: RunCommand cancels this restore.
        if (!g_restoreGate.Ready(g_cameraValid && !MapOcclusionPreparing(), presents, GetTickCount64())) return;
        MvmDebugLog_LinefAlways("environment.autosave", "restore ready map=%s presents=%llu bufferMs=%llu",
            map.c_str(), presents - g_restoreGate.firstPresent, GetTickCount64() - g_restoreGate.startedAt);
        g_restoreAutosave = false;
        std::string error;
        bool restored = false;
        {
            std::error_code ec;
            if (std::filesystem::exists(RestoringMarker(map), ec)) {
                // The last restore never settled: set its scene aside instead of applying it again.
                const auto saved = Root()/"autosaves"/(map+".json");
                std::filesystem::rename(saved, Root()/"autosaves"/(map+".json.held"), ec);
                std::filesystem::remove(Root()/"autosaves"/(map+".json.bak"), ec);
                std::filesystem::remove(RestoringMarker(map), ec);
                g_autosave.dirty = false;
                g_message = "Saved lighting for " + map + " was not applied: the game stopped responding after it "
                    "was last applied. It was kept as " + map + ".json.held in the lighting folder.";
                MvmDebugLog_LinefAlways("environment.autosave", "restore held map=%s (previous restore never settled)", map.c_str());
                Scene initial = LiveScene(); initial.map = map;
                g_autosave.Bind(map, SerializeScene(initial));
                return;
            }
        }
        // Arm the crash guard before resolving assets or applying engine materials.
        // A crash inside those operations must leave evidence for the next launch.
        auto armRestore = [&]() {
            std::error_code ec;
            std::filesystem::create_directories(Root()/"autosaves", ec);
            std::ofstream(RestoringMarker(map), std::ios::binary | std::ios::trunc) << "restoring\n";
        };
        if(g_autosave.dirty){
            Scene pending;
            if(ParseScene(g_autosave.pending,pending,error)&&pending.map==map){
                armRestore();
                HoldRestoredPasses(pending.climate, pending.weather.type, pending.held);
                if(Resolve(pending,error)&&PrepareWorldLook(pending.world,error)){
                    ApplyWorldLook(pending.world);FilmmakerSettings_AcceptCurrent();
                    g_scene=std::move(pending);++g_sceneGeneration;SceneRig_CancelCameraRides();restored=true;
                    g_message="Recovered environment for "+map+". Effects stay off until you switch them on; their settings are kept.";
                }
            }
        }
        for (const char* suffix : {".json", ".json.bak"}) {
            if(restored)break;
            const auto path = Root()/"autosaves"/(map+suffix);
            try {
                if (!std::filesystem::exists(path)) continue;
                if (std::filesystem::file_size(path) > 1024*1024) { error="Autosave exceeds 1 MB"; continue; }
                std::ifstream file(path, std::ios::binary);
                std::string bytes((std::istreambuf_iterator<char>(file)), {});
                Scene scene;
                if (!ParseScene(bytes, scene, error) || scene.map != map) continue;
                armRestore();
                HoldRestoredPasses(scene.climate, scene.weather.type, scene.held);
                if (!Resolve(scene, error) || !PrepareWorldLook(scene.world, error)) continue;
                ApplyWorldLook(scene.world);
                FilmmakerSettings_AcceptCurrent();
                g_scene = std::move(scene);
                ++g_sceneGeneration; SceneRig_CancelCameraRides();
                restored = true;
                g_message = "Restored environment for " + map + ". Effects stay off until you switch them on; their settings are kept.";
                break;
            } catch (const std::exception& e) { error=e.what(); }
        }
        if (restored) {
            g_restoreSettling = true;
            g_restoreFirstPresent = RenderCompletedPresents();
            g_restoreMap = map;
        } else {
            std::error_code ec;
            std::filesystem::remove(RestoringMarker(map), ec);
        }
        // Keep between demos onto a map with no scene of its own: the look carries over, held passes
        // and all, but a scene bound to the old map leaves that map's objects and placed volumes
        // behind. It used to be wiped whole, which is why everything came back off AND unsaved.
        if (!restored && !g_scene.map.empty() && g_scene.map != map) {
            UnbindSceneFromMap(g_scene);
            ++g_sceneGeneration;
        }
        Scene initial = LiveScene(); initial.map = map;
        if(!g_autosave.dirty)g_autosave.Bind(map, SerializeScene(initial));
        MvmDebugLog_LinefAlways("environment.autosave", "restore map=%s success=%d error=%s", map.c_str(), int(restored), error.c_str());
    }
    const auto now = GetTickCount64();
    if ((now >= g_nextAutosavePoll || g_autosaveEditPending) && now >= g_nextAutosavePoll && !g_drag.active && !g_autosaveQuiet) {
        g_nextAutosavePoll = now + 250;
        g_autosaveEditPending = false;
        Scene committed = LiveScene();
        if (committed.map.empty() || committed.map == map) {
            committed.map = map;
            g_autosave.Observe(SerializeScene(committed), now);
        }
    }
    FlushAutosave(false);
}
// A slider drag sends a stream of edits: the ones that follow each other closely are one undo step
// (the scene from before the first of them).
void Remember() {
    const ULONGLONG now = GetTickCount64();
    const bool continuing = !g_undo.empty() && now - g_lastRemember < 600;
    g_lastRemember = now;
    if (continuing) { g_undoStamps.back() = NextSceneUndoStamp(); return; }
    PushUndoScene(LiveScene());
}
// A new object starts `distance` ahead of the view you are looking through -- the camera bridge's,
// the one Props places from. g_camera is whatever camera the Environment last saw render, and a
// preview scene (the Assets turntable) or another pass could leave it anywhere: a light once
// landed across the map. A surface nearer than `distance` stops it just short of the surface.
void Place(Object &o, float distance) {
    double origin[3] = {}, view[3] = {}, fov = 90;
    CameraBridge_GetCurrentCamera(origin, view, fov);
    Vec3 eye{float(origin[0]), float(origin[1]), float(origin[2])};
    Vec3 forward;
    {
        const double pitch = view[0] * 3.14159265358979 / 180.0, yaw = view[1] * 3.14159265358979 / 180.0;
        forward = {float(std::cos(pitch) * std::cos(yaw)), float(std::cos(pitch) * std::sin(yaw)), float(-std::sin(pitch))};
    }
    if (!Finite(eye) || !Finite(forward) || Dot(forward, forward) < .5f) {
        if (!g_cameraValid) throw std::runtime_error("Waiting for a rendered camera");
        eye = g_camera; forward = g_forward;
    }
    float reach = distance;
    if (auto world = MapOcclusion()) {
        SurfaceHit hit;
        if (SurfaceRaycast(*world, eye, forward, distance, hit)) reach = (std::max)(8.f, hit.distance - 16.f);
    }
    o.position = eye + forward * reach;
    if (!o.IsProp())
        o.angles = {float(view[0]), float(view[1]), 0.f};
    if (o.IsCamera())
        o.fov = std::clamp(float(fov), 1.f, 179.f);
}
float Number(const char *value) {
    char *end = nullptr;
    float n = strtof(value, &end);
    if (end == value || *end || !std::isfinite(n))
        throw std::runtime_error("Enter a finite number");
    return n;
}
int Id(const char *value) {
    float n = Number(value);
    if (n < 1 || n > 1000000 || std::floor(n) != n)
        throw std::runtime_error("Invalid object ID");
    return int(n);
}
void SetVector(Vec3 &v, const std::string &key, float n) {
    if (key == "x" || key == "r")
        v.x = n;
    else if (key == "y" || key == "g")
        v.y = n;
    else if (key == "z" || key == "b")
        v.z = n;
    else
        throw std::runtime_error("Unknown vector field");
}
// Never reuses an id (Scene::nextObjectId): rigs key their per-demo data by object id.
int NextId(Scene &s) {
    int id = std::max(1, s.nextObjectId);
    for (auto &o : s.objects)
        id = std::max(id, o.id + 1);
    s.nextObjectId = id + 1;
    return id;
}
// Scene object rigs: a rigged object renders, picks and shows its gizmo where its rig put it this
// frame (SceneRigTransient.h), or not at all while its parent is missing and the policy hides it.
void ApplyRig(Object &o, const RigTransient::State &rig) {
    const auto e = rig.objects.find(o.id);
    if (e == rig.objects.end()) return;
    if (e->second.pose) {
        if (!e->second.visible) { o.enabled = false; return; }
        o.position = {float(e->second.pos[0]), float(e->second.pos[1]), float(e->second.pos[2])};
        o.angles = {float(e->second.ang[0]), float(e->second.ang[1]), float(e->second.ang[2])};
        if (o.IsCamera()) o.fov = float(e->second.fov);
    }
    // Keyed light settings (scene-object-rigs.md): brightness, range, beam angle, emitter size, panel,
    // and its colour (0..255 per channel on the TIMELINE).
    float *light[9] = {&o.intensity, &o.range, &o.cone, &o.studio.sourceRadius, &o.studio.width, &o.studio.height,
                       &o.color.x, &o.color.y, &o.color.z};
    if (o.IsLight())
        for (int i = 0; i < 9; ++i)
            if (e->second.lightMask & (1u << i))
                *light[i] = i >= 6 ? std::clamp(float(e->second.light[i]) / 255.f, 0.f, 1.f) : float(e->second.light[i]);
}
// Lights on the camera (scene-object-rigs.md) ride the view this frame renders from: the pose
// the rig published is in the camera's frame, and the eye and axes here come from the frame's own
// view matrix. The main thread's world pose for them is a frame behind a moving camera path.
void RideFrameView(std::vector<Object> &objects, const RigTransient::State &rig, Vec3 eye, Vec3 forward, Vec3 up) {
    const Rig::Pose view = Rig::ViewPose({eye.x, eye.y, eye.z}, {forward.x, forward.y, forward.z}, {up.x, up.y, up.z});
    for (auto &o : objects) {
        const auto e = rig.objects.find(o.id);
        if (e == rig.objects.end() || !e->second.view || !e->second.visible || !o.enabled) continue;
        Rig::Pose local;
        local.pos = {e->second.viewPos[0], e->second.viewPos[1], e->second.viewPos[2]};
        local.ang = {e->second.viewAng[0], e->second.viewAng[1], e->second.viewAng[2]};
        const Rig::Pose world = Rig::Compose(view, local);
        const Vec3 before = o.position;
        o.position = {float(world.pos.x), float(world.pos.y), float(world.pos.z)};
        o.angles = {float(world.ang.pitch), float(world.ang.yaw), float(world.ang.roll)};
        if (MvmDebugLog_Active()) {
            static ULONGLONG last = 0;
            const ULONGLONG now = GetTickCount64();
            if (now - last >= 1000) {
                last = now;
                MvmDebugLog_Linef("environment.camera.light",
                    "id=%d kind=%s view=%.1f %.1f %.1f / %.2f %.2f %.2f local=%.1f %.1f %.1f light=%.1f %.1f %.1f / %.2f %.2f %.2f mainThread=%.1f %.1f %.1f color=%.2f %.2f %.2f intensity=%.2f range=%.0f cone=%.0f",
                    o.id, o.kind.c_str(), view.pos.x, view.pos.y, view.pos.z, view.ang.pitch, view.ang.yaw, view.ang.roll,
                    local.pos.x, local.pos.y, local.pos.z, o.position.x, o.position.y, o.position.z,
                    o.angles.x, o.angles.y, o.angles.z, before.x, before.y, before.z,
                    o.color.x, o.color.y, o.color.z, o.intensity, o.range, o.cone);
            }
        }
    }
}
bool g_rigDrag = false; // the open gizmo drag moves a rigged object (SceneRig owns its pose)
std::string ObjectName(const Object &o) {
    if (o.IsLight()) return o.kind == "spot" ? "Spot light" : o.kind == "area" ? "Area light" : "Point light";
    if (o.IsCamera()) return "Camera";
    if (o.kind == "obj") return std::filesystem::path(o.asset).stem().string();
    std::string name = o.kind;
    if (!name.empty()) name[0] = char(toupper(static_cast<unsigned char>(name[0])));
    return name;
}
} // namespace
std::filesystem::path MapDataFolder() { return Root() / "occlusion"; }
// The weather's wind as CONFIG shows it: speed and compass direction in degrees, 0..360 (the
// inverse of `weather wind`, which stores x = speed * cos, y = speed * sin).
static std::pair<double, double> WindPolar(double x, double y) {
    const double speed = std::sqrt(x * x + y * y);
    double direction = speed > 0 ? std::atan2(y, x) * 180.0 / 3.14159265358979323846 : 0.0;
    if (direction < 0) direction += 360.0;
    return {speed, direction};
}
// Overlay a copy: CONFIG, undo snapshots and autosaves retain authored values.
static Scene AnimatedScene(Scene scene) {
    const auto rig = RigTransient::Read();
    const auto state = WorldTransient::Read();
    if (rig->objects.empty() && state->fields.empty()) return scene;
    for (auto &o : scene.objects) ApplyRig(o, *rig);
    if (state->fields.empty()) return scene;
    static const auto kClimateEnvKeys = []() {
        std::array<std::string, ClimateCount> keys;
        for (int i = 0; i < ClimateCount; ++i) keys[i] = std::string("env.") + ClimateSpecs()[i].key;
        return keys;
    }();
    static const auto kColourEnvKeys = []() {
        std::vector<std::string> keys;
        const auto &cols = ClimateColours();
        keys.reserve(cols.size());
        for (const auto &k : cols) keys.push_back(std::string("env.") + k.id);
        return keys;
    }();
    auto number = [&](const std::string& id, double base, size_t component = 0) {
        auto f = state->fields.find(id);
        return f != state->fields.end() && component < f->second.size() ? f->second[component] : base;
    };
    for (int i=0;i<ClimateCount;++i) scene.climate.values[i]=float(number(kClimateEnvKeys[i],scene.climate.values[i]));
    // A climate colour keyed as one colour (ClimateColours) writes its three fields.
    const auto &colourSpecs = ClimateColours();
    for (size_t idx = 0; idx < colourSpecs.size(); ++idx) {
        const auto f = state->fields.find(kColourEnvKeys[idx]);
        if (f == state->fields.end() || f->second.size() < 3) continue;
        for (int c = 0; c < 3; ++c) scene.climate.values[colourSpecs[idx].red + c] = ClimateColourFromKey(colourSpecs[idx], c, f->second[c]);
    }
    // Keyed time of day moves both sun and moon. Keyed sun angles do the same through
    // TimeOfDayFromSun, as they do when set through the console.
    auto keyed = [&](ClimateField f) { return state->fields.count(kClimateEnvKeys[f]) != 0; };
    if (keyed(CL_timeOfDay) || keyed(CL_sunPath) || keyed(CL_sunHeight)) ApplyTimeOfDay(scene.climate);
    else if (keyed(CL_sunAzimuth) || keyed(CL_sunElevation)) { TimeOfDayFromSun(scene.climate); ApplyTimeOfDay(scene.climate); }
    static const std::string kEnvEnabled = "env.enabled", kEnvExposure = "env.exposure",
        kEnvFogColor = "env.fogColor", kEnvTint = "env.tint", kEnvWeatherColor = "env.weather.color",
        kEnvWeatherType = "env.weather.type", kEnvWeatherSpeed = "env.weather.speed",
        kEnvWeatherSize = "env.weather.size", kEnvWeatherCount = "env.weather.count",
        kEnvWindSpeed = "env.weather.windSpeed", kEnvWindDir = "env.weather.windDirection";
    scene.enabled=number(kEnvEnabled,scene.enabled)!=0;
    scene.exposure=float(number(kEnvExposure,scene.exposure));
    auto color=[&](const std::string& id,Vec3 c) {return Vec3{float(number(id,c.x*255,0)/255),float(number(id,c.y*255,1)/255),float(number(id,c.z*255,2)/255)};};
    scene.fogColor=color(kEnvFogColor,scene.fogColor);scene.tint=color(kEnvTint,scene.tint);
    scene.weather.color=color(kEnvWeatherColor,scene.weather.color);
    scene.weather.type=int(number(kEnvWeatherType,scene.weather.type));
    scene.weather.speed=float(number(kEnvWeatherSpeed,scene.weather.speed));
    scene.weather.size=float(number(kEnvWeatherSize,scene.weather.size));
    // Intensity is keyed in CONFIG's percent; the field stores the particle count (percent * 60).
    if (state->fields.count(kEnvWeatherCount))
        scene.weather.count=int(std::lround(std::clamp(number(kEnvWeatherCount,0.0),0.0,100.0)*60.0));
    // Wind is keyed as CONFIG's speed and compass direction (`weather wind`); either one keyed
    // keeps the other at the authored wind's.
    if (state->fields.count(kEnvWindSpeed) || state->fields.count(kEnvWindDir)) {
        const auto polar = WindPolar(scene.weather.windX, scene.weather.windY);
        const double speed = number(kEnvWindSpeed, polar.first), direction = Radians(float(number(kEnvWindDir, polar.second)));
        scene.weather.windX=float(speed*std::cos(direction));
        scene.weather.windY=float(speed*std::sin(direction));
    }
    return scene;
}
std::map<std::string,std::vector<double>> CaptureAnimationValues() {
    std::lock_guard<std::mutex> lock(g_mutex);
    std::map<std::string,std::vector<double>> out;
    for(int i=0;i<ClimateCount;++i)out[std::string("env.")+ClimateSpecs()[i].key]={g_scene.climate.values[i]};
    out["env.enabled"]={double(g_scene.enabled)};out["env.exposure"]={g_scene.exposure};
    auto color=[&](const char* id,Vec3 c){out[id]={c.x*255.,c.y*255.,c.z*255.};};
    color("env.fogColor",g_scene.fogColor);color("env.tint",g_scene.tint);color("env.weather.color",g_scene.weather.color);
    for(const auto& k:ClimateColours()){auto& v=out[std::string("env.")+k.id];for(int c=0;c<3;++c)v.push_back(ClimateColourToKey(k,g_scene.climate.values[k.red+c]));}
    out["env.weather.type"]={double(g_scene.weather.type)};out["env.weather.speed"]={g_scene.weather.speed};
    out["env.weather.size"]={g_scene.weather.size};out["env.weather.count"]={g_scene.weather.count/60.0};
    const auto wind=WindPolar(g_scene.weather.windX,g_scene.weather.windY);
    out["env.weather.windSpeed"]={wind.first};out["env.weather.windDirection"]={wind.second};
    return out;
}
float RunMainThreadFrame() {
    bool pumpCollisionGrid = false;
    bool cleanupCollisionGrid = false;
    const float rainWet = [&]() -> float {
    std::lock_guard<std::mutex> lock(g_mutex);
    auto map = CurrentMap();
    const auto relightStatus = Relight::CaptureSceneStatus(map);
    // A replacement world placed at an offset (AltEnvironment.h) is not where its map data says it
    // is, and shadows or relighting from that data would land beside the walls they belong to.
    if (!IsSceneMap(map)) {
        g_mapDataDemandMap.clear();
        g_loadedOcclusionMap.clear();
        UpdateMapOcclusion(map, MapDataFolder());
        if (MapCollisionGrid_Ready()) cleanupCollisionGrid = true;
    } else if (AltEnvironment::WorldMoved()) {
        g_loadedOcclusionMap.clear();
        HoldMapOcclusion("Map data off: this demo plays on " + map + " moved to line up with the demo, and the map data is not moved with it.");
        if (MapCollisionGrid_Ready()) cleanupCollisionGrid = true;
    } else {
        // First-time uncached map extraction still runs eagerly (zero first-enable stutter);
        // when the on-disk cache is already current and every consumer is idle, skip loading
        // 170-709 MiB of map meshes into RAM until a feature or raycast consumer actually asks.
        const bool cacheWarm = MapCacheIsWarmLocked(map);
        const auto wtState = WorldTransient::Read();
        static const std::string kEnvEnabledKey = "env.enabled";
        bool keyedEnabled = false;
        if (!wtState->fields.empty()) {
            const auto it = wtState->fields.find(kEnvEnabledKey);
            if (it != wtState->fields.end() && !it->second.empty())
                keyedEnabled = it->second[0] != 0.0;
        }
        const bool needMapData = !cacheWarm || g_scene.enabled || keyedEnabled || !g_scene.objects.empty() ||
                                 relightStatus.enabled || (g_proof.enabled && g_proof.map == map) ||
                                 g_mapDataDemandMap == map || Heatmap::Enabled() || MapOcclusionPreparing() ||
                                 (g_restoreAutosave && EffectsPersistence_Keep("effects") &&
                                  HasSavedAutosaveLocked(map));
        if (needMapData) {
            UpdateMapOcclusion(map, MapDataFolder());
            g_loadedOcclusionMap = map;
        } else if (!g_loadedOcclusionMap.empty() && g_loadedOcclusionMap != map) {
            g_loadedOcclusionMap.clear();
            UpdateMapOcclusion("", MapDataFolder());
            if (MapCollisionGrid_Ready()) cleanupCollisionGrid = true;
        }
    }
    UpdateAutosave(map);
    if (g_restoreAutosave) return 0.f;
    const auto geometry=MapOcclusion();
    if(geometry&&Relight::UpdateMapLighting(map,geometry->lightMetadataPath)&&g_savedName.empty()){
        const auto lights=Relight::CaptureScene(map);
        if(lights.hasSun){
            g_scene.climate[CL_sunElevation]=lights.sunAngles.x;g_scene.climate[CL_sunAzimuth]=lights.sunAngles.y;
            // The time of day and the moon follow the map's own sun.
            TimeOfDayFromSun(g_scene.climate);ApplyTimeOfDay(g_scene.climate);
        }
    }
    // AnimatedScene copies the whole scene; with no rig and no keyed value it changes nothing.
    const bool animating = !RigTransient::Read()->objects.empty() || !WorldTransient::Read()->fields.empty();
    Scene overlaid;
    if (animating) overlaid = AnimatedScene(g_scene);
    const Scene &animated = animating ? overlaid : g_scene;
    bool active = animated.enabled && !map.empty() && map.rfind("ui/", 0) != 0 && map.rfind("ui_", 0) != 0 &&
                  (animated.map.empty() || animated.map == map);
    const auto relightStatusAfter = Relight::CaptureSceneStatus(map);
    if (active || relightStatusAfter.enabled || (g_proof.enabled && g_proof.map == map) || NativeUi_ConfigUp())
        g_liveWorld = CaptureWorldLook();
    // What the keyed values hand the renderer this frame (keyed sun/moon/fog colours and the 2026-11
    // keyable looks). Read from the animated copy, so a key that never reaches it shows as CONFIG's.
    if (MvmDebugLog_Active() && !WorldTransient::Read()->fields.empty()) {
        static ULONGLONG last = 0;
        if (GetTickCount64() - last > 250) {
            last = GetTickCount64();
            const auto& a = animated.climate;
            MvmDebugLog_Linef("environment.keyed",
                "sun=%.3f,%.3f,%.3f moon=%.2f phase=%.2f size=%.2f moonColor=%.2f,%.2f,%.2f mapLight=%.2f fill=%.2f "
                "bounce=%.2f lamp=%.2f soft=%.2f bias=%.2f gfColor=%.2f,%.2f,%.2f gfShade=%.2f,%.2f,%.2f "
                "snowDepth=%.2f lightning=%.2f cloudRain=%.2f hideClouds=%.0f",
                a[CL_sunColorR], a[CL_sunColorG], a[CL_sunColorB], a[CL_moon], a[CL_moonPhase], a[CL_moonSize],
                a[CL_moonColorR], a[CL_moonColorG], a[CL_moonColorB], a[CL_mapLightPower], a[CL_playerFill],
                a[CL_bounce], a[CL_lampAngle], a[CL_shadowSoftness], a[CL_exposureBias],
                a[CL_groundFogColorR], a[CL_groundFogColorG], a[CL_groundFogColorB],
                a[CL_groundFogShadeR], a[CL_groundFogShadeG], a[CL_groundFogShadeB],
                a[CL_snowDepth], a[CL_stormStrength], a[CL_cloudRain], a[CL_hideMapClouds]);
        }
    }
    auto climate = EffectiveClimate(animated.climate);
    // Keep the native image intact until its replacement can actually render. This also
    // restores native lighting on device loss, rather than showing an unlit preparation frame.
    const bool rendering=active && g_cameraValid && RendererReady();
    // Our sky owns the sun while it is up, disc and halo included. Scoped to the sky rather than
    // to the lighting pass, because the leftover halo is a SKY artefact: it shows up whenever the
    // backdrop is replaced, whether or not the surfaces are being relit.
    // The map's own clouds go with its sky too; under the map's own sky they go when the Clouds page
    // says so (Hide map clouds), with or without our cloud layer over it.
    SetEngineSunDiscSuppressed(rendering && climate[CL_sky] > 0,
        rendering && (climate[CL_sky] > 0 || climate[CL_hideMapClouds] > .5f));
    // The owned render pipeline supplies its own lighting inputs. Environment's
    // engine-side overrides must not alter its baseline or unsupported skybox draws.
    // Baked lighting is not an engine switch: CL_bakedSuppressed substitutes the lightmap inputs
    // inside the native-material replay (EnvironmentNativeMaterial.cpp), so nothing is asked of
    // the engine here for it.
    const bool lightingReady = bool(geometry) && !map.empty() && relightStatusAfter.mapLoaded;
    // The map's lighting is only taken over when Lighting is switched on (CL_relighting) or the
    // light editor has map lights to own. Weather, fog, sky or grading alone leave CS2's own
    // lighting in place: switching on rain must not relight the map.
    const bool relightingOn=active && climate[CL_relighting]>.5f;
    const bool ownedLighting=(lightingReady && (relightingOn || relightStatusAfter.enabled)) ||
                             (geometry && g_proof.enabled && g_proof.map==map);
    SetEngineLightingTakeover(g_cameraValid && RendererReady() && ownedLighting);
    // The panes lose their baked emission only while their beams light the room in its place.
    bool stainedGlassOwned = false;
    if ((active || relightStatusAfter.enabled) && RendererReady() && relightStatusAfter.mapLoaded) {
        if (g_stainedGlassMap != map || g_stainedGlassGen != relightStatusAfter.generation) {
            g_stainedGlassMap = map;
            g_stainedGlassGen = relightStatusAfter.generation;
            g_stainedGlassActive = Relight::CaptureScene(map).stainedGlass > 0;
        }
        stainedGlassOwned = g_stainedGlassActive;
    }
    Relight::UpdateStainedGlassMaterials(stainedGlassOwned);
    UpdateNativeWater(animated,map);
    UpdateNativeRain(animated, map, active, g_camera, g_cameraValid);
    UpdateNativeFog(animated, map, active, g_camera, g_cameraValid);
    const Weather &weather = animated.weather;
    // Rain needs the walls too: they tell whether a roof keeps the drops off the lens (below).
    pumpCollisionGrid = active && (animated.climate[CL_tumbleweeds] > 0 ||
        (weather.type == kPrecipitationRain && weather.count > 0 && weather.shelter));
    if (!active || !g_cameraValid || weather.type != kPrecipitationRain || weather.count <= 0) return 0.f;
    const auto layout = PrecipitationLattice(weather.radius, std::clamp(weather.count / 3000.f, 0.f, 1.f),
        bool(geometry), geometry ? geometry->low : Vec3{}, geometry ? geometry->high : Vec3{}, weather.height);
    if (!CameraInPrecipitation(layout, g_camera, weather.follow, weather.center, weather.height)) return 0.f;
    if (weather.shelter && geometry && MapCollisionGrid_Ready()) {
        const Vec3 upstream = Normalize({-weather.windX, -weather.windY, (std::max)(weather.speed, 1.f)});
        const float rise = (std::max)(0.f, geometry->high.z - g_camera.z + 16.f);
        SurfaceHit roof;
        if (MapCollisionRaycast(g_camera, upstream, rise / upstream.z, roof)) return 0.f;
    }
    return std::clamp(weather.count / 6000.f, 0.f, 1.f);
    }();
    // MapCollisionGrid_Pump calls CollisionGeometrySnapshot which acquires g_mutex; run after unlock.
    if (pumpCollisionGrid) {
        MapCollisionGrid_Pump();
    } else if (cleanupCollisionGrid) {
        g_suppressMapDataDemand = true;
        MapCollisionGrid_Pump();
        g_suppressMapDataDemand = false;
    }
    return rainWet;
}
bool PositionEditing() { std::lock_guard<std::mutex> lock(g_mutex); return g_editing!=0; }
bool RenderedCamera(Matrix &worldToClip, Vec3 &eye) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_cameraValid) return false;
    worldToClip = g_gizmoProjection; eye = g_camera;
    return true;
}
void StopPositionEditing() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if(g_drag.active) {g_scene=g_dragBefore;g_drag.Cancel();}
    g_editing=0;++g_editRevision;
}
void FlushCommittedEdits() {
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        // The queue contains accepted snapshots, never an in-progress gizmo drag.
        FlushAutosave(true);
    }
    AsyncDurableWriter_Flush(500);
}
bool SceneEnabled() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_scene.enabled;
}
bool StormCentreSet() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_scene.climate[CL_stormX] != 0 || g_scene.climate[CL_stormY] != 0 || g_scene.climate[CL_stormZ] != 0;
}
std::string CurrentMapName() { return CurrentMap(); }
std::shared_ptr<const OcclusionMesh> CollisionGeometrySnapshot() {
    std::lock_guard<std::mutex> lock(g_mutex);
    auto occ = MapOcclusion();
    if (!occ && !g_suppressMapDataDemand) {
        const auto map = CurrentMap();
        if (IsSceneMap(map) && !AltEnvironment::WorldMoved()) {
            g_mapDataDemandMap = map;
            g_loadedOcclusionMap = map;
            UpdateMapOcclusion(map, MapDataFolder());
            occ = MapOcclusion();
        }
    }
    return occ;
}
void OnLevelInit() {
    Relight::ResetStainedGlassMaterials();
    ResetEngineLightingTakeover();
    ResetEngineSunDiscSuppression();
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        FlushAutosave(true);
        // An orderly reload, including the same map, is not a crashed process.
        // Keep an orphaned marker from a previous process for UpdateAutosave to hold.
        if (g_restoreSettling) {
            std::error_code ec;
            std::filesystem::remove(RestoringMarker(g_restoreMap), ec);
            g_restoreSettling = false;
        }
        g_proof.enabled=false;
        Relight::OnLevelChanged();
        g_restoreAutosave = true;
        g_autosaveQuiet = false;
        g_autosaveEditPending = false;
        g_mapDataDemandMap.clear();
        g_loadedOcclusionMap.clear();
        g_cacheCheckValid = false;
        g_autosaveFileMap.clear();
        g_stainedGlassMap.clear();
        g_stainedGlassGen = 0;
        g_stainedGlassActive = false;
        g_restoreGate.Reset();
        ++g_sceneGeneration; SceneRig_CancelCameraRides();
        ResetNativeWater();
        ResetNativeRain();
        ResetNativeFog();
        g_cameraValid = false;

        ReloadMapOcclusion();
        if (g_drag.active) g_scene = g_dragBefore;
        g_selected = 0; g_editing = 0; g_drag = {}; ++g_editRevision;
        g_undo.clear();
        g_undoStamps.clear();
        if (!EffectsPersistence_Keep("effects"))
            g_scene = Scene{};
        // Keep-on leaves the previous scene in memory until the autosave replaces it.
        // Either way dynamic lighting stays off across the demo change; the restore
        // path disarms the saved switch again after it copies the saved values in.
        HoldRestoredPasses(g_scene.climate, g_scene.weather.type, g_scene.held);
        MvmDebugLog_LinefAlways("environment.level", "cleared=%d mapBinding=%s relighting=0",
                                !EffectsPersistence_Keep("effects"), g_scene.map.c_str());
    }
    // Drain any queued autosave of the previous map without holding g_mutex so a same-map reload
    // sees its latest file on disk, and release the old collision grid.
    AsyncDurableWriter_Flush(250);
    g_suppressMapDataDemand = true;
    MapCollisionGrid_Pump();
    g_suppressMapDataDemand = false;
}
void SetRenderStatus(const char *status, bool drawn) {
    std::lock_guard<std::mutex> lock(g_statusMutex);
    if (g_status != status) {
        g_status = status;
        MvmDebugLog_LinefAlways("environment.render", "status=%s", status);
    }
    if (drawn)
        ++g_draws;
}
// WHERE THE PLAYERS ARE, so the world coatings and rain impacts can leave them alone.
//
// The coating masks are a function of world position, which is right for the map and wrong for
// anything that moves: a pattern painted over a running player slides across them. Players get no
// world coating, and the shader finds them from these pawn origins.
//
// WHERE A PAWN'S FEET ARE. Its model names its bones; the ankle and toe ("ball") of each leg are
// looked up once per model and read from the model state's world pose (eight floats a bone,
// position first), the pose this frame is drawn with. A model without those bones, or a pose that
// cannot be read, leaves the actor without feet and its steps are worked out from its movement.
namespace {
struct FootRig {
    int ankle[2] = {-1, -1}, toe[2] = {-1, -1};
    // The bone tables the rig was read from: the model's identity, so an address handed to another
    // model is read again, a model found without feet included.
    const void *names = nullptr, *parents = nullptr;
};
std::unordered_map<const void *, FootRig> g_footRigs;
bool BoneIs(const char *const *names, const int16_t *parents, int index, const char *wanted) {
    char name[64];
    int parent = 0;
    return index >= 0 && ModelPoseAccess::ReadBoneEntry(names, parents, index, name, sizeof(name), parent) && !_stricmp(name, wanted);
}
const FootRig *FootRigOf(const void *model) {
    const char *const *names = nullptr;
    const int16_t *parents = nullptr;
    if (!ModelPoseAccess::ReadTablePointers(model, names, parents)) return nullptr;
    auto found = g_footRigs.find(model);
    // A model's address can be handed to another model after a map change: check it is still ours.
    // Its bone tables say so for every entry (a model without feet too: kept on the address alone,
    // a player model that later took it walked on inferred steps for good); the ankle's name as well
    // for a rig with feet.
    if (found != g_footRigs.end() && found->second.names == names && found->second.parents == parents &&
        (found->second.ankle[0] < 0 || BoneIs(names, parents, found->second.ankle[0], "ankle_l")))
        return found->second.ankle[0] < 0 ? nullptr : &found->second;
    if (g_footRigs.size() > 256) g_footRigs.clear();
    FootRig rig;
    for (int b = 0; b < 256; ++b) {
        char name[64];
        int parent = 0;
        if (!ModelPoseAccess::ReadBoneEntry(names, parents, b, name, sizeof(name), parent) || parent >= b || parent < -1) break;
        if (!_stricmp(name, "ankle_l")) rig.ankle[0] = b;
        if (!_stricmp(name, "ankle_r")) rig.ankle[1] = b;
        if (!_stricmp(name, "ball_l")) rig.toe[0] = b;
        if (!_stricmp(name, "ball_r")) rig.toe[1] = b;
    }
    if (rig.ankle[0] < 0 || rig.ankle[1] < 0) rig = FootRig();
    rig.names = names;
    rig.parents = parents;
    MvmDebugLog_LinefAlways("environment.footprints", "model=%p ankles=%d,%d toes=%d,%d", model, rig.ankle[0], rig.ankle[1], rig.toe[0], rig.toe[1]);
    auto &kept = g_footRigs[model] = rig;
    return kept.ankle[0] < 0 ? nullptr : &kept;
}
bool ReadFootBones(unsigned char *modelState, const FootRig &rig, float out[4][3], bool &onGround, CEntityInstance *ent) {
    __try {
        const float *world = *(const float **)(modelState + 0x80);
        if ((uintptr_t)world < 0x10000) return false;
        const int bones[4] = {rig.ankle[0], rig.ankle[1], rig.toe[0], rig.toe[1]};
        for (int k = 0; k < 4; ++k) {
            const int b = bones[k] >= 0 ? bones[k] : bones[k & 1];
            for (int a = 0; a < 3; ++a) {
                out[k][a] = world[b * 8 + a];
                if (!std::isfinite(out[k][a])) return false;
            }
        }
        const ptrdiff_t flags = g_clientDllOffsets.C_BaseEntity.m_fFlags;
        onGround = flags ? (*(const uint32_t *)((const unsigned char *)ent + flags) & 1u) != 0 : true;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void ReadFeet(CEntityInstance *ent, CoatingActor &a) {
    unsigned char *modelState = ModelPoseAccess::ModelStateOf(ent);
    const void *model = ModelPoseAccess::ModelOf(modelState);
    const FootRig *rig = model ? FootRigOf(model) : nullptr;
    float bones[4][3];
    bool onGround = false;
    if (!rig || !ReadFootBones(modelState, *rig, bones, onGround, ent)) return;
    for (int k = 0; k < 2; ++k) {
        const float *ankle = bones[k], *toe = bones[2 + k];
        // The bones must belong to this pawn: a pose not yet built reads as zeros or as another place.
        if (std::abs(ankle[0] - a.origin.x) > 64 || std::abs(ankle[1] - a.origin.y) > 64 || std::abs(ankle[2] - a.origin.z) > 96) return;
        const float dx = toe[0] - ankle[0], dy = toe[1] - ankle[1], length = std::sqrt(dx * dx + dy * dy);
        const bool pointed = rig->toe[k] >= 0 && length > .5f;
        a.footYaw[k] = pointed ? std::atan2(dy, dx) : 0;
        // The boot's middle: its heel is a little behind the ankle and its tip a little beyond the toe bone.
        a.foot[k] = pointed ? Vec3{ankle[0] + dx * .5f + dx / length * .6f, ankle[1] + dy * .5f + dy / length * .6f, a.origin.z} : Vec3{ankle[0], ankle[1], a.origin.z};
        a.ankleZ[k] = ankle[2];
        a.toeZ[k] = rig->toe[k] >= 0 ? toe[2] : ankle[2] - 2.5f;
    }
    a.hasFeet = true;
    a.grounded = onGround;
}
// WHERE A DEAD PLAYER'S BODY IS: the bones of its trunk, head, arms and legs, from the pose it is
// drawn with (the pawn's own, or its client-side ragdoll's when the game made one). The bones must
// hang together as one body; a pose that does not is left out.
struct BodyRig {
    int bone[kBodyBones];
    bool usable = false;
};
std::unordered_map<const void *, BodyRig> g_bodyRigs;
const BodyRig *BodyRigOf(const void *model) {
    const char *const *names = nullptr;
    const int16_t *parents = nullptr;
    if (!ModelPoseAccess::ReadTablePointers(model, names, parents)) return nullptr;
    auto found = g_bodyRigs.find(model);
    if (found != g_bodyRigs.end() && (!found->second.usable || BoneIs(names, parents, found->second.bone[BB_pelvis], kBodyBoneNames[BB_pelvis])))
        return found->second.usable ? &found->second : nullptr;
    if (g_bodyRigs.size() > 256) g_bodyRigs.clear();
    BodyRig rig;
    for (int &b : rig.bone) b = -1;
    int have = 0;
    for (int b = 0; b < 256; ++b) {
        char name[64];
        int parent = 0;
        if (!ModelPoseAccess::ReadBoneEntry(names, parents, b, name, sizeof(name), parent) || parent >= b || parent < -1) break;
        for (int k = 0; k < kBodyBones; ++k)
            if (rig.bone[k] < 0 && !_stricmp(name, kBodyBoneNames[k])) {
                rig.bone[k] = b;
                ++have;
            }
    }
    rig.usable = rig.bone[BB_pelvis] >= 0 && have >= 8;
    MvmDebugLog_LinefAlways("environment.footprints", "body model=%p bones=%d of %d usable=%d", model, have, int(kBodyBones), int(rig.usable));
    auto &kept = g_bodyRigs[model] = rig;
    return kept.usable ? &kept : nullptr;
}
bool ReadBodyBones(unsigned char *modelState, const BodyRig &rig, FallenBones &out) {
    __try {
        const float *world = *(const float **)(modelState + 0x80);
        if ((uintptr_t)world < 0x10000) return false;
        for (int k = 0; k < kBodyBones; ++k) {
            out.has[k] = rig.bone[k] >= 0;
            if (!out.has[k]) continue;
            const float *b = world + rig.bone[k] * 8;
            if (!std::isfinite(b[0]) || !std::isfinite(b[1]) || !std::isfinite(b[2])) return false;
            out.bone[k] = {b[0], b[1], b[2]};
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool ReadFallen(CEntityInstance *pawn, FallenBones &out) {
    CEntityInstance *carriers[2] = {RagdollBodies::ClientRagdollOf(pawn), pawn};
    for (CEntityInstance *carrier : carriers) {
        if (!carrier) continue;
        unsigned char *modelState = ModelPoseAccess::ModelStateOf(carrier);
        const void *model = ModelPoseAccess::ModelOf(modelState);
        const BodyRig *rig = model ? BodyRigOf(model) : nullptr;
        if (!rig || !ReadBodyBones(modelState, *rig, out)) continue;
        // One body: no bone further from the pelvis than a body is long, and not a pose left at the
        // map's origin.
        const Vec3 pelvis = out.bone[BB_pelvis];
        bool whole = std::abs(pelvis.x) + std::abs(pelvis.y) + std::abs(pelvis.z) > 1;
        for (int k = 0; k < kBodyBones && whole; ++k)
            if (out.has[k]) {
                const Vec3 d = out.bone[k] - pelvis;
                whole = d.x * d.x + d.y * d.y + d.z * d.z < 80 * 80;
            }
        if (whole) return true;
    }
    return false;
}
// A LIVE PLAYER'S BODY, the same bones from the pose it is drawn with, for its shadow on the ground
// fog. The pelvis must stand over the pawn and every bone hang within a body's length of it: a pose
// not built yet reads as zeros or as another place, and then the shadow falls back to a capsule.
void ReadLiveBody(CEntityInstance *pawn, CoatingActor &a) {
    unsigned char *modelState = ModelPoseAccess::ModelStateOf(pawn);
    const void *model = ModelPoseAccess::ModelOf(modelState);
    const BodyRig *rig = model ? BodyRigOf(model) : nullptr;
    FallenBones bones;
    if (!rig || !ReadBodyBones(modelState, *rig, bones)) return;
    const Vec3 pelvis = bones.bone[BB_pelvis];
    if (std::abs(pelvis.x - a.origin.x) > 40 || std::abs(pelvis.y - a.origin.y) > 40 || pelvis.z < a.origin.z - 8 ||
        pelvis.z > a.origin.z + 64)
        return;
    for (int k = 0; k < kBodyBones; ++k)
        if (bones.has[k]) {
            const Vec3 d = bones.bone[k] - pelvis;
            if (d.x * d.x + d.y * d.y + d.z * d.z > 64 * 64) return;
        }
    a.body = bones;
    a.hasBody = true;
}
void CaptureFirstPersonHead(Frame &f) {
    f.hasFirstPersonHead = false;
    if (!f.active || !g_cameraValid) return;
    __try {
        const int specIdx = AfxGetSpectatedPawnIndex();
        CEntityInstance *viewer = specIdx >= 0 ? CosmeticEntFromIndex(specIdx) : AfxGetLocalViewerPawn();
        if (!viewer || !viewer->IsPlayerPawn() || viewer->GetHealth() == 0) return;
        float ox = 0, oy = 0, oz = 0;
        viewer->GetOrigin(ox, oy, oz);
        if (!std::isfinite(ox) || !std::isfinite(oy) || !std::isfinite(oz)) return;
        CoatingActor a{};
        a.origin = {ox, oy, oz};
        ReadLiveBody(viewer, a);
        if (a.hasBody && a.body.has[BB_head]) {
            const Vec3 headBone = a.body.bone[BB_head];
            const Vec3 d = f.camera - headBone;
            const float distSq = d.x * d.x + d.y * d.y + d.z * d.z;
            // Only in first person: eye camera sits inside/just in front of the head bone (<18 units).
            // In third person or freecam, CS2 already draws the full third-person head mesh.
            if (distSq < 18.f * 18.f) {
                f.hasFirstPersonHead = true;
                f.firstPersonHead = {headBone.x, headBone.y, headBone.z + 2.4f};
                f.firstPersonNeck = a.body.has[BB_chest]
                    ? Vec3{a.body.bone[BB_chest].x, a.body.bone[BB_chest].y, a.body.bone[BB_chest].z + 1.5f}
                    : Vec3{headBone.x, headBone.y, headBone.z - 6.5f};
            }
        } else if (specIdx >= 0) {
            f.hasFirstPersonHead = true;
            f.firstPersonHead = {f.camera.x, f.camera.y, f.camera.z + 1.0f};
            f.firstPersonNeck = {f.camera.x, f.camera.y, f.camera.z - 7.5f};
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        f.hasFirstPersonHead = false;
    }
}
} // namespace
static void AppendCoatingPawn(Frame &f, int i, CEntityInstance *ent) {
    if (!ent || !ent->IsPlayerPawn())
        return;
    if (ent->GetHealth() == 0) {
        FallenBody body;
        body.entity = i;
        if ((int)f.fallen.size() < Frame::kMaxActors && ReadFallen(ent, body.bones)) f.fallen.push_back(body);
        return;
    }
    if ((int)f.actors.size() >= Frame::kMaxActors)
        return;
    float x = 0, y = 0, z = 0;
    ent->GetOrigin(x, y, z);
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
        return;
    CoatingActor a;
    a.origin = {x, y, z};
    // Body-sized: the shader's CoatingActor also rejects floor and walls, but a wider
    // column still let the ground around the feet read as body.
    a.radius = kCoatingBodyRadius;
    a.entity = i;
    ReadFeet(ent, a);
    // The body's bones keep the coatings off it (BonesClaim) and shape its shadow on the ground fog.
    ReadLiveBody(ent, a);
    f.actors.push_back(a);
}
// SEH-guarded for the same reason the cosmetics code is: a stale entity in the list must read as
// "no actor", not take the thread down. Failing to find anyone is not an error -- nothing is excluded.
void CaptureCoatingActors(Frame &f) {
    f.actors.clear();
    f.fallen.clear();
    const auto &c = f.scene.climate;
    // The round heat map leaves the live players' shoes unpainted from the same list, and the ground
    // fog is pushed aside by the same bodies.
    const bool weatherNeedsActors = f.active && (c[CL_snow] > 0 || c[CL_sand] > 0 || c[CL_tumbleweeds] > 0 || c[CL_wet] > 0 ||
        c[CL_puddles] > 0 || ((f.scene.weather.type == 1 || f.scene.weather.type == 7) && f.scene.weather.count > 0) ||
        c[CL_groundFog] > 0);
    if (!weatherNeedsActors && !Heatmap::Enabled()) return;
    __try {
        if (AfxEntityRegistry_Ready()) {
            const auto &pawns = AfxEntityRegistry_PlayerPawns();
            for (size_t k = 0; k < pawns.size(); ++k) {
                if ((int)f.actors.size() >= Frame::kMaxActors && (int)f.fallen.size() >= Frame::kMaxActors)
                    break;
                CEntityInstance *ent = AfxResolveTrackedEntity(pawns[k]);
                if (ent) AppendCoatingPawn(f, pawns[k].index, ent);
            }
        } else {
            const int highest = GetHighestEntityIndex();
            for (int i = 1; i <= highest && (int)f.actors.size() < Frame::kMaxActors; ++i)
                AppendCoatingPawn(f, i, CosmeticEntFromIndex(i));
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        f.actors.clear();
        f.fallen.clear();
    }
}
// WHERE THE SMOKES ARE. CS2's OIT absorbance says how much a smoke hides at each pixel but not how
// far away it is; fog, rain and props need that to stay visible in FRONT of a smoke and vanish
// BEHIND it. A detonated smoke is placed as a sphere around its detonation point -- an
// approximation of the voxel cloud that only has to get the ordering right.
static constexpr float kSmokeRadius = 200.f; // a bloomed CS2 cloud's typical half-width
static bool SmokeVolumeOf(CEntityInstance *ent, SmokeVolume &out) {
    const auto &o = g_clientDllOffsets.C_SmokeGrenadeProjectile;
    __try {
        if (!*(bool *)((unsigned char *)ent + o.m_bDidSmokeEffect))
            return false;
        if (o.m_nSmokeEffectTickBegin) {
            const int start = *(int *)((unsigned char *)ent + o.m_nSmokeEffectTickBegin);
            const double age = g_MirvTime.curtime_get() - double(start) / 64.0;
            // OIT still supplies actual density/fade. This only removes future or dead
            // projectiles after a seek; leave the entire rendered tail available.
            if (start <= 0 || age < 0 || age > 24) return false;
        }
        const float *p = (const float *)((unsigned char *)ent + o.m_vSmokeDetonationPos);
        if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2]))
            return false;
        out.center = {p[0], p[1], p[2]};
        out.radius = kSmokeRadius;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void CaptureSmokeVolumes(std::vector<SmokeVolume> &out) {
    out.clear();
    const auto &o = g_clientDllOffsets.C_SmokeGrenadeProjectile;
    if (!o.m_vSmokeDetonationPos || !o.m_bDidSmokeEffect)
        return;
    auto inspect = [&](CEntityInstance *ent) {
        if (!ent)
            return;
        const char *cls = ent->GetClassName();
        if (!cls || std::strcmp(cls, "smokegrenade_projectile") != 0)
            return;
        SmokeVolume v;
        if (SmokeVolumeOf(ent, v))
            out.push_back(v);
    };
    if (AfxEntityRegistry_Ready()) {
        for (const auto &tracked : AfxEntityRegistry_Projectiles()) {
            if ((int)out.size() >= Frame::kMaxSmokes)
                break;
            inspect(AfxResolveTrackedEntity(tracked));
        }
    } else {
        const int highest = GetHighestEntityIndex();
        for (int i = 1; i <= highest && (int)out.size() < Frame::kMaxSmokes; ++i)
            inspect(CosmeticEntFromIndex(i));
    }
}
// Clock evidence for the frame time (issue 135): a burst of consecutive frames every 20 seconds,
// with the whole-tick and the fractional demo time beside the one the frame uses, so a log shows
// whether the time handed to the renderer moves every frame at a low demo_timescale or only on
// whole ticks.
static void LogFrameClock(double used) {
    static ULONGLONG burstStart = 0;
    static int burstFrames = 0;
    static double lastUsed = 0, lastTickTime = 0, lastFractional = 0;
    const ULONGLONG now = GetTickCount64();
    if (burstFrames == 0 && burstStart && now - burstStart < 20000) return;
    if (burstFrames == 0) burstStart = now;
    int tick = -1;
    g_MirvTime.GetCurrentDemoTick(tick);
    double tickTime = 0, fractional = 0;
    g_MirvTime.GetCurrentDemoTime(tickTime);
    g_MirvTime.GetFractionalDemoTime(fractional);
    const double clientTicks = double(g_MirvTime.curtime_get()) / g_MirvTime.interval_per_tick_get();
    const bool first = burstFrames == 0;
    MvmDebugLog_LinefAlways("environment.clock",
        "frame=%d tick=%d interp=%.4f clientTicks-tick=%.4f tickTime=%.5f fractional=%.5f used=%.5f "
        "dTickTime=%.5f dFractional=%.5f dUsed=%.5f",
        g_MirvTime.framecount_get(), tick, g_MirvTime.interpolation_amount_get(), clientTicks - tick, tickTime,
        fractional, used, first ? 0.0 : tickTime - lastTickTime, first ? 0.0 : fractional - lastFractional,
        first ? 0.0 : used - lastUsed);
    lastUsed = used;
    lastTickTime = tickTime;
    lastFractional = fractional;
    if (++burstFrames >= 240) burstFrames = 0;
}
Frame CaptureFrame(const Matrix &projection, const Matrix &worldToClip) {
    Frame f;
    std::lock_guard<std::mutex> lock(g_mutex);
    f.projection = projection;
    f.worldToClip = worldToClip;
    g_gizmoProjection = worldToClip;
    f.hasWorldToClip = true;
    Matrix inverse;
    g_cameraValid = Inverse(worldToClip, inverse);
    Vec3 up{};
    bool upValid = false;
    if (g_cameraValid) {
        Matrix inverseView = Multiply(inverse, projection);
        g_camera = Transform(inverseView, {0, 0, 0});
        g_forward = Normalize(Transform(inverseView, {0, 0, -1}) - g_camera);
        g_angles = {std::asin(std::clamp(-g_forward.z, -1.f, 1.f)) / Radians(1),
                    std::atan2(g_forward.y, g_forward.x) / Radians(1), 0};
        g_cameraValid = Finite(g_camera) && Finite(g_forward);
        f.camera = g_camera;
        f.angles = g_angles;
        up = Normalize(Transform(inverseView, {0, 1, 0}) - g_camera);
        upValid = g_cameraValid && Finite(up);
    }
    auto map = CurrentMap();
    const bool validMap = !map.empty() && map.rfind("ui/", 0) != 0 && map.rfind("ui_", 0) != 0;
    const auto relightStatus = Relight::CaptureSceneStatus(map);
    const bool proofWanted = !g_restoreAutosave && g_proof.enabled && g_proof.map == map && validMap;
    f.occlusion = MapOcclusion();
    const bool lightingReadyFast = bool(f.occlusion) && validMap && relightStatus.mapLoaded;
    const bool relightWanted = !g_restoreAutosave && lightingReadyFast && relightStatus.enabled;
    const bool hasTransient = !RigTransient::Read()->objects.empty() || !WorldTransient::Read()->fields.empty();
    const bool mightBeSceneActive = !g_restoreAutosave && validMap && (g_scene.enabled || hasTransient) &&
                                    (g_scene.map.empty() || g_scene.map == map);
    if (!mightBeSceneActive && !proofWanted && !relightWanted) {
        AutoExposure_SetEnvironment(false, 0.f);
        SetVfxConsumersActive(false);
        f.generation = g_sceneGeneration;
        f.active = false;
        if (!g_MirvTime.GetFractionalDemoTime(f.time))
            f.time = g_MirvTime.curtime_get();
        if (Heatmap::Enabled()) CaptureCoatingActors(f);
        return f;
    }
    f.scene = hasTransient ? AnimatedScene(g_scene) : g_scene;
    // Same-map reloads retain authored state, but must render the native world
    // during the buffer instead of immediately reusing the previous scene.
    if (g_restoreAutosave) f.scene = Scene{};
    f.scene.world=g_liveWorld;
    // Outliner "in renders" off: shown while you work, left out of what is recorded.
    if (AfxStreams_IsRcording())
        f.scene.objects.erase(std::remove_if(f.scene.objects.begin(), f.scene.objects.end(),
            [](const Object &o) { return !o.render; }), f.scene.objects.end());
    f.generation = g_sceneGeneration;
    f.proof=g_proof;f.proof.enabled=proofWanted;
    const bool sceneActive=!g_restoreAutosave && validMap && f.scene.enabled&&(f.scene.map.empty()||f.scene.map==map);
    const bool relightingOn=sceneActive && EffectiveClimate(f.scene.climate)[CL_relighting]>.5f;
    if (!sceneActive && !proofWanted && !relightWanted) {
        AutoExposure_SetEnvironment(false, 0.f);
        SetVfxConsumersActive(false);
        f.active = false;
        if (!g_MirvTime.GetFractionalDemoTime(f.time))
            f.time = g_MirvTime.curtime_get();
        if (Heatmap::Enabled()) CaptureCoatingActors(f);
        return f;
    }
    // Capture full Relight::Scene only when relighting/proof/scene lighting actually needs it.
    if (relightWanted || (sceneActive && lightingReadyFast) || proofWanted) {
        f.relight=Relight::CaptureScene(map);
        {
            // The exposure CS2's tonemapper applies this frame: a pinned one (Night mode, the Exposure
            // slider), else our adaptation's, else CS2's own adaptation as its per-view constants carry
            // it (NativeExposureScale). Unknown (0) keeps every authored range.
            const float pinned=NightMode_Exposure();
            float exposure=pinned!=kExposureAuto?pinned:AutoExposure_CurrentScale();
            if(!(exposure>0))exposure=NativeExposureScale();
            f.relight.visibleRadiance=Relight::VisibleRadianceCutoff(f.relight.reach,exposure);
            // Never inside the visible reach: shadows always cover every light that is drawn.
            f.relight.shadowRadiance=f.relight.shadowReach>0?
                Relight::VisibleRadianceCutoff((std::max)(f.relight.shadowReach,f.relight.reach),exposure):0.f;
        }
    }
    if (g_restoreAutosave) { f.relight.enabled = false; f.proof.enabled = false; }
    const bool lightingReady=Relight::MapLightingReady(f.relight,map,bool(f.occlusion));
    if(!lightingReady)f.relight.enabled=false;
    // The Environment's own auto exposure: only while its lighting has the map (see AutoExposure.h).
    AutoExposure_SetEnvironment(sceneActive&&lightingReady&&relightingOn&&f.scene.climate[CL_autoExposure]>.5f,f.scene.climate[CL_exposureBias]);
    if(sceneActive){
        if(lightingReady&&relightingOn){
            const auto authoredTerms=Relight::CaptureDaylightTerms(f.relight);
            Relight::ApplyEnvironmentLighting(f.relight,f.scene.climate,f.scene.world);
            f.bakedDaylight=Relight::DaylightEnergyRatio(authoredTerms,f.relight);
        }
        else if(f.relight.enabled)Relight::ApplyGlobalLighting(f.relight,f.scene.world);
        // The native material path now owns all illumination. The differential
        // baked-colour replay must not add its former fill on top of that result.
        f.scene.climate[CL_relighting]=0;f.scene.climate[CL_relight]=0;
        f.scene.climate[CL_bakedSuppressed]=0;f.scene.climate[CL_bakedFill]=0;
        // Bounce is the native material's probe volume (Relight probe GI). The composite's own
        // world bounce would add a second, screen-space copy of it on top.
        f.scene.climate[CL_worldGi]=0;
    }
    else if(f.relight.enabled)Relight::ApplyGlobalLighting(f.relight,f.scene.world);
    if (f.relight.enabled || !f.relight.lights.empty()) Relight::ApplyLightChoices(f.relight);
    f.active = (sceneActive||f.proof.enabled||f.relight.enabled) && validMap;
    // Relight is independent of saved Environment enablement. An inactive or other-map
    // Environment scene must not contribute objects/weather just because Relight runs.
    if(!sceneActive&&(f.proof.enabled||f.relight.enabled))f.scene=Scene{};
    if (upValid && !f.scene.objects.empty())
        RideFrameView(f.scene.objects, *RigTransient::Read(), g_camera, g_forward, up);
    if (!g_cameraValid)
        f.active = false;
    // The FRACTIONAL demo time: whole-tick time held precipitation, storm flashes and light cues
    // still between ticks, so at a low demo_timescale they stepped while the players glided
    // (issue 135).
    if (!g_MirvTime.GetFractionalDemoTime(f.time))
        f.time = g_MirvTime.curtime_get();
    if (!std::isfinite(f.time))
        f.active = false;
    if (f.active && MvmDebugLog_Active())
        LogFrameClock(f.time);
    // GLB animation: each object playing a clip draws its own copy of the mesh, posed at demo
    // time (so a render and a scrub pose it the same way), at the object's speed.
    for (auto &o : f.scene.objects) {
        if (!o.mesh || !o.mesh->rig || o.clip.empty() || !std::isfinite(f.time)) continue;
        const int clip = GltfClipIndex(*o.mesh->rig, o.clip);
        if (clip < 0) continue;
        auto posed = std::make_shared<Mesh>(*o.mesh);
        std::vector<Vec3> positions, normals;
        GltfSkin(*o.mesh->rig, clip, f.time * double(o.clipSpeed), positions, normals);
        if (positions.size() != posed->vertices.size()) continue;
        for (size_t i = 0; i < positions.size(); ++i) {
            posed->vertices[i].position = positions[i];
            posed->vertices[i].normal = normals[i];
        }
        o.mesh = posed;
    }
    const auto sceneLights=f.active?Relight::ApplySceneObjectLights(f.relight,f.scene.objects,f.time):0u;
    if(MvmDebugLog_Active()) {
        static ULONGLONG last=0;const auto now=GetTickCount64();
        if(now-last>=3000){last=now;MvmDebugLog_LinefAlways("environment.scene.lights",
            "active=%d native=%d emitters=%u total=%zu time=%.3f",int(f.active),int(f.relight.enabled),sceneLights,f.relight.lights.size(),f.time);}
    }
    CaptureVfxLights(f.relight,f.time,map,f.active);
    CaptureCoatingActors(f);
    if (f.active && (f.relight.enabled || f.proof.enabled))
        CaptureFirstPersonHead(f);
    const auto &cl = f.scene.climate;
    const bool hasProps = std::any_of(f.scene.objects.begin(), f.scene.objects.end(),
        [](const Object &o) { return o.enabled && o.IsProp() && o.cameraVisible; });
    // Relighting takes the sun out of CS2's own smoke and lights the clouds itself, so without this
    // list (PrepareSmokeInputs) a relit smoke is a flat, sunless shape.
    const bool smokeConsumer = f.relight.enabled || cl[CL_fogDensity] > 0 || cl[CL_groundFog] > 0 || cl[CL_gusts] > 0 ||
        cl[CL_snow] > 0 || cl[CL_sand] > 0 || cl[CL_wet] > 0 || cl[CL_puddles] > 0 ||
        (f.scene.weather.type > 0 && f.scene.weather.count > 0) || hasProps ||
        cl[CL_tumbleweeds] > 0 || SmokeDebugView();
    if (f.active && smokeConsumer)
        CaptureSmokeVolumes(f.smokes);
    f.snowHeat.clear();
    const bool snowLies = f.scene.climate[CL_snow] > 0 && f.scene.climate[CL_snow] >= f.scene.climate[CL_sand];
    const bool sandLies = f.scene.climate[CL_sand] > 0 && f.scene.climate[CL_sand] > f.scene.climate[CL_snow];
    const bool groundFog = f.active && f.scene.climate[CL_groundFog] > 0;
    const std::vector<VfxBlast> vfxBlasts =
        (f.active && (snowLies || sandLies || groundFog)) ? CaptureVfxBlasts(f.time) : std::vector<VfxBlast>{};
    if (f.active && (snowLies || sandLies)) {
        // Every flame melts the snow round it, on the floor it burns on (sand does not melt in fire).
        // Explosions throw both snow and sand clear and leave a shallow crater.
        if (snowLies)
            for (const auto &flame : CaptureBurningFires()) f.snowHeat.push_back({flame, 60.f, -1.f});
        for (const auto &b : vfxBlasts) f.snowHeat.push_back({b.position, 150.f, b.age});
    }
    if (groundFog || (f.active && f.scene.climate[CL_fogDensity] > 0)) {
        const auto burning = CaptureMollyLightSources();
        for (const auto &s : burning) f.fogEffects.push_back({s.position, !strcmp(s.kind, "vfx:fire") ? kGroundFogFireRadius : 48.f});
        for (const auto &p : CaptureVfxEffectPoints(f.time, f.camera)) f.fogEffects.push_back({p.position, p.radius});
        for (const auto &s : f.smokes) f.fogEffects.push_back({s.center, s.radius * 1.6f});
        KeepNearestFogEffects(f.fogEffects, f.camera);
        if (groundFog) {
            // What moves the ground fog: blasts push it, fires and smokes hold it back.
            for (const auto &b : vfxBlasts) f.fogBlasts.push_back(GroundFogExplosion(b.position, b.age));
            for (const auto &s : burning)
                if (!strcmp(s.kind, "vfx:fire")) f.fogBlasts.push_back({s.position, kGroundFogFireRadius, kGroundFogFirePush});
            for (const auto &s : f.smokes) f.fogBlasts.push_back({s.center, s.radius * kGroundFogSmokeShare, 0.f});
        }
    }
    return f;
}
std::vector<PickBox> ScenePickBoxes() {
    std::lock_guard<std::mutex> lock(g_mutex);
    std::vector<PickBox> out;
    if (!g_scene.map.empty() && g_scene.map != CurrentMap()) return out;
    const auto rig = RigTransient::Read();
    for (Object o : g_scene.objects) {
        ApplyRig(o, *rig);
        if (!o.enabled || o.locked) continue;
        const auto ridden = rig->objects.find(o.id);
        if (ridden != rig->objects.end() && ridden->second.view) continue; // a light on the camera sits on the lens
        PickBox box;
        box.id = o.id;
        box.center = o.position;
        box.kind = o.IsProp() ? "mesh" : o.kind;
        box.color = o.color;
        box.selected = o.id == g_selected;
        box.name = ObjectName(o);
        if (!o.IsProp()) {
            // The light's (or camera's) dot: drawn at a fixed screen size over the view (Props
            // marks it), and a 24-unit box for the hover outline.
            box.light = true;
            const Vec3 h{12, 12, 12};
            for (int i = 0; i < 8; ++i)
                box.corners[i] = o.position + Vec3{(i & 1) ? h.x : -h.x, (i & 2) ? h.y : -h.y, (i & 4) ? h.z : -h.z};
        } else {
            // The mesh's own bounds, measured once per mesh: this runs every frame for the view's
            // markers and hover, and walking a large GLB's vertices each time cost frames.
            Vec3 lo{-1, -1, -1}, hi{1, 1, 1};
            if (o.mesh && !o.mesh->vertices.empty()) {
                struct Bounds { size_t count; Vec3 lo, hi; };
                static std::unordered_map<const void *, Bounds> s_bounds;
                auto found = s_bounds.find(o.mesh.get());
                if (found == s_bounds.end() || found->second.count != o.mesh->vertices.size()) {
                    if (s_bounds.size() > 512) s_bounds.clear();
                    Bounds b{o.mesh->vertices.size(), o.mesh->vertices[0].position, o.mesh->vertices[0].position};
                    for (const auto &v : o.mesh->vertices) {
                        b.lo = {std::min(b.lo.x, v.position.x), std::min(b.lo.y, v.position.y), std::min(b.lo.z, v.position.z)};
                        b.hi = {std::max(b.hi.x, v.position.x), std::max(b.hi.y, v.position.y), std::max(b.hi.z, v.position.z)};
                    }
                    found = s_bounds.insert_or_assign(o.mesh.get(), b).first;
                }
                lo = found->second.lo; hi = found->second.hi;
            }
            const Matrix model = ModelMatrix(o.position, o.angles, o.scale);
            for (int i = 0; i < 8; ++i)
                box.corners[i] = Transform(model, {(i & 1) ? hi.x : lo.x, (i & 2) ? hi.y : lo.y, (i & 4) ? hi.z : lo.z});
        }
        out.push_back(box);
    }
    return out;
}
bool ObjectWorldPose(int id, float outPos[3], float outAngles[3]) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const auto rig = RigTransient::Read();
    for (Object o : g_scene.objects) {
        if (o.id != id) continue;
        ApplyRig(o, *rig);
        outPos[0] = o.position.x; outPos[1] = o.position.y; outPos[2] = o.position.z;
        outAngles[0] = o.angles.x; outAngles[1] = o.angles.y; outAngles[2] = o.angles.z;
        return true;
    }
    return false;
}
void SelectInView(int id) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_drag.active) { g_scene = g_dragBefore; g_drag.Cancel(); }
    g_drag = {};
    if (id > 0 && std::any_of(g_scene.objects.begin(), g_scene.objects.end(), [&](const Object &o) { return o.id == id; })) {
        g_selected = g_editing = id;
        g_message = "Drag an arrow to move it. Click elsewhere to deselect.";
    } else {
        g_editing = 0;
    }
    ++g_editRevision;
}
void AppendStateJson(std::ostringstream &out) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_scanned) {
        try {
            Scan();
        } catch (const std::exception &e) {
            g_message = e.what();
        }
    }
    const Scene live = LiveScene();
    static uint64_t s_cachedSceneGen = 0;
    static uint64_t s_cachedEditRev = 0;
    static WorldLook s_cachedWorld;
    static bool s_cachedValid = false;
    static std::string s_cachedSceneJson;
    if (g_drag.active || !s_cachedValid || s_cachedSceneGen != g_sceneGeneration ||
        s_cachedEditRev != g_editRevision ||
        s_cachedWorld.sky != live.world.sky || s_cachedWorld.fields != live.world.fields) {
        s_cachedSceneJson = SerializeScene(live);
        s_cachedSceneGen = g_sceneGeneration;
        s_cachedEditRev = g_editRevision;
        s_cachedWorld = live.world;
        s_cachedValid = !g_drag.active;
    }
    out << ",\"environment\":" << s_cachedSceneJson << ",\"envSelected\":" << g_selected
        << ",\"envMessage\":\"" << JsonBuilder::Escape(g_message) << "\",\"envSaved\":\""
        << JsonBuilder::Escape(g_savedName)
        << "\",\"envDirty\":" << (s_cachedSceneJson != g_savedJson ? "true" : "false")
        << ",\"envUndo\":" << (!g_undo.empty() ? "true" : "false") << ",\"envMap\":\""
        << JsonBuilder::Escape(CurrentMap()) << "\"";
    auto list = [&](const char *name, const std::vector<std::string> &items) {
        out << ",\"" << name << "\":[";
        bool first = true;
        for (auto &i : items) {
            if (!first)
                out << ',';
            first = false;
            out << '\"' << JsonBuilder::Escape(i) << '\"';
        }
        out << ']';
    };
    out << ",\"lightEditor\":" << (Relight::LightEditorActive() ? "true" : "false")
        << ",\"lightsOff\":" << Relight::LightsSwitchedOff();
    out << ",\"envEditing\":" << g_editing << ",\"envDragging\":" << (g_drag.active ? "true" : "false")
        << ",\"envEditRevision\":" << g_editRevision;
    out << ",\"envGizmo\":";
    auto selected = std::find_if(g_scene.objects.begin(), g_scene.objects.end(), [](const Object &o){return o.id==g_selected;});
    Object shown;
    if (selected!=g_scene.objects.end()) { shown=*selected; ApplyRig(shown,*RigTransient::Read()); }
    if (!g_cameraValid || selected==g_scene.objects.end() || !shown.enabled || (!g_scene.map.empty() && g_scene.map!=CurrentMap())) out << "null";
    else {
        const auto &o=shown;
        auto point=[&](Vec3 p) {
            const auto q=GizmoProject(g_gizmoProjection,p);
            out << '[' << q.x << ',' << q.y << ',' << (q.visible?"true":"false") << ']';
        };
        out << "{\"origin\":"; point(o.position); out << ",\"axes\":[";
        float size=GizmoWorldSize(g_gizmoProjection,o.position);
        for(int i=0;i<3;++i){if(i)out<<',';point(o.position+GizmoAxis(i)*size);}
        out << "],\"bounds\":[";
        const Matrix model=ModelMatrix(o.position,o.angles,o.IsProp()?o.scale:Vec3{8,8,8});
        for(int i=0;i<8;++i){if(i)out<<',';point(Transform(model,{i&1?1.f:-1.f,i&2?1.f:-1.f,i&4?1.f:-1.f}));}
        out << "]}";
    }
    // The Effects > Lighting switch mirrors the climate rather than an engine cvar: baked
    // lighting is off exactly when an enabled scene asks for the lightmap substitution.
    {
        const bool suppressed = live.enabled && EffectiveClimate(live.climate)[CL_bakedSuppressed] > .5f;
        out << ",\"bakedLighting\":" << (suppressed ? "false" : "true") << ",\"bakedLightingOk\":true";
    }
    std::string occlusionStatus = MapOcclusionStatus();
    bool occlusionBusy = MapOcclusionPreparing();
    std::string buildStatus;
    bool buildBusy = occlusionBusy;
    if (occlusionBusy)
        buildStatus = occlusionStatus;
    out << ",\"groundFogView\":" << (GroundFogOverlay() ? "true" : "false");
    out << ",\"envOcclusionReady\":" << (MapOcclusion() ? "true" : "false") << ",\"envOcclusionStatus\":\""
        << JsonBuilder::Escape(occlusionStatus) << "\"";
    // Map data is extracted and loaded asynchronously; report that work in the panel.
    std::lock_guard<std::mutex> statusLock(g_statusMutex);
    if (g_status.find("Preparing") != std::string::npos || g_status.find("Waiting") == 0) {
        buildBusy = true;
        if (buildStatus.empty())
            buildStatus = g_status;
    }
    if (buildStatus.empty())
        buildStatus = occlusionBusy ? occlusionStatus : (g_status.empty() ? occlusionStatus : g_status);
    out << ",\"envOcclusionPreparing\":" << (buildBusy ? "true" : "false");
    out << ",\"envBuildBusy\":" << (buildBusy ? "true" : "false") << ",\"envBuildStatus\":\""
        << JsonBuilder::Escape(buildStatus) << "\"";
    list("envPresets", g_presets);
    list("envAssets", g_assets);
    list("envTextures",g_textures);
    // The animations each placed GLB carries, by object id: the inspector's clip picker.
    out << ",\"envClips\":{";
    bool firstClip = true;
    for (const auto &o : g_scene.objects) {
        if (!o.mesh || !o.mesh->rig || o.mesh->rig->clips.empty()) continue;
        out << (firstClip ? "" : ",") << '\"' << o.id << "\":[";
        firstClip = false;
        for (size_t i = 0; i < o.mesh->rig->clips.size(); ++i)
            out << (i ? "," : "") << '\"' << JsonBuilder::Escape(o.mesh->rig->clips[i].name) << '\"';
        out << ']';
    }
    out << '}';
    // No draw counter here: it changed every frame and made the Config panel re-render every frame.
    // `mirv_filmmaker environment status` prints it.
    out << ",\"envRender\":\"" << JsonBuilder::Escape(g_status) << '"';
}
namespace {
bool UndoLastEditLocked(std::string &error) {
    if (g_undo.empty()) { error = "Nothing to undo"; return false; }
    if (!PrepareWorldLook(g_undo.back().world, error)) return false;
    ApplyWorldLook(g_undo.back().world);
    FilmmakerSettings_AcceptCurrent();
    g_scene = g_undo.back();
    g_restoreAutosave = false;
    ++g_sceneGeneration; SceneRig_CancelCameraRides();
    g_undo.pop_back();
    g_undoStamps.pop_back();
    g_lastRemember = 0;
    g_selected = 0;
    QueueCommittedScene();
    return true;
}
} // namespace
uint64_t SceneGeneration() { return g_sceneGeneration; }
uint64_t LastUndoStamp() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_undoStamps.empty() ? 0 : g_undoStamps.back();
}
bool UndoLastEdit(std::string &error) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!UndoLastEditLocked(error)) return false;
    g_message = "Undid last scene edit.";
    return true;
}
namespace {
// The tail of every committed edit, under g_mutex: the validated scene becomes the live one, and
// the map's autosave hears about it on the next coalesced poll/flush (zero per-slider JSON spam).
void AdoptValidatedScene(Scene validated) {
    g_autosaveQuiet = false; // an edit: from here the map's file follows the scene again
    g_scene = std::move(validated);
    g_restoreAutosave = false;
    ++g_sceneGeneration; SceneRig_CancelCameraRides();
    g_autosaveEditPending = true;
    PanoramaPerf_NoteParamApplied();
}
} // namespace
std::vector<ObjectSummary> ObjectSummaries() {
    std::lock_guard<std::mutex> lock(g_mutex);
    std::vector<ObjectSummary> out;
    if (g_restoreAutosave || (!g_scene.map.empty() && g_scene.map != CurrentMap())) return out;
    out.reserve(g_scene.objects.size());
    for (const auto &o : g_scene.objects) {
        ObjectSummary s;
        s.id = o.id; s.kind = o.kind; s.name = ObjectName(o); s.group = o.group; s.enabled = o.enabled;
        s.position = o.position; s.angles = o.angles; s.fov = o.fov;
        s.color = o.color; s.cone = o.cone; s.width = o.studio.width; s.height = o.studio.height;
        s.intensity = o.intensity; s.range = o.range; s.radius = o.studio.sourceRadius;
        out.push_back(std::move(s));
    }
    return out;
}
int SelectedObject() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_selected;
}
bool SetObjectRestPose(int id, const Vec3 &position, const Vec3 &angles, float fov, std::string &error) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_drag.active) { error = "Finish the drag first"; return false; }
    if (!g_scene.map.empty() && g_scene.map != CurrentMap()) { error = "Object belongs to another map"; return false; }
    Scene next = g_scene;
    auto it = std::find_if(next.objects.begin(), next.objects.end(), [&](const Object &o) { return o.id == id; });
    if (it == next.objects.end()) { error = "Object no longer exists"; return false; }
    auto wrap = [](float a) { a = std::fmod(a, 360.f); return a > 180.f ? a - 360.f : a <= -180.f ? a + 360.f : a; };
    it->position = position;
    it->angles = {wrap(angles.x), wrap(angles.y), wrap(angles.z)};
    if (it->IsCamera()) it->fov = std::clamp(fov, 1.f, 179.f);
    if (!ValidateScene(next, error)) return false;
    Remember();
    AdoptValidatedScene(std::move(next));
    g_message = "Scene updated.";
    MvmDebugLog_LinefAlways("environment.edit", "op=restpose id=%d pos=%.1f %.1f %.1f ang=%.1f %.1f %.1f",
        id, position.x, position.y, position.z, angles.x, angles.y, angles.z);
    return true;
}
std::string ConfigPresetSceneJson() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return SerializeScene(LiveScene());
}
bool LoadConfigPresetScene(const std::string &bytes, std::string &error) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_drag.active) { error = "Finish the drag first"; return false; }
    Scene next;
    if (!ParseScene(bytes, next, error)) return false;
    if (!next.map.empty() && next.map != CurrentMap()) {
        // Placed objects and the local volumes stand where that map's streets were.
        next.objects.clear();
        next.map.clear();
        next.climate[CL_surfaceRadius] = 0;
        next.climate[CL_localFogRadius] = 0;
        next.climate[CL_worldGi] = 0;
        if (g_cameraValid) {
            next.climate[CL_stormX] = g_camera.x; next.climate[CL_stormY] = g_camera.y; next.climate[CL_stormZ] = g_camera.z - 64;
        }
    }
    if (!ValidateScene(next, error) || !Resolve(next, error) || !PrepareWorldLook(next.world, error))
        return false;
    Remember();
    ApplyWorldLook(next.world, "all");
    AdoptValidatedScene(std::move(next));
    g_selected = 0;
    g_message = "Config preset loaded.";
    return true;
}
void RunCommand(advancedfx::ICommandArgs *args) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const int argc = args->ArgC();
    auto arg = [&](int i) -> std::string { return i < argc ? args->ArgV(i) : ""; };
    auto required = [&](int n) {
        if (argc != n)
            throw std::runtime_error("Wrong argument count; use environment help");
    };
    try {
        if (!g_scanned)
            Scan();
        auto op = arg(2);
        if(op=="particle-shadows") {
            if(argc==4){const auto value=arg(3);if(value!="0"&&value!="1")throw std::runtime_error("particle-shadows expects 0 or 1");SetParticleShadowsEnabled(value=="1");}
            else required(3);
            advancedfx::Message("environment particle-shadows: %d (temporary A/B control; native effects and illumination retained)\n",int(ParticleShadowsEnabled()));return;
        }
        if(op=="proof") {
            const auto action=arg(3);
            if(action=="load") {
                required(6);std::ifstream file(std::filesystem::u8path(arg(4)),std::ios::binary|std::ios::ate);
                if(!file||file.tellg()<0||file.tellg()>4*1024*1024)throw std::runtime_error("Invalid proof metadata size");
                auto bytes=static_cast<size_t>(file.tellg());file.seekg(0);std::string text(bytes,'\0');file.read(text.data(),bytes);
                JsonValue root;if(!file||!JsonParse(text,root))throw std::runtime_error("Invalid proof metadata JSON");
                const auto* map=root.Find("map");const auto* lights=root.Find("lights");const auto* format=root.Find("format");
                if(!map||map->AsString()!=CurrentMap()||!lights||lights->type!=JsonValue::Type::Array||!format||format->AsInt()!=1)
                    throw std::runtime_error("Proof metadata map/format mismatch");
                LightingProof next;next.map=map->AsString();unsigned matches=0;
                for(const auto& light:lights->arr){
                    auto id=light.Find("identity");if(!id||id->AsString()!=arg(5))continue;++matches;
                    auto kind=light.Find("kind");if(!kind||kind->AsString()!="light_omni2")throw std::runtime_error("Proof requires authored omni2");
                    auto number=[&](const char* key){auto v=light.Find(key);if(!v||v->type!=JsonValue::Type::Number||!std::isfinite(v->number))throw std::runtime_error("Invalid fixture number");return float(v->number);};
                    auto vector=[&](const char* key){auto v=light.Find(key);if(!v||v->type!=JsonValue::Type::Array||v->arr.size()!=3)throw std::runtime_error("Invalid fixture vector");Vec3 out;float* values=&out.x;for(int i=0;i<3;++i){if(v->arr[i].type!=JsonValue::Type::Number||!std::isfinite(v->arr[i].number))throw std::runtime_error("Invalid fixture component");values[i]=float(v->arr[i].number);}return out;};
                    next.identity=id->AsString();next.position=vector("origin");next.color=vector("color")*(1.f/255);
                    next.lumens=number("brightnessLumens");next.authoredScale=number("brightnessScale");next.range=number("range");
                    if(next.lumens<0||next.lumens>1e7||next.authoredScale<0||next.authoredScale>100||next.range<1||next.range>10000||!Finite(next.position)||!Finite(next.color))throw std::runtime_error("Fixture outside proof bounds");
                }
                if(matches!=1)throw std::runtime_error("Fixture identity missing or ambiguous");
                next.generation=g_proof.generation+1;g_proof=next;
            } else if(action=="on"||action=="off") {
                required(4);if(action=="on"&&(g_proof.identity.empty()||g_proof.map!=CurrentMap()))throw std::runtime_error("Load an authored fixture for this map first");
                g_proof.enabled=action=="on";++g_proof.generation;
            } else if(action=="fixture"||action=="intensity"||action=="range"||action=="indirect"||action=="shadows") {
                required(5);float n=Number(args->ArgV(4));
                if(n<0||n>(action=="range"?10000.f:action=="intensity"?100.f:1.f)||(action=="range"&&n<1))throw std::runtime_error("Proof control out of range");
                if(action=="shadows")g_proof.shadows=n!=0;else if(action=="fixture")g_proof.fixture=n!=0;else if(action=="intensity")g_proof.intensity=n;else if(action=="range")g_proof.range=n;else g_proof.indirect=n;
                ++g_proof.generation;
            } else if(action=="color") {
                required(7);Vec3 color{Number(args->ArgV(4)),Number(args->ArgV(5)),Number(args->ArgV(6))};
                if(color.x<0||color.y<0||color.z<0||color.x>1||color.y>1||color.z>1)throw std::runtime_error("Proof color must be sRGB 0..1");g_proof.color=color;++g_proof.generation;
            } else if(action!="status")throw std::runtime_error("proof load <metadata.json> <identity> | on|off|status | fixture|intensity|range|indirect|shadows <value> | color <r> <g> <b>");
            if(action!="status")++g_sceneGeneration;
            advancedfx::Message("proof: enabled=%d generation=%llu fixture=%d lumens=%g multiplier=%g range=%g indirect=%g identity='%s'; experimental native direct lighting; material coverage incomplete\n",g_proof.enabled,g_proof.generation,g_proof.fixture,g_proof.lumens,g_proof.intensity,g_proof.range,g_proof.indirect,g_proof.identity.c_str());return;
        }
        if (op.empty() || op == "status") {
            std::lock_guard<std::mutex> statusLock(g_statusMutex);
            advancedfx::Message("environment: enabled=%d map='%s' current='%s' objects=%zu weather=%d "
                                "render='%s' draws=%llu selected=%d\n%s\n",
                                g_scene.enabled, g_scene.map.c_str(), CurrentMap().c_str(),
                                g_scene.objects.size(), g_scene.weather.type, g_status.c_str(), g_draws,
                                g_selected, SerializeScene(LiveScene()).c_str());
            advancedfx::Message("  mapdata: ready=%d status='%s'\n",bool(MapOcclusion()),MapOcclusionStatus().c_str());
            advancedfx::Message("  cs2 textures: %s\n",GameTexturesStatus().c_str());
            advancedfx::Message("  tumbleweeds: %s\n",TumbleweedsStatus().c_str());
            advancedfx::Message("  %s\n",ReflectionProbes_Status().c_str());
            advancedfx::Message("  %s\n",WeatherCoverStatus().c_str());
            return;
        }
        if (op == "climate" && argc == 3) {
            for (int i = 0; i < ClimateCount; ++i) {
                const auto &spec = ClimateSpecs()[i];
                advancedfx::Message("%s: %g (range %g..%g, default %g, page %s)\n", spec.key,
                                    g_scene.climate.values[i], spec.lo, spec.hi, spec.initial, spec.page);
            }
            return;
        }
        if (op == "help") {
            advancedfx::Message(
                "Environment UI: Looks, Sky, Lighting, Fog, Weather, Scene Objects.\n"
                "Fog: climate fogDensity|fogStart|fogHeight|fogNoise|lightShafts|scatter; set fogR|fogG|fogB.\n"
                "Ground: climate rainTexture 0..2 (how many of CS2's water beads; 0 off). The snow is always CS2's own.\n"
                "Ground fog: climate groundFog|groundFogHeight|groundFogDetail|groundFogFlow|groundFogRecovery|\n"
                "  groundFogSwirl|groundFogWind|groundFogWindAngle|groundFogSoftness|groundFogWisps|groundFogWispSize|\n"
                "  groundFogStreak|groundFogBillowSize|groundFogChurn|groundFogSun|groundFogShade|groundFogShadeR|G|B|groundFogPushSize|groundFogShadows.\n"
                "Rendering: Balanced preview / High export (fixed). Presets: version 14 only.\n"
                "mirv_filmmaker environment on|off|status|undo|rescan|folder\n"
                " environment weather wind <speed> <direction-degrees>\n"
                " environment reset [all|lighting|sky|atmosphere|weather|props]\n"
                " environment weather clear|rain|snow|ash|sand|sandstorm|storm|embers|motes|smoke\n"
                " environment rainview on|2|off|toggle - weather cover view (grey open sky, green reached, blue sheltered); 2 = what the drifts read\n"
                " environment footview on|off|toggle - feet as read (green down, red lifted) and a ring at each footfall\n"
                " environment coverplan <file.ppm> - the walkable floor from above, coloured by weather cover\n"
                " environment look clear|storm|winter|sunset|night|sandstorm; climate <field> <value>\n"
                " environment pass-off <field|weatherType> <neutral> [...] - switch a pass off, keeping its value held\n"
                " environment surface-center|fog-center|gi-center|reload-geometry\n"
                " environment weather set "
                "type|count|seed|radius|height|speed|size|windX|windY|follow|shelter|x|y|z|r|g|b <number>\n"
                " environment set exposure|ambient|fogR|fogG|fogB|tintR|tintG|tintB <number>\n"
                " environment add point|spot|area|obj [asset-name]\n"
                " environment add point|spot|area camera   a light that rides the camera\n"
                " environment select|remove|duplicate <id>; environment place <id> <distance>\n"
                " environment object <id> "
                "x|y|z|pitch|yaw|roll|sx|sy|sz|r|g|b|intensity|range|cone|enabled|shadows|width|height|sourceRadius|pattern|profile|cue|patternScale|rate|amount|phase "
                "<number>\n"
                " environment object <id> materialEnabled|cameraVisible|roughness|metallic|coat|coatRoughness|anisotropy|emission|normalStrength|uvScale <number>\n"
                " environment edit start <id>|stop|begin <axis> <u> <v> <aspect>|drag <u> <v>|commit|cancel\n"
                " environment smokeview [on|off] - show the CS2 smoke coverage that hides additions\n"
                " environment groundfog-view [on|off|map|<units across>] - show the live ground fog sim in a corner of the screen\n"
                " environment wind-view [on|off|map|<units across>] - show the live wind gusts (Gusts) from above: buildings red, fast air blue, blown mist white\n"
                " environment groundfog-dump - save the ground fog field (where players pushed it) to the debug log folder\n"
                " environment mapinfo [rain|ripple|ripdir|wet|drying|trace <value>] - read/write the map's native weather\n"
                " environment dxr-sun on|off|toggle|status|samples <1..16> - hardware sun visibility\n"
                " environment trace-probe - test hardware geometry tracing (debug log)\n"
                " environment particle-shadows [0|1] - temporary smoke shadow A/B control\n"
                " environment texture <id> albedo|normal|roughness <asset-name or ->\n"
                " environment save|load <preset-name>; environment bind (keep scene, bind to current map)\n");
            return;
        }
        if (op == "edit") {
            const auto action=arg(3);
            if (action=="start") {
                required(5);
                const int id=Id(args->ArgV(4));
                auto it=std::find_if(g_scene.objects.begin(),g_scene.objects.end(),[&](const Object &o){return o.id==id;});
                if(it==g_scene.objects.end())throw std::runtime_error("Object no longer exists");
                if(!NativeUi_ConfigUp() || !g_cameraValid)throw std::runtime_error("Open Config and wait for a rendered camera");
                if(!g_scene.map.empty() && g_scene.map!=CurrentMap())throw std::runtime_error("Object belongs to another map");
                if(g_drag.active) g_scene=g_dragBefore;
                g_drag={};g_selected=g_editing=id;++g_editRevision;
                g_message="Drag an axis to move. Release to keep; Escape cancels.";
            } else if(action=="begin") {
                required(8); // axis, normalized viewport x/y, viewport aspect
                if(!g_editing || g_drag.active)throw std::runtime_error("Choose Edit position first");
                const int axis=arg(4)=="x"?0:arg(4)=="y"?1:arg(4)=="z"?2:-1;
                auto it=std::find_if(g_scene.objects.begin(),g_scene.objects.end(),[&](const Object &o){return o.id==g_editing;});
                if(it==g_scene.objects.end() || axis<0)throw std::runtime_error("Invalid object or axis");
                float u=Number(args->ArgV(5)),v=Number(args->ArgV(6)),aspect=Number(args->ArgV(7));
                Object shown=*it;ApplyRig(shown,*RigTransient::Read());
                if(!shown.enabled)throw std::runtime_error("Its parent is not in the demo at this tick");
                auto origin=GizmoProject(g_gizmoProjection,shown.position);
                auto tip=GizmoProject(g_gizmoProjection,shown.position+GizmoAxis(axis)*GizmoWorldSize(g_gizmoProjection,shown.position));
                if(u<0||u>1||v<0||v>1||aspect<.1f||aspect>10 ||
                   GizmoSegmentDistance({u,v,true},origin,tip,aspect)>.025f ||
                   !g_drag.Begin(g_editing,axis,shown.position,g_camera,g_gizmoProjection,u,v))
                    throw std::runtime_error("This axis cannot be dragged from the current view");
                g_dragBefore=LiveScene();++g_editRevision;
                // An attached or keyed object's pose belongs to its rig: the drag keys it (or moves
                // its attach offset) instead of moving the map's authored position.
                g_rigDrag=SceneRig_Rigged(g_editing);
                if(g_rigDrag)SceneRig_BeginGesture();
            } else if(action=="drag") {
                required(6);
                if(!g_drag.active) return;
                if(!g_drag.Move(Number(args->ArgV(4)),Number(args->ArgV(5)))) return;
                if(g_rigDrag){
                    const double at[3]={g_drag.current.x,g_drag.current.y,g_drag.current.z};
                    SceneRig_SetWorld(g_drag.objectId,at,nullptr);
                    return;
                }
                Scene preview=g_scene;
                auto it=std::find_if(preview.objects.begin(),preview.objects.end(),[&](const Object &o){return o.id==g_drag.objectId;});
                if(it==preview.objects.end())throw std::runtime_error("Object no longer exists");
                it->position=g_drag.current;
                std::string error;
                if(!Resolve(preview,error)) { g_message=error;return; }
                g_scene=std::move(preview);
            } else if(action=="commit") {
                required(4);
                if(g_drag.active && g_rigDrag) {
                    SceneRig_EndGesture(true);g_rigDrag=false;
                    MvmDebugLog_LinefAlways("environment.edit","rig position commit id=%d axis=%d",g_drag.objectId,g_drag.axisIndex);
                    g_drag.Commit();++g_editRevision;
                } else if(g_drag.active) {
                    auto moved=std::find_if(g_scene.objects.begin(),g_scene.objects.end(),[&](const Object &o){return o.id==g_drag.objectId;});
                    const Vec3 delta=moved==g_scene.objects.end()?Vec3{}:moved->position-g_drag.origin;
                    if(Dot(delta,delta)>.000001f) {
                        PushUndoScene(g_dragBefore);g_lastRemember=0;
                        MvmDebugLog_LinefAlways("environment.edit","position commit id=%d axis=%d",g_drag.objectId,g_drag.axisIndex);
                    }
                    g_drag.Commit();++g_editRevision;g_restoreAutosave=false;++g_sceneGeneration;QueueCommittedScene();
                }
            } else if(action=="cancel" || action=="stop") {
                required(4);
                if(g_drag.active && g_rigDrag) {SceneRig_EndGesture(false);g_rigDrag=false;g_drag.Cancel();}
                else if(g_drag.active) {g_scene=g_dragBefore;g_drag.Cancel();}
                else if(action=="cancel")g_editing=0;
                if(action=="stop")g_editing=0;
                ++g_editRevision;
            } else throw std::runtime_error("Use edit start <id>|stop|begin <axis> <u> <v> <aspect>|drag <u> <v>|commit|cancel");
            return;
        }
        // An unrelated edit ends the transient gesture first, so it cannot invalidate its object.
        if(g_drag.active && op!="status") {
            if(g_rigDrag){SceneRig_EndGesture(false);g_rigDrag=false;}else g_scene=g_dragBefore;
            g_drag.Cancel();++g_editRevision;
        }
        if(op=="select"||op=="remove"||op=="add"||op=="load"||op=="reset"||op=="undo")g_editing=0;
        if (op == "mapinfo") {
            // Research surface for CS2's native weather globals on info_map_parameters.
            const auto &o = g_clientDllOffsets.CMapInfo;
            {
                char report[512];
                NativeWorldWeatherReport(report, sizeof(report));
                advancedfx::Message("%s%c", report, 10);
                advancedfx::Message("%s%c", NativeFrostStatus(), 10);
            }
            if (!o.m_flEnvRainStrength) throw std::runtime_error("CMapInfo schema fields are unresolved");
            CEntityInstance *info = nullptr;
            for (int i = 1, n = GetHighestEntityIndex(); i <= n && !info; ++i) {
                CEntityInstance *e = CosmeticEntFromIndex(i);
                const char *c = e ? e->GetClassName() : nullptr;
                if (c && std::strcmp(c, "info_map_parameters") == 0) info = e;
            }
            if (!info) throw std::runtime_error("this map has no info_map_parameters entity");
            unsigned char *base = (unsigned char *)info;
            if (argc > 4) {
                const std::string field = arg(3);
                const float v = std::stof(arg(4));
                ptrdiff_t at = field == "rain" ? o.m_flEnvRainStrength : field == "ripple" ? o.m_flEnvPuddleRippleStrength
                             : field == "ripdir" ? o.m_flEnvPuddleRippleDirection : field == "wet" ? o.m_flEnvWetnessCoverage
                             : field == "drying" ? o.m_flEnvWetnessDryingAmount : 0;
                if (field == "trace" && o.m_bRainTraceToSkyEnabled) *(bool *)(base + o.m_bRainTraceToSkyEnabled) = v != 0;
                else if (at) *(float *)(base + at) = v;
                else throw std::runtime_error("unknown mapinfo field");
            }
            char text[256];
            std::snprintf(text, sizeof(text), "mapinfo trace=%d rain=%.3f ripple=%.3f ripdir=%.3f wet=%.3f drying=%.3f",
                          o.m_bRainTraceToSkyEnabled ? (int)*(bool *)(base + o.m_bRainTraceToSkyEnabled) : -1,
                          *(float *)(base + o.m_flEnvRainStrength), *(float *)(base + o.m_flEnvPuddleRippleStrength),
                          *(float *)(base + o.m_flEnvPuddleRippleDirection), *(float *)(base + o.m_flEnvWetnessCoverage),
                          *(float *)(base + o.m_flEnvWetnessDryingAmount));
            advancedfx::Message("%s%c", text, 10);
            g_message = text;
            return;
        }
        if (op == "shadowview") {
            // Debug: which sun cascade each pixel's shadow lookup resolved to. on|off|toggle.
            // red close, green detail, blue middle, yellow outer, MAGENTA none -- magenta marks
            // surfaces no cascade projects, so no caster geometry can ever shadow them.
            const std::string v = argc > 3 ? arg(3) : "toggle";
            SetShadowCascadeView(v == "on" || v == "1" || (v == "toggle" && !ShadowCascadeView()));
            g_message = ShadowCascadeView()
                            ? "Sun cascade view on (red close, green detail, blue middle, yellow outer, magenta none)"
                            : "Sun cascade view off";
            return;
        }
        if (op == "rainview") {
            // Debug: what reaches each surface (WeatherCover). Grey = open sky, green = open air under cover,
            // dark blue = sheltered; doorways and arches facing the wind show the graded fringe.
            const std::string v = argc > 3 ? arg(3) : "toggle";
            SetRainExposureView(v == "2" ? 2 : v == "on" || v == "1" || (v == "toggle" && !RainExposureView()) ? 1 : 0);
            g_message = RainExposureView() == 2 ? "Drift view on (teal narrow sky, orange near a wall, purple in a corner)" : RainExposureView() ?"Weather cover view on (grey open sky, green reached under cover, dark blue sheltered)" : "Rain exposure view off";
            return;
        }
        if (op == "footview") {
            // Debug: where the feet are read to be and when a footfall fires, drawn over the frame.
            const std::string v = argc > 3 ? arg(3) : "toggle";
            SetFootView(v == "on" || v == "1" || (v == "toggle" && !FootView()));
            g_message = FootView() ? "Foot view on (cross on each foot: green down, red lifted; yellow ring where a footfall fires)" : "Foot view off";
            return;
        }
        if (op == "coverplan") {
            // Debug: the walkable floor from above, coloured by weather cover, as a PPM file.
            if (argc < 4) throw std::runtime_error("environment coverplan <file.ppm>");
            auto world = MapOcclusion();
            if (!world) throw std::runtime_error("Map geometry is not ready");
            std::string result;
            const bool ok = WriteWeatherCoverPlan(*world, arg(3), result);
            if (!ok) throw std::runtime_error(result);
            g_message = "Cover plan written, " + result;
            advancedfx::Message("environment coverplan: %s\n", result.c_str());
            return;
        }
        if (op == "smokeview") {
            // Debug: draw CS2's smoke coverage (what hides our additions) as grey. on|off|toggle.
            const std::string v = argc > 3 ? arg(3) : "toggle";
            SetSmokeDebugView(v == "on" || v == "1" || (v == "toggle" && !SmokeDebugView()));
            g_message = SmokeDebugView() ? "Smoke coverage view on" : "Smoke coverage view off";
            return;
        }
        if (op == "groundfog-view") {
            // The live fluid in a corner of the frame. on|off|toggle|map|<units across>.
            const std::string v = argc > 3 ? arg(3) : "toggle";
            const float span = v == "map" ? 0.f : float(std::atof(v.c_str()));
            if (v == "map" || span > 0) SetGroundFogOverlay(true, span);
            else SetGroundFogOverlay(v == "on" || v == "1" || (v == "toggle" && !GroundFogOverlay()));
            g_message = GroundFogOverlay() ? "Ground fog sim view on" : "Ground fog sim view off";
            return;
        }
        if (op == "wind-view") {
            // The live wind fluid in a corner of the frame. on|off|toggle|map|<units across>.
            const std::string v = argc > 3 ? arg(3) : "toggle";
            const float span = v == "map" ? 0.f : float(std::atof(v.c_str()));
            if (v == "map" || span > 0) SetWindFluidOverlay(true, span);
            else SetWindFluidOverlay(v == "on" || v == "1" || (v == "toggle" && !WindFluidOverlay()));
            g_message = WindFluidOverlay() ? "Wind view on: " + WindFluidStatus() : "Wind view off";
            return;
        }
        if (op == "groundfog-dump") {
            RequestGroundFogDump();
            g_message = "Ground fog field queued: a BMP and its statistics land in the debug log folder";
            return;
        }
        if (op == "trace-probe") { required(3); RequestHardwareRayProbe(CurrentMap()); g_message="Hardware ray probe queued; results in debug log"; return; }
        if (op == "dxr-sun") {
            const std::string sub = argc > 3 ? arg(3) : "status";
            if (sub == "on" || sub == "1") {
                SetDxrSunEnabled(true);
            } else if (sub == "off" || sub == "0") {
                SetDxrSunEnabled(false);
            } else if (sub == "toggle") {
                SetDxrSunEnabled(!DxrSunEnabled());
            } else if (sub == "samples") {
                required(5);
                const auto value = arg(4);
                const int n = value.size() <= 2 && value.find_first_not_of("0123456789") == std::string::npos
                    ? std::atoi(value.c_str()) : 0;
                if (n < 1 || n > 16)
                    throw std::runtime_error("dxr-sun samples must be 1..16");
                SetDxrSunSamples(unsigned(n));
            } else if (sub != "status") {
                throw std::runtime_error("Usage: mirv_filmmaker environment dxr-sun [on|off|toggle|status|samples <1..16>]");
            }
            g_message = "DXR sun visibility: " + DxrSunStatus();
            advancedfx::Message("%s\n", g_message.c_str());
            return;
        }
        if (op == "reload-geometry") {
            required(3);
            g_cacheCheckValid = false;
            g_mapDataDemandMap = CurrentMap();
            ReloadMapOcclusion();
            g_message = "Reloading map data";
            return;
        }
        if (op == "folder") {
            required(3);
            auto path = Root();
            ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return;
        }
        if (op == "rescan") {
            required(3);
            Scan();
            g_message = "Preset and OBJ lists refreshed.";
            return;
        }
        if (op == "save") {
            required(4);
            auto name = arg(3);
            if (!ValidPresetName(name))
                throw std::runtime_error("Use 1-48 letters, numbers, spaces, - or _ for a preset name");
            std::string error, bytes = SerializeScene(LiveScene());
            if (!AtomicSave(Root() / "presets" / std::filesystem::u8path(name + ".json"), bytes, error))
                throw std::runtime_error(error);
            g_savedName = name;
            g_savedJson = bytes;
            Scan();
            g_message = "Saved " + name;
            return;
        }
        if (op == "delete") {
            // Removes a saved preset file. The scene on screen stays; when it was saved as that preset
            // it reads as unsaved from here on.
            required(4);
            auto name = arg(3);
            if (!ValidPresetName(name)) throw std::runtime_error("No preset by that name");
            std::error_code ec;
            if (!std::filesystem::remove(Root() / "presets" / std::filesystem::u8path(name + ".json"), ec) || ec)
                throw std::runtime_error("Could not delete preset " + name);
            if (g_savedName == name) {
                g_savedName.clear();
                g_savedJson.clear();
            }
            Scan();
            g_message = "Deleted " + name;
            return;
        }
        if (op == "select") {
            required(4);
            int id = Id(args->ArgV(3));
            for (auto &o : g_scene.objects)
                if (o.id == id) {
                    g_selected = id;
                    return;
                }
            throw std::runtime_error("Object no longer exists");
        }
        if (op == "undo") {
            required(3);
            std::string error;
            if (!UndoLastEditLocked(error)) throw std::runtime_error(error);
            g_message = "Undid last scene edit.";
            return;
        }
        if ((op == "object" && argc == 6) || (op == "place" && argc == 5)) {
            const int id = Id(args->ArgV(3));
            auto it = std::find_if(g_scene.objects.begin(), g_scene.objects.end(), [&](const Object &o) { return o.id == id; });
            if (it != g_scene.objects.end() && SceneRig_Rigged(id)) {
                if (op == "place") {
                    Object placed = *it;
                    Place(placed, Number(args->ArgV(4)));
                    const double at[3] = {placed.position.x, placed.position.y, placed.position.z};
                    const double turn[3] = {placed.angles.x, placed.angles.y, placed.angles.z};
                    SceneRig_SetWorld(id, at, placed.IsProp() ? nullptr : turn);
                    g_message = "Placed. The rig keeps this pose.";
                    return;
                }
                const int channel = Rig::ChannelOfKey(arg(4));
                if (channel >= 0 && channel < Rig::kPoseChannels && (channel != Rig::Fov || it->IsCamera())) {
                    if (!SceneRig_SetLocal(id, channel, Number(args->ArgV(5))))
                        throw std::runtime_error("The rig refused that value");
                    g_message = "Scene updated.";
                    return;
                }
            }
        }
        const bool needsWorldLook = (op == "reset" || op == "load");
        const bool needsResolve = (op == "reset" || op == "load" || op == "add" || op == "remove" ||
                                   op == "duplicate" || op == "texture");
        Scene next = needsWorldLook ? LiveScene() : g_scene;
        std::string resetPage = "all";
        int nextSelected = g_selected;
        if (op == "on" || op == "off") {
            required(3);
            next.enabled = op == "on";
        } else if (op == "reset") {
            if (argc != 3 && argc != 4)
                throw std::runtime_error("Use reset all|environment|lighting|sky|atmosphere|weather|props");
            if (argc == 4)
                resetPage = arg(3);
            if (resetPage != "all" && resetPage != "environment" && resetPage != "lighting" && resetPage != "sky" &&
                resetPage != "atmosphere" && resetPage != "weather" && resetPage != "props")
                throw std::runtime_error("Unknown environment page");
            ResetScenePage(next, resetPage);
            // A reset page's held values are part of what it resets.
            if (resetPage == "all" || resetPage == "environment") next.held.clear();
            else for (auto it = next.held.begin(); it != next.held.end();) {
                bool onPage = it->first == HeldWeatherTypeKey() ? resetPage == "weather" : false;
                for (int i = 0; i < ClimateCount; ++i)
                    if (it->first == ClimateSpecs()[i].key) onPage = resetPage == ClimateSpecs()[i].page;
                it = onPage ? next.held.erase(it) : std::next(it);
            }
            nextSelected = 0;
        } else if (op == "bind") {
            required(3);
            if (CurrentMap().empty())
                throw std::runtime_error("Load a map first");
            next.map = CurrentMap();
        } else if (op == "load") {
            required(4);
            if (!ValidPresetName(arg(3)))
                throw std::runtime_error("Invalid preset name");
            auto path = Root() / "presets" / std::filesystem::u8path(arg(3) + ".json");
            if (!std::filesystem::exists(path) || std::filesystem::file_size(path) > 1024 * 1024)
                throw std::runtime_error("Missing or oversized preset");
            std::ifstream in(path);
            std::string bytes((std::istreambuf_iterator<char>(in)), {}), error;
            if (!ParseScene(bytes, next, error))
                throw std::runtime_error(error);
            if (!next.map.empty() && next.map != CurrentMap())
                throw std::runtime_error("This scene belongs to " + next.map +
                                         ". Load that map before loading this preset.");
        } else if (op == "weather-center") {
            required(3);
            if (!g_cameraValid)
                throw std::runtime_error("Waiting for a rendered camera");
            next.weather.center = g_camera;
            next.weather.follow = false;
            next.map = CurrentMap();
        } else if (op == "weather") {
            auto mode = arg(3);
            auto &w = next.weather;
            if (mode == "wind") {
                required(6);
                float speed=Number(args->ArgV(4)),direction=Number(args->ArgV(5));
                if(speed<0||speed>500||direction<0||direction>360)throw std::runtime_error("Wind speed is 0..500 and direction 0..360");
                w.windX=speed*std::cos(Radians(direction));w.windY=speed*std::sin(Radians(direction));
            } else if (mode == "set") {
                required(6);
                std::string key = arg(4);
                float n = Number(args->ArgV(5));
                if (key == "type" || key == "count" || key == "seed") {
                    if (std::floor(n) != n || n < 0 || n > 65535)
                        throw std::runtime_error("Expected a bounded whole number");
                    if (key == "type") {
                        w.type = int(n);
                        next.held.erase(HeldWeatherTypeKey());
                    }
                    else if (key == "count")
                        w.count = int(n);
                    else
                        w.seed = int(n);
                } else if(key=="shelter"&&(n==0||n==1))
                    w.shelter=n!=0;
                else if (key == "radius")
                    w.radius = n;
                else if (key == "height")
                    w.height = n;
                else if (key == "speed")
                    w.speed = n;
                else if (key == "size")
                    w.size = n;
                else if (key == "windX")
                    w.windX = n;
                else if (key == "windY")
                    w.windY = n;
                else if (key == "follow" && (n == 0 || n == 1)) {
                    if (n == 0 && w.follow) {
                        if (CurrentMap().empty() || !g_cameraValid)
                            throw std::runtime_error("Load a map and wait for a rendered camera first");
                        if (!next.map.empty() && next.map != CurrentMap())
                            throw std::runtime_error("Scene belongs to another map. Reset or bind it first.");
                        w.center = g_camera;
                        next.map = CurrentMap();
                    }
                    w.follow = n != 0;
                } else if (key == "x" || key == "y" || key == "z")
                    SetVector(w.center, key, n);
                else if (key == "r" || key == "g" || key == "b")
                    SetVector(w.color, key, n);
                else
                    throw std::runtime_error("Unknown weather field");
            } else {
                required(4);
                next.held.erase(HeldWeatherTypeKey());
                // Each weather brings its own air with it: the gusts, the haze and the fog it is seen
                // through. Clear takes them away again. Anything changed afterwards stays changed until
                // a weather is picked again. (Ground fog is its own pass and is never touched here.)
                auto look = [&](float gusts, float fog, float fogHeight, float fogNoise, Vec3 fogColor, float haze) {
                    auto &c = next.climate;
                    const bool useAlyxFog = c[CL_alyxFog] > 0.5f;
                    const float effFog = (useAlyxFog && fog > 0.f) ? (std::min)(6.0f, fog * 1.35f) : fog;
                    // The ground drift starts as each weather's own look (1), whatever the last one was set to.
                    const std::pair<ClimateField, float> keys[] = {{CL_gusts, gusts},     {CL_fogDensity, effFog}, {CL_fogHeight, fogHeight},
                                                                    {CL_fogNoise, fogNoise}, {CL_haze, haze},       {CL_gustDensity, 1.f},
                                                                    {CL_gustHeight, 1.f},  {CL_gustWisps, 1.f}, {CL_gustFloor, 1.f}};
                    for (const auto &[field, value] : keys) {
                        c.values[field] = value;
                        next.held.erase(ClimateSpecs()[field].key);
                    }
                    if (useAlyxFog && fog > 0.f) {
                        c[CL_lightShafts] = 1.0f;
                        c[CL_scatter] = 0.72f;
                        c[CL_fogLightIntensity] = gusts > 0.7f ? 1.55f : 1.35f;
                        next.held.erase("lightShafts");
                        next.held.erase("scatter");
                        next.held.erase("fogLightIntensity");
                    }
                    if (effFog > 0) next.fogColor = fogColor;
                    // The renderer's master switch follows what is on, as the panel's does: a
                    // weather that brings gusts and fog switches it on.
                    if (gusts > 0 || effFog > 0) c[CL_enabled] = 1;
                };
                // And its ground, replacing the last weather's: rain lifts the snow/sand, snow and sand
                // dry the street and replace each other, ash and clear leave it dry. Picking a weather
                // sets the whole of it.
                auto ground = [&](float snow, float sand, float wet, float puddles) {
                    auto &c = next.climate;
                    // Pools belong to a map, as `climate puddles` binds them.
                    if (puddles > 0 && !next.map.empty() && next.map != CurrentMap()) puddles = 0;
                    if (puddles > 0) next.map = CurrentMap();
                    const std::pair<ClimateField, float> keys[] = {{CL_snow, snow}, {CL_sand, sand}, {CL_wet, wet}, {CL_puddles, puddles}};
                    for (const auto &[field, value] : keys) {
                        c.values[field] = value;
                        next.held.erase(ClimateSpecs()[field].key);
                    }
                    if (snow > 0 || sand > 0 || wet > 0) c[CL_enabled] = 1;
                };
                const bool wasSandstorm = (w.type == 7 && next.climate[CL_groundFog] > 0.f);
                auto clearSandstormFloorFog = [&]() {
                    if (!wasSandstorm) return;
                    const ClimateField fields[] = {
                        CL_fogStart, CL_groundFog, CL_groundFogCoverage, CL_groundFogHeight, CL_groundFogDetail,
                        CL_groundFogSoftness, CL_groundFogWisps, CL_groundFogStreak, CL_groundFogChurn,
                        CL_groundFogWind, CL_groundFogWindAngle, CL_groundFogColorR, CL_groundFogColorG,
                        CL_groundFogColorB, CL_groundFogShadeR, CL_groundFogShadeG, CL_groundFogShadeB};
                    for (const ClimateField field : fields) {
                        next.climate.values[field] = ClimateSpecs()[field].initial;
                        next.held.erase(ClimateSpecs()[field].key);
                    }
                };
                if (mode == "clear") {
                    clearSandstormFloorFog();
                    w.type = 0;
                    next.fogColor = {.45f, .5f, .6f};
                    next.climate[CL_tumbleweeds] = 0;
                    next.held.erase("tumbleweeds");
                    look(0, 0, ClimateSpecs()[CL_fogHeight].initial, ClimateSpecs()[CL_fogNoise].initial, next.fogColor, ClimateSpecs()[CL_haze].initial);
                    ground(0, 0, 0, 0);
                } else if (mode == "rain" || mode == "storm") {
                    clearSandstormFloorFog();
                    w.type = 1;
                    w.speed = mode == "storm" ? 1050.f : 700.f;
                    w.count = mode == "storm" ? 5200 : 3600;
                    w.size = 1.3f;
                    w.color = {.6f, .7f, .85f};
                    // A storm at sea: rain blown nearly level through a blue-grey haze, gusts of
                    // spray running low over the ground.
                    w.windX = mode == "storm" ? 220.f : 110.f;
                    w.windY = mode == "storm" ? 70.f : 35.f;
                    look(mode == "storm" ? .85f : .55f, mode == "storm" ? .3f : .16f, 420, .6f, {.50f, .56f, .64f}, mode == "storm" ? 1.1f : .8f);
                    ground(0, 0, .6f, .25f);
                } else if (mode == "snow") {
                    clearSandstormFloorFog();
                    w.type = 2;
                    w.speed = 65;
                    // About as many flakes as a blizzard in the reference pack holds near the camera
                    // (it keeps about 0.3 a cubic metre; 4200 here was nine times that).
                    w.count = 1200;
                    w.size = 1.9f;
                    w.color = {.9f, .95f, 1};
                    // A blizzard: a white-out haze and banks of blown snow
                    // sweeping over the ground.
                    w.windX = 55;
                    w.windY = 20;
                    look(.75f, .26f, 520, .7f, {.86f, .88f, .91f}, 1.f);
                    ground(.6f, 0, 0, 0);
                } else if (mode == "ash") {
                    clearSandstormFloorFog();
                    w.type = 3;
                    w.speed = 24;
                    w.count = 1500;
                    w.size = 1.35f;
                    w.color = {.62f, .61f, .6f};
                    // A sand storm in ash's greys: a warm grey haze, ash blown along the ground
                    // in banks, embers among the flakes.
                    w.windX = 48;
                    w.windY = 14;
                    look(.6f, .3f, 620, .7f, {.54f, .51f, .47f}, 1.2f);
                    // Hold a little more of each low ash bank between the gusts.
                    next.climate[CL_gustWisps] = .68f;
                    ground(0, 0, 0, 0);
                } else if (mode == "sand") {
                    clearSandstormFloorFog();
                    w.type = 7;
                    w.speed = 32;
                    w.count = 1400;
                    w.size = .52f;
                    w.color = {.88f, .79f, .60f};
                    // Desert breeze: warm golden haze, fine wind-driven sand grains in the air,
                    // low blown-sand drifts sweeping over sandy ground.
                    w.windX = 165;
                    w.windY = 42;
                    look(.78f, .24f, 520, .65f, {.78f, .68f, .50f}, 1.15f);
                    ground(0, .65f, 0, 0);
                } else if (mode == "sandstorm") {
                    w.type = 7;
                    w.speed = 38;
                    w.count = 2400;
                    w.size = .56f;
                    w.color = {.90f, .76f, .46f};
                    // Full desert sandstorm: dense dusty yellow height fog + yellow floor fog,
                    // heavy gusts, driven sand grains, sandy ground and rolling tumbleweeds.
                    w.windX = 235;
                    w.windY = 58;
                    // A storm you can still see through: the low floor fog stays under the eye (40 units) and
                    // thin, the haze carries the rest. (At 0.75 and 76 units it stood as one opaque
                    // yellow wall at eye height that hid the sand and the tumbleweeds, 2026-11-23.)
                    look(.95f, .4f, 900, .72f, {.84f, .67f, .34f}, 1.6f);
                    const std::pair<ClimateField, float> floorFog[] = {
                        {CL_fogStart, 40.f},
                        {CL_groundFog, .3f}, {CL_groundFogCoverage, .7f}, {CL_groundFogHeight, 40.f},
                        {CL_groundFogDetail, .75f}, {CL_groundFogSoftness, .68f}, {CL_groundFogWisps, .68f},
                        {CL_groundFogStreak, .80f}, {CL_groundFogChurn, 1.6f},
                        {CL_groundFogWind, 95.f}, {CL_groundFogWindAngle, 14.f},
                        {CL_groundFogColorR, .88f}, {CL_groundFogColorG, .72f}, {CL_groundFogColorB, .38f},
                        {CL_groundFogShadeR, .86f}, {CL_groundFogShadeG, .72f}, {CL_groundFogShadeB, .44f},
                    };
                    for (const auto &[field, value] : floorFog) {
                        next.climate.values[field] = value;
                        next.held.erase(ClimateSpecs()[field].key);
                    }
                    ground(0, .85f, 0, 0);
                    next.climate[CL_tumbleweeds] = (std::max)(next.climate[CL_tumbleweeds], 5.f);
                    next.held.erase("tumbleweeds");
                } else if (mode == "embers" || mode == "motes" || mode == "smoke") {
                    w.count = mode == "smoke" ? 450 : 1200;
                    w.type = mode == "embers" ? 4 : mode == "motes" ? 5 : 6;
                    w.speed = mode == "embers" ? 35 : 8;
                    w.size = mode == "smoke" ? 12 : 2;
                    w.color = mode == "embers" ? Vec3{1, .25f, .04f} : Vec3{.8f, .85f, .9f};
                } else
                    throw std::runtime_error("Unknown weather preset");
                next.enabled = true;
            }
        } else if (op == "climate") {
            required(5);
            std::string key = arg(3);
            double n = Number(args->ArgV(4));
            int field = -1;
            for (int i = 0; i < ClimateCount; ++i)
                if (key == ClimateSpecs()[i].key)
                    field = i;
            if (!ClimateValueValid(field, n))
                throw std::runtime_error("Unknown or out-of-range climate value");
            next.held.erase(key);
            if ((field == CL_surfaceRadius || field == CL_localFogRadius || field == CL_puddles ||
                 field == CL_worldGi || field == CL_storm) &&
                n > 0) {
                if (!next.map.empty() && next.map != CurrentMap())
                    throw std::runtime_error("Scene belongs to another map. Reset or bind it first.");
                next.map = CurrentMap();
            }
            if ((field == CL_gi || field == CL_ssr) && n != 0)
                throw std::runtime_error("Screen-space GI and reflections are not available. Use world-space "
                                         "shadows in Lighting");
            if (field == CL_worldGi && n == 1 && g_cameraValid && next.climate[CL_bounceX] == 0 &&
                next.climate[CL_bounceY] == 0 && next.climate[CL_bounceZ] == 0) {
                next.climate[CL_bounceX] = g_camera.x;
                next.climate[CL_bounceY] = g_camera.y;
                next.climate[CL_bounceZ] = g_camera.z;
            }
            if(field==CL_storm && n>0 && next.climate[CL_storm]==0 && g_cameraValid) {
                next.climate[CL_stormX]=g_camera.x;next.climate[CL_stormY]=g_camera.y;next.climate[CL_stormZ]=g_camera.z-64;
            }
            next.climate.values[field] = float(n);
            // Without the climate the relit map has no sun (EffectiveClimate): the editor's switches turn it
            // on first, so the typed command does too.
            if (field == CL_relighting && n > 0.5) next.climate[CL_enabled] = 1.0f;
            if (field == CL_alyxFog && n > 0.5) {
                if (next.climate[CL_fogDensity] <= 1e-4f) {
                    next.climate[CL_fogDensity] = 0.45f;
                    next.held.erase("fogDensity");
                }
                next.climate[CL_enabled] = 1.0f;
                next.climate[CL_lightShafts] = 1.0f;
            }
            // The sun and the moon move together (ApplyTimeOfDay): a time-of-day value places both,
            // and a sun placed by its angles sets the time of day that puts it there.
            if (field == CL_sunAzimuth || field == CL_sunElevation) TimeOfDayFromSun(next.climate);
            if (field == CL_sunAzimuth || field == CL_sunElevation || IsTimeOfDayField(ClimateField(field))) ApplyTimeOfDay(next.climate);
            // Sun placement is one creative operation. It always drives the sky, foreground map,
            // props and preserved 3D skybox together instead of requiring three hidden toggles.
            CoupleSunToLighting(next.climate, ClimateField(field));
            next.enabled = true;
        } else if (op == "pass-off") {
            // A card's switch going OFF: each key goes to its neutral value and the value it had is
            // kept in `held`, exactly as a demo change holds it (HoldRestoredPasses), so the card
            // switched on again -- after a restart too -- gets it back. `climate` would drop the held
            // value, which is why switching fog off used to forget its density for good.
            if (argc < 5 || (argc - 3) % 2 != 0)
                throw std::runtime_error("Use pass-off <key> <neutral> [<key> <neutral> ...]");
            for (int a = 3; a + 1 < argc; a += 2) {
                const std::string key = arg(a);
                const double neutral = Number(args->ArgV(a + 1));
                if (key == HeldWeatherTypeKey()) {
                    if (next.weather.type != 0) next.held[key] = float(next.weather.type);
                    next.weather.type = 0;
                    continue;
                }
                int field = -1;
                for (int i = 0; i < ClimateCount; ++i)
                    if (key == ClimateSpecs()[i].key)
                        field = i;
                if (!ClimateValueValid(field, neutral))
                    throw std::runtime_error("Unknown or out-of-range climate value");
                if (std::abs(next.climate.values[field] - float(neutral)) > 1e-4f)
                    next.held[key] = next.climate.values[field];
                next.climate.values[field] = float(neutral);
            }
        } else if (op == "surface-center" || op == "fog-center" || op == "gi-center" || op == "storm-center") {
            // DROP THIS VOLUME WHERE THE CAMERA IS, once. It then stays there: a placed volume that
            // followed the camera would defeat the reason for placing it.
            //
            // Placing is now a CHOICE, not a prerequisite. Radius 0 means global, so every coating
            // and the fog already do something before you come here; this narrows them to a spot.
            required(3);
            if (!g_cameraValid)
                throw std::runtime_error("Waiting for a rendered camera");
            if (!next.map.empty() && next.map != CurrentMap())
                throw std::runtime_error("Scene belongs to another map. Reset or bind it first.");
            auto &c = next.climate;
            if (op == "storm-center") {
                c[CL_stormX] = g_camera.x; c[CL_stormY] = g_camera.y; c[CL_stormZ] = g_camera.z - 64;
            } else if (op == "gi-center") {
                c[CL_bounceX] = g_camera.x;
                c[CL_bounceY] = g_camera.y;
                c[CL_bounceZ] = g_camera.z;
            } else if (op == "surface-center") {
                c[CL_surfaceX] = g_camera.x;
                c[CL_surfaceY] = g_camera.y;
                c[CL_surfaceRadius] = 600;
                c[CL_puddleHeight] = g_camera.z - 64;
            } else {
                c[CL_fogX] = g_camera.x;
                c[CL_fogY] = g_camera.y;
                c[CL_fogZ] = g_camera.z;
                c[CL_localFogRadius] = 600;
                c[CL_fogBase] = g_camera.z;
            }
            next.map = CurrentMap();
            next.enabled = true;
        } else if (op == "look") {
            required(4);
            auto name = arg(3);
            auto &c = next.climate;
            next.held.clear(); // a look is a whole new set of passes
            if (name == "clear")
                c = Climate{};
            else if (name == "storm" || name == "winter" || name == "sunset" || name == "night" || name == "sandstorm") {
                const float keepAlyxFog = c[CL_alyxFog];
                c = Climate{};
                c[CL_alyxFog] = keepAlyxFog;
                next.weather = Weather{};
                c[CL_enabled] = 1;
                c[CL_relighting] = 1;
                c[CL_relight] = name == "night" ? .9f : name == "storm" ? .4f : .55f;
                c[CL_sky] = 1;
                c[CL_clouds] = 1;
                c[CL_sunRelight] = .45f;
                c[CL_sunElevation] = name == "night" ? -12 : name == "sunset" ? 8 : name == "sandstorm" ? 20 : 25;
                c[CL_coverage] = name == "storm" ? .8f : (name == "winter" || name == "sandstorm") ? .7f : .45f;
                c[CL_fogDensity] = name == "sandstorm" ? .4f : name == "storm" ? .25f : .12f;
                if (keepAlyxFog > 0.5f) {
                    c[CL_fogDensity] = (std::min)(6.0f, c[CL_fogDensity] * 1.35f);
                    c[CL_scatter] = 0.72f;
                    c[CL_fogLightIntensity] = 1.45f;
                    c[CL_lightShafts] = 1.0f;
                }
                c[CL_bloom] = .18f;
                if (name == "winter") {
                    c[CL_snow] = .8f;
                    next.weather.type = 2;
                    next.weather.speed = 65;
                    next.weather.size = 2;
                    next.weather.color = {.9f, .95f, 1};
                }
                if (name == "sandstorm") {
                    c[CL_haze] = 1.6f;
                    c[CL_sunColorR] = 1.15f; c[CL_sunColorG] = .95f; c[CL_sunColorB] = .68f;
                    c[CL_fogStart] = 40.f; c[CL_fogHeight] = 900.f; c[CL_fogNoise] = .72f;
                    next.fogColor = {.84f, .67f, .34f};
                    c[CL_groundFog] = .3f; c[CL_groundFogCoverage] = .7f; c[CL_groundFogHeight] = 40.f;
                    c[CL_groundFogDetail] = .75f; c[CL_groundFogSoftness] = .68f; c[CL_groundFogWisps] = .68f;
                    c[CL_groundFogStreak] = .80f; c[CL_groundFogChurn] = 1.6f;
                    c[CL_groundFogWind] = 95.f; c[CL_groundFogWindAngle] = 14.f;
                    c[CL_groundFogColorR] = .88f; c[CL_groundFogColorG] = .72f; c[CL_groundFogColorB] = .38f;
                    c[CL_groundFogShadeR] = .86f; c[CL_groundFogShadeG] = .72f; c[CL_groundFogShadeB] = .44f;
                    c[CL_gusts] = .95f; c[CL_sand] = .85f; c[CL_tumbleweeds] = 5.f;
                    next.weather.type = 7;
                    next.weather.speed = 38;
                    next.weather.count = 2400;
                    next.weather.size = .56f;
                    next.weather.color = {.90f, .76f, .46f};
                    next.weather.windX = 235;
                    next.weather.windY = 58;
                }
                if (name == "storm") {
                    c[CL_storm] = 1;
                    c[CL_density] = 1.3f; c[CL_cloudDepth] = 2200; c[CL_windSpeed] = 90;
                    c[CL_sunElevation] = -5; c[CL_sunPower] = .2f; c[CL_ambient] = .12f;
                    c[CL_moon] = 0; // a storm hides the moon; no moonlight under the overcast
                    c[CL_cloudBase] = g_cameraValid ? g_camera.z + 1100 : 1500;
                    if (g_cameraValid) {
                        c[CL_stormX] = g_camera.x; c[CL_stormY] = g_camera.y; c[CL_stormZ] = g_camera.z - 64;
                        next.map = CurrentMap();
                    }
                    next.weather.count = 4500; next.weather.windX = 180; next.weather.windY = 60;
                    next.weather.shelter = true;
                    c[CL_wet] = .8f;
                    next.weather.type = 1;
                    next.weather.speed = 900;
                    next.weather.size = .8f;
                }
                if (name == "night") {
                    c[CL_ambient] = .08f;
                    c[CL_sunRelight] = .08f;
                }
                // Each look's sun is a time of day: a night look has a moon up.
                TimeOfDayFromSun(c);
                ApplyTimeOfDay(c);
            } else
                throw std::runtime_error("Use look clear|storm|winter|sunset|night|sandstorm");
            next.enabled = true;
        } else if (op == "set") {
            required(5);
            next.enabled = true;
            auto key = arg(3);
            float n = Number(args->ArgV(4));
            if (key == "exposure")
                next.exposure = n;
            else if (key == "ambient")
                next.ambient = n;
            else if (key == "fogR")
                next.fogColor.x = n;
            else if (key == "fogG")
                next.fogColor.y = n;
            else if (key == "fogB")
                next.fogColor.z = n;
            else if (key == "tintR")
                next.tint.x = n;
            else if (key == "tintG")
                next.tint.y = n;
            else if (key == "tintB")
                next.tint.z = n;
            else
                throw std::runtime_error("Unknown environment field");
        } else if (op == "add") {
            // `add point|spot|area camera`: a light that rides the camera (SceneRig attaches it).
            const bool onCamera = arg(3) != "obj" && argc == 5 && arg(4) == "camera";
            if (!onCamera) required(arg(3) == "obj" ? 5 : 4);
            if (CurrentMap().empty())
                throw std::runtime_error("Load a map first");
            if (!next.map.empty() && next.map != CurrentMap())
                throw std::runtime_error("Scene belongs to another map. Reset or explicitly bind it first.");
            Object o;
            o.id = NextId(next);
            o.kind = arg(3);
            // Puddles and snow are weather (Weather > Ground), not placed objects.
            if (o.kind=="snowdrift"||o.kind=="puddle"||o.kind=="flood")
                throw std::runtime_error("Puddles and snow are weather: use Weather > Ground");
            // The basic test shapes are no longer something to place: real models come from CS2
            // assets (Filmmaker/Props). The meshes stay for imported OBJ and the render tests.
            if (o.kind=="box"||o.kind=="beveledbox"||o.kind=="sphere"||o.kind=="cylinder")
                throw std::runtime_error("Basic shapes are not available. Place a model from Scene Objects > CS2 assets");
            if (onCamera && !o.IsLight()) throw std::runtime_error("Only lights ride the camera");
            o.asset = onCamera ? "" : arg(4);
            if (o.IsLight()) {
                o.color = {1, .8f, .6f};
                o.scale = {1, 1, 1};
                if (o.kind == "area") o.cone = 150;
            }
            if (o.IsCamera()) {
                o.color = {1, .85f, .3f};
                o.scale = {1, 1, 1};
            }
            Place(o, onCamera ? 0.f : 160.f);
            next.objects.push_back(o);
            if (onCamera) SceneRig_QueueCameraRide(o.id);
            next.map = CurrentMap();
            // Placed lights and meshes are drawn by the Environment pass, so adding one switches the
            // pass on. That is NOT a lighting takeover: a light adds its fill on top of whichever
            // lighting is running (CS2's own unless Lighting is switched on). Leaving the pass off
            // for lights is why a new light drew nothing until some other card happened to be on.
            next.enabled = true;
            nextSelected = o.id;
        } else if (op == "remove" || op == "duplicate" || op == "place" || op == "object" || op == "texture") {
            required(op == "object" || op == "texture" ? 6 : op == "place" ? 5 : 4);
            int id = Id(args->ArgV(3));
            auto it =
                std::find_if(next.objects.begin(), next.objects.end(), [&](auto &o) { return o.id == id; });
            if (it == next.objects.end())
                throw std::runtime_error("Object no longer exists");
            if (op == "remove") {
                next.objects.erase(it);
                nextSelected = 0;
            } else if (op == "duplicate") {
                Object copy = *it;
                copy.id = NextId(next);
                copy.position.x += 24;
                next.objects.push_back(copy);
                nextSelected = copy.id;
            } else if (op == "place")
                Place(*it, Number(args->ArgV(4)));
            else if(op=="texture"){
                if(!it->IsProp())throw std::runtime_error("Textures belong to solid props");
                std::string name=arg(5)=="-"?"":arg(5);auto channel=arg(4);
                if(!name.empty()&&!ValidName(name))throw std::runtime_error("Invalid texture asset name");
                if(channel=="albedo")it->material.albedoTexture=name;
                else if(channel=="normal")it->material.normalTexture=name;
                else if(channel=="roughness")it->material.roughnessTexture=name;
                else throw std::runtime_error("Use texture ID albedo|normal|roughness name (or - to clear)");
                it->material.enabled=true;
            }
            else if (arg(4) == "group") { // object <id> group <name>|-  (outliner)
                std::string name = arg(5) == "-" ? "" : arg(5);
                if (name.size() > 40) throw std::runtime_error("Group names are at most 40 characters");
                it->group = name;
            }
            else if (arg(4) == "clip") { // object <id> clip <name>|-  (a GLB's animation; - = rest pose)
                std::string name;
                for (int i = 5; i < argc; ++i) name += (i > 5 ? " " : "") + arg(i); // clip names may have spaces
                if (name == "-") name.clear();
                if (name.size() > 128) throw std::runtime_error("Clip names are at most 128 characters");
                it->clip = name;
            }
            else {
                auto key = arg(4);
                float n = Number(args->ArgV(5));
                if (key == "x" || key == "y" || key == "z")
                    SetVector(it->position, key, n);
                else if (key == "r" || key == "g" || key == "b")
                    SetVector(it->color, key, n);
                else if (key == "pitch")
                    it->angles.x = n;
                else if (key == "yaw")
                    it->angles.y = n;
                else if (key == "roll")
                    it->angles.z = n;
                else if (key == "sx")
                    it->scale.x = n;
                else if (key == "sy")
                    it->scale.y = n;
                else if (key == "sz")
                    it->scale.z = n;
                else if (key == "range")
                    it->range = n;
                else if (key == "intensity")
                    it->intensity = n;
                else if (key == "cone")
                    it->cone = n;
                else if (key == "fov" && it->IsCamera() && n >= 1 && n <= 179)
                    it->fov = n;
                else if(it->IsProp()&&key=="materialEnabled"&&(n==0||n==1))it->material.enabled=n!=0;
                else if(it->IsProp()&&key=="cameraVisible"&&(n==0||n==1))it->cameraVisible=n!=0;
                else if(key=="render"&&(n==0||n==1))it->render=n!=0;
                else if(key=="locked"&&(n==0||n==1))it->locked=n!=0;
                else if(it->IsProp()&&key=="clipSpeed"&&n>=-4&&n<=4)it->clipSpeed=n;
                else if(it->IsProp()&&key=="roughness")it->material.roughness=n;
                else if(it->IsProp()&&key=="metallic")it->material.metallic=n;
                else if(it->IsProp()&&key=="coat")it->material.coat=n;
                else if(it->IsProp()&&key=="coatRoughness")it->material.coatRoughness=n;
                else if(it->IsProp()&&key=="anisotropy")it->material.anisotropy=n;
                else if(it->IsProp()&&key=="emission")it->material.emission=n;
                else if(it->IsProp()&&key=="normalStrength")it->material.normalStrength=n;
                else if(it->IsProp()&&key=="uvScale")it->material.uvScale=n;
                else if (it->IsLight() && key == "width") it->studio.width=n;
                else if (it->IsLight() && key == "height") it->studio.height=n;
                else if (it->IsLight() && key == "sourceRadius") it->studio.sourceRadius=n;
                else if (it->IsLight() && key == "patternScale") it->studio.patternScale=n;
                else if (it->IsLight() && key == "rate") it->studio.rate=n;
                else if (it->IsLight() && key == "amount") it->studio.amount=n;
                else if (it->IsLight() && key == "phase") it->studio.phase=n;
                else if (it->IsLight() && key == "pattern" && n>=0 && n<=4 && n==std::floor(n)) it->studio.pattern=int(n);
                else if (it->IsLight() && key == "profile" && n>=0 && n<=3 && n==std::floor(n)) it->studio.profile=int(n);
                else if (it->IsLight() && key == "cue" && n>=0 && n<=4 && n==std::floor(n)) it->studio.cue=int(n);
                else if (key == "shadows" && it->IsLight() && (n == 0 || n == 1))
                    it->shadows = n != 0;
                else if (key == "enabled" && (n == 0 || n == 1))
                    it->enabled = n != 0;
                else
                    throw std::runtime_error("Unknown object field");
            }
        } else
            throw std::runtime_error("Unknown operation; use environment help");
        std::string error;
        if (!ValidateScene(next, error) || (needsResolve && !Resolve(next, error)))
            throw std::runtime_error(error);
        if ((op == "load" || op == "reset") && !PrepareWorldLook(next.world, error))
            throw std::runtime_error(error);
        Remember();
        if (op == "load" || op == "reset") {
            ApplyWorldLook(next.world, op == "reset" ? resetPage : "all");
            FilmmakerSettings_AcceptCurrent();
        }
        AdoptValidatedScene(std::move(next));
        g_selected = nextSelected;
        if (op == "load") {
            g_savedName = arg(3);
            g_savedJson = SerializeScene(LiveScene());
            g_selected = 0;
        }
        g_message = op == "reset"  ? "Restored map defaults for " + resetPage + ". Undo is available."
                    : op == "load" ? "Loaded " + arg(3)
                                   : "Scene updated.";
        MvmDebugLog_LinefAlways("environment.edit", "op=%s objects=%zu weather=%d enabled=%d map=%s",
                                op.c_str(), g_scene.objects.size(), g_scene.weather.type, g_scene.enabled,
                                g_scene.map.c_str());
    } catch (const std::exception &e) {
        g_message = e.what();
        advancedfx::Warning("environment: %s\n", e.what());
        MvmDebugLog_LinefAlways("environment.error", "%s", e.what());
    }
}
} // namespace Filmmaker::Environment
