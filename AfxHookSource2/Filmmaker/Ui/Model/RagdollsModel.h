#pragma once

// Config › Ragdolls: what the Ragdolls section reads (death animations and their per-player picker,
// the nervous system, the held death weapon, ragdoll physics, method acting). Filled by
// Host/ModelRagdolls.cpp in the game and by UiMockupNative/standins/RagdollsStandin.cpp in the mockup.
// Every field is a value the Panorama Config panel's state JSON carried for the RAGDOLLS tab
// (Movie/DeathAnimations.cpp, NervousSystem.cpp, RagdollWeapon.cpp, RagdollPhysics.cpp,
// MethodActing.cpp); the section writes back only through console lines.
//
// Engine-free.

#include <memory>
#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {

struct RagdollsModel {
	// ---------------------------------------------------------------------------- death animations
	// Source indices are the engine's: 0 Modern Warfare 2019, 1 Classic CoD, 2 Extra, 3 Half-Life: Alyx.
	static constexpr int kSources = 4;

	bool daOn = false;
	int daSource = 0;
	// Clips in each source (0 until the library has been read).
	int daClips[kSources] = {};
	bool daLoaded = false;          // the clip library has been read (daStatus says why it holds none)
	int daActive = 0;               // deaths playing a clip right now
	int daAssigned = 0;             // players that have their own clip
	std::string daStatus;           // the library's own words when it holds no clips
	float daBlendIn = 0.1f;         // seconds, 0..1
	float daStrength = 100.0f;      // percent, 10..100
	float daImpact = 100.0f;        // percent, 0..300
	float daBlendOut = 0.5f;        // seconds, 0..1
	bool daWalls = true;
	bool daSolid = false;

	// The players the picker can assign a clip to (only while a demo is playing).
	struct Player {
		std::string key;            // the console key: steam id, or the name for a bot
		std::string name;
		int team = 0;               // 2 T, 3 CT
		std::string clip;           // their own clip, "" for the automatic pick
		std::string model;          // their agent's model path
	};
	std::vector<Player> players;

	// One clip of the library, as the picker lists it. Tag values are the library's own words:
	// source "MW2019" | "Classic CoD" | "Extra" | "HL: Alyx"; stance standing | crouched | prone | running;
	// area one of the Hit area keys (head, neck, torso, leftarm, rightarm, leftleg, rightleg, explosion,
	// fire, melee, generic, manual, moving); side any | front | back | left | right; weapon any | shotgun |
	// sniper | heavy.
	struct Clip {
		std::string name;
		std::string source, stance, area, side, weapon;
		int frames = 0;             // 30 fps
		double Seconds() const { return frames > 1 ? (double)(frames - 1) / 30.0 : 0.0; }
	};
	// The whole library. Filled when it changes (catalogRev goes up), never every frame; the section
	// keeps its filtered list against catalogRev. Shared so a copy of the model stays cheap.
	std::shared_ptr<const std::vector<Clip>> catalog;
	unsigned catalogRev = 0;
	bool catalogLoaded = false;     // the library has been read (`deathanim catalog` reads it)

	// ---------------------------------------------------------------------------- nervous system
	bool nsOn = false;
	float nsStrength = 100.0f;      // percent, 10..200
	float nsDuration = 8.0f;        // seconds, 2..20
	float nsBlendIn = 0.5f;         // seconds, 0..2
	float nsBlendOut = 1.5f;        // seconds, 0..4
	bool nsReach = true, nsBreath = true, nsWrithe = true, nsTwitch = true, nsRollOver = true;
	int nsActive = 0;               // bodies reacting right now

	// ---------------------------------------------------------------------------- death weapon
	bool weaponKeep = false;        // the weapon stays in the hand for the hold duration
	bool weaponFire = false;        // involuntary firing
	float weaponHoldMs = 250.0f;    // 1..10000
	float weaponChance = 100.0f;    // percent, 0..100
	float weaponFireMs = 250.0f;    // 1..5000
	int weaponPhysicsWaiting = 0;   // weapons whose physics is unavailable

	// ---------------------------------------------------------------------------- physics
	float gravity = 1.0f;           // x, -2..4
	float friction = 0.6f;          // x, 0..4
	float limit = 20.0f;            // bodies, 1..64
	float minAge = 10.0f;           // seconds, 0..300
	bool collide = false;

	// ---------------------------------------------------------------------------- method acting
	bool actingOn = false;
	bool actingBlink = true;
	float actingSquint = 50.0f;     // percent of a shut lid while firing, 0 off
	bool actingGaze = true;
	bool actingDeathEyes = true;

	// ---------------------------------------------------------------------------- footer
	bool keepRagdolls = true;       // "Keep between demos"
};

} // namespace Ui
} // namespace Filmmaker
