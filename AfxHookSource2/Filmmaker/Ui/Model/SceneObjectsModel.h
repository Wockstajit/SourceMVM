#pragma once

// Config › Look's scene cards: what Scene objects (placed props, the Environment's lights and meshes,
// camera objects, their groups and the selected object), Round heat map and Map read. Filled by
// Host/ModelSceneObjects.cpp in the game and by UiMockupNative/standins/SceneObjectsStandin.cpp in the
// mockup. The rest of Look reads LookModel.
//
// The fields follow the state the Panorama card read (st.props, st.environment.objects, st.rig,
// st.decals, st.heatmap, st.altenv), so the native cards and the old ones see the same feature state.
//
// Screen points (Pt) are fractions of the whole game picture (0..1 across and down), the way the
// backend projects them; the overlay maps them onto Shell::GameRect().
//
// Engine-free.

#include <cstdint>
#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {

struct SceneObjectsModel {
	struct Pt {
		float x = 0.0f, y = 0.0f;
		bool visible = false;
	};

	// ------------------------------------------------------------------------------ CS2 assets (Props)
	struct Prop {
		int id = 0;
		std::string model, name, folder, source;
		float ang[3] = { 0, 0, 0 };     // pitch, yaw, roll
		float scale = 1.0f;
		bool visible = true, render = true, locked = false, solid = false;
		bool effect = false;            // a particle system (.vpcf), not a model
		std::string group;
		std::string play;               // "", kill, headshot, flashbang, hegrenade, smoke, molotov, bomb, marker, tick
		int playTick = 0;
		float playLife = 0.0f;
		bool playing = false;
	};
	std::vector<Prop> props;
	int selectedProp = 0;               // 0 none

	// ------------------------------------------------------------------ Environment lights, meshes, cameras
	struct EnvObject {
		int id = 0;
		std::string kind;               // point, spot, area, camera, or a mesh kind (obj, glb, box ...)
		std::string asset;              // a mesh's file name
		std::string group;
		bool enabled = true, render = true, locked = false;
		bool shadows = false, cameraVisible = true, materialEnabled = false;
		float angles[3] = { 0, 0, 0 };
		float scale[3] = { 32, 32, 32 };
		float color[3] = { 1, 1, 1 };
		float intensity = 1.0f, range = 400.0f, cone = 45.0f, width = 64.0f, height = 64.0f, sourceRadius = 0.0f;
		float roughness = 0.5f, metallic = 0.0f, emission = 0.0f;
		float fov = 90.0f;
		std::string clip;               // the playing clip, "" the rest pose
		float clipSpeed = 1.0f;
		std::string albedoTexture, normalTexture, roughnessTexture;
		std::vector<std::string> clips; // what the GLB carries
		bool IsLight() const { return kind == "point" || kind == "spot" || kind == "area"; }
		bool IsCamera() const { return kind == "camera"; }
	};
	std::vector<EnvObject> objects;
	int selectedEnv = 0;                // 0 none
	int editing = 0;                    // the object whose move arrows are up
	bool editDragging = false;
	int editRevision = 0;
	bool lit = false;                   // the Environment lighting draws the lights
	std::string envMessage;
	std::string map;                    // the loaded map
	std::vector<std::string> meshFiles; // OBJ / GLB / glTF in the meshes folder
	std::vector<std::string> textures;  // image files an object's material can use

	const Prop* FindProp(int id) const {
		for (const Prop& p : props)
			if (p.id == id) return &p;
		return nullptr;
	}
	const EnvObject* FindObject(int id) const {
		for (const EnvObject& o : objects)
			if (o.id == id) return &o;
		return nullptr;
	}

	// ----------------------------------------------------------------------------------- the library
	struct Result {
		std::string model, name, folder, source;
	};
	std::string query;
	std::string category = "all";       // all, foliage, props, effects, map
	int limit = 24;
	int total = -1;                     // -1 while the catalog loads
	std::vector<Result> results;
	std::string propsMessage;
	bool held = false;                  // saved objects held back by the crash-loop guard
	bool placing = false;
	std::string placingName;
	std::string grab;                   // "", axis, turn, tilt, roll, move
	struct Brush {
		bool active = false;
		std::string name, group;
		std::vector<std::string> models;
		float radius = 256.0f, spacing = 48.0f, size = 1.0f, jitter = 0.2f, turn = 180.0f, density = 1.0f;
		bool erasing = false;
		int count = 0;
		std::vector<Pt> ring;           // the brush circle on the ground
		std::vector<Pt> dots;           // where the next copies land
	} brush;

	// ------------------------------------------------------------------------------------ in the view
	struct Gizmo {
		bool valid = false;
		Pt origin;
		Pt axes[3];                     // x, y, z tips
		Pt bounds[8];
		bool hasBounds = false;
		std::vector<Pt> rings[3];       // turn, tilt, roll (a prop only)
	};
	Gizmo propGizmo, envGizmo;

