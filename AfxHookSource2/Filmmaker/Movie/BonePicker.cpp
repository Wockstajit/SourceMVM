// The entity headers pull in Windows.h, whose min/max macros break std::max in the gizmo math.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "BonePicker.h"

#include "FollowBones.h"
#include "FollowCamera.h"
#include "FollowTargetProviders.h"
#include "../Environment/EnvironmentScene.h"
#include "../Environment/EnvironmentGizmoMath.h"
#include "../Debug/MvmDebugLog.h"
#include "../../ClientEntitySystem.h"
#include "../../MirvTime.h"
#include "../../../Shared/AfxConsole.h"

#include "../../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <vector>

extern SOURCESDK::CS2::ISource2EngineToClient* g_pEngineToClient;

namespace Filmmaker {

namespace {

// The bone the orbit circles when the follow camera is not already on one: the chest, else the
// nearest stand-in the model has.
const char* const kDefaultPivots[] = { "spine_2", "spine_1", "spine_3", "spine_0", "pelvis", "neck_0", "head_0" };
// The orbit's first view: a three-quarter look at the player's front, a little above them.
constexpr double kOpenYawFromEyes = 215.0;
constexpr double kOpenPitch = 10.0;
constexpr double kOpenDistance = 90.0;
// A player's name tag floats this far above their head bone.
constexpr double kTagAboveHead = 14.0;

struct Picker {
	bool open = false;
	bool preview = false;     // the attached view shows instead of the orbit
	bool pausedByUs = false;  // the demo was playing when the picker opened
	int entity = -1;
	uint64_t handle = 0;
	int team = 0;
	std::string name;
	std::string selected;
	bool gun = false;         // `selected` is a bone of the held gun, not of the player
	FollowOrbit orbit;
	double fov = 90.0;
	FollowCameraState saved;
};

// Written on the main thread only, always under g_mutex; the main thread reads it without the
// lock, view setup copies it under the lock. g_openAtomic mirrors g_p.open so BonePicker_ViewSetup
// skips g_mutex on every idle frame.
std::mutex g_mutex;
Picker g_p;
std::atomic<bool> g_openAtomic{ false };
// mvm_debug: frames left to log the selected bone as the panel state and the view setup read it.
std::atomic<int> g_poseProbeFrames{0};

// A skeleton as view setup read it this frame. That read matches the model on screen; read again on
// the main thread, a paused player's bones come back as either of the last two ticks' poses, and
// the dots jumped beside the body every few frames.
struct ViewRead {
	std::vector<FollowVec3> positions;
	std::vector<bool> valid;
};
// Under g_mutex: the player's skeleton and the held gun's.
ViewRead g_viewBody, g_viewGun;

// While the demo is paused, CS2's skeleton read alternates between the last two ticks' poses.
// Freeze the first sample taken on a paused tick so the orbit camera and bone dots stay rock-solid.
struct PausedHold {
	bool valid = false;
	int tick = -1;
	int entity = -1;
	uint64_t handle = 0;
	ViewRead body;
	ViewRead gun;
	std::string selected;
	bool selectedGun = false;
	bool selectedValid = false;
	FollowVec3 selectedPos;
	FollowAngles selectedAng;
};
PausedHold g_pausedHold;

bool DemoPlaying() {
	if (!g_pEngineToClient) return false;
	auto demo = g_pEngineToClient->GetDemoFile();
	return demo && demo->IsPlayingDemo();
}
bool DemoPaused() {
	if (!g_pEngineToClient) return false;
	auto demo = g_pEngineToClient->GetDemoFile();
	return demo && demo->IsDemoPaused();
}
void DemoCmd(const char* command) {
	if (g_pEngineToClient) g_pEngineToClient->ExecuteClientCmd(0, command, true);
}

uint64_t HandleOf(CEntityInstance* entity) {
	const auto handle = entity->GetHandle();
	return handle.IsValid() ? (uint64_t)(uint32_t)handle.ToInt() : 0;
}

CEntityInstance* PickerPawn(int index, uint64_t handle) {
	CEntityInstance* pawn = EntityAt(index);
	if (!pawn || !pawn->IsPlayerPawn()) return nullptr;
	if (handle && HandleOf(pawn) != handle) return nullptr;
	return pawn;
}

// The skeleton's own spelling of a bone name, matched without case (CS2 writes hand_R); '' if absent.
std::string FindBone(const std::vector<FollowBoneInfo>& bones, const std::string& name) {
	for (const auto& bone : bones) if (0 == _stricmp(bone.name.c_str(), name.c_str())) return bone.name;
	return std::string();
}

// The gun point named `id` on this gun, matched without case; '' if the gun has none.
std::string FindGunPoint(const std::vector<FollowGunPoint>& points, const std::string& id) {
	for (const auto& point : points) if (0 == _stricmp(point.id.c_str(), id.c_str())) return point.id;
	return std::string();
}

// Where the selected bone or gun point is this frame.
bool ReadSelected(const Picker& p, FollowVec3& pos, FollowAngles& ang) {
	CEntityInstance* pawn = PickerPawn(p.entity, p.handle);
	if (!pawn) return false;
	return p.gun ? FollowReadGunPoint(FollowHeldWeapon(pawn), p.selected, pos, ang) : FollowReadBone(pawn, p.selected, pos, ang);
}

// Every gun point's world position, in FollowGunPoints order.
void ReadGunPositions(CEntityInstance* gun, const std::vector<FollowGunPoint>& points, std::vector<FollowVec3>& positions, std::vector<bool>& valid) {
	positions.assign(points.size(), FollowVec3{});
	valid.assign(points.size(), false);
	for (size_t i = 0; i < points.size(); ++i) {
		FollowAngles ang;
		valid[i] = FollowReadGunPoint(gun, points[i].id, positions[i], ang);
	}
}

std::string GunName(CEntityInstance* gun) {
	if (!gun) return std::string();
	const std::string designer = DesignerClass(gun);
	const std::string cls = designer.empty() ? EntityClass(gun) : designer;
	return cls.empty() ? std::string("Gun") : PrettyWeaponName(cls);
}

bool OrbitCamera(const Picker& p, FollowVec3& pos, FollowAngles& ang) {
	FollowVec3 pivot;
	FollowAngles boneAngles;
	if (!ReadSelected(p, pivot, boneAngles)) return false;
	FollowOrbitView(pivot, p.orbit, pos, ang);
	return true;
}

// Puts the follow camera on the selected bone, framed exactly as the orbit shows it now. `live`
// also turns the follow camera on so its view replaces the orbit.
bool Snap(bool live) {
	FollowVec3 pos;
	FollowAngles ang;
	if (!OrbitCamera(g_p, pos, ang)) {
		advancedfx::Warning("[bonepicker] bone '%s' cannot be read right now.\n", g_p.selected.c_str());
		return false;
	}
	FollowCamera& follow = FollowCameraRef();
	if (follow.State().mode != FollowMode::Attach) follow.SetMode(FollowMode::Attach);
	follow.SetAttachmentName(std::string(g_p.gun ? kFollowGunPrefix : kFollowBonePrefix) + g_p.selected);
	if (!follow.CaptureAttachPose(pos, ang, g_p.fov, false)) return false;
	if (live && !follow.State().enabled) follow.Preview();
	return true;
}

void SetPreview(bool on) {
	if (!g_p.open) return;
	if (on) {
		if (!Snap(true)) return;
	} else {
		FollowCamera& follow = FollowCameraRef();
		if (follow.State().enabled) follow.StopPreview("bone picker overview");
	}
	std::lock_guard<std::mutex> lock(g_mutex);
	g_p.preview = on;
}

// Fills in who `p` looks at and which bone it circles: `want` on the gun or the body when the
// model has it, else the chest. The orbit opens on the player's front.
void Aim(Picker& p, int index, CEntityInstance* pawn, const std::vector<FollowBoneInfo>& bones, const std::string& want, bool wantGun) {
	p.entity = index;
	p.name.clear();
	p.team = 0;
	for (const auto& player : FollowCameraRef().Players()) {
		if (player.entityIndex != index) continue;
		p.name = player.name;
		p.team = player.team;
	}
	p.handle = HandleOf(pawn);
	p.selected.clear();
	p.gun = false;
	if (wantGun && !want.empty()) {
		p.selected = FindGunPoint(FollowGunPoints(FollowHeldWeapon(pawn)), want);
		p.gun = !p.selected.empty();
	}
	if (p.selected.empty() && !want.empty()) p.selected = FindBone(bones, want);
	for (const char* pivot : kDefaultPivots) {
		if (!p.selected.empty()) break;
		p.selected = FindBone(bones, pivot);
	}
	if (p.selected.empty()) p.selected = bones.front().name;
	float eyes[3] = { 0, 0, 0 };
	if (pawn->GetHealth() > 0) pawn->GetRenderEyeAngles(eyes);
	p.orbit.yaw = std::isfinite(eyes[1]) ? eyes[1] + kOpenYawFromEyes : kOpenYawFromEyes;
	p.orbit.pitch = kOpenPitch;
	p.orbit = FollowOrbitClamp(p.orbit);
}

void Open() {
	FollowCamera& follow = FollowCameraRef();
	if (g_p.open) return;
	const FollowCameraState& st = follow.State();
	if (st.targetType != FollowTargetType::Player) {
		advancedfx::Warning("[bonepicker] the follow target has to be a player.\n");
		return;
	}
	CEntityInstance* pawn = PickerPawn(st.targetEntityIndex, 0);
	std::vector<FollowBoneInfo> bones;
	if (!pawn || !FollowBoneTable(pawn, bones)) {
		advancedfx::Warning("[bonepicker] no readable skeleton on entity %d.\n", st.targetEntityIndex);
		return;
	}

	Picker p;
	p.open = true;
	p.saved = follow.Snapshot();
	p.fov = std::clamp(std::isfinite(st.fov) ? st.fov : 90.0, 20.0, 120.0);
	p.orbit.distance = kOpenDistance;
	const bool onGun = FollowIsGunMount(st.attachmentName);
	Aim(p, st.targetEntityIndex, pawn, bones,
		onGun ? FollowGunMountName(st.attachmentName) : FollowBoneMountName(st.attachmentName), onGun);

	if (st.enabled) follow.StopPreview("bone picker");
	p.pausedByUs = DemoPlaying() && !DemoPaused();
	if (p.pausedByUs) DemoCmd("demo_pause");
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		g_p = p;
		g_openAtomic.store(true, std::memory_order_release);
	}
	MvmDebugLog_Linef("bonepicker.open", "entity=%d handle=%llu bones=%d selected=%s gun=%d paused=%d",
		p.entity, (unsigned long long)p.handle, (int)bones.size(), p.selected.c_str(), p.gun ? 1 : 0, p.pausedByUs ? 1 : 0);
	advancedfx::Message("[bonepicker] open on %s (%d bones), circling '%s'%s.\n",
		p.name.empty() ? "player" : p.name.c_str(), (int)bones.size(), p.selected.c_str(), p.gun ? " on the gun" : "");
}

// `use` keeps the selected bone as the mount and leaves the follow camera live; otherwise the
// follow camera goes back to exactly what it was.
void Close(bool use, const char* reason) {
	if (!g_p.open) return;
	FollowCamera& follow = FollowCameraRef();
	if (use) {
		if (!Snap(true)) return;
	} else {
		follow.Restore(g_p.saved);
	}
	const bool resume = g_p.pausedByUs && DemoPlaying() && DemoPaused();
	const std::string bone = g_p.selected;
	const bool gun = g_p.gun;
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		g_p = Picker();
		g_openAtomic.store(false, std::memory_order_release);
		g_viewBody = ViewRead();
		g_viewGun = ViewRead();
	}
	if (resume) DemoCmd("demo_resume");
	MvmDebugLog_Linef("bonepicker.close", "use=%d reason=%s bone=%s gun=%d resume=%d", use ? 1 : 0, reason, bone.c_str(), gun ? 1 : 0, resume ? 1 : 0);
	if (use) advancedfx::Message("[bonepicker] follow camera mounted on %s bone '%s'.\n", gun ? "gun" : "player", bone.c_str());
	else advancedfx::Message("[bonepicker] closed (%s); follow camera restored.\n", reason);
}

