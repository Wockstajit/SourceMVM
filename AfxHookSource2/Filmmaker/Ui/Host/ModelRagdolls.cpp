// Fills Ui::RagdollsModel from the features the Panorama RAGDOLLS tab mirrored (Panorama/ConfigHud.cpp's
// state JSON): Death Animations, the Nervous System, the death weapon, ragdoll physics, Method Acting and
// the tab's "Keep between demos" (EffectsPersistence). Main thread.
//
// Every setting has a direct getter and is read every frame. What the features only publish as JSON
// (the clip counts, whether the library loaded and why not, the deaths and bodies active right now, the
// per-player list, the weapons waiting for physics) is built at most every 100 ms and parsed only when
// the text changed: DeathAnimations_AppendStateJson walks the entity list for the players, so it is not
// a per-frame call.
//
// The clip catalog: the library is read once (`mirv_filmmaker deathanim catalog`, which the picker
// sends when it opens, or the first death that plays a clip). Once it has been read this copies
// DeathAnimations_Catalog into a shared list with a new revision, and never again: the library does not
// change while the game runs. The clip counts per source come from DeathAnimations_ClipCount.

#include "UiModelFill.h"

#include "../../Config/EffectsPersistence.h"
#include "../../Movie/DeathAnimations.h"
#include "../../Movie/MethodActing.h"
#include "../../Movie/NervousSystem.h"
#include "../../Movie/RagdollPhysics.h"
#include "../../Movie/RagdollWeapon.h"
#include "../../Platform/JsonParser.h"

#include <chrono>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {

namespace {

using M = RagdollsModel;

// What only the state JSON carries.
struct Published {
	int active = 0;
	std::string status;
	std::vector<M::Player> players;
	int nsActive = 0;
	int physicsWaiting = 0;
};

void Read(const JsonValue& root, Published& out) {
	out = Published();
	if (const JsonValue* v = root.Find("daActive")) out.active = v->AsInt();
	if (const JsonValue* v = root.Find("daStatus")) out.status = v->AsString();
	if (const JsonValue* v = root.Find("nsActive")) out.nsActive = v->AsInt();
	if (const JsonValue* v = root.Find("ragdollPhysicsWaiting")) out.physicsWaiting = v->AsInt();
	if (const JsonValue* list = root.Find("daPlayers")) {
		for (const JsonValue& p : list->arr) {
			M::Player pl;
			if (const JsonValue* v = p.Find("k")) pl.key = v->AsString();
			if (const JsonValue* v = p.Find("n")) pl.name = v->AsString();
			if (const JsonValue* v = p.Find("t")) pl.team = v->AsInt();
			if (const JsonValue* v = p.Find("c")) pl.clip = v->AsString();
			if (const JsonValue* v = p.Find("m")) pl.model = v->AsString();
			if (!pl.key.empty()) out.players.push_back(std::move(pl));
		}
	}
}

} // namespace

