#pragma once

// A model's named skeleton and the live world pose of any one of its bones, for the Follow
// Camera's bone mounts ("bone:<name>") and the Bone Picker.
//
// The stock player mounts (Head, Chest, Pelvis, the hands) are model ATTACHMENTS the engine
// resolves for us. These are the bones themselves: every joint the model names, read from the
// pose the model is drawn with this frame (Movie/ModelPoseAccess.h). A dead player's bones come
// from its client-side ragdoll when the game made one, the same carriers the ground-fog bodies use.

#include "FollowCameraMath.h"

#include <string>
#include <vector>

class CEntityInstance;

namespace Filmmaker {

// The mount id prefix: "bone:head_0" mounts on the bone named head_0.
constexpr const char* kFollowBonePrefix = "bone:";
inline bool FollowIsBoneMount(const std::string& id) { return id.rfind(kFollowBonePrefix, 0) == 0; }
inline std::string FollowBoneMountName(const std::string& id) {
	return FollowIsBoneMount(id) ? id.substr(5) : std::string();
}
// "gun:<point>" mounts on a point of the gun the player holds: one of its model attachments
// (muzzle_flash, shell_eject, ...) or one of its bones.
constexpr const char* kFollowGunPrefix = "gun:";
inline bool FollowIsGunMount(const std::string& id) { return id.rfind(kFollowGunPrefix, 0) == 0; }
inline std::string FollowGunMountName(const std::string& id) {
	return FollowIsGunMount(id) ? id.substr(4) : std::string();
}

struct FollowBoneInfo {
	std::string name;
	int parent = -1;
};

// The skeleton of the model an entity is drawn with, in bone order (a parent always precedes its
// children). Read once per model and checked against the model's own tables on every use, so a
// model address handed to another model after a map change is read again. False when the model
// or its tables cannot be read. Thread-safe.
bool FollowBoneTable(CEntityInstance* entity, std::vector<FollowBoneInfo>& out);

// The entity whose model carries a player's bones this frame: its client-side ragdoll once it has
// died and the game made one, otherwise the pawn itself.
CEntityInstance* FollowBoneCarrier(CEntityInstance* entity);

// The gun a living player holds: the entity of their active weapon, which has its own model and
// skeleton. Null when the player is dead or holds nothing.
CEntityInstance* FollowHeldWeapon(CEntityInstance* pawn);

// World position and orientation of the named bone, from the pose drawn this frame. False when
// the model has no bone of that name or the pose cannot be read, or reads as zeros.
bool FollowReadBone(CEntityInstance* entity, const std::string& boneName, FollowVec3& pos, FollowAngles& ang);

// Every bone's world position at once, in the order FollowBoneTable lists them. `valid` marks the
// entries that read as a finite point.
bool FollowReadBonePositions(CEntityInstance* entity, std::vector<FollowVec3>& positions, std::vector<bool>& valid);

// A point on a held gun the camera can ride. Attachments are the ones the gun's model answers to
// by name (the same list the Weapon target's Mount row offers); bones are its skeleton, less the
// hand helpers the hands are posed by. `parent` indexes the gun's root bone, for drawing.
struct FollowGunPoint {
	std::string id;
	std::string label;   // English, for the panel to translate; empty for a bone
	bool attachment = false;
	int parent = -1;
};
std::vector<FollowGunPoint> FollowGunPoints(CEntityInstance* gun);
// World transform of a gun point by id: an attachment of that name, else a bone.
bool FollowReadGunPoint(CEntityInstance* gun, const std::string& id, FollowVec3& pos, FollowAngles& ang);

} // namespace Filmmaker