void Select(const std::string& name, bool gun) {
	if (!g_p.open || name.empty()) return;
	CEntityInstance* pawn = PickerPawn(g_p.entity, g_p.handle);
	std::vector<FollowBoneInfo> bones;
	const std::string found = gun ? FindGunPoint(FollowGunPoints(FollowHeldWeapon(pawn)), name)
		: (pawn && FollowBoneTable(pawn, bones)) ? FindBone(bones, name) : std::string();
	if (found.empty()) {
		advancedfx::Warning("[bonepicker] no %s named '%s'.\n", gun ? "gun point" : "player bone", name.c_str());
		return;
	}
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		g_p.selected = found;
		g_p.gun = gun;
	}
	if (g_p.preview) Snap(false);
}

// Moves the picker to another player. Cancel still restores what the follow camera was before the
// picker opened, the first player included.
void SwitchPlayer(int index) {
	if (!g_p.open || index == g_p.entity) return;
	CEntityInstance* pawn = PickerPawn(index, 0);
	std::vector<FollowBoneInfo> bones;
	if (!pawn || !FollowBoneTable(pawn, bones)) {
		advancedfx::Warning("[bonepicker] no readable skeleton on entity %d.\n", index);
		return;
	}
	const bool wasPreview = g_p.preview;
	if (wasPreview) SetPreview(false);
	Picker p = g_p;
	Aim(p, index, pawn, bones, p.selected, p.gun);
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		g_p = p;
		g_viewBody = ViewRead();
		g_viewGun = ViewRead();
	}
	// The follow target moves with the picker, so RunFrame's "target changed" check holds.
	FollowCameraRef().SelectEntity(index);
	MvmDebugLog_Linef("bonepicker.player", "entity=%d name=%s selected=%s gun=%d", p.entity, p.name.c_str(), p.selected.c_str(), p.gun ? 1 : 0);
	if (wasPreview) SetPreview(true);
}

