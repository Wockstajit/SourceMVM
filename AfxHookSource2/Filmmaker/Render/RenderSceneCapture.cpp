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
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace Filmmaker {
namespace {

constexpr int kMaxBones = 256;
constexpr size_t kMaxQueuedFrames = 64;

struct Transform {
	float p[3];
	float scale;
	float q[4]; // Source quaternion order, xyzw
};

struct AssetRecord {
	int id = 0;
	std::string path;
	uint64_t mask = 0;
	size_t boneCount = 0;
};

struct CapturedAssetDef {
	int id = 0;
	std::string model;
	uint64_t mask = 0;
	std::vector<std::string> bones;
};

struct CapturedEntity {
	uint32_t handle = 0;
	int entityIndex = -1;
	int assetId = 0;
	const char* role = "";
	std::string label;
	bool hasWearer = false;
	uint32_t wearerHandle = 0;
	Transform world{};
	uint32_t boneOffset = 0;
	uint32_t boneCount = 0;
	bool hasFinish = false;
	EconFinish finish{};
	bool hasExtras = false;
	EconItemExtras extras{};
	bool hasMuzzle = false;
	Transform muzzle{};
};

struct ViewmodelProjection {
	float offsets[3]{};
	float fov = 0;
	int leftHanded = -1;
	int matrixFrame = -1;
	float inverse[16]{};
	float worldOffset[3]{};
};

struct CapturedFrame {
	int frameIndex = 0;
	int demoTick = 0;
	uint64_t viewer = 0;
	ViewmodelProjection projection{};
	std::vector<CapturedAssetDef> assets;
	std::vector<CapturedEntity> entities;
	std::vector<Transform> bonePool;
	std::vector<JsonBuilder> events;
};

struct ModelMaskKey {
	const void* model;
	uint64_t mask;
	bool operator==(const ModelMaskKey& o) const { return model == o.model && mask == o.mask; }
};

struct ModelMaskKeyHash {
	size_t operator()(const ModelMaskKey& k) const {
		size_t h = std::hash<const void*>{}(k.model);
		return h ^ (std::hash<uint64_t>{}(k.mask) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2));
	}
};

struct AssetPathKey {
	std::string path;
	uint64_t mask = 0;
};

struct AssetPathView {
	std::string_view path;
	uint64_t mask = 0;
};

struct AssetPathLess {
	using is_transparent = void;
	static bool Less(std::string_view ap, uint64_t am, std::string_view bp, uint64_t bm) {
		if (am != bm) return am < bm;
		return ap < bp;
	}
	bool operator()(const AssetPathKey& a, const AssetPathKey& b) const { return Less(a.path, a.mask, b.path, b.mask); }
	bool operator()(const AssetPathKey& a, const AssetPathView& b) const { return Less(a.path, a.mask, b.path, b.mask); }
	bool operator()(const AssetPathView& a, const AssetPathKey& b) const { return Less(a.path, a.mask, b.path, b.mask); }
};

FILE* s_file = nullptr;
std::vector<char> s_fileBuf;
bool s_enabled = false;
uint64_t s_requestedPov = 0;
std::vector<AssetRecord> s_assetRecords;
std::unordered_map<ModelMaskKey, int, ModelMaskKeyHash> s_assetsByModel;
std::map<AssetPathKey, int, AssetPathLess> s_assetsByPath;
std::map<int, CapturedFrame> s_frames;
std::atomic<bool> s_recording{false};
std::mutex s_projectionMutex;
ViewmodelProjection s_projection;
std::mutex s_eventsMutex;
std::vector<JsonBuilder> s_events;

// Background JSON formatting & buffered disk writer thread.
std::mutex s_writerMutex;
std::condition_variable s_writerCv;
std::condition_variable s_writerFreeCv;
std::deque<CapturedFrame> s_writerQueue;
std::thread s_writerThread;
bool s_writerRunning = false;
bool s_writerStop = false;
std::atomic<bool> s_writeFailed{false};

inline unsigned char AsciiLower(unsigned char c) {
	return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + ('a' - 'A')) : c;
}

