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

struct Picker {
	bool open = false;
	bool preview = false;     // the attached view shows instead of the orbit
	bool pausedByUs = false;  // the demo was playing when the picker opened
	int entity = -1;
	uint64_t handle = 0;
	int team = 0;
	std::string name;
	std::string selected;
	FollowOrbit orbit;
	double fov = 90.0;
	FollowCameraState saved;
};

// Written on the main thread only, always under g_mutex; the main thread reads it without the
// lock, view setup copies it under the lock.
std::mutex g_mutex;
Picker g_p;
// mvm_debug: frames left to log the selected bone as the panel state and the view setup read it.
std::atomic<int> g_poseProbeFrames{0};
// The skeleton as view setup read it this frame, under g_mutex. That read matches the model on screen;
// read again on the main thread, a paused player's bones come back as either of the last two ticks'
// poses, and the dots jumped beside the body every few frames.
std::vector<FollowVec3> g_viewPositions;
std::vector<bool> g_viewValid;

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

bool OrbitCamera(const Picker& p, FollowVec3& pos, FollowAngles& ang) {
	CEntityInstance* pawn = PickerPawn(p.entity, p.handle);
	FollowVec3 pivot;
	FollowAngles boneAngles;
	if (!pawn || !FollowReadBone(pawn, p.selected, pivot, boneAngles)) return false;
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
	follow.SetAttachmentName(std::string(kFollowBonePrefix) + g_p.selected);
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
	p.entity = st.targetEntityIndex;
	p.handle = HandleOf(pawn);
	p.saved = follow.Snapshot();
	p.fov = std::clamp(std::isfinite(st.fov) ? st.fov : 90.0, 20.0, 120.0);
	const std::string current = FollowBoneMountName(st.attachmentName);
	if (!current.empty()) p.selected = FindBone(bones, current);
	for (const char* pivot : kDefaultPivots) {
		if (!p.selected.empty()) break;
		p.selected = FindBone(bones, pivot);
	}
	if (p.selected.empty()) p.selected = bones.front().name;
	for (const auto& player : follow.Players()) {
		if (player.entityIndex != p.entity) continue;
		p.name = player.name;
		p.team = player.team;
	}
	float eyes[3] = { 0, 0, 0 };
	if (pawn->GetHealth() > 0) pawn->GetRenderEyeAngles(eyes);
	p.orbit.yaw = std::isfinite(eyes[1]) ? eyes[1] + kOpenYawFromEyes : kOpenYawFromEyes;
	p.orbit.pitch = kOpenPitch;
	p.orbit.distance = kOpenDistance;
	p.orbit = FollowOrbitClamp(p.orbit);

	if (st.enabled) follow.StopPreview("bone picker");
	p.pausedByUs = DemoPlaying() && !DemoPaused();
	if (p.pausedByUs) DemoCmd("demo_pause");
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		g_p = p;
	}
	MvmDebugLog_Linef("bonepicker.open", "entity=%d handle=%llu bones=%d selected=%s paused=%d",
		p.entity, (unsigned long long)p.handle, (int)bones.size(), p.selected.c_str(), p.pausedByUs ? 1 : 0);
	advancedfx::Message("[bonepicker] open on %s (%d bones), circling '%s'.\n",
		p.name.empty() ? "player" : p.name.c_str(), (int)bones.size(), p.selected.c_str());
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
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		g_p = Picker();
		g_viewPositions.clear();
		g_viewValid.clear();
	}
	if (resume) DemoCmd("demo_resume");
	MvmDebugLog_Linef("bonepicker.close", "use=%d reason=%s bone=%s resume=%d", use ? 1 : 0, reason, bone.c_str(), resume ? 1 : 0);
	if (use) advancedfx::Message("[bonepicker] follow camera mounted on bone '%s'.\n", bone.c_str());
	else advancedfx::Message("[bonepicker] closed (%s); follow camera restored.\n", reason);
}