void SetOrbit(const FollowOrbit& orbit) {
	if (!g_p.open) return;
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		g_p.orbit = FollowOrbitClamp(orbit);
	}
	if (g_p.preview) Snap(false);
}

void TogglePlay() {
	if (!g_p.open || !DemoPlaying()) return;
	DemoCmd(DemoPaused() ? "demo_resume" : "demo_pause");
}

void PrintBones(const char* label, CEntityInstance* entity) {
	std::vector<FollowBoneInfo> bones;
	if (!entity || !FollowBoneTable(entity, bones)) {
		advancedfx::Warning("[bonepicker] no readable %s skeleton.\n", label);
		return;
	}
	for (size_t i = 0; i < bones.size(); ++i) {
		const int parent = bones[i].parent;
		advancedfx::Message("[bonepicker][%s] %3d %-28s parent=%s\n", label, (int)i, bones[i].name.c_str(),
			parent >= 0 && parent < (int)bones.size() ? bones[parent].name.c_str() : "-");
	}
}

// One skeleton as the panel draws it: [name, parent, x, y, visible] per bone, x and y as fractions
// of the full frame (Y down), -1 when the bone does not project.
void WriteSkeleton(std::ostringstream& o, CEntityInstance* entity, const ViewRead& cached, bool haveCamera,
	const Environment::Matrix& vp, const char* probeWhere) {
	std::vector<FollowBoneInfo> bones;
	ViewRead read = cached;
	// No view-setup read yet (the frame the picker opened or switched): read the bones here once.
	if (!entity || !FollowBoneTable(entity, bones)) read = ViewRead();
	else if (read.positions.size() != bones.size() && !FollowReadBonePositions(entity, read.positions, read.valid)) read = ViewRead();
	if (probeWhere && MvmDebugLog_Active() && g_poseProbeFrames > 0) {
		for (size_t i = 0; i < bones.size() && i < read.positions.size(); ++i) {
			if (bones[i].name != g_p.selected) continue;
			MvmDebugLog_Linef("bonepicker.pose", "where=%s bone=%s pos=(%.3f %.3f %.3f)", probeWhere,
				bones[i].name.c_str(), read.positions[i].x, read.positions[i].y, read.positions[i].z);
		}
	}
	o << '[';
	for (size_t i = 0; i < bones.size(); ++i) {
		Environment::GizmoPoint point;
		if (haveCamera && i < read.positions.size() && read.valid[i])
			point = Environment::GizmoProject(vp, { (float)read.positions[i].x, (float)read.positions[i].y, (float)read.positions[i].z });
		const bool shown = point.visible && point.x >= 0.f && point.x <= 1.f && point.y >= 0.f && point.y <= 1.f;
		if (i) o << ',';
		o << "[\"" << JsonEscape(bones[i].name) << "\"," << bones[i].parent << ','
			<< (shown ? point.x : -1.0f) << ',' << (shown ? point.y : -1.0f) << ',' << (shown ? 1 : 0) << ']';
	}
	o << ']';
}

} // namespace

