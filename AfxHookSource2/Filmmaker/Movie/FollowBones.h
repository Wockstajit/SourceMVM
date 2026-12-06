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

// World position and orientation of the named bone, from the pose drawn this frame. False when
// the model has no bone of that name or the pose cannot be read, or reads as zeros.
bool FollowReadBone(CEntityInstance* entity, const std::string& boneName, FollowVec3& pos, FollowAngles& ang);

// Every bone's world position at once, in the order FollowBoneTable lists them. `valid` marks the
// entries that read as a finite point.
bool FollowReadBonePositions(CEntityInstance* entity, std::vector<FollowVec3>& positions, std::vector<bool>& valid);

} // namespace Filmmaker