bool ContainsAsciiNoCase(const char* haystack, const char* needle) {
	if (!haystack || !needle) return false;
	if (!*needle) return true;
	const unsigned char n0 = AsciiLower((unsigned char)needle[0]);
	for (const char* p = haystack; *p; ++p) {
		if (AsciiLower((unsigned char)*p) != n0) continue;
		const char* h = p + 1;
		const char* q = needle + 1;
		while (*q && *h && AsciiLower((unsigned char)*h) == AsciiLower((unsigned char)*q)) {
			++h;
			++q;
		}
		if (!*q) return true;
	}
	return false;
}

bool IsGrenadeClassCStr(const char* s) {
	if (!s || !*s || !ContainsAsciiNoCase(s, "projectile")) return false;
	return ContainsAsciiNoCase(s, "grenade") || ContainsAsciiNoCase(s, "flashbang")
		|| ContainsAsciiNoCase(s, "molotov") || ContainsAsciiNoCase(s, "incendiary")
		|| ContainsAsciiNoCase(s, "decoy");
}

bool IsDroppedWeaponCStr(CEntityInstance* entity, const char* cls) {
	return entity && cls && IsWeaponClassCStr(cls) && !entity->GetOwnerEntityHandle().IsValid();
}

const char* DesignerClassCStr(CEntityInstance* entity) {
	if (!entity) return "";
	const char* cls = entity->GetClassName();
	return cls ? cls : "";
}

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

const AssetRecord& DefineAsset(std::vector<CapturedAssetDef>& definitions, const char* path, uint64_t mask,
	const void* model) {
	const std::string_view pathView(path);
	if (model) {
		const auto byModel = s_assetsByModel.find(ModelMaskKey{ model, mask });
		if (byModel != s_assetsByModel.end()) {
			const AssetRecord& rec = s_assetRecords[(size_t)byModel->second];
			if (rec.path == pathView) return rec;
		}
	}
	const auto byPath = s_assetsByPath.find(AssetPathView{ pathView, mask });
	if (byPath != s_assetsByPath.end()) {
		const int id = byPath->second;
		if (model) s_assetsByModel.try_emplace(ModelMaskKey{ model, mask }, id);
		return s_assetRecords[(size_t)id];
	}

	const int id = static_cast<int>(s_assetRecords.size());
	CapturedAssetDef def;
	def.id = id;
	def.model.assign(pathView);
	def.mask = mask;

	const char* const* names = nullptr;
	const int16_t* parents = nullptr;
	if (model && ModelPoseAccess::ReadTablePointers(model, names, parents)) {
		for (int i = 0; i < kMaxBones; ++i) {
			char name[128];
			int parent = 0;
			if (!ModelPoseAccess::ReadBoneEntry(names, parents, i, name, sizeof(name), parent)
				|| parent < -1 || parent >= i) break;
			def.bones.emplace_back(name);
		}
	}

	AssetRecord rec;
	rec.id = id;
	rec.path = def.model;
	rec.mask = mask;
	rec.boneCount = def.bones.size();
	s_assetRecords.push_back(std::move(rec));
	s_assetsByPath.emplace(AssetPathKey{ def.model, mask }, id);
	if (model) s_assetsByModel.try_emplace(ModelMaskKey{ model, mask }, id);
	definitions.push_back(std::move(def));
	return s_assetRecords[(size_t)id];
}