void BonePicker_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd) {
	const char* sub = argc >= 4 ? args->ArgV(3) : "";
	const char* a4 = argc >= 5 ? args->ArgV(4) : "";
	g_poseProbeFrames = 90;
	if (0 == _stricmp(sub, "open")) Open();
	else if (0 == _stricmp(sub, "cancel")) Close(false, "cancel");
	else if (0 == _stricmp(sub, "use")) Close(true, "use");
	else if (0 == _stricmp(sub, "select")) Select(a4, false);
	else if (0 == _stricmp(sub, "selectgun")) Select(a4, true);
	else if (0 == _stricmp(sub, "player")) SwitchPlayer(atoi(a4));
	else if (0 == _stricmp(sub, "preview")) SetPreview(argc >= 5 ? atoi(a4) != 0 : !g_p.preview);
	else if (0 == _stricmp(sub, "orbit")) {
		if (argc < 6) { advancedfx::Warning("usage: %s follow picker orbit <dx> <dy>\n", cmd); return; }
		SetOrbit(FollowOrbitDrag(g_p.orbit, atof(a4), atof(args->ArgV(5))));
	} else if (0 == _stricmp(sub, "distance")) {
		FollowOrbit orbit = g_p.orbit;
		orbit.distance = atof(a4);
		SetOrbit(orbit);
	} else if (0 == _stricmp(sub, "play")) TogglePlay();
	else if (0 == _stricmp(sub, "bones")) {
		CEntityInstance* pawn = g_p.open ? PickerPawn(g_p.entity, g_p.handle) : PickerPawn(FollowCameraRef().State().targetEntityIndex, 0);
		PrintBones("bone", pawn);
		CEntityInstance* gun = FollowHeldWeapon(pawn);
		PrintBones("gunbone", gun);
		for (const auto& point : FollowGunPoints(gun))
			advancedfx::Message("[bonepicker][gun] %-20s %s %s\n", point.id.c_str(), point.attachment ? "attachment" : "bone", point.label.c_str());
	}
	else if (0 == _stricmp(sub, "state")) advancedfx::Message("[bonepicker][state] %s\n", BonePicker_StateJson().c_str());
	else advancedfx::Warning("usage: %s follow picker open|cancel|use|select <bone>|selectgun <bone>|player <entity>|preview <0|1>|orbit <dx> <dy>|distance <u>|play|bones|state\n", cmd);
}

