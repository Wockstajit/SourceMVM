#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "AgentCommand.h"

#include "../../Shared/AfxConsole.h"
#include "../ClientEntitySystem.h"
#include "../RenderSystemDX11Hooks.h"
#include "../WrpConsole.h"
#include "AltEnvironment/AltEnvironment.h"
#include "Environment/EnvironmentScene.h"
#include "Filmmaker.h"
#include "Movie/CameraBridge.h"
#include "Movie/DemoScrub.h"
#include "Movie/SceneRig.h"
#include "Platform/JsonBuilder.h"
#include "Props/Props.h"
#include "Render/RenderCommand.h"
#include "WorldWarp/WorldWarp.h"
#include "../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <stdexcept>
#include <string_view>

extern SOURCESDK::CS2::ISource2EngineToClient* g_pEngineToClient;

namespace Filmmaker {
namespace {

class StackCommandArgs final : public advancedfx::ICommandArgs {
public:
	StackCommandArgs(const char* const* argv, int argc) : m_argv(argv), m_argc(argc) {}
	int ArgC() override { return m_argc; }
	char const* ArgV(int i) override { return (i >= 0 && i < m_argc) ? m_argv[i] : ""; }
private:
	const char* const* m_argv;
	int m_argc;
};

void Reply(std::string_view nonce, const JsonBuilder& json) {
	constexpr char hex[] = "0123456789abcdef";
	const auto& bytes = json.Str();
	// CS2 wraps console/netcon output lines around 255 bytes; 80 raw bytes = 160 hex chars
	// plus the "MVM_AGENT <nonce> " prefix stays safely under 200 bytes per line.
	char chunk[161];
	for (size_t offset = 0; offset < bytes.size(); offset += 80) {
		size_t outLen = 0;
		const size_t end = (std::min)(bytes.size(), offset + 80);
		for (size_t i = offset; i < end; ++i) {
			const auto c = static_cast<unsigned char>(bytes[i]);
			chunk[outLen++] = hex[c >> 4];
			chunk[outLen++] = hex[c & 15];
		}
		chunk[outLen] = '\0';
		advancedfx::Message("MVM_AGENT %.*s %s\n", int(nonce.size()), nonce.data(), chunk);
	}
	advancedfx::Message("MVM_AGENT %.*s END\n", int(nonce.size()), nonce.data());
}

void Require(bool valid, const char* message) {
	if (!valid) throw std::runtime_error(message);
}

double Number(const char* input, double low, double high) {
	char* end = nullptr;
	const double value = std::strtod(input, &end);
	Require(end != input && *end == '\0' && std::isfinite(value) && value >= low && value <= high,
		"Numeric argument is invalid or outside its range");
	return value;
}

int Integer(const char* input, int low, int high) {
	const double value = Number(input, low, high);
	Require(value == std::trunc(value), "Expected a whole number");
	return int(value);
}

void Vector(JsonBuilder& out, const char* field, double x, double y, double z) {
	out.Key(field); out.BeginArray();
	out.ValueDouble(x); out.ValueDouble(y); out.ValueDouble(z);
	out.EndArray();
}

void Players(JsonBuilder& out) {
	out.Key("players"); out.BeginArray();
	if (g_pEntityList && *g_pEntityList && g_GetEntityFromIndex) {
		const int highest = GetHighestEntityIndex();
		for (int index = 1; index <= highest; ++index) {
			auto* pawn = static_cast<CEntityInstance*>(g_GetEntityFromIndex(*g_pEntityList, index));
			if (!pawn || !pawn->IsPlayerPawn() || !pawn->GetHealth()) continue;
			float x, y, z;
			pawn->GetOrigin(x, y, z);
			if (!(std::abs(x) <= 32768 && std::abs(y) <= 32768 && std::abs(z) <= 32768)) continue;
			const auto handle = pawn->GetPlayerControllerHandle();
			auto* controller = handle.IsValid()
				? static_cast<CEntityInstance*>(g_GetEntityFromIndex(*g_pEntityList, handle.GetEntryIndex())) : nullptr;
			const char* name = controller && controller->IsPlayerController() ? controller->GetSanitizedPlayerName() : nullptr;
			out.BeginObject();
			out.IntField("pawn", index);
			out.IntField("team", pawn->GetTeam());
			out.StringField("name", name ? name : "");
			Vector(out, "origin", x, y, z);
			float eye[3]{};
			pawn->GetRenderEyeOrigin(eye);
			if (std::abs(eye[0]) <= 32768 && std::abs(eye[1]) <= 32768 && std::abs(eye[2]) <= 32768)
				Vector(out, "eye", eye[0], eye[1], eye[2]);
			out.EndObject();
		}
	}
	out.EndArray();
}

void Objects(JsonBuilder& out, int offset, int limit) {
	const auto objects = Environment::ObjectSummaries();
	out.IntField("total", objects.size());
	out.Key("objects"); out.BeginArray();
	for (size_t i = offset; i < objects.size() && i < size_t(offset) + limit; ++i) {
		const auto& o = objects[i];
		out.BeginObject();
		out.IntField("id", o.id);
		out.StringField("kind", o.kind);
		out.StringField("name", o.name);
		out.BoolField("enabled", o.enabled);
		Vector(out, "position", o.position.x, o.position.y, o.position.z);
		Vector(out, "angles", o.angles.x, o.angles.y, o.angles.z);
		float position[3]{}, angles[3]{};
		if (Environment::ObjectWorldPose(o.id, position, angles))
			Vector(out, "worldPosition", position[0], position[1], position[2]);
		out.EndObject();
	}
	out.EndArray();
}

} // namespace

void Agent_RunCommand(advancedfx::ICommandArgs* args) {
	const int argc = args->ArgC();
	if (argc < 4) return;
	const std::string_view nonce = args->ArgV(2);
	if ((nonce.size() != 16 && nonce.size() != 24)
		|| nonce.find_first_not_of("0123456789abcdef") != std::string_view::npos) return;
	const std::string_view action = args->ArgV(3);
	try {
		auto* demo = g_pEngineToClient ? g_pEngineToClient->GetDemoFile() : nullptr;
		const bool paused = demo && demo->IsDemoPaused();
		Require(demo && (paused || demo->IsPlayingDemo()) && demo->GetDemoTick() >= 0,
			"Open an offline CS2 replay first");
		const auto map = Environment::CurrentMapName();
		const auto replay = PlayingDemoPath();
		Require(!map.empty() && !replay.empty(), "Wait for the replay and its map to finish loading");
		char replayHash[17]{};
		std::snprintf(replayHash, sizeof(replayHash), "%012llx",
			static_cast<unsigned long long>(std::hash<std::wstring>{}(replay) & 0xffffffffffffULL));
		const auto session = std::to_string(GetCurrentProcessId()) + "-" + replayHash + "-" + map;
		const bool worldMoved = AltEnvironment::WorldMoved() || WorldWarp_Active();
		JsonBuilder out;
		out.BeginObject();
		out.BoolField("ok", true);
		out.StringField("map", map);
		out.StringField("session", session);
		out.IntField("tick", demo->GetDemoTick());
		out.BoolField("paused", paused);
		out.BoolField("worldMoved", worldMoved);
		if (action == "state" && argc == 4) {
			double position[3]{}, angles[3]{}, fov = 90;
			CameraBridge_GetCurrentCamera(position, angles, fov);
			Vector(out, "position", position[0], position[1], position[2]);
			Vector(out, "angles", angles[0], angles[1], angles[2]);
			out.DoubleField("fov", fov);
			out.BoolField("freeCamera", CameraBridge_GetFreeCamEnabled());
			out.BoolField("cameraOwned", CameraPathOwnsView() || SceneRig_LookThrough() > 0);
		} else if (action == "players" && argc == 4) {
			Players(out);
		} else if ((action == "props" || action == "objects") && argc == 6) {
			const int offset = Integer(args->ArgV(4), 0, 1000000);
			const int limit = Integer(args->ArgV(5), 1, 40);
			if (action == "props") Props_AgentList(out, offset, limit);
			else Objects(out, offset, limit);
		} else if (action == "models" && argc == 7) {
			const std::string_view category = args->ArgV(5);
			Require(category == "props" || category == "foliage", "Expected props or foliage");
			Props_AgentSearch(out, args->ArgV(6), Integer(args->ArgV(4), 1, 40), category == "foliage");
		} else {
			Require(argc >= 5 && session == args->ArgV(4), "The replay changed; refresh scene state");
			Require(!Render_IsJobActive() && !AfxStreams_IsRcording() && !DemoScrub_Active(),
				"Finish rendering or scrubbing before changing the scene");
			if (action == "camera" && argc == 12) {
				Require(!worldMoved, "Static map clearance is unavailable for a moved environment");
				Require(!CameraPathOwnsView() && SceneRig_LookThrough() <= 0,
					"Stop the camera path, follow camera, or scene camera before taking the free camera");
				const double x = Number(args->ArgV(5), -32768, 32768);
				const double y = Number(args->ArgV(6), -32768, 32768);
				const double z = Number(args->ArgV(7), -32768, 32768);
				const double pitch = Number(args->ArgV(8), -180, 180);
				const double yaw = Number(args->ArgV(9), -180, 180);
				const double roll = Number(args->ArgV(10), -180, 180);
				const double fov = Number(args->ArgV(11), 1, 179);
				if (auto mirvInput = WrpFindCommandCallback("mirv_input")) {
					static constexpr const char* kOffsetArgs[] = { "mirv_input", "cfg", "offsetMode", "ownLast" };
					StackCommandArgs offsetArgs(kOffsetArgs, 4);
					mirvInput(&offsetArgs);
				} else {
					g_pEngineToClient->ExecuteClientCmd(0, "mirv_input cfg offsetMode ownLast", true);
				}
				CameraBridge_SetFreeCamEnabled(true);
				CameraBridge_SetCameraPose(x, y, z, pitch, yaw, roll, fov);
				out.BoolField("queued", true);
			} else if (action == "release_camera" && argc == 5) {
				CameraBridge_SetFreeCamEnabled(false);
			} else if (action == "place_prop" && (argc == 15 || argc == 16)) {
				Require(!worldMoved, "Static map clearance is unavailable for a moved environment");
				const int id = Integer(args->ArgV(5), 0, 1000000);
				float position[3], angles[3], finalPosition[3]{};
				for (int i = 0; i < 3; ++i) {
					position[i] = float(Number(args->ArgV(7 + i), -32768, 32768));
					angles[i] = float(Number(args->ArgV(10 + i), -180, 180));
				}
				const float scale = float(Number(args->ArgV(13), 0.05, 20));
				const float clearance = float(Number(args->ArgV(14), 1, 512));
				const bool groundSnap = argc == 16 && Integer(args->ArgV(15), 0, 1) != 0;
				out.IntField("id", Props_AgentPlace(map, args->ArgV(6), position, angles, scale, clearance, id, groundSnap, finalPosition));
				Vector(out, "position", finalPosition[0], finalPosition[1], finalPosition[2]);
			} else if (action == "remove_prop" && argc == 6) {
				const int id = Integer(args->ArgV(5), 1, 1000000);
				Props_AgentRemove(map, id);
				out.IntField("removed", id);
			} else if (action == "add_object" && argc == 13) {
				Require(!worldMoved, "Static map clearance is unavailable for a moved environment");
				const auto position = Environment::Vec3{
					float(Number(args->ArgV(6), -32768, 32768)),
					float(Number(args->ArgV(7), -32768, 32768)),
					float(Number(args->ArgV(8), -32768, 32768))};
				const auto angles = Environment::Vec3{
					float(Number(args->ArgV(9), -180, 180)),
					float(Number(args->ArgV(10), -180, 180)),
					float(Number(args->ArgV(11), -180, 180))};
				const float fov = float(Number(args->ArgV(12), 1, 179));
				out.IntField("id", Environment::AddObjectAt(args->ArgV(5), position, angles, fov));
			} else if (action == "move_object" && argc == 13) {
				Require(!worldMoved, "Static map clearance is unavailable for a moved environment");
				const int id = Integer(args->ArgV(5), 1, 1000000);
				const auto position = Environment::Vec3{
					float(Number(args->ArgV(6), -32768, 32768)),
					float(Number(args->ArgV(7), -32768, 32768)),
					float(Number(args->ArgV(8), -32768, 32768))};
				const auto angles = Environment::Vec3{
					float(Number(args->ArgV(9), -180, 180)),
					float(Number(args->ArgV(10), -180, 180)),
					float(Number(args->ArgV(11), -180, 180))};
				const float fov = float(Number(args->ArgV(12), 1, 179));
				std::string error;
				if (!Environment::SetObjectRestPose(id, position, angles, fov, error))
					throw std::runtime_error(error.empty() ? "Could not move scene object" : error);
				out.IntField("id", id);
			} else if (action == "remove_object" && argc == 6) {
				const int id = Integer(args->ArgV(5), 1, 1000000);
				std::string error;
				if (!Environment::RemoveObject(id, error))
					throw std::runtime_error(error.empty() ? "Could not remove scene object" : error);
				out.IntField("removed", id);
			} else if (action == "undo" && argc == 5) {
				out.StringField("undone", Props_AgentUndo(map));
			} else if ((action == "pause" || action == "resume") && argc == 5) {
				const bool wantPaused = action == "pause";
				if (wantPaused != paused) {
					g_pEngineToClient->ExecuteClientCmd(0, wantPaused ? "demo_pause" : "demo_resume", true);
					out.BoolField("queued", true);
				}
			} else if (action == "seek" && argc == 6) {
				Require(paused, "Pause the replay before seeking");
				const auto command = "demo_gototick " + std::to_string(Integer(args->ArgV(5), 0, 2147483647)) + " 0 1";
				g_pEngineToClient->ExecuteClientCmd(0, command.c_str(), true);
				out.BoolField("queued", true);
			} else {
				throw std::runtime_error("Unknown agent command or argument count");
			}
		}
		out.EndObject();
		Reply(nonce, out);
	} catch (const std::exception& error) {
		JsonBuilder out;
		out.BeginObject();
		out.BoolField("ok", false);
		out.StringField("error", error.what());
		out.EndObject();
		Reply(nonce, out);
	}
}

} // namespace Filmmaker
