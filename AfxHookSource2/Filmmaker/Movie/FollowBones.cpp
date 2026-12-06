#include "FollowBones.h"

#include "ModelPoseAccess.h"
#include "RagdollBodies.h"
#include "../../ClientEntitySystem.h"

#include <cmath>
#include <mutex>
#include <string.h>
#include <unordered_map>

namespace Filmmaker {

namespace {

// Player models have about a hundred bones; the walk stops at the first entry that does not read
// as a bone, so this is only a guard against a table that never ends.
constexpr int kMaxBones = 512;

struct CachedTable {
	const void* names = nullptr;
	const void* parents = nullptr;
	std::vector<FollowBoneInfo> bones;
	std::unordered_map<std::string, int> index;
};

std::mutex g_tableMutex;
std::unordered_map<const void*, CachedTable> g_tables;

// Reads (or re-uses) the table for a model. Caller holds g_tableMutex.
const CachedTable* TableOf(const void* model) {
	const char* const* names = nullptr;
	const int16_t* parents = nullptr;
	if (!model || !ModelPoseAccess::ReadTablePointers(model, names, parents)) return nullptr;
	auto found = g_tables.find(model);
	if (found != g_tables.end() && found->second.names == names && found->second.parents == parents)
		return found->second.bones.empty() ? nullptr : &found->second;
	if (g_tables.size() > 256) g_tables.clear();
	CachedTable table;
	table.names = names;
	table.parents = parents;
	for (int b = 0; b < kMaxBones; ++b) {
		char name[96];
		int parent = 0;
		if (!ModelPoseAccess::ReadBoneEntry(names, parents, b, name, sizeof(name), parent) || parent >= b || parent < -1) break;
		table.index.emplace(name, b);
		table.bones.push_back({name, parent});
	}
	auto& kept = g_tables[model] = std::move(table);
	return kept.bones.empty() ? nullptr : &kept;
}

unsigned char* ModelStateAndTable(CEntityInstance* entity, const CachedTable*& table) {
	table = nullptr;
	unsigned char* ms = ModelPoseAccess::ModelStateOf(entity);
	const void* model = ModelPoseAccess::ModelOf(ms);
	if (!model) return nullptr;
	table = TableOf(model);
	return table ? ms : nullptr;
}

bool UsablePoint(const float p[3]) {
	return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2])
		&& std::fabs(p[0]) + std::fabs(p[1]) + std::fabs(p[2]) > 1.0f;
}

} // namespace

CEntityInstance* FollowBoneCarrier(CEntityInstance* entity) {
	if (!entity) return nullptr;
	if (entity->IsPlayerPawn() && entity->GetHealth() == 0) {
		if (CEntityInstance* ragdoll = RagdollBodies::ClientRagdollOf(entity)) return ragdoll;
	}
	return entity;
}

bool FollowBoneTable(CEntityInstance* entity, std::vector<FollowBoneInfo>& out) {
	out.clear();
	std::lock_guard<std::mutex> lock(g_tableMutex);
	const CachedTable* table = nullptr;
	if (!ModelStateAndTable(FollowBoneCarrier(entity), table) || !table) return false;
	out = table->bones;
	return true;
}

bool FollowReadBone(CEntityInstance* entity, const std::string& boneName, FollowVec3& pos, FollowAngles& ang) {
	if (boneName.empty()) return false;
	int index = -1;
	unsigned char* ms = nullptr;
	{
		std::lock_guard<std::mutex> lock(g_tableMutex);
		const CachedTable* table = nullptr;
		ms = ModelStateAndTable(FollowBoneCarrier(entity), table);
		if (!ms || !table) return false;
		const auto it = table->index.find(boneName);
		if (it != table->index.end()) index = it->second;
		else {
			// CS2 writes sides upper case (hand_R); a typed bone:hand_r still finds it.
			for (size_t b = 0; b < table->bones.size() && index < 0; ++b)
				if (0 == _stricmp(table->bones[b].name.c_str(), boneName.c_str())) index = (int)b;
			if (index < 0) return false;
		}
	}
	float p[3], q[4];
	if (!ModelPoseAccess::ReadWorldBone(ms, index, p, q) || !UsablePoint(p)) return false;
	for (float v : q) if (!std::isfinite(v)) return false;
	pos = {p[0], p[1], p[2]};
	ang = FollowQuatToAngles(q[0], q[1], q[2], q[3]);
	return true;
}

bool FollowReadBonePositions(CEntityInstance* entity, std::vector<FollowVec3>& positions, std::vector<bool>& valid) {
	positions.clear();
	valid.clear();
	size_t count = 0;
	unsigned char* ms = nullptr;
	{
		std::lock_guard<std::mutex> lock(g_tableMutex);
		const CachedTable* table = nullptr;
		ms = ModelStateAndTable(FollowBoneCarrier(entity), table);
		if (!ms || !table) return false;
		count = table->bones.size();
	}
	positions.resize(count);
	valid.resize(count, false);
	for (size_t i = 0; i < count; ++i) {
		float p[3], q[4];
		if (!ModelPoseAccess::ReadWorldBone(ms, (int)i, p, q)) return false;
		if (!UsablePoint(p)) continue;
		positions[i] = {p[0], p[1], p[2]};
		valid[i] = true;
	}
	return true;
}

} // namespace Filmmaker