void BonePicker_RunFrame(bool cameraEditorActive) {
	if (!g_p.open) return;
	if (!cameraEditorActive) Close(false, "camera editor closed");
	else if (!PickerPawn(g_p.entity, g_p.handle)) Close(false, "player gone");
	else if (FollowCameraRef().State().targetEntityIndex != g_p.entity) Close(false, "target changed");
}

bool BonePicker_IsOpen() { return g_openAtomic.load(std::memory_order_relaxed); }

std::string BonePicker_StateJson() {
	if (!g_p.open) return "{\"open\":false}";
	CEntityInstance* pawn = PickerPawn(g_p.entity, g_p.handle);
	CEntityInstance* gun = FollowHeldWeapon(pawn);
	std::ostringstream o;
	o << std::fixed << std::setprecision(1);
	o << "{\"open\":true,\"entity\":" << g_p.entity << ",\"name\":\"" << JsonEscape(g_p.name) << "\",\"team\":" << g_p.team
		<< ",\"selected\":\"" << JsonEscape(g_p.selected) << "\""
		<< ",\"selectedGun\":" << (g_p.gun ? "true" : "false")
		<< ",\"gunName\":\"" << JsonEscape(GunName(gun)) << "\""
		<< ",\"distance\":" << g_p.orbit.distance
		<< ",\"minDistance\":" << kFollowOrbitMinDistance << ",\"maxDistance\":" << kFollowOrbitMaxDistance
		<< ",\"preview\":" << (g_p.preview ? "true" : "false")
		<< ",\"playing\":" << (DemoPlaying() && !DemoPaused() ? "true" : "false");

	Environment::Matrix vp{};
	Environment::Vec3 eye{};
	const bool haveCamera = Environment::RenderedCamera(vp, eye);
	ViewRead body, gunRead;
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		body = g_viewBody;
		gunRead = g_viewGun;
	}
	o << std::setprecision(4) << ",\"bones\":";
	WriteSkeleton(o, pawn, body, haveCamera, vp, g_p.gun ? nullptr : "state");

	// The gun's points: [id, parent, x, y, visible, label], as the bones plus an English label for
	// attachments ('' for a bone).
	const std::vector<FollowGunPoint> points = FollowGunPoints(gun);
	if (gunRead.positions.size() != points.size()) ReadGunPositions(gun, points, gunRead.positions, gunRead.valid);
	o << ",\"gun\":[";
	for (size_t i = 0; i < points.size(); ++i) {
		Environment::GizmoPoint point;
		if (haveCamera && gunRead.valid[i])
			point = Environment::GizmoProject(vp, { (float)gunRead.positions[i].x, (float)gunRead.positions[i].y, (float)gunRead.positions[i].z });
		const bool shown = point.visible && point.x >= 0.f && point.x <= 1.f && point.y >= 0.f && point.y <= 1.f;
		if (i) o << ',';
		o << "[\"" << JsonEscape(points[i].id) << "\"," << points[i].parent << ','
			<< (shown ? point.x : -1.0f) << ',' << (shown ? point.y : -1.0f) << ',' << (shown ? 1 : 0)
			<< ",\"" << JsonEscape(points[i].label) << "\"]";
	}
	o << ']';

	// Every player, for the list on the card, and where the others' name tags sit on the frame:
	// [entity, name, team, alive, x, y], x and y -1 when the tag is off screen.
	o << ",\"players\":[";
	bool first = true;
	for (const auto& player : FollowCameraRef().Players()) {
		CEntityInstance* other = PickerPawn(player.entityIndex, 0);
		if (!other) continue;
		float x = -1.f, y = -1.f;
		FollowVec3 head;
		FollowAngles headAng;
		if (haveCamera && player.entityIndex != g_p.entity && player.alive && FollowReadBone(other, "head_0", head, headAng)) {
			const auto point = Environment::GizmoProject(vp, { (float)head.x, (float)head.y, (float)(head.z + kTagAboveHead) });
			if (point.visible && point.x >= 0.f && point.x <= 1.f && point.y >= 0.f && point.y <= 1.f) { x = point.x; y = point.y; }
		}
		if (!first) o << ',';
		first = false;
		o << '[' << player.entityIndex << ",\"" << JsonEscape(player.name) << "\"," << player.team << ','
			<< (player.alive ? 1 : 0) << ',' << x << ',' << y << ']';
	}
	o << "]}";
	return o.str();
}

