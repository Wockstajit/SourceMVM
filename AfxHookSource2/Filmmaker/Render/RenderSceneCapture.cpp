#include "RenderSceneCapture.h"

#include "../Cosmetics/CosmeticEntityAccess.h"
#include "../Cosmetics/CosmeticModelSwap.h"
#include "../Cosmetics/CosmeticUiQueries.h"
#include "../Debug/MvmDebugLog.h"
#include "../Movie/FollowTargetProviders.h"
#include "../Movie/ModelPoseAccess.h"
#include "../Movie/RagdollBodies.h"
#include "../Platform/JsonBuilder.h"
#include "../Platform/JsonParser.h"
#include "../../MirvTime.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string_view>
#include <vector>

namespace Filmmaker {
namespace {

constexpr int kMaxBones = 256;

struct Transform {
	float p[3];
	float scale;
	float q[4]; // Source quaternion order, xyzw
};

struct Asset {
	int id;
	std::vector<std::string> bones;
};

struct ViewmodelProjection {
	float offsets[3]{};
	float fov = 0;
	int leftHanded = -1;
	int matrixFrame = -1;
	float inverse[16]{};
	float worldOffset[3]{};
};

struct RenderedModels {
	JsonBuilder assets;
	JsonBuilder entities;
	JsonBuilder events;
	uint64_t viewer = 0;
};

FILE* s_file = nullptr;
bool s_enabled = false;
uint64_t s_requestedPov = 0;
std::map<std::string, Asset> s_assets;
std::map<int, RenderedModels> s_frames;
std::atomic<bool> s_recording{false};
std::mutex s_projectionMutex;
ViewmodelProjection s_projection;
std::mutex s_eventsMutex;
std::vector<JsonBuilder> s_events;

bool ReadSceneTransform(CEntityInstance* entity, Transform& out) {
	const auto& offsets = g_clientDllOffsets;
	if (!offsets.C_BaseEntity.m_pGameSceneNode || !offsets.CGameSceneNode.m_nodeToWorld)
		return false;
	__try {
		const auto* node = *reinterpret_cast<const unsigned char* const*>(
			reinterpret_cast<const unsigned char*>(entity) + offsets.C_BaseEntity.m_pGameSceneNode);
		if (!node) return false;
		out = *reinterpret_cast<const Transform*>(node + offsets.CGameSceneNode.m_nodeToWorld);
		return true;
	} __except (1) { return false; }
}

bool ValidTransform(const Transform& transform) {
	for (float value : transform.p)
		if (!std::isfinite(value) || std::fabs(value) > 1e6f) return false;
	float norm = 0;
	for (float value : transform.q) norm += value * value;
	return norm > 0.5f && norm < 2.0f && std::isfinite(transform.scale);
}

void WriteTransform(JsonBuilder& json, const Transform* transform) {
	json.BeginArray();
	if (transform && ValidTransform(*transform)) {
		for (float component : transform->p) json.ValueDouble(component);
		for (float component : transform->q) json.ValueDouble(component);
		json.ValueDouble(transform->scale);
	}
	json.EndArray();
}

const Asset& DefineAsset(JsonBuilder& definitions, const std::string& path, uint64_t mask,
	const void* model) {
	std::string maskText = std::to_string(mask);
	const auto [entry, inserted] = s_assets.try_emplace(path + '|' + maskText,
		Asset{ static_cast<int>(s_assets.size()), {} });
	Asset& asset = entry->second;
	if (!inserted) return asset;

	const char* const* names = nullptr;
	const int16_t* parents = nullptr;
	if (model && ModelPoseAccess::ReadTablePointers(model, names, parents)) {
		for (int i = 0; i < kMaxBones; ++i) {
			char name[128];
			int parent = 0;
			if (!ModelPoseAccess::ReadBoneEntry(names, parents, i, name, sizeof(name), parent)
				|| parent < -1 || parent >= i) break;
			asset.bones.emplace_back(name);
		}
	}
	definitions.BeginObject();
	definitions.IntField("id", asset.id);
	definitions.StringField("model", path);
	definitions.StringField("meshMask", maskText);
	definitions.Key("bones");
	definitions.BeginArray();
	for (const auto& bone : asset.bones) definitions.ValueString(bone);
	definitions.EndArray();
	definitions.EndObject();
	return asset;
}

bool ReadWorldPose(const unsigned char* state, size_t count, Transform* transforms) {
	constexpr ptrdiff_t kWorldPose = 0x80;
	__try {
		const auto* bones = *reinterpret_cast<const Transform* const*>(state + kWorldPose);
		if (reinterpret_cast<uintptr_t>(bones) < 0x10000) return false;
		for (size_t index = 0; index < count; ++index) transforms[index] = bones[index];
		return true;
	} __except (1) { return false; }
}

bool ReadAttachment(CEntityInstance* entity, const char* name, Transform& transform) {
	__try {
		const auto index = entity->LookupAttachment(name);
		SOURCESDK::Vector point;
		SOURCESDK::Quaternion orientation;
		if (!index || !entity->GetAttachment(index, point, orientation)) return false;
		transform = {{point.x, point.y, point.z}, 1.0f,
			{orientation.x, orientation.y, orientation.z, orientation.w}};
		return true;
	} __except (1) { return false; }
}

// The stickers, charm, name tag and StatTrak count of a weapon. A value the item does not record is
// left out, so the reader never mistakes a default for it.
void WriteExtras(JsonBuilder& json, const EconItemExtras& item) {
	const auto number = [&json](const char* name, const EconValue& value) {
		if (value.has) json.DoubleField(name, value.value);
	};
	bool stickers = false;
	for (const EconSticker& sticker : item.extras.stickers) stickers = stickers || sticker.kit;
	if (stickers) {
		json.Key("stickers");
		json.BeginArray();
		for (int slot = 0; slot < kEconStickerSlots; ++slot) {
			const EconSticker& sticker = item.extras.stickers[slot];
			if (!sticker.kit) continue;
			json.BeginObject();
			json.IntField("slot", slot);
			json.IntField("kit", sticker.kit);
			number("wear", sticker.wear);
			number("scale", sticker.scale);
			number("rotation", sticker.rotation);
			number("offsetX", sticker.offsetX);
			number("offsetY", sticker.offsetY);
			if (sticker.hasSchema) json.IntField("schema", sticker.schema);
			json.EndObject();
		}
		json.EndArray();
	}
	const EconCharm& charm = item.extras.charm;
	if (charm.kit) {
		json.Key("charm");
		json.BeginObject();
		json.IntField("kit", charm.kit);
		number("offsetX", charm.offsetX);
		number("offsetY", charm.offsetY);
		number("offsetZ", charm.offsetZ);
		if (charm.hasSeed) json.IntField("seed", charm.seed);
		if (charm.sticker) json.IntField("sticker", charm.sticker);
		json.EndObject();
	}
	if (item.nameTag[0]) json.StringField("nameTag", item.nameTag);
	if (item.extras.hasStatTrak) json.IntField("statTrak", item.extras.statTrak);
}

// `finish` is the paint the entity is drawn with, when it has one, and `extras` what else is on it.
// A first-person copy takes both from the item it shows, because the copy itself is not an econ
// entity. `wearer` is the player a glove model is worn by, so the reader knows whose default gloves
// it replaces; for a weapon module it is the weapon that carries it.
void WriteEntity(JsonBuilder& entities, JsonBuilder& definitions, CEntityInstance* entity,
	const char* role, bool weapon = false, std::string_view label = {}, const EconFinish* finish = nullptr,
	CEntityInstance* wearer = nullptr, const EconItemExtras* extras = nullptr) {
	if (!entity) return;
	const auto handle = entity->GetHandle();
	if (!handle.IsValid()) return;
	char path[320];
	CosmeticReadEntityModelPath(entity, path, sizeof(path));
	if (!path[0]) return;
	Transform root{};
	if (!ReadSceneTransform(entity, root) || !ValidTransform(root)) return;
	auto* state = ModelPoseAccess::ModelStateOf(entity);
	const void* model = ModelPoseAccess::ModelOf(state);
	const Asset& asset = DefineAsset(definitions, path, ReadEntityMeshGroupMask(entity), model);

	entities.BeginObject();
	entities.IntField("handle", static_cast<uint32_t>(handle.ToInt()));
	entities.IntField("asset", asset.id);
	entities.StringField("role", role);
	if (std::string_view(role) == "breakable") entities.IntField("entityIndex", handle.GetEntryIndex());
	if (!label.empty()) entities.StringField("label", std::string(label));
	if (wearer && wearer->GetHandle().IsValid())
		entities.IntField("wearer", static_cast<uint32_t>(wearer->GetHandle().ToInt()));
	entities.Key("world");
	WriteTransform(entities, &root);
	entities.Key("bones");
	entities.BeginArray();
	Transform poses[kMaxBones];
	if (state && !asset.bones.empty() && ReadWorldPose(state, asset.bones.size(), poses)) {
		for (size_t i = 0; i < asset.bones.size(); ++i) WriteTransform(entities, &poses[i]);
	}
	entities.EndArray();
	if (finish && finish->paintKit > 0) {
		entities.Key("finish");
		entities.BeginObject();
		entities.IntField("item", finish->def);
		entities.IntField("paintKit", finish->paintKit);
		entities.IntField("seed", finish->seed);
		entities.DoubleField("wear", finish->wear);
		entities.EndObject();
	}
	if (extras) WriteExtras(entities, *extras);
	if (weapon) {
		Transform muzzle;
		if (ReadAttachment(entity, "muzzle", muzzle) || ReadAttachment(entity, "muzzle_flash", muzzle)) {
			entities.Key("muzzle");
			WriteTransform(entities, &muzzle);
		}
	}
	entities.EndObject();
}

CEntityInstance* WeaponFor(CEntityInstance* pawn) {
	const auto handle = pawn->GetActiveWeaponHandle();
	return handle.IsValid() ? EntityAt(handle.GetEntryIndex()) : nullptr;
}

bool IsGloveModel(CEntityInstance* entity) {
	char path[320];
	CosmeticReadEntityModelPath(entity, path, sizeof(path));
	return std::strstr(path, "/arms/glove") != nullptr;
}

int ReadChildOwners(CEntityInstance* entity, CEntityInstance** children, int capacity) {
	const auto& offsets = g_clientDllOffsets;
	if (!entity || !offsets.C_BaseEntity.m_pGameSceneNode || !offsets.CGameSceneNode.m_pChild ||
		!offsets.CGameSceneNode.m_pNextSibling || !offsets.CGameSceneNode.m_pOwner) return 0;
	int count = 0;
	__try {
		const auto* node = *reinterpret_cast<const unsigned char* const*>(
			reinterpret_cast<const unsigned char*>(entity) + offsets.C_BaseEntity.m_pGameSceneNode);
		if (!node) return 0;
		const auto* child = *reinterpret_cast<const unsigned char* const*>(node + offsets.CGameSceneNode.m_pChild);
		for (int guard = 0; child && guard < 64 && count < capacity; ++guard) {
			auto* owner = *reinterpret_cast<CEntityInstance* const*>(child + offsets.CGameSceneNode.m_pOwner);
			if (owner) children[count++] = owner;
			child = *reinterpret_cast<const unsigned char* const*>(child + offsets.CGameSceneNode.m_pNextSibling);
		}
	} __except (1) {}
	return count;
}

// What the recorder read off one weapon and which models the game hangs on it, for mvm_debug.
void LogWeaponItem(const char* role, CEntityInstance* weapon, const EconItemExtras& item) {
	if (!weapon || !MvmDebugLog_Active()) return;
	for (int slot = 0; slot < kEconStickerSlots; ++slot) {
		const EconSticker& sticker = item.extras.stickers[slot];
		if (!sticker.kit) continue;
		MvmDebugLog_Linef("scene.items", "%s slot=%d sticker=%u wear=%s%.4f rotation=%s%.2f offset=%s(%.5f,%.5f) schema=%s%u",
			role, slot, sticker.kit, sticker.wear.has ? "" : "absent:", sticker.wear.value,
			sticker.rotation.has ? "" : "absent:", sticker.rotation.value,
			sticker.offsetX.has || sticker.offsetY.has ? "" : "absent:", sticker.offsetX.value, sticker.offsetY.value,
			sticker.hasSchema ? "" : "absent:", sticker.schema);
	}
	const EconCharm& charm = item.extras.charm;
	MvmDebugLog_Linef("scene.items", "%s charm=%u seed=%s%u position=%s(%.4f,%.4f,%.4f) statTrak=%s%u nameTag='%s'",
		role, charm.kit, charm.hasSeed ? "" : "absent:", charm.seed, charm.offsetX.has ? "" : "absent:",
		charm.offsetX.value, charm.offsetY.value, charm.offsetZ.value, item.extras.hasStatTrak ? "" : "absent:",
		item.extras.statTrak, item.nameTag);
}

void LogChild(const char* role, CEntityInstance* child) {
	if (!MvmDebugLog_Active()) return;
	char path[320] = "";
	CosmeticReadEntityModelPath(child, path, sizeof(path));
	const char* className = child->GetClientClassName();
	MvmDebugLog_Linef("scene.items", "%s child class=%s model='%s'", role, className ? className : "?", path);
}

// The StatTrak counter, name plate and charm are client-side models the game parents to the weapon.
// Recording them keeps the placement and charm swing the game computed.
void WriteWeaponModules(JsonBuilder& entities, JsonBuilder& definitions, CEntityInstance* weapon, bool log) {
	constexpr int kMaxChildren = 16;
	CEntityInstance* children[kMaxChildren];
	int total = ReadChildOwners(weapon, children, kMaxChildren);
	for (int index = 0; index < total; ++index) {
		CEntityInstance* child = children[index];
		if (log) LogChild("weapon", child);
		char path[320];
		CosmeticReadEntityModelPath(child, path, sizeof(path));
		if (std::strstr(path, "weapons/models/shared/stattrak/") || std::strstr(path, "weapons/models/shared/nametag/")
			|| std::strstr(path, "weapons/keychains/"))
			WriteEntity(entities, definitions, child, "weaponModule", false, {}, nullptr, weapon);
		total += ReadChildOwners(child, children + total, kMaxChildren - total);
	}
}

void WriteWeapon(JsonBuilder& entities, JsonBuilder& definitions, CEntityInstance* weapon, const char* role,
	bool log) {
	EconFinish finish;
	const bool painted = ReadEconEntityFinish(weapon, finish);
	EconItemExtras extras;
	const bool carries = ReadEconEntityExtras(weapon, extras);
	if (log && carries) LogWeaponItem(role, weapon, extras);
	WriteEntity(entities, definitions, weapon, role, true, {}, painted ? &finish : nullptr, nullptr,
		carries ? &extras : nullptr);
	WriteWeaponModules(entities, definitions, weapon, log && carries);
}

void WriteViewmodelAttachments(JsonBuilder& entities, JsonBuilder& definitions,
	CEntityInstance* arms, CEntityInstance* weapon, const EconFinish* gloves) {
	constexpr int kMaxChildren = 32;
	CEntityInstance* children[kMaxChildren];
	int total = ReadChildOwners(arms, children, kMaxChildren);
	total += ReadChildOwners(weapon, children + total, kMaxChildren - total);
	std::set<CEntityInstance*> seen{arms, weapon};
	for (int index = 0; index < total; ++index) {
		CEntityInstance* child = children[index];
		if (!seen.insert(child).second) continue;
		WriteEntity(entities, definitions, child, "viewAttachment", false, {},
			gloves && IsGloveModel(child) ? gloves : nullptr);
		total += ReadChildOwners(child, children + total, kMaxChildren - total);
	}
}

bool IsBreakableModel(std::string_view designer) {
	return designer == "func_breakable" || designer == "func_breakable_surf"
		|| designer == "prop_dynamic_breakable" || designer == "prop_door_rotating"
		|| designer.rfind("prop_physics", 0) == 0 || designer.rfind("prop_breakable", 0) == 0;
}

void WriteDeathPose(JsonBuilder& entities, JsonBuilder& definitions, CEntityInstance* pawn) {
	// After death the controller can switch to a spectator before the body settles.
	// Sample the client model's rendered bones, falling back to an in-place ragdoll.
	auto* body = RagdollBodies::ClientRagdollOf(pawn);
	if (!body) {
		RagdollBodies::BodySet bodies{};
		char why[256]{};
		if (!RagdollBodies::Acquire(pawn, bodies, why, sizeof(why))) return;
		body = bodies.carrier;
	}
	if (body) WriteEntity(entities, definitions, body, "ragdoll");
}

bool WriteLine(const std::string& line) {
	return std::fwrite(line.data(), 1, line.size(), s_file) == line.size()
		&& std::fputc('\n', s_file) != EOF;
}

} // namespace

bool RenderSceneCapture_Enabled() { return s_enabled; }
void RenderSceneCapture_SetEnabled(bool enabled, uint64_t pov) {
	s_enabled = enabled;
	s_requestedPov = enabled ? pov : 0;
}
uint64_t RenderSceneCapture_Pov() { return s_requestedPov; }
uint64_t RenderSceneCapture_Viewer(int frameIndex) {
	const auto sample = s_frames.find(frameIndex);
	return sample == s_frames.end() ? 0 : sample->second.viewer;
}

bool RenderSceneCapture_Open(const std::wstring& directory) {
	RenderSceneCapture_Close();
	if (_wfopen_s(&s_file, (directory + L"\\scene.jsonl").c_str(), L"wb") || !s_file) return false;
	if (!WriteLine("{\"format\":\"SourceMVM scene\",\"version\":1}")) return false;
	s_recording.store(true, std::memory_order_release);
	return true;
}

void RenderSceneCapture_Collect(int frameIndex) {
	if (frameIndex < 0 || !RenderSceneCapture_WantsProjection()) return;
	auto [entry, inserted] = s_frames.try_emplace(frameIndex);
	if (!inserted) return;
	auto& sample = entry->second;
	auto& definitions = sample.assets;
	auto& entities = sample.entities;
	definitions.BeginArray();
	entities.BeginArray();
	CEntityInstance* viewer = EntityAt(AfxGetSpectatedPawnIndexHeld());
	if (!viewer) viewer = AfxGetLocalViewerPawn();
	if (viewer && viewer->IsPlayerPawn()) {
		const auto controllerHandle = viewer->GetPlayerControllerHandle();
		if (auto* controller = controllerHandle.IsValid() ? EntityAt(controllerHandle.GetEntryIndex()) : nullptr)
			sample.viewer = controller->GetSteamId();
		CEntityInstance* weapon = WeaponFor(viewer);
		const std::string weaponClass = DesignerClass(weapon);
		void* firstPersonWeapon = nullptr;
		void* firstPersonArms = nullptr;
		ResolveViewmodelWeaponEntityIndex(reinterpret_cast<unsigned char*>(viewer), weaponClass.c_str(),
			nullptr, 0, &firstPersonWeapon, &firstPersonArms);
		auto* viewArms = static_cast<CEntityInstance*>(firstPersonArms);
		auto* viewWeapon = static_cast<CEntityInstance*>(firstPersonWeapon);
		EconFinish weaponFinish, gloveFinish;
		const bool paintedWeapon = ReadEconEntityFinish(weapon, weaponFinish);
		const bool paintedGloves = ReadPawnGloveFinish(viewer, gloveFinish);
		EconItemExtras extras;
		const bool carries = ReadEconEntityExtras(weapon, extras);
		if (frameIndex == 0 && viewWeapon && MvmDebugLog_Active()) {
			if (carries) LogWeaponItem("viewWeapon", viewWeapon, extras);
			CEntityInstance* children[16];
			const int count = ReadChildOwners(viewWeapon, children, 16);
			for (int index = 0; index < count; ++index) LogChild("viewWeapon", children[index]);
		}
		WriteEntity(entities, definitions, viewArms, "viewArms");
		WriteEntity(entities, definitions, viewWeapon, "viewWeapon", true, {},
			paintedWeapon ? &weaponFinish : nullptr, nullptr, carries ? &extras : nullptr);
		WriteViewmodelAttachments(entities, definitions, viewArms, viewWeapon,
			paintedGloves ? &gloveFinish : nullptr);
	}
	// Client controllers are the authoritative roster. Their pawns are replaced on respawn.
	for (int index = 1, end = GetHighestEntityIndex(); index <= end; ++index) {
		CEntityInstance* entity = EntityAt(index);
		if (!entity) continue;
		if (!entity->IsPlayerController()) {
			const std::string designer = DesignerClass(entity);
			if (entity->IsPlayerPawn() && !entity->GetHealth())
				WriteDeathPose(entities, definitions, entity);
			else if (IsBreakableModel(designer))
				WriteEntity(entities, definitions, entity, "breakable");
			else if (IsGrenadeClass(designer)) WriteEntity(entities, definitions, entity, "projectile");
			else if (designer.rfind("weapon_", 0) == 0 && IsDroppedWeapon(entity, designer))
				WriteWeapon(entities, definitions, entity, "droppedWeapon", frameIndex == 0);
			else if (designer == "planted_c4") WriteEntity(entities, definitions, entity, "plantedBomb");
			continue;
		}
		const auto handle = entity->GetPlayerPawnHandle();
		CEntityInstance* pawn = handle.IsValid() ? EntityAt(handle.GetEntryIndex()) : nullptr;
		if (!pawn || !pawn->IsPlayerPawn() || !pawn->GetHealth()) continue;
		const bool pov = pawn == viewer;
		const char* name = entity->GetPlayerName();
		WriteEntity(entities, definitions, pawn, pov ? "povPlayer" : "player", false,
			name ? std::string_view(name, strnlen_s(name, 128)) : std::string_view{});
		WriteWeapon(entities, definitions, WeaponFor(pawn), pov ? "povWeapon" : "weapon", frameIndex == 0);
		// Skinned gloves are their own model, worn over a body that hides its default pair.
		EconFinish gloveFinish;
		const int gloves = PawnGloveEntityIndex(reinterpret_cast<unsigned char*>(pawn));
		const bool paintedGloves = ReadPawnGloveFinish(pawn, gloveFinish);
		// The glove model is a client-only entity, above the networked range EntityAt covers.
		CEntityInstance* gloveEntity = gloves > 0 ? RagdollBodies::EntityInSlot(gloves) : nullptr;
		if (frameIndex == 0 && MvmDebugLog_Active()) {
			char glovePath[320] = "";
			if (gloveEntity) CosmeticReadEntityModelPath(gloveEntity, glovePath, sizeof(glovePath));
			MvmDebugLog_Linef("scene.gloves", "pawn=%d gloveEntity=%d model='%s' painted=%d item=%d paintKit=%d seed=%d wear=%.4f",
				handle.GetEntryIndex(), gloves, glovePath, paintedGloves ? 1 : 0, gloveFinish.def,
				gloveFinish.paintKit, gloveFinish.seed, gloveFinish.wear);
		}
		if (gloveEntity && paintedGloves)
			WriteEntity(entities, definitions, gloveEntity, pov ? "povGloves" : "gloves", false, {}, &gloveFinish, pawn);
	}
	entities.EndArray();
	definitions.EndArray();
	sample.events.BeginArray();
	{
		std::lock_guard lock(s_eventsMutex);
		for (const auto& event : s_events) sample.events.ValueJson(event);
		s_events.clear();
	}
	sample.events.EndArray();
}

bool RenderSceneCapture_Append(int frameIndex, int demoTick) {
	if (!s_file) return false;
	const auto found = s_frames.find(frameIndex);
	if (found == s_frames.end()) return false;
	const auto& sample = found->second;
	ViewmodelProjection projection;
	{
		std::lock_guard lock(s_projectionMutex);
		projection = s_projection;
	}
	JsonBuilder timing;
	timing.BeginObject();
	timing.IntField("frame", frameIndex);
	timing.IntField("tick", demoTick);
	if (sample.viewer) timing.StringField("viewedSteamId", std::to_string(sample.viewer));
	if (projection.fov > 0 && projection.fov < 180.0f) {
		timing.DoubleField("viewFov", projection.fov);
		timing.Key("viewOffsets");
		timing.BeginArray();
		for (float offset : projection.offsets) timing.ValueDouble(offset);
		timing.EndArray();
	}
	if (projection.leftHanded >= 0) timing.BoolField("leftHanded", projection.leftHanded != 0);
	if (projection.matrixFrame == frameIndex) {
		timing.Key("viewProjectionToWorld");
		timing.BeginArray();
		for (float element : projection.inverse) timing.ValueDouble(element);
		timing.EndArray();
		timing.Key("viewWorldOffset");
		timing.BeginArray();
		for (float element : projection.worldOffset) timing.ValueDouble(element);
		timing.EndArray();
	}
	timing.Key("assets");
	timing.ValueJson(sample.assets);
	timing.Key("entities");
	timing.ValueJson(sample.entities);
	timing.Key("events");
	timing.ValueJson(sample.events);
	timing.EndObject();
	s_frames.erase(found);
	return WriteLine(timing.Str());
}

bool RenderSceneCapture_Close() {
	s_recording.store(false, std::memory_order_release);
	{
		std::lock_guard lock(s_projectionMutex);
		s_projection = {};
	}
	s_assets.clear();
	s_frames.clear();
	{
		std::lock_guard lock(s_eventsMutex);
		s_events.clear();
	}
	const bool closed = !s_file || std::fclose(s_file) == 0;
	s_file = nullptr;
	return closed;
}

void RenderSceneCapture_ViewmodelProjection(const float* offsets, const float* fov) {
	if (!s_recording.load(std::memory_order_acquire) || !offsets || !fov) return;
	if (!std::isfinite(*fov)) return;
	for (int i = 0; i < 3; ++i) if (!std::isfinite(offsets[i])) return;
	std::lock_guard lock(s_projectionMutex);
	s_projection.fov = *fov;
	for (int i = 0; i < 3; ++i) s_projection.offsets[i] = offsets[i];
}

void RenderSceneCapture_ViewmodelHand(bool leftHanded) {
	if (!s_recording.load(std::memory_order_acquire)) return;
	std::lock_guard lock(s_projectionMutex);
	s_projection.leftHanded = leftHanded;
}

bool RenderSceneCapture_WantsProjection() {
	return s_recording.load(std::memory_order_acquire);
}

void RenderSceneCapture_ViewProjection(int frameIndex, const float* inverse, const float* offset) {
	if (frameIndex < 0 || !RenderSceneCapture_WantsProjection()) return;
	for (int i = 0; i < 16; ++i) if (!std::isfinite(inverse[i])) return;
	for (int i = 0; i < 3; ++i) if (!std::isfinite(offset[i])) return;
	std::lock_guard lock(s_projectionMutex);
	for (int i = 0; i < 16; ++i) s_projection.inverse[i] = inverse[i];
	for (int i = 0; i < 3; ++i) s_projection.worldOffset[i] = offset[i];
	s_projection.matrixFrame = frameIndex;
}

bool RenderSceneCapture_WantsEvent(const char* name) {
	if (!name || !s_recording.load(std::memory_order_acquire)) return false;
	const std::string_view event = name;
	for (const std::string_view wanted : {"weapon_fire", "weapon_reload", "bullet_impact", "grenade_thrown",
		"hegrenade_detonate", "flashbang_detonate", "smokegrenade_detonate", "smokegrenade_expired",
		"inferno_startburn", "inferno_expire", "decoy_started", "decoy_detonate", "bomb_exploded",
		"player_hurt", "player_death", "player_blind", "break_prop", "break_breakable",
		"prop_break", "cs_break_prop", "cs_break_breakable", "glass_break"})
		if (event == wanted) return true;
	return false;
}

void RenderSceneCapture_Particle(const char* definition, int tick, bool firstPerson) {
	JsonBuilder event;
	event.BeginObject();
	event.StringField("kind", "particle_spawn");
	event.StringField("definition", definition);
	event.IntField("eventTick", tick);
	event.BoolField("firstPerson", firstPerson);
	event.EndObject();
	std::lock_guard lock(s_eventsMutex);
	if (s_recording.load(std::memory_order_acquire)) s_events.push_back(std::move(event));
}

void RenderSceneCapture_GameEvent(const char* name, const char* eventData) {
	JsonValue data;
	if (!JsonParse(eventData, data) || data.type != JsonValue::Type::Object) return;
	JsonBuilder event;
	event.BeginObject();
	event.StringField("kind", name);
	double tick = 0;
	if (g_MirvTime.GetFractionalDemoTick(tick)) event.DoubleField("eventTick", tick);
	for (const char* field : {"userid", "attacker", "entityid", "entindex"}) {
		if (const auto* value = data.Find(field)) event.IntField(field, value->AsInt(-1));
	}
	if (const auto* weapon = data.Find("weapon"); weapon && weapon->type == JsonValue::Type::String)
		event.StringField("weapon", weapon->str);
	const auto* x = data.Find("x");
	const auto* y = data.Find("y");
	const auto* z = data.Find("z");
	if (x && y && z) {
		event.Key("position");
		event.BeginArray();
		for (const auto* component : { x, y, z }) event.ValueDouble(component->AsNumber(0.0));
		event.EndArray();
	}
	event.EndObject();
	std::lock_guard lock(s_eventsMutex);
	if (s_recording.load(std::memory_order_acquire)) s_events.push_back(std::move(event));
}

} // namespace Filmmaker
