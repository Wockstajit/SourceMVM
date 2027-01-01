// Fills Ui::FollowModel from the follow camera: the same state FollowCamera::BuildStateJson hands the
// Panorama editor (the bone picker's projected dots included), read through the repo's JSON parser, so
// the native Follow section and the old inspector read exactly the same feature state. Main thread.

#include "UiModelFill.h"

#include "../../Movie/FollowCamera.h"
#include "../../Platform/JsonParser.h"

#include <string>

namespace Filmmaker {
namespace Ui {

namespace {

const JsonValue* Get(const JsonValue& o, const char* key) { return o.Find(key); }
double Num(const JsonValue& o, const char* key, double def = 0.0) { const JsonValue* v = Get(o, key); return v ? v->AsNumber(def) : def; }
bool Bool(const JsonValue& o, const char* key, bool def = false) { const JsonValue* v = Get(o, key); return v ? v->AsBool(def) : def; }
std::string Str(const JsonValue& o, const char* key) { const JsonValue* v = Get(o, key); return v ? v->AsString() : std::string(); }

void Triple(const JsonValue& o, const char* key, float* out) {
	const JsonValue* v = Get(o, key);
	if (!v || v->type != JsonValue::Type::Array) return;
	for (size_t i = 0; i < 3 && i < v->arr.size(); ++i) out[i] = (float)v->arr[i].AsNumber();
}

double At(const JsonValue& a, size_t i, double def = 0.0) { return i < a.arr.size() ? a.arr[i].AsNumber(def) : def; }
std::string AtStr(const JsonValue& a, size_t i) { return i < a.arr.size() ? a.arr[i].AsString() : std::string(); }
bool AtBool(const JsonValue& a, size_t i) {
	if (i >= a.arr.size()) return false;
	return a.arr[i].type == JsonValue::Type::Bool ? a.arr[i].boolean : a.arr[i].AsNumber() != 0.0;
}

FollowModel::AttachPoint ParseAttachPoint(const JsonValue& p) {
	FollowModel::AttachPoint out;
	out.id = Str(p, "id");
	out.label = Str(p, "label");
	out.kind = Str(p, "kind");
	out.valid = Bool(p, "valid");
	return out;
}

} // namespace

void FillFollowModel(FollowModel& out) {
	static std::string s_lastJson;
	static const FollowModel* s_lastOut = nullptr;
	std::string json = FollowCameraRef().BuildStateJson();
	if (json == s_lastJson && s_lastOut == &out) return;
	s_lastJson.swap(json);
	s_lastOut = &out;

	out = FollowModel();
	JsonValue root;
	if (!JsonParse(s_lastJson, root) || root.type != JsonValue::Type::Object) return;

	out.enabled = Bool(root, "enabled");
	out.hasCamera = Bool(root, "hasCamera");
	out.repositioning = Bool(root, "repositioning");
	out.mode = Num(root, "mode") == 1.0 ? FollowModel::Mode::Attach : FollowModel::Mode::LockOn;
	const int type = (int)Num(root, "type");
	out.type = type == 1 ? FollowModel::Type::Grenade : type == 2 ? FollowModel::Type::Weapon : FollowModel::Type::Player;
	const int source = (int)Num(root, "weaponSource");
	out.weaponSource = source == 1 ? FollowModel::WeaponSource::Held : source == 2 ? FollowModel::WeaponSource::Dropped : FollowModel::WeaponSource::Auto;
	out.weaponPlayerIndex = (int)Num(root, "weaponPlayerIndex", -1);
	out.weaponFilterPlayer = (int)Num(root, "weaponFilterPlayer", -1);

	out.targetIndex = (int)Num(root, "targetIndex", -1);
	out.targetHandle = (uint64_t)Num(root, "targetHandle");
	out.targetValid = Bool(root, "targetValid");
	out.targetDead = Bool(root, "targetDead");
	out.deathElapsed = (float)Num(root, "deathElapsed");
	out.targetName = Str(root, "targetName");
	out.targetDistance = (float)Num(root, "targetDistance");
	out.distanceLevel = (int)Num(root, "distanceLevel");
	out.message = Str(root, "message");
	out.grenadePending = Bool(root, "grenadePending");
	out.grenadeThrowTick = (int)Num(root, "grenadeThrowTick", -1);
	out.grenadeSeekTick = (int)Num(root, "grenadeSeekTick", -1);
	out.debug = Bool(root, "debug");

	Triple(root, "offset", out.offset);
	Triple(root, "rotation", out.rotation);
	out.fov = (float)Num(root, "fov", 90.0);
	out.look = (float)Num(root, "look");
	out.position = (float)Num(root, "position");
	out.prediction = (float)Num(root, "prediction");
	out.deadzone = (float)Num(root, "deadzone");
	out.maxTurn = (float)Num(root, "maxTurn", 720.0);

	out.autoDead = Bool(root, "autoDead");
	out.deathHold = (float)Num(root, "deathHold", 3.0);
	out.switchWeapon = Bool(root, "switchWeapon");
	out.switchBomb = Bool(root, "switchBomb");
	out.holdLast = Bool(root, "holdLast", true);

	out.attachment = Str(root, "attachment");
	out.levelAim = Bool(root, "levelAim");
	out.clearance = Bool(root, "clearance", true);

	if (const JsonValue* v = Get(root, "attachPoints"))
		for (const JsonValue& p : v->arr) out.attachPoints.push_back(ParseAttachPoint(p));

	if (const JsonValue* d = Get(root, "attachDebug")) {
		FollowModel::AttachDebug& a = out.attachDebug;
		a.active = Bool(*d, "active");
		a.entityIndex = (int)Num(*d, "entityIndex", -1);
		a.attachId = Str(*d, "attachId");
		a.source = Str(*d, "source");
		Triple(*d, "rawTarget", a.rawTarget);
		Triple(*d, "camera", a.camera);
		a.distance = (float)Num(*d, "distance");
		a.aimError = (float)Num(*d, "aimError");
		a.jitter = (float)Num(*d, "jitter");
		a.cameraDelta = (float)Num(*d, "cameraDelta");
		a.targetDelta = (float)Num(*d, "targetDelta");
	}

	if (const JsonValue* v = Get(root, "players")) {
		for (const JsonValue& p : v->arr) {
			FollowModel::Player pl;
			pl.index = (int)Num(p, "index", -1);
			pl.name = Str(p, "name");
			pl.team = Str(p, "team");
			pl.alive = Bool(p, "alive", true);
			out.players.push_back(pl);
		}
	}

	if (const JsonValue* v = Get(root, "candidates")) {
		for (const JsonValue& j : v->arr) {
			FollowModel::Candidate c;
			c.index = (int)Num(j, "index", -1);
			c.handle = (uint64_t)Num(j, "handle");
			c.name = Str(j, "name");
			c.className = Str(j, "className");
			c.team = Str(j, "team");
			c.ownerName = Str(j, "ownerName");
			c.status = Str(j, "status");
			c.grenadeType = Str(j, "grenadeType");
			c.alive = Bool(j, "alive", true);
			c.isWeapon = Bool(j, "isWeapon");
			c.isBomb = Bool(j, "isBomb");
			c.dropped = Bool(j, "dropped");
			c.held = Bool(j, "held");
			c.current = Bool(j, "current");
			c.ownerIndex = (int)Num(j, "ownerIndex", -1);
			c.throwTick = (int)Num(j, "throwTick", -1);
			c.tickDelta = (int)Num(j, "tickDelta");
			c.distance = (float)Num(j, "distance");
			c.distanceLevel = (int)Num(j, "distanceLevel");
			out.candidates.push_back(c);

			// The Mount list falls back to the selected candidate's own points when the camera has
			// none of its own to report.
			const bool selected = (c.index == out.targetIndex && out.targetIndex >= 0) || (c.handle != 0 && c.handle == out.targetHandle);
			if (selected && out.attachPoints.empty()) {
				if (const JsonValue* pts = Get(j, "attachPoints"))
					for (const JsonValue& p : pts->arr) out.attachPoints.push_back(ParseAttachPoint(p));
				if (out.attachPoints.empty())
					if (const JsonValue* names = Get(j, "attachments"))
						for (const JsonValue& n : names->arr) {
							FollowModel::AttachPoint a;
							a.id = n.AsString();
							a.label = a.id;
							a.kind = "attachment";
							a.valid = true;
							out.attachPoints.push_back(a);
						}
			}
		}
	}

	out.eventStatus = (int)Num(root, "eventStatus");
	out.eventScanSeconds = (float)(Num(root, "eventScanElapsedMs") / 1000.0);
	out.eventError = Str(root, "eventError");
	out.eventCount = (int)Num(root, "eventCount");
	out.selectedEvent = (int)Num(root, "selectedEvent", -1);
	if (const JsonValue* v = Get(root, "events")) {
		for (const JsonValue& j : v->arr) {
			FollowModel::Event e;
			e.index = (int)Num(j, "index");
			e.tick = (int)Num(j, "tick");
			e.type = Str(j, "type");
			e.item = Str(j, "item");
			e.ownerName = Str(j, "ownerName");
			out.events.push_back(e);
		}
	}

	// The Bone Picker: {"open":false}, or its skeleton, gun points and player tags.
	const JsonValue* pk = Get(root, "picker");
	if (pk && Bool(*pk, "open")) {
		FollowModel::Picker& p = out.picker;
		p.open = true;
		p.entity = (int)Num(*pk, "entity", -1);
		p.name = Str(*pk, "name");
		p.team = (int)Num(*pk, "team");
		p.selected = Str(*pk, "selected");
		p.selectedGun = Bool(*pk, "selectedGun");
		p.gunName = Str(*pk, "gunName");
		p.distance = (float)Num(*pk, "distance", 150.0);
		p.minDistance = (float)Num(*pk, "minDistance", 12.0);
		p.maxDistance = (float)Num(*pk, "maxDistance", 400.0);
		p.preview = Bool(*pk, "preview");
		p.playing = Bool(*pk, "playing");
		if (const JsonValue* v = Get(*pk, "bones")) {
			for (const JsonValue& b : v->arr) {          // [name, parent, x, y, visible]
				FollowModel::Picker::Bone bone;
				bone.name = AtStr(b, 0);
				bone.parent = (int)At(b, 1, -1);
				bone.x = (float)At(b, 2, -1);
				bone.y = (float)At(b, 3, -1);
				bone.visible = AtBool(b, 4);
				p.bones.push_back(bone);
			}
		}
		if (const JsonValue* v = Get(*pk, "gun")) {
			for (const JsonValue& g : v->arr) {          // [id, parent, x, y, visible, label]
				FollowModel::Picker::GunPoint point;
				point.id = AtStr(g, 0);
				point.parent = (int)At(g, 1, -1);
				point.x = (float)At(g, 2, -1);
				point.y = (float)At(g, 3, -1);
				point.visible = AtBool(g, 4);
				point.label = AtStr(g, 5);
				p.gun.push_back(point);
			}
		}
		if (const JsonValue* v = Get(*pk, "players")) {
			for (const JsonValue& pl : v->arr) {         // [entity, name, team, alive, x, y]
				FollowModel::Picker::PickPlayer player;
				player.entity = (int)At(pl, 0, -1);
				player.name = AtStr(pl, 1);
				player.team = (int)At(pl, 2);
				player.alive = AtBool(pl, 3);
				player.x = (float)At(pl, 4, -1);
				player.y = (float)At(pl, 5, -1);
				p.players.push_back(player);
			}
		}
	}
}

} // namespace Ui
} // namespace Filmmaker