bool BonePicker_ViewSetup(double& x, double& y, double& z, double& pitch, double& yaw, double& roll, double& fov) {
	if (!g_openAtomic.load(std::memory_order_acquire)) return false;
	Picker p;
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		if (!g_p.open) return false;
		p.entity = g_p.entity;
		p.handle = g_p.handle;
		p.selected = g_p.selected;
		p.gun = g_p.gun;
		p.orbit = g_p.orbit;
		p.fov = g_p.fov;
		p.preview = g_p.preview;
	}
	const bool paused = DemoPaused();
	int pausedTick = 0;
	if (paused) g_MirvTime.GetCurrentDemoTick(pausedTick);

	ViewRead body, gun;
	bool haveSel = false;
	FollowVec3 pivot;
	FollowAngles boneAng;

	const bool samePausedEntity = paused && g_pausedHold.valid && g_pausedHold.tick == pausedTick
		&& g_pausedHold.entity == p.entity && g_pausedHold.handle == p.handle;
	if (samePausedEntity) {
		body = g_pausedHold.body;
		gun = g_pausedHold.gun;
		if (g_pausedHold.selectedValid && g_pausedHold.selected == p.selected && g_pausedHold.selectedGun == p.gun) {
			pivot = g_pausedHold.selectedPos;
			boneAng = g_pausedHold.selectedAng;
			haveSel = true;
		} else {
			haveSel = ReadSelected(p, pivot, boneAng);
			g_pausedHold.selected = p.selected;
			g_pausedHold.selectedGun = p.gun;
			g_pausedHold.selectedValid = haveSel;
			g_pausedHold.selectedPos = pivot;
			g_pausedHold.selectedAng = boneAng;
		}
	} else {
		CEntityInstance* pawn = PickerPawn(p.entity, p.handle);
		if (!pawn || !FollowReadBonePositions(pawn, body.positions, body.valid)) body = ViewRead();
		CEntityInstance* held = FollowHeldWeapon(pawn);
		if (held) ReadGunPositions(held, FollowGunPoints(held), gun.positions, gun.valid);
		haveSel = ReadSelected(p, pivot, boneAng);
		if (paused) {
			g_pausedHold.valid = true;
			g_pausedHold.tick = pausedTick;
			g_pausedHold.entity = p.entity;
			g_pausedHold.handle = p.handle;
			g_pausedHold.body = body;
			g_pausedHold.gun = gun;
			g_pausedHold.selected = p.selected;
			g_pausedHold.selectedGun = p.gun;
			g_pausedHold.selectedValid = haveSel;
			g_pausedHold.selectedPos = pivot;
			g_pausedHold.selectedAng = boneAng;
		} else {
			g_pausedHold.valid = false;
		}
	}
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		g_viewBody = std::move(body);
		g_viewGun = std::move(gun);
	}
	if (MvmDebugLog_Active() && g_poseProbeFrames > 0) {
		--g_poseProbeFrames;
		if (haveSel)
			MvmDebugLog_Linef("bonepicker.pose", "where=viewsetup bone=%s gun=%d pos=(%.3f %.3f %.3f) preview=%d paused=%d",
				p.selected.c_str(), p.gun ? 1 : 0, pivot.x, pivot.y, pivot.z, p.preview ? 1 : 0, paused ? 1 : 0);
	}
	if (p.preview) return false;
	if (!haveSel) return false;
	FollowVec3 pos;
	FollowAngles ang;
	FollowOrbitView(pivot, p.orbit, pos, ang);
	x = pos.x; y = pos.y; z = pos.z;
	pitch = ang.pitch; yaw = ang.yaw; roll = 0.0;
	fov = p.fov;
	return true;
}

} // namespace Filmmaker