void FillRagdollsModel(RagdollsModel& out) {
	using Clock = std::chrono::steady_clock;

	// ---- what only the JSON carries, throttled and parsed on change
	static Published pub;
	static std::string lastText;
	static Clock::time_point lastBuild;
	static bool built = false;
	const Clock::time_point now = Clock::now();
	if (!built || now - lastBuild >= std::chrono::milliseconds(100)) {
		built = true;
		lastBuild = now;
		std::ostringstream o;
		DeathAnimations_AppendStateJson(o);
		NervousSystem_AppendStateJson(o);
		RagdollWeapon_AppendStateJson(o);
		std::string text = o.str();
		if (text != lastText) {
			lastText = std::move(text);
			JsonValue root;
			if (lastText.size() > 1 && lastText[0] == ',' && JsonParse("{" + lastText.substr(1) + "}", root)) Read(root, pub);
		}
	}

	// ---- the catalog, once the library has been read
	static std::shared_ptr<const std::vector<M::Clip>> catalog;
	static unsigned catalogRev = 0;
	const bool libraryRead = DeathAnimations_LibraryRead();
	if (libraryRead && !catalog) {
		std::vector<DeathAnimCatalogClip> lib;
		DeathAnimations_Catalog(lib);
		auto clips = std::make_shared<std::vector<M::Clip>>();
		clips->reserve(lib.size());
		for (DeathAnimCatalogClip& e : lib) {
			M::Clip c;
			c.name = std::move(e.name);
			c.source = e.source;
			c.stance = e.stance;
			c.area = e.area;
			c.side = e.side;
			c.weapon = e.weapon;
			c.frames = e.frames;
			clips->push_back(std::move(c));
		}
		catalog = std::move(clips);
		++catalogRev;
	}

	// ---- the settings, from their getters
	M& m = out;
	m.daOn = DeathAnimations_Enabled();
	m.daSource = DeathAnimations_Source();
	for (int i = 0; i < M::kSources; ++i) m.daClips[i] = DeathAnimations_ClipCount(i);
	m.daLoaded = libraryRead;
	m.daActive = pub.active;
	m.daAssigned = (int)DeathAnimations_PlayerClips().size();
	m.daStatus = pub.status;
	m.daBlendIn = (float)DeathAnimations_BlendIn();
	m.daStrength = (float)DeathAnimations_Strength();
	m.daImpact = (float)DeathAnimations_Impact();
	m.daBlendOut = (float)DeathAnimations_BlendOut();
	m.daWalls = DeathAnimations_Walls();
	m.daSolid = DeathAnimations_Solid();
	if (m.players.size() != pub.players.size()) m.players = pub.players;
	else
		for (size_t i = 0; i < pub.players.size(); ++i) {
			const M::Player& a = m.players[i];
			const M::Player& b = pub.players[i];
			if (a.key != b.key || a.name != b.name || a.team != b.team || a.clip != b.clip || a.model != b.model) {
				m.players = pub.players;
				break;
			}
		}
	m.catalog = catalog;
	m.catalogRev = catalogRev;
	m.catalogLoaded = catalog != nullptr;

	m.nsOn = NervousSystem_Enabled();
	m.nsStrength = (float)NervousSystem_Strength();
	m.nsDuration = (float)NervousSystem_Duration();
	m.nsBlendIn = (float)NervousSystem_BlendIn();
	m.nsBlendOut = (float)NervousSystem_BlendOut();
	m.nsReach = NervousSystem_Reach();
	m.nsBreath = NervousSystem_Breath();
	m.nsWrithe = NervousSystem_Writhe();
	m.nsTwitch = NervousSystem_Twitch();
	m.nsRollOver = NervousSystem_RollOver();
	m.nsActive = pub.nsActive;

	m.weaponKeep = RagdollWeapon_KeepEnabled();
	m.weaponFire = RagdollWeapon_FireEnabled();
	m.weaponHoldMs = (float)RagdollWeapon_HoldDurationMs();
	m.weaponChance = (float)RagdollWeapon_FireChance();
	m.weaponFireMs = (float)RagdollWeapon_FireDurationMs();
	m.weaponPhysicsWaiting = pub.physicsWaiting;

	m.gravity = RagdollPhysics_Get(kRpGravity);
	m.friction = RagdollPhysics_Get(kRpFriction);
	m.limit = RagdollPhysics_Get(kRpLimit);
	m.minAge = RagdollPhysics_Get(kRpMinAge);
	m.collide = RagdollPhysics_Get(kRpCollide) >= 0.5f;

	m.actingOn = MethodActing_Enabled();
	m.actingBlink = MethodActing_BlinkEnabled();
	m.actingSquint = (float)(MethodActing_SquintLevel() * 100.0);
	m.actingGaze = MethodActing_GazeEnabled();
	m.actingDeathEyes = MethodActing_DeathEyesEnabled();

	m.keepRagdolls = EffectsPersistence_Keep("ragdolls");
}

} // namespace Ui
} // namespace Filmmaker