void Select(const std::string& name) {
	if (!g_p.open || name.empty()) return;
	CEntityInstance* pawn = PickerPawn(g_p.entity, g_p.handle);
	std::vector<FollowBoneInfo> bones;
	const std::string found = (pawn && FollowBoneTable(pawn, bones)) ? FindBone(bones, name) : std::string();
	if (found.empty()) {
		advancedfx::Warning("[bonepicker] no bone named '%s'.\n", name.c_str());
		return;
	}
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		g_p.selected = found;
	}
	if (g_p.preview) Snap(false);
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

void PrintBones() {
	CEntityInstance* pawn = g_p.open ? PickerPawn(g_p.entity, g_p.handle) : PickerPawn(FollowCameraRef().State().targetEntityIndex, 0);
	std::vector<FollowBoneInfo> bones;
	if (!pawn || !FollowBoneTable(pawn, bones)) {
		advancedfx::Warning("[bonepicker] no readable skeleton.\n");
		return;
	}
	for (size_t i = 0; i < bones.size(); ++i) {
		const int parent = bones[i].parent;
		advancedfx::Message("[bonepicker][bone] %3d %-28s parent=%s\n", (int)i, bones[i].name.c_str(),
			parent >= 0 && parent < (int)bones.size() ? bones[parent].name.c_str() : "-");
	}
}

} // namespace

void BonePicker_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd) {
	const char* sub = argc >= 4 ? args->ArgV(3) : "";
	const char* a4 = argc >= 5 ? args->ArgV(4) : "";
	g_poseProbeFrames = 90;
	if (0 == _stricmp(sub, "open")) Open();
	else if (0 == _stricmp(sub, "cancel")) Close(false, "cancel");
	else if (0 == _stricmp(sub, "use")) Close(true, "use");
	else if (0 == _stricmp(sub, "select")) Select(a4);
	else if (0 == _stricmp(sub, "preview")) SetPreview(argc >= 5 ? atoi(a4) != 0 : !g_p.preview);
	else if (0 == _stricmp(sub, "orbit")) {
		if (argc < 6) { advancedfx::Warning("usage: %s follow picker orbit <dx> <dy>\n", cmd); return; }
		SetOrbit(FollowOrbitDrag(g_p.orbit, atof(a4), atof(args->ArgV(5))));
	} else if (0 == _stricmp(sub, "distance")) {
		FollowOrbit orbit = g_p.orbit;
		orbit.distance = atof(a4);
		SetOrbit(orbit);
	} else if (0 == _stricmp(sub, "play")) TogglePlay();
	else if (0 == _stricmp(sub, "bones")) PrintBones();
	else if (0 == _stricmp(sub, "state")) advancedfx::Message("[bonepicker][state] %s\n", BonePicker_StateJson().c_str());
	else advancedfx::Warning("usage: %s follow picker open|cancel|use|select <bone>|preview <0|1>|orbit <dx> <dy>|distance <u>|play|bones|state\n", cmd);
}

void BonePicker_RunFrame(bool cameraEditorActive) {
	if (!g_p.open) return;
	if (!cameraEditorActive) Close(false, "camera editor closed");
	else if (!PickerPawn(g_p.entity, g_p.handle)) Close(false, "player gone");
	else if (FollowCameraRef().State().targetEntityIndex != g_p.entity) Close(false, "target changed");
}

bool BonePicker_IsOpen() { return g_p.open; }