	struct Marker {
		int id = 0;                     // an Environment object's id; 0 for an effect
		int eventFx = 0;                // an Event FX spot's entry
		int propId = 0;                 // a placed effect's id
		std::string kind;               // point, spot, area, camera, mesh, effect
		std::string name;
		std::string play;
		bool selected = false, playing = false;
		uint32_t color = 0xffffff;      // the object's colour (rgb)
		uint32_t accent = 0;            // its kind's ring colour (rgb); 0 none
		Pt at;
	};
	std::vector<Marker> markers;

	struct Hover {
		bool valid = false;
		std::string name, kind;
		Pt at;
		Pt bounds[8];
		bool hasBounds = false;
	} hover;

	// ------------------------------------------------------------------------------------------ rigs
	struct Mount {
		std::string id, label;
	};
	struct Rig {
		int id = 0;
		std::string parent = "none";    // none, player, held, dropped, grenade, object, camera
		std::string who, player, mount, missing = "hide";
		int object = 0;
		bool attached = false, animated = false, visible = true, valid = true;
		int keys = 0;
		float local[7] = { 0, 0, 0, 0, 0, 0, 90 }; // forward, right, up, pitch, yaw, roll, fov
		std::vector<Mount> mounts;
	};
	std::vector<Rig> rigs;
	const Rig* FindRig(int id) const {
		for (const Rig& r : rigs)
			if (r.id == id) return &r;
		return nullptr;
	}
	int lookThrough = 0;
	std::string rigMessage;
	struct RigPlayer {
		int pawn = 0;
		std::string name;
		int team = 0;
		bool alive = true;
	};
	struct RigGrenade {
		int index = -1;
		std::string handle, type, thrower;
		int throwTick = 0;
		bool active = false;
	};
	struct RigDropped {
		int index = 0;
		std::string name;
	};
	std::vector<RigPlayer> rigPlayers;
	std::vector<RigGrenade> rigGrenades;
	std::vector<RigDropped> rigDropped;
	std::vector<Mount> playerMounts, weaponMounts;

	// ------------------------------------------------------------------------------------- decals
	struct Decal {
		int id = 0;
		std::string name, kind;         // text, image, video, arrow, route
		bool enabled = true, outline = false, skipPlayers = false, videoLoop = false;
		bool arrowDashed = false, routeAnimate = false, routeDashed = false, routeArrowCap = false;
		std::string text, mediaPath, blend = "alpha";
		float width = 64, height = 64, depth = 32;
		float ang[3] = { 0, 0, 0 };
		float color[4] = { 1, 1, 1, 1 };
		float fontSize = 48, videoSpeed = 1, arrowHead = 0.3f, arrowShaft = 0.2f, arrowPulse = 0;
		float routeWidth = 16, routeProgress = 1, routeDuration = 3;
		int routeCount = 0;
		int attachObjectId = -1;
	};
	std::vector<Decal> decals;
	int selectedDecal = 0;
	bool decalPickerPending = false;
	const Decal* SelectedDecal() const {
		for (const Decal& d : decals)
			if (d.id == selectedDecal) return &d;
		return nullptr;
	}

	// ----------------------------------------------------------------------------- round heat map
	struct HeatMap {
		bool on = false;
		float radius = 1500.0f;
		std::string teams = "all";      // all, t, ct
		std::string state;              // nodemo, loading, error, noround, warmup, ready
		std::string error;
		int round = 0, rounds = 0;
		int players = 0;                // near the camera; -1 while the grid builds
	} heat;

	// ------------------------------------------------------------------------------------- Map
	// A top-down picture of a map, as the backend draws it. texture is the host's registered image
	// (UiDraw.h kTexFirstImage and up) for version; 0 until the host has one, and the view then
	// draws the layers as outlines.
	struct MapPic {
		bool valid = false;
		uint64_t texture = 0;
		unsigned version = 0;
		float x0 = 0, y0 = 0, w = 0, h = 0; // the world rectangle it covers
	};
	struct MapEntry {
		std::string map, title, addon;
		bool tiny = false;
		int alike = 0;                  // percent
		int layout = -1;                // percent, -1 not measured
		long long added = 0;            // unix seconds, 0 unknown
	};
	struct AltEnv {
		bool demo = false, enabled = false, copy = false, props = false, dirty = false, view = false;
		bool building = false, autoRunning = false, mapsBusy = false;
		std::string demoMap, demoTitle, pick, pickTitle, pickAddon, applied, appliedTitle;
		std::string status, error, picStatus, feetStatus, listSort = "alike", listQuery;
		float draft[4] = { 0, 0, 0, 0 };    // x, y, z, yaw
		float progress = 0, autoProgress = 0;
		bool haveFit = false;
		float fitFloor = 0, fitPlayers = 0;
		int fitSamples = 0;
		bool haveLanding = false;
		float landOn = 0, landFloating = 0, landUnder = 0, landOutside = 0;
		MapPic demoPic, mapPic;
		struct Player {
			float x = 0, y = 0;
			int team = 0;
		};
		std::vector<Player> players;
		std::vector<MapEntry> maps;
	} alt;

	// ------------------------------------------------------------------------------------- counts
	int AssetCount() const { return (int)props.size(); }
};

} // namespace Ui
} // namespace Filmmaker
