#pragma once

// Config › Bots: what the Bots section reads. Filled by Host/ModelBots.cpp in the game and by
// UiMockupNative/standins/BotsStandin.cpp in the mockup. The fields are the ones the Panorama Config
// panel's `takes` state carried (Takes::AppendStateJson), plus the actor animation catalog the picker
// browsed (ActorAnim::CatalogJson) and the agent list the Player model dropdown offered.
//
// Engine-free.

#include <string>
#include <utility>
#include <vector>

namespace Filmmaker {
namespace Ui {

struct BotsModel {
	// Bots need a private match: a demo has no server to put them on. Everything below is still
	// filled, so the controls can show their state while they are disabled.
	bool available = false;

	// ---- the scene -------------------------------------------------------------------------------------
	std::string phase = "idle";      // "idle", "adding bots", "spawning", "playing", "finished"
	bool recording = false;
	float recSeconds = 0.0f;         // length of the take being recorded
	float sceneSeconds = 0.0f;       // where the pass is
	float lengthSeconds = 0.0f;      // how long the whole scene is
	// A scene with a bot that walks after someone, or a placed one that looks at someone, has no end of its
	// own: it plays until Stop (OpenEnded in Takes/TakesMath.h).
	bool OpenEnded() const {
		if (loop || demoRecording) return false;
		for (const Take& t : takes)
			if (t.enabled && (t.walk != Take::AsRecorded || (t.placedActor && t.look != Take::AsRecorded))) return true;
		return false;
	}
	bool loop = false;
	bool thirdPerson = false;
	bool demoRecording = false;      // a pass is being recorded to a demo
	std::string follow = "auto";     // "auto", "on", "off": hold bots to the recorded path
	std::string message;             // the backend's own status line

	// ---- gun randomness, solid objects ---------------------------------------------------------------
	bool botDamage = false;          // bots that follow someone hurt others, and can be hurt by more than you
	float botSpread = 1000.0f;       // units off your way they may go on their own routes
	bool noSpread = false;
	float recoilRandom = 100.0f;     // percent
	bool solidNew = false;           // new props start solid
	int solidCount = 0;

	// ---- the local actor animation ---------------------------------------------------------------------
	std::string localAnim;           // the clip playing on you now ("" when none)
	float localAnimSpeed = 1.0f;
	bool alyxWalk = true;            // Half-Life: Alyx legs on everyone who walks
	std::string animWeapon = "auto"; // "auto", "keep" or a weapon class

	// The keys the panel names in its hints, as the player has bound them.
	std::string recordKey = "F6", playKey = "F7";

	// ---- takes -----------------------------------------------------------------------------------------
	struct Take {
		std::string name;
		int team = 3;                // 2 T, 3 CT
		float seconds = 0.0f;
		bool enabled = true;
		bool holdFire = false;
		float delay = 0.0f;          // seconds
		std::string agent;           // the player model path, "" for the default
		bool hasBot = false;         // a bot is performing it now
		float maxDrift = 0.0f;
		int deaths = 0;
		std::vector<std::string> weapons;                         // the guns the take used ("weapon_ak47")
		std::vector<std::pair<std::string, std::string>> swaps;   // from, to
		int animCueCount = 0;
		std::string animClip;        // the first cue's clip ("" when none)
		float animSpeed = 1.0f;
		bool animLoop = false;
		// Directing it after it was recorded: who it looks at and who it walks after, instead of what was
		// recorded. The take index is only read for Take (-1: that take is gone).
		enum Target : int { AsRecorded = 0, You, OtherTake, Spot };
		int look = AsRecorded, lookTake = -1;
		int walk = AsRecorded, walkTake = -1;
		float walkDistance = 120.0f; // units behind whoever it walks after
		int bends = 0;               // points of its walk pulled aside in Scene
		bool placedActor = false;    // placed, not recorded: it has no walk of its own
	};
	std::vector<Take> takes;
	bool showPaths = true;           // the walks are drawn in the world
	bool sceneSaved = false;         // this map has a saved scene file
	bool takesUnsaved = false;       // the takes changed since the last Save or Load

	// ---- the Player model dropdown ------------------------------------------------------------------
	struct Agent {
		std::string model;           // "agents/models/ctm_sas/ctm_sas.vmdl"
		std::string name;            // "Default CT Agent"
	};
	std::vector<Agent> agents;

	// ---- the animation catalog -----------------------------------------------------------------------------
	enum ClipCategory : int { Locomotion = 0, Crouch, Weapon, Gestures, Idle, Reactions, Cinematic, CategoryCount };
	struct Clip {
		std::string id;              // "hla_run_forward"
		std::string name;            // "Metrocop: Run forward"
		int category = Locomotion;   // ClipCategory
		float duration = 0.0f;       // seconds
		bool loopable = false;
		bool rootMotion = false;
		int weaponClass = 0;         // 0 unarmed, 1 rifle, 2 pistol, 3 grenade
		float rootSpeed = 0.0f;      // units per second the clip travels (0: in place)
	};
	std::vector<Clip> clips;
	bool catalogLoaded = false;      // false until `mirv_filmmaker takes anim catalog` has loaded the pack
	std::string catalogStatus;       // the pack loader's word when it found nothing ("pack not found ...")
};

} // namespace Ui
} // namespace Filmmaker
