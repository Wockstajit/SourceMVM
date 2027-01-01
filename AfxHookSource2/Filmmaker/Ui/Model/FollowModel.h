#pragma once

// Camera › Follow: what the follow camera inspector reads. Filled by Host/ModelFollow.cpp in the game
// (from the same FollowCamera::BuildStateJson the Panorama inspector read, so the bone picker's
// projected dots are included) and by UiMockupNative/standins/FollowStandin.cpp in the mockup.
//
// Engine-free.

#include <cstdint>
#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {

struct FollowModel {
	enum class Type : uint8_t { Player = 0, Grenade = 1, Weapon = 2 };
	enum class Mode : uint8_t { LockOn = 0, Attach = 1 };
	enum class WeaponSource : uint8_t { Auto = 0, Held = 1, Dropped = 2 };

	// The camera.
	bool enabled = false;          // Live: the follow camera owns the view
	bool hasCamera = false;        // a lock-on camera is placed
	bool repositioning = false;
	Mode mode = Mode::LockOn;
	Type type = Type::Player;
	WeaponSource weaponSource = WeaponSource::Auto;
	int weaponPlayerIndex = -1;    // the player whose weapon is followed, -1 none
	int weaponFilterPlayer = -1;   // who the weapon list is scoped to

	// The target.
	int targetIndex = -1;
	uint64_t targetHandle = 0;
	bool targetValid = false;
	bool targetDead = false;       // active target is dead (holding ragdoll / waiting to retarget)
	float deathElapsed = 0.0f;     // seconds elapsed since target died
	std::string targetName;
	float targetDistance = 0.0f;
	int distanceLevel = 0;         // 0 near, 1 medium, 2 far, 3 very far
	std::string message;           // the follow camera's last message ("" none)
	bool grenadePending = false;   // waiting for the selected grenade to be thrown
	int grenadeThrowTick = -1;     // recorded throw tick of the pending/selected grenade
	int grenadeSeekTick = -1;      // demo tick being sought before the throw
	bool debug = false;

	// Framing and tracking (the values the sliders show).
	float offset[3] = { 0, 0, 0 };
	float rotation[3] = { 0, 0, 0 };   // pitch, yaw, roll
	float fov = 90.0f;
	float look = 0.0f;                 // aim smoothing, s
	float position = 0.0f;             // target smoothing, s
	float prediction = 0.0f;           // s
	float deadzone = 0.0f;             // degrees
	float maxTurn = 720.0f;            // degrees per second

	// On death.
	bool autoDead = false;             // Timed hold (false: keep following the ragdoll)
	float deathHold = 3.0f;            // s
	bool switchWeapon = false;
	bool switchBomb = false;
	bool holdLast = true;

	// The mount (Attach mode).
	std::string attachment;            // "head", "bone:hand_R", "gun:muzzle_flash", ...
	bool levelAim = false;
	bool clearance = true;
	struct AttachPoint {
		std::string id, label, kind;
		bool valid = false;
	};
	std::vector<AttachPoint> attachPoints; // what the selected target offers

	// Attach diagnostics, shown with `follow debug` on and a live attach.
	struct AttachDebug {
		bool active = false;
		int entityIndex = -1;
		std::string attachId, source;
		float rawTarget[3] = { 0, 0, 0 };
		float camera[3] = { 0, 0, 0 };
		float distance = 0, aimError = 0, jitter = 0, cameraDelta = 0, targetDelta = 0;
	} attachDebug;

	// Every player (the weapon list is scoped to one of them).
	struct Player {
		int index = -1;
		std::string name;
		std::string team;              // "T", "CT", "-"
		bool alive = true;
	};
	std::vector<Player> players;

	// What the Target list offers: the nearest candidates of the current type.
	struct Candidate {
		int index = -1;
		uint64_t handle = 0;
		std::string name, className, team, ownerName, status, grenadeType;
		bool alive = true, isWeapon = false, isBomb = false, dropped = false, held = false, current = false;
		int ownerIndex = -1;
		int throwTick = -1, tickDelta = 0;
		float distance = 0.0f;
		int distanceLevel = 0;
	};
	std::vector<Candidate> candidates;

	// Recorded drop and pickup events of the demo (weapon targets).
	int eventStatus = 0;               // 0 idle, 1 scanning, 2 ready, 3 failed
	float eventScanSeconds = 0.0f;
	std::string eventError;
	int eventCount = 0;                // total recorded events in demo (events[] is capped at nearest 60)
	int selectedEvent = -1;
	struct Event {
		int index = 0;                 // index in the full list (eventselect takes it)
		int tick = 0;
		std::string type;              // weapon_drop | bomb_dropped | bomb_pickup | bomb_planted | item_pickup
		std::string item, ownerName;
	};
	std::vector<Event> events;

	// The Bone Picker: the player's skeleton and the held gun's points, projected onto the game
	// picture as fractions of it, plus the other players' name tags.
	struct Picker {
		bool open = false;
		int entity = -1;
		std::string name;
		int team = 0;                  // 2 T, 3 CT
		std::string selected;          // "head_0", or a gun point id
		bool selectedGun = false;
		std::string gunName;
		float distance = 150.0f, minDistance = 12.0f, maxDistance = 400.0f;
		bool preview = false;          // Camera view instead of Overview
		bool playing = false;
		struct Bone {
			std::string name;
			int parent = -1;
			float x = -1, y = -1;
			bool visible = false;
		};
		std::vector<Bone> bones;
		struct GunPoint {
			std::string id;
			int parent = -1;
			float x = -1, y = -1;
			bool visible = false;
			std::string label;         // an attachment's label, "" for a bone
		};
		std::vector<GunPoint> gun;
		struct PickPlayer {
			int entity = -1;
			std::string name;
			int team = 0;
			bool alive = true;
			float x = -1, y = -1;      // the name tag's anchor, -1 off screen
		};
		std::vector<PickPlayer> players;
	} picker;
};

} // namespace Ui
} // namespace Filmmaker