bool ReadWorldPose(const unsigned char* state, size_t count, Transform* transforms) {
	constexpr ptrdiff_t kWorldPose = 0x80;
	__try {
		const auto* bones = *reinterpret_cast<const Transform* const*>(state + kWorldPose);
		if (reinterpret_cast<uintptr_t>(bones) < 0x10000) return false;
		std::memcpy(transforms, bones, count * sizeof(Transform));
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
void CaptureEntity(CapturedFrame& frame, CEntityInstance* entity,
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
	const AssetRecord& asset = DefineAsset(frame.assets, path, ReadEntityMeshGroupMask(entity), model);

	CapturedEntity ce;
	ce.handle = static_cast<uint32_t>(handle.ToInt());
	ce.entityIndex = handle.GetEntryIndex();
	ce.assetId = asset.id;
	ce.role = role;
	if (!label.empty()) ce.label.assign(label);
	if (wearer && wearer->GetHandle().IsValid()) {
		ce.hasWearer = true;
		ce.wearerHandle = static_cast<uint32_t>(wearer->GetHandle().ToInt());
	}
	ce.world = root;
	if (state && asset.boneCount > 0) {
		const size_t offset = frame.bonePool.size();
		frame.bonePool.resize(offset + asset.boneCount);
		if (ReadWorldPose(state, asset.boneCount, frame.bonePool.data() + offset)) {
			ce.boneOffset = static_cast<uint32_t>(offset);
			ce.boneCount = static_cast<uint32_t>(asset.boneCount);
		} else {
			frame.bonePool.resize(offset);
		}
	}
	if (finish && finish->paintKit > 0) {
		ce.hasFinish = true;
		ce.finish = *finish;
	}
	if (extras) {
		ce.hasExtras = true;
		ce.extras = *extras;
	}
	if (weapon) {
		Transform muzzle;
		if (ReadAttachment(entity, "muzzle", muzzle) || ReadAttachment(entity, "muzzle_flash", muzzle)) {
			ce.hasMuzzle = true;
			ce.muzzle = muzzle;
		}
	}
	frame.entities.push_back(std::move(ce));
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
void CaptureWeaponModules(CapturedFrame& frame, CEntityInstance* weapon, bool log) {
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
			CaptureEntity(frame, child, "weaponModule", false, {}, nullptr, weapon);
		total += ReadChildOwners(child, children + total, kMaxChildren - total);
	}
}

void CaptureWeapon(CapturedFrame& frame, CEntityInstance* weapon, const char* role, bool log) {
	EconFinish finish;
	const bool painted = ReadEconEntityFinish(weapon, finish);
	EconItemExtras extras;
	const bool carries = ReadEconEntityExtras(weapon, extras);
	if (log && carries) LogWeaponItem(role, weapon, extras);
	CaptureEntity(frame, weapon, role, true, {}, painted ? &finish : nullptr, nullptr,
		carries ? &extras : nullptr);
	CaptureWeaponModules(frame, weapon, log && carries);
}

void CaptureViewmodelAttachments(CapturedFrame& frame, CEntityInstance* arms, CEntityInstance* weapon,
	const EconFinish* gloves) {
	constexpr int kMaxChildren = 32;
	CEntityInstance* children[kMaxChildren];
	int total = ReadChildOwners(arms, children, kMaxChildren);
	total += ReadChildOwners(weapon, children + total, kMaxChildren - total);
	CEntityInstance* seen[kMaxChildren + 2];
	int seenCount = 0;
	if (arms) seen[seenCount++] = arms;
	if (weapon && weapon != arms) seen[seenCount++] = weapon;
	for (int index = 0; index < total; ++index) {
		CEntityInstance* child = children[index];
		bool dup = false;
		for (int s = 0; s < seenCount; ++s) {
			if (seen[s] == child) { dup = true; break; }
		}
		if (dup) continue;
		if (seenCount < kMaxChildren + 2) seen[seenCount++] = child;
		CaptureEntity(frame, child, "viewAttachment", false, {},
			gloves && IsGloveModel(child) ? gloves : nullptr);
		total += ReadChildOwners(child, children + total, kMaxChildren - total);
	}
}

bool IsBreakableModel(std::string_view designer) {
	return designer == "func_breakable" || designer == "func_breakable_surf"
		|| designer == "prop_dynamic_breakable" || designer == "prop_door_rotating"
		|| designer.rfind("prop_physics", 0) == 0 || designer.rfind("prop_breakable", 0) == 0;
}

void CaptureDeathPose(CapturedFrame& frame, CEntityInstance* pawn) {
	// After death the controller can switch to a spectator before the body settles.
	// Sample the client model's rendered bones, falling back to an in-place ragdoll.
	auto* body = RagdollBodies::ClientRagdollOf(pawn);
	if (!body) {
		RagdollBodies::BodySet bodies{};
		char why[256]{};
		if (!RagdollBodies::Acquire(pawn, bodies, why, sizeof(why))) return;
		body = bodies.carrier;
	}
	if (body) CaptureEntity(frame, body, "ragdoll");
}

bool WriteLine(const std::string& line) {
	return s_file
		&& std::fwrite(line.data(), 1, line.size(), s_file) == line.size()
		&& std::fputc('\n', s_file) != EOF;
}

void SerializeFrameToJson(const CapturedFrame& sample, JsonBuilder& json) {
	json.BeginObject();
	json.IntField("frame", sample.frameIndex);
	json.IntField("tick", sample.demoTick);
	if (sample.viewer) json.StringField("viewedSteamId", std::to_string(sample.viewer));
	const ViewmodelProjection& projection = sample.projection;
	if (projection.fov > 0 && projection.fov < 180.0f) {
		json.DoubleField("viewFov", projection.fov);
		json.Key("viewOffsets");
		json.BeginArray();
		for (float offset : projection.offsets) json.ValueDouble(offset);
		json.EndArray();
	}
	if (projection.leftHanded >= 0) json.BoolField("leftHanded", projection.leftHanded != 0);
	if (projection.matrixFrame == sample.frameIndex) {
		json.Key("viewProjectionToWorld");
		json.BeginArray();
		for (float element : projection.inverse) json.ValueDouble(element);
		json.EndArray();
		json.Key("viewWorldOffset");
		json.BeginArray();
		for (float element : projection.worldOffset) json.ValueDouble(element);
		json.EndArray();
	}

	json.Key("assets");
	json.BeginArray();
	for (const CapturedAssetDef& def : sample.assets) {
		json.BeginObject();
		json.IntField("id", def.id);
		json.StringField("model", def.model);
		json.StringField("meshMask", std::to_string(def.mask));
		json.Key("bones");
		json.BeginArray();
		for (const std::string& bone : def.bones) json.ValueString(bone);
		json.EndArray();
		json.EndObject();
	}
	json.EndArray();

	json.Key("entities");
	json.BeginArray();
	for (const CapturedEntity& ce : sample.entities) {
		json.BeginObject();
		json.IntField("handle", ce.handle);
		json.IntField("asset", ce.assetId);
		json.StringField("role", ce.role);
		if (std::string_view(ce.role) == "breakable") json.IntField("entityIndex", ce.entityIndex);
		if (!ce.label.empty()) json.StringField("label", ce.label);
		if (ce.hasWearer) json.IntField("wearer", ce.wearerHandle);
		json.Key("world");
		WriteTransform(json, &ce.world);
		json.Key("bones");
		json.BeginArray();
		for (uint32_t i = 0; i < ce.boneCount; ++i)
			WriteTransform(json, &sample.bonePool[(size_t)ce.boneOffset + i]);
		json.EndArray();
		if (ce.hasFinish) {
			json.Key("finish");
			json.BeginObject();
			json.IntField("item", ce.finish.def);
			json.IntField("paintKit", ce.finish.paintKit);
			json.IntField("seed", ce.finish.seed);
			json.DoubleField("wear", ce.finish.wear);
			json.EndObject();
		}
		if (ce.hasExtras) WriteExtras(json, ce.extras);
		if (ce.hasMuzzle) {
			json.Key("muzzle");
			WriteTransform(json, &ce.muzzle);
		}
		json.EndObject();
	}
	json.EndArray();

	json.Key("events");
	json.BeginArray();
	for (const JsonBuilder& event : sample.events) json.ValueJson(event);
	json.EndArray();
	json.EndObject();
}

void WriterThreadMain() {
	size_t reserveHint = 128u << 10;
	for (;;) {
		CapturedFrame frame;
		{
			std::unique_lock<std::mutex> lock(s_writerMutex);
			s_writerCv.wait(lock, []() { return !s_writerQueue.empty() || s_writerStop; });
			if (s_writerQueue.empty()) {
				if (s_writerStop) break;
				continue;
			}
			frame = std::move(s_writerQueue.front());
			s_writerQueue.pop_front();
			s_writerFreeCv.notify_one();
		}

		if (s_writeFailed.load(std::memory_order_relaxed))
			continue;

		JsonBuilder json;
		json.Reserve(reserveHint);
		SerializeFrameToJson(frame, json);
		const std::string& line = json.Str();
		if (line.size() > reserveHint)
			reserveHint = line.size() + (line.size() >> 2);
		if (!WriteLine(line))
			s_writeFailed.store(true, std::memory_order_release);
	}
	std::lock_guard<std::mutex> lock(s_writerMutex);
	s_writerRunning = false;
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
	s_fileBuf.resize(1u << 20);
	std::setvbuf(s_file, s_fileBuf.data(), _IOFBF, s_fileBuf.size());
	if (!WriteLine("{\"format\":\"SourceMVM scene\",\"version\":1}")) {
		std::fclose(s_file);
		s_file = nullptr;
		std::vector<char>().swap(s_fileBuf);
		return false;
	}
	s_writeFailed.store(false, std::memory_order_relaxed);
	{
		std::lock_guard<std::mutex> lock(s_writerMutex);
		s_writerQueue.clear();
		s_writerStop = false;
		s_writerRunning = true;
		s_writerThread = std::thread(WriterThreadMain);
	}
	s_recording.store(true, std::memory_order_release);
	return true;
}

void RenderSceneCapture_Collect(int frameIndex) {
	if (frameIndex < 0 || !RenderSceneCapture_WantsProjection()) return;
	auto [entry, inserted] = s_frames.try_emplace(frameIndex);
	if (!inserted) return;
	CapturedFrame& sample = entry->second;
	sample.frameIndex = frameIndex;
	sample.entities.reserve(48);
	sample.bonePool.reserve(2048);

	CEntityInstance* viewer = EntityAt(AfxGetSpectatedPawnIndexHeld());
	if (!viewer) viewer = AfxGetLocalViewerPawn();
	if (viewer && viewer->IsPlayerPawn()) {
		const auto controllerHandle = viewer->GetPlayerControllerHandle();
		if (auto* controller = controllerHandle.IsValid() ? EntityAt(controllerHandle.GetEntryIndex()) : nullptr)
			sample.viewer = controller->GetSteamId();
		CEntityInstance* weapon = WeaponFor(viewer);
		const char* weaponClass = DesignerClassCStr(weapon);
		void* firstPersonWeapon = nullptr;
		void* firstPersonArms = nullptr;
		ResolveViewmodelWeaponEntityIndex(reinterpret_cast<unsigned char*>(viewer), weaponClass,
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
		CaptureEntity(sample, viewArms, "viewArms");
		CaptureEntity(sample, viewWeapon, "viewWeapon", true, {},
			paintedWeapon ? &weaponFinish : nullptr, nullptr, carries ? &extras : nullptr);
		CaptureViewmodelAttachments(sample, viewArms, viewWeapon,
			paintedGloves ? &gloveFinish : nullptr);
	}
	// Client controllers are the authoritative roster. Their pawns are replaced on respawn.
	for (int index = 1, end = GetHighestEntityIndex(); index <= end; ++index) {
		CEntityInstance* entity = EntityAt(index);
		if (!entity) continue;
		if (!entity->IsPlayerController()) {
			if (entity->IsPlayerPawn() && !entity->GetHealth()) {
				CaptureDeathPose(sample, entity);
				continue;
			}
			const char* rawCls = DesignerClassCStr(entity);
			if (!rawCls[0]) continue;
			const std::string_view designer(rawCls);
			if (IsBreakableModel(designer))
				CaptureEntity(sample, entity, "breakable");
			else if (IsGrenadeClassCStr(rawCls))
				CaptureEntity(sample, entity, "projectile");
			else if (designer.rfind("weapon_", 0) == 0 && IsDroppedWeaponCStr(entity, rawCls))
				CaptureWeapon(sample, entity, "droppedWeapon", frameIndex == 0);
			else if (designer == "planted_c4")
				CaptureEntity(sample, entity, "plantedBomb");
			continue;
		}
		const auto handle = entity->GetPlayerPawnHandle();
		CEntityInstance* pawn = handle.IsValid() ? EntityAt(handle.GetEntryIndex()) : nullptr;
		if (!pawn || !pawn->IsPlayerPawn() || !pawn->GetHealth()) continue;
		const bool pov = pawn == viewer;
		const char* name = entity->GetPlayerName();
		CaptureEntity(sample, pawn, pov ? "povPlayer" : "player", false,
			name ? std::string_view(name, strnlen_s(name, 128)) : std::string_view{});
		CaptureWeapon(sample, WeaponFor(pawn), pov ? "povWeapon" : "weapon", frameIndex == 0);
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
			CaptureEntity(sample, gloveEntity, pov ? "povGloves" : "gloves", false, {}, &gloveFinish, pawn);
	}
	{
		std::lock_guard lock(s_eventsMutex);
		sample.events.swap(s_events);
		s_events.clear();
	}
}

bool RenderSceneCapture_Append(int frameIndex, int demoTick) {
	if (!s_file || s_writeFailed.load(std::memory_order_acquire)) return false;
	const auto found = s_frames.find(frameIndex);
	if (found == s_frames.end()) return false;

	// Prune any skipped/older frames so unappended Collect() entries never leak RAM.
	if (found != s_frames.begin())
		s_frames.erase(s_frames.begin(), found);

	CapturedFrame frame = std::move(found->second);
	s_frames.erase(found);
	frame.frameIndex = frameIndex;
	frame.demoTick = demoTick;
	{
		std::lock_guard lock(s_projectionMutex);
		frame.projection = s_projection;
	}

	{
		std::unique_lock<std::mutex> lock(s_writerMutex);
		s_writerFreeCv.wait(lock, []() {
			return s_writerQueue.size() < kMaxQueuedFrames || s_writerStop || s_writeFailed.load(std::memory_order_relaxed);
		});
		if (s_writerStop || s_writeFailed.load(std::memory_order_acquire))
			return false;
		s_writerQueue.push_back(std::move(frame));
		s_writerCv.notify_one();
	}
	return true;
}

bool RenderSceneCapture_Close() {
	s_recording.store(false, std::memory_order_release);
	std::thread toJoin;
	{
		std::lock_guard<std::mutex> lock(s_writerMutex);
		s_writerStop = true;
		s_writerCv.notify_all();
		s_writerFreeCv.notify_all();
		if (s_writerThread.joinable()) toJoin = std::move(s_writerThread);
	}
	if (toJoin.joinable()) toJoin.join();
	{
		std::lock_guard<std::mutex> lock(s_writerMutex);
		s_writerQueue.clear();
		s_writerStop = false;
		s_writerRunning = false;
	}
	{
		std::lock_guard lock(s_projectionMutex);
		s_projection = {};
	}
	s_assetRecords.clear();
	s_assetsByModel.clear();
	s_assetsByPath.clear();
	s_frames.clear();
	{
		std::lock_guard lock(s_eventsMutex);
		s_events.clear();
	}
	const bool writeOk = !s_writeFailed.load(std::memory_order_acquire);
	const bool closed = (!s_file || std::fclose(s_file) == 0) && writeOk;
	s_file = nullptr;
	std::vector<char>().swap(s_fileBuf);
	s_writeFailed.store(false, std::memory_order_relaxed);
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