std::string BonePicker_StateJson() {
	if (!g_p.open) return "{\"open\":false}";
	std::ostringstream o;
	o << std::fixed << std::setprecision(1);
	o << "{\"open\":true,\"name\":\"" << JsonEscape(g_p.name) << "\",\"team\":" << g_p.team
		<< ",\"selected\":\"" << JsonEscape(g_p.selected) << "\""
		<< ",\"distance\":" << g_p.orbit.distance
		<< ",\"minDistance\":" << kFollowOrbitMinDistance << ",\"maxDistance\":" << kFollowOrbitMaxDistance
		<< ",\"preview\":" << (g_p.preview ? "true" : "false")
		<< ",\"playing\":" << (DemoPlaying() && !DemoPaused() ? "true" : "false");

	// Every bone and where it sits on the frame rendered last: [name, parent, x, y, visible], x and
	// y as fractions of the full frame (Y down), -1 when it does not project.
	CEntityInstance* pawn = PickerPawn(g_p.entity, g_p.handle);
	std::vector<FollowBoneInfo> bones;
	std::vector<FollowVec3> positions;
	std::vector<bool> valid;
	Environment::Matrix vp{};
	Environment::Vec3 eye{};
	const bool haveCamera = Environment::RenderedCamera(vp, eye);
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		positions = g_viewPositions;
		valid = g_viewValid;
	}
	// No view-setup read yet (the frame the picker opened): read the bones here once.
	if (!pawn || !FollowBoneTable(pawn, bones)) positions.clear();
	else if (positions.size() != bones.size() && !FollowReadBonePositions(pawn, positions, valid)) positions.clear();
	if (MvmDebugLog_Active() && g_poseProbeFrames > 0) {
		for (size_t i = 0; i < bones.size() && i < positions.size(); ++i) {
			if (bones[i].name != g_p.selected) continue;
			MvmDebugLog_Linef("bonepicker.pose", "where=state bone=%s pos=(%.3f %.3f %.3f) eye=(%.3f %.3f %.3f)",
				bones[i].name.c_str(), positions[i].x, positions[i].y, positions[i].z, eye.x, eye.y, eye.z);
		}
	}
	o << std::setprecision(4) << ",\"bones\":[";
	for (size_t i = 0; i < bones.size(); ++i) {
		Environment::GizmoPoint point;
		if (haveCamera && i < positions.size() && valid[i])
			point = Environment::GizmoProject(vp, { (float)positions[i].x, (float)positions[i].y, (float)positions[i].z });
		const bool shown = point.visible && point.x >= 0.f && point.x <= 1.f && point.y >= 0.f && point.y <= 1.f;
		if (i) o << ',';
		o << "[\"" << JsonEscape(bones[i].name) << "\"," << bones[i].parent << ','
			<< (shown ? point.x : -1.0f) << ',' << (shown ? point.y : -1.0f) << ',' << (shown ? 1 : 0) << ']';
	}
	o << "]}";
	return o.str();
}

bool BonePicker_ViewSetup(double& x, double& y, double& z, double& pitch, double& yaw, double& roll, double& fov) {
	Picker p;
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		if (!g_p.open) return false;
		p.entity = g_p.entity;
		p.handle = g_p.handle;
		p.selected = g_p.selected;
		p.orbit = g_p.orbit;
		p.fov = g_p.fov;
		p.preview = g_p.preview;
	}
	{
		std::vector<FollowVec3> positions;
		std::vector<bool> valid;
		CEntityInstance* pawn = PickerPawn(p.entity, p.handle);
		if (!pawn || !FollowReadBonePositions(pawn, positions, valid)) positions.clear(), valid.clear();
		std::lock_guard<std::mutex> lock(g_mutex);
		g_viewPositions.swap(positions);
		g_viewValid.swap(valid);
	}
	if (MvmDebugLog_Active() && g_poseProbeFrames > 0) {
		--g_poseProbeFrames;
		FollowVec3 bonePos;
		FollowAngles boneAng;
		CEntityInstance* pawn = PickerPawn(p.entity, p.handle);
		if (pawn && FollowReadBone(pawn, p.selected, bonePos, boneAng))
			MvmDebugLog_Linef("bonepicker.pose", "where=viewsetup bone=%s pos=(%.3f %.3f %.3f) preview=%d",
				p.selected.c_str(), bonePos.x, bonePos.y, bonePos.z, p.preview ? 1 : 0);
	}
	if (p.preview) return false;
	FollowVec3 pos;
	FollowAngles ang;
	if (!OrbitCamera(p, pos, ang)) return false;
	x = pos.x; y = pos.y; z = pos.z;
	pitch = ang.pitch; yaw = ang.yaw; roll = 0.0;
	fov = p.fov;
	return true;
}

} // namespace Filmmaker
