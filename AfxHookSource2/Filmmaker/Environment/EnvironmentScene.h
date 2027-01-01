#pragma once
#include "EnvironmentMath.h"
#include "EnvironmentStudioMath.h"
#include "EnvironmentMaterialMath.h"
#include "EnvironmentShadowMath.h"
#include "EnvironmentWorld.h"
#include "EnvironmentClimateMath.h"
#include "EnvironmentGroundFogMath.h"
#include "EnvironmentFootprintMath.h"
#include "EnvironmentLightingProofMath.h"
#include "../Relight/RelightMath.h"
#include <filesystem>
#include <memory>
#include <sstream>
#include <string>
#include <vector>
namespace advancedfx {
class ICommandArgs;
}
namespace Filmmaker::Environment {
struct Vertex {
    Vec3 position, normal;
    float u=0,v=0;
};
// A run of a mesh's vertices drawn with its own embedded material (a GLB primitive): textures and
// factors as the file authored them. A material set on the placed object overrides every part.
struct MeshPart {
    unsigned first = 0, count = 0;
    Vec3 color{1, 1, 1};
    float roughness = .5f, metallic = 0;
    std::shared_ptr<const MaterialImage> albedo, normal, roughnessMap;
};
struct GltfModel;
struct Mesh {
    std::vector<Vertex> vertices;
    std::vector<MeshPart> parts;          // empty: one draw with the object's material (OBJ, primitives)
    std::shared_ptr<const GltfModel> rig; // a GLB/glTF: its skeleton and clips (posed per frame)
};
struct Object {
    int id = 0;
    std::string kind = "box", asset;
    bool enabled = true, shadows = false;
    Vec3 position, angles, scale{32, 32, 32}, color{.65f, .65f, .65f};
    float intensity = 1, range = 400, cone = 45;
    float shadowNearClip = 1; // Runtime projection for a finite authored emitter.
    StudioLight studio;
    SurfaceMaterial material;
    bool cameraVisible=true;
    // Scene Objects outliner: the group it is filed under ("" = none), whether it is kept out of
    // renders (still shown in the live view), and whether the outliner locks it against edits.
    std::string group;
    bool render = true, locked = false;
    // A GLB's animation: the clip it plays ("" = the rest pose) and how fast (1 = as authored).
    std::string clip;
    float clipSpeed = 1;
    // A "camera" object (scene-object-rigs.md): a viewpoint you can attach, key and look through.
    float fov = 90;
    std::shared_ptr<const Mesh> mesh;
    bool IsLight() const { return kind == "point" || kind == "spot" || kind == "area"; }
    bool IsCamera() const { return kind == "camera"; }
    // A solid placed mesh (OBJ / GLB, or the legacy test shapes): what is drawn, shadowed and
    // given a material. Lights and cameras are not.
    bool IsProp() const { return !IsLight() && !IsCamera(); }
};
inline constexpr int kPrecipitationRain = 1;
struct Weather {
    int type = 0, count = 1800, seed = 7;
    float radius = 900, height = 900, speed = 600, size = 1, windX = 40, windY = 0;
    bool follow = true, shelter = true;
    Vec3 center, color{.65f, .75f, .9f};
};
struct Scene {
    bool enabled = false;
    std::string map;
    Weather weather;
    Climate climate;
    WorldLook world = DefaultWorldLook();
    float exposure = 1, ambient = .6f;
    Vec3 fogColor{.45f, .5f, .6f}, tint{1, 1, 1};
    std::vector<Object> objects;
    // The next object id. Ids are never reused within a map's scene: scene object rigs keep
    // per-demo keys and attachments by id, and a new light must not inherit a removed one's.
    int nextObjectId = 1;
    // Passes switched off by a restore, with the value each had (HoldRestoredPasses). Climate keys
    // plus "weatherType". An explicit edit of a key drops it; switching its card on reads it.
    std::map<std::string, float> held;
};
// A player the world coatings and rain impacts skip. The shader tests pixels against this pawn
// origin and radius (CoatingActor in EnvironmentClimateShaders.h).
struct CoatingActor {
    Vec3 origin;      // pawn origin (feet), world space
    float radius = 0; // horizontal reach; the vertical extent is derived in the shader
    int entity = 0;   // entity index: ground fog measures each pawn's speed across frames by it
    // Its two feet, from its ankle and toe bones, for the marks they leave (EnvironmentFootprintMath.h):
    // the middle of each boot, the height of its ankle and toe, and the way it points.
    bool hasFeet = false, grounded = false;
    Vec3 foot[2]{};
    float ankleZ[2]{}, toeZ[2]{}, footYaw[2]{};
    // Its trunk, head, arms and legs as drawn this frame, which shape its shadow on the ground fog
    // (GroundFogBodyShadow). Without them the shadow is a plain upright capsule.
    bool hasBody = false;
    FallenBones body;
};
// A dead player's body, as the bones the snow is pressed by (EnvironmentFootprintMath.h).
struct FallenBody {
    int entity = 0;
    FallenBones bones;
};
// A detonated CS2 smoke, as a sphere. Only its position ALONG the view ray is used (in front of or
// behind an addition); how much it hides comes from CS2's own OIT absorbance.
struct SmokeVolume {
    Vec3 center;
    float radius = 0;
};
struct Frame {
    LightingProof proof;
    Relight::Scene relight;
    uint64_t generation = 0;
    Scene scene;
    static const int kMaxSmokes = 8; // must match SMOKE_VOLUMES in the shader
    std::vector<SmokeVolume> smokes;
    // Bounded on purpose: this rides the frame constants, and a match is 10 players.
    static const int kMaxActors = 12;
    std::vector<CoatingActor> actors;
    std::vector<FallenBody> fallen; // dead players, as many as kMaxActors
    // What clears lying snow this frame: fires (radius, no age) and explosions (age in seconds).
    struct SnowHeat { Vec3 position; float radius = 0, age = -1; };
    std::vector<SnowHeat> snowHeat;
    // What clears the ground fog this frame: explosions, burning fires and smokes.
    std::vector<GroundFogBlast> fogBlasts;
    // Where this frame's particle effects are, which says how much fog lies in front of them.
    std::vector<FogEffectAnchor> fogEffects;
    std::shared_ptr<const OcclusionMesh> occlusion;
    Vec3 camera, angles;
    Matrix projection{};
    Matrix worldToClip{};
    bool hasWorldToClip = false;
    bool hasFirstPersonHead = false;
    Vec3 firstPersonHead{};
    Vec3 firstPersonNeck{};
    // The first-person weapon's bone this frame, in world space, for its motion on screen.
    // heldWeapon is only an identity (which weapon and model), 0 when there is none.
    uint64_t heldWeapon = 0;
    Vec3 heldWeaponPos{};
    float heldWeaponQuat[4] = {0, 0, 0, 1};
    double time = 0;
    bool active = false;
    bool hdr = false, exporting = false;
    bool nativeLightingPass = false, nativeLightingApplied = false;
    bool nativeSkyApplied = false;
    // Ray tracing lights the lying snow this frame (RenderSnowSurfaces), so its footprints are kept
    // while the overlay, which draws no snow of its own, runs after it.
    bool snowSurfacesLit = false;
    bool nativeCompressedHdr = false;
    // Relight::DaylightEnergyRatio of the Environment lighting over the map's authored
    // lighting; negative when the Environment does not own the lighting this frame.
    float bakedDaylight = -1;
};
// Engine-free validation/serialization, shared with the native tests.
void ResetScenePage(Scene &scene, const std::string &page);
// Strips what belongs to the scene's map (objects, placed volumes, a fixed weather centre) and keeps
// every global value, so Keep between demos can carry the look onto a map that has no scene saved.
void UnbindSceneFromMap(Scene &scene);
bool ValidName(const std::string &name);
// A scene preset's name, typed by the user: ValidName, with any non-ASCII (UTF-8) letter allowed too.
bool ValidPresetName(const std::string &name);
bool ParseScene(const std::string &json, Scene &out, std::string &error);
std::string SerializeScene(const Scene &scene);
bool LoadObj(std::istream &stream, Mesh &mesh, std::string &error);
// A .glb / .gltf: its triangles, one part per primitive with its own textures, and its rig.
bool LoadGltfMesh(const std::filesystem::path &path, Mesh &mesh, std::string &error);
std::shared_ptr<const Mesh> Primitive(const std::string &kind);

void OnLevelInit();
// The short name of the level the engine is running, for features that key off it.
std::string CurrentMapName();
// Immutable validated map physics for independent visual volume growth.
std::shared_ptr<const OcclusionMesh> CollisionGeometrySnapshot();
void FlushCommittedEdits();
// Whether the Environment scene is switched on (CONFIG > ENVIRONMENT, `environment on`). Its
// lights, fog, sky and the scene keys' env.* channels only render while it is.
bool SceneEnabled();
// Whether the Lightning storm cell has been placed (CL_stormX/Y/Z not all 0).
bool StormCentreSet();
std::map<std::string, std::vector<double>> CaptureAnimationValues();
// Returns the effective rain intensity (0..1) for the lens on this frame.
float RunMainThreadFrame();
bool PositionEditing();
// The last rendered camera: world-to-clip of the full frame and the eye. False until a frame
// has rendered. Other in-world editors (Props) project their overlays with it.
bool RenderedCamera(Matrix &worldToClip, Vec3 &eye);
void StopPositionEditing();
void RunCommand(advancedfx::ICommandArgs *args);
// The Environment scene's undo history (lights, meshes, sky and the rest of the scene): the
// SceneUndoClock stamp of its newest step (0 when empty), and taking that step back.
uint64_t LastUndoStamp();
// Bumped by every change to the Environment scene (lights, meshes, sky, lighting, a restore).
uint64_t SceneGeneration();
bool UndoLastEdit(std::string &error);
void AppendStateJson(std::ostringstream &out);
// A config preset (FilmmakerSettingsStore.cpp) carries the whole environment: the scene as a scene
// preset holds it, and loading one back. Made on another map, it brings the look without what
// belongs to that map (placed objects, local volumes). Main thread.
std::string ConfigPresetSceneJson();
bool LoadConfigPresetScene(const std::string &bytes, std::string &error);
// Clicking in the view (Filmmaker/Props pick ranks these with the CS2 assets): the box of every
// placed mesh, and a small handle box around every light, in world space. Enabled, unlocked
// objects of the current map only.
struct PickBox {
    int id = 0;
    Vec3 corners[8];
    Vec3 center;
    bool light = false;      // drawn and clicked as a fixed-size dot at `center`
    std::string kind, name;  // "point"/"spot"/"area"/"mesh"...; what the hover label shows
    Vec3 color{1, 1, 1};
    bool selected = false;
};
std::vector<PickBox> ScenePickBoxes();
// A click picked object `id`: select it and arm its move gizmo at once (what Edit position did).
// 0 = the click picked something else or nothing: stop editing.
void SelectInView(int id);
Frame CaptureFrame(const Matrix &projection, const Matrix &worldToClip);
// Reads the first-person weapon's pose into a captured frame. Main thread.
void CaptureHeldWeapon(Frame &frame);
// The detonated smokes as spheres (at most Frame::kMaxSmokes), whether or not the Environment is on:
// depth of field reads them too (LensSmoke). Main thread.
void CaptureSmokeVolumes(std::vector<SmokeVolume> &out);
void SetRenderStatus(const char *status, bool drawn = false);
// Scene object rigs (Filmmaker/Movie/SceneRig.cpp). The loaded map's placed objects as authored
// (their rest pose, before any rig moves them); empty while the scene belongs to another map.
struct ObjectSummary {
    int id = 0;
    std::string kind, name, group;
    bool enabled = true;
    Vec3 position, angles;
    float fov = 90;
    // A light's look for the in-world overlay: its colour, a spot's cone (full angle in degrees)
    // and an area light's panel.
    Vec3 color{1, 1, 1};
    float cone = 45, width = 64, height = 64;
    float intensity = 1, range = 400, radius = 0; // also its keyable settings' rest values
};
std::vector<ObjectSummary> ObjectSummaries();
bool ObjectWorldPose(int id, float outPos[3], float outAngles[3]);
int SelectedObject();
// Set a placed object's authored pose (one undo step, saved with the map's scene).
bool SetObjectRestPose(int id, const Vec3 &position, const Vec3 &angles, float fov, std::string &error);
// The agent bridge (AgentCommand.cpp): a light or saved camera at an explicit world pose, and taking
// one away. One undo step each, saved with the map's scene. AddObjectAt returns the new id and throws
// std::runtime_error when the scene refuses it.
int AddObjectAt(const std::string &kind, const Vec3 &position, const Vec3 &angles, float fov);
bool RemoveObject(int id, std::string &error);
} // namespace Filmmaker::Environment
