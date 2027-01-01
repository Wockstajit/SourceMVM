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
#include "Movie/CameraPath.h"
#include "Movie/DemoScrub.h"
#include "Movie/SceneRig.h"
#include "Demo/PlayingDemoPath.h"
#include "Platform/AgentWire.h"
#include "Platform/JsonBuilder.h"
#include "Platform/JsonParser.h"
#include "Platform/TextEncoding.h"
#include "Props/Props.h"
#include "Render/RenderCommand.h"
#include "Render/RenderSessionDriver.h"
#include "WorldWarp/WorldWarp.h"
#include "../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

extern SOURCESDK::CS2::ISource2EngineToClient* g_pEngineToClient;

namespace Filmmaker {
namespace {

class StringCommandArgs final : public advancedfx::ICommandArgs {
public:
	explicit StringCommandArgs(const std::vector<std::string>& argv) : m_argv(argv) {}
	int ArgC() override { return int(m_argv.size()); }
	char const* ArgV(int i) override { return i >= 0 && i < ArgC() ? m_argv[i].c_str() : ""; }
private:
	const std::vector<std::string>& m_argv;
};

// Requests that are still arriving, by nonce, oldest first. Main thread only.
struct Pending { std::string nonce, body; };
std::vector<Pending> g_pending;
constexpr size_t kMaxPending = 16, kMaxRequest = 4 * 1024 * 1024, kMaxOutput = 1024 * 1024;

void Reply(std::string_view nonce, const JsonBuilder& json) {
	// CS2 wraps console and netcon output around 255 bytes: 150 raw bytes are 200 characters, and
	// the "MVM_AGENT <nonce> " prefix keeps the line under 230.
	const std::string text = AgentWire::Encode(json.Str());
	for (size_t offset = 0; offset < text.size(); offset += 200)
		advancedfx::Message("MVM_AGENT %.*s %.200s\n", int(nonce.size()), nonce.data(), text.c_str() + offset);
	advancedfx::Message("MVM_AGENT %.*s END\n", int(nonce.size()), nonce.data());
}

void Refuse(std::string_view nonce, const char* why) {
	JsonBuilder out;
	out.BeginObject();
	out.BoolField("ok", false);
	out.StringField("error", why);
	out.EndObject();
	Reply(nonce, out);
}

// What a command prints while the agent runs it goes into the reply, whole, instead of the console.
// Only the running thread is captured; every other thread keeps printing as before.
thread_local std::string* t_output = nullptr;
advancedfx::Con_Printf_t g_message = nullptr, g_warning = nullptr;

void Print(advancedfx::Con_Printf_t original, const char* fmt, va_list args) {
	char stack[1024];
	va_list copy;
	va_copy(copy, args);
	const int length = std::vsnprintf(stack, sizeof(stack), fmt, copy);
	va_end(copy);
	if (length < 0) return;
	std::string heap;
	const char* text = stack;
	if (size_t(length) >= sizeof(stack)) {
		heap.resize(size_t(length) + 1);
		std::vsnprintf(heap.data(), heap.size(), fmt, args);
		text = heap.c_str();
	}
	if (!t_output) original("%s", text);
	else if (t_output->size() < kMaxOutput) t_output->append(text, size_t(length));
}
void CaptureMessage(const char* fmt, ...) {
	va_list args; va_start(args, fmt); Print(g_message, fmt, args); va_end(args);
}
void CaptureWarning(const char* fmt, ...) {
	va_list args; va_start(args, fmt); Print(g_warning, fmt, args); va_end(args);
}
struct CaptureOutput {
	explicit CaptureOutput(std::string& out) {
		if (advancedfx::Message != CaptureMessage) { g_message = advancedfx::Message; advancedfx::Message = CaptureMessage; }
		if (advancedfx::Warning != CaptureWarning) { g_warning = advancedfx::Warning; advancedfx::Warning = CaptureWarning; }
		t_output = &out;
	}
	~CaptureOutput() { t_output = nullptr; }
};

// One console line. The hook's own commands run right here, at any length, and their output is
// returned. Anything else goes to the engine, which queues it: its effect is visible later.
void RunLine(JsonBuilder& out, const std::string& line) {
	std::vector<std::string> argv;
	std::string output, error;
	bool queued = false;
	if (!AgentWire::Tokenize(line, argv)) error = "Unbalanced quotes";
	else if (argv.empty()) error = "Empty command";
	else if (argv.size() > 1 && !_stricmp(argv[0].c_str(), "mirv_filmmaker") && !_stricmp(argv[1].c_str(), "agent"))
		error = "Agent requests cannot be nested";
	else if (const auto callback = WrpFindCommandCallback(argv[0].c_str())) {
		StringCommandArgs args(argv);
		CaptureOutput capture(output);
		try { callback(&args); }
		catch (const std::exception& e) { error = e.what(); }
	}
	else if (line.size() > 500) error = "The engine's own commands are limited to 500 bytes";
	else if (line.find_first_of("\r\n") != std::string::npos) error = "One command per line";
	else if (!g_pEngineToClient) error = "The engine is not ready";
	else {
		g_pEngineToClient->ExecuteClientCmd(0, line.c_str(), true);
		queued = true;
	}
	out.BeginObject();
	out.StringField("command", line);
	out.StringField("output", output);
	if (queued) out.BoolField("queued", true);
	if (!error.empty()) out.StringField("error", error);
	out.EndObject();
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

// argv: mirv_filmmaker agent <nonce> <action> [argument ...]
void RunRequest(std::string_view nonce, const std::vector<std::string>& argv) {
	StringCommandArgs request(argv);
	StringCommandArgs* const args = &request;
	const int argc = args->ArgC();
	const std::string_view action = args->ArgV(3);
	try {
		if (action == "run") { // run <console line> ...: works on the main menu too
			JsonBuilder out;
			out.BeginObject();
			out.BoolField("ok", true);
			out.Key("results"); out.BeginArray();
			for (int i = 4; i < argc; ++i) RunLine(out, args->ArgV(i));
			out.EndArray();
			out.EndObject();
			Reply(nonce, out);
			return;
		}
		auto* demo = g_pEngineToClient ? g_pEngineToClient->GetDemoFile() : nullptr;
		if (action == "status") { // what this game is doing, with or without a replay
			const bool playing = demo && (demo->IsDemoPaused() || demo->IsPlayingDemo());
			JsonBuilder out;
			out.BeginObject();
			out.BoolField("ok", true);
			out.IntField("pid", GetCurrentProcessId());
			out.StringField("map", Environment::CurrentMapName());
			out.StringField("demo", playing ? WideToUtf8(PlayingDemoPath()) : "");
			out.IntField("tick", playing ? demo->GetDemoTick() : -1);
			out.BoolField("paused", playing && demo->IsDemoPaused());
			out.BoolField("rendering", Render_IsJobActive() || AfxStreams_IsRcording());
			// A finished job still plays back to where the replay was before it, and a change of map
			// reopens the replay and seeks back.
			out.BoolField("busy", Render_IsJobActive() || AfxStreams_IsRcording() || DemoScrub_Active() || SwitchingPlayingCopy());
			const RenderProgress& job = RenderSessionDriver_Progress();
			out.Key("render"); out.BeginObject();
			out.StringField("phase", job.phase);
			out.IntField("frames", job.framesDone);
			out.IntField("framesTotal", job.framesTotal);
			out.StringField("take", job.takeDirUtf8);
			out.StringField("error", job.lastError);
			out.EndObject();
			out.EndObject();
			Reply(nonce, out);
			return;
		}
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
			out.BoolField("rendering", Render_IsJobActive() || AfxStreams_IsRcording());
		} else if (action == "players" && argc == 4) {
			Players(out);
		} else if (action == "path" && argc == 4) { // the camera path, in project.mvm's own form
			out.StringField("path", CameraPathRef().SerializedPath());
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
			if (action == "set_path" && argc == 6) {
				CameraPath& path = CameraPathRef();
				path.StopPreview();
				Require(path.AdoptSerialized(args->ArgV(5)), "That is not a camera path");
				path.Save();
				out.IntField("markers", path.Count());
			} else if (action == "camera" && argc == 12) {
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
					static const std::vector<std::string> kOffsetArgs{ "mirv_input", "cfg", "offsetMode", "ownLast" };
					StringCommandArgs offsetArgs(kOffsetArgs);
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
		Refuse(nonce, error.what());
	}
}

} // namespace

// mirv_filmmaker agent <nonce> + <piece>   one piece of the request, in order
// mirv_filmmaker agent <nonce> go          run it; the request is a JSON array of strings
void Agent_RunCommand(advancedfx::ICommandArgs* args) {
	const int argc = args->ArgC();
	if (argc < 4) return;
	const std::string nonce = args->ArgV(2);
	if (nonce.size() != 16 || nonce.find_first_not_of("0123456789abcdef") != std::string::npos) return;
	const auto pending = std::find_if(g_pending.begin(), g_pending.end(),
		[&](const Pending& p) { return p.nonce == nonce; });
	const std::string_view step = args->ArgV(3);
	if (step == "+" && argc == 5) {
		if (pending == g_pending.end()) {
			if (g_pending.size() >= kMaxPending) g_pending.erase(g_pending.begin());
			g_pending.push_back({ nonce, args->ArgV(4) });
		} else if (pending->body.size() < kMaxRequest) {
			pending->body += args->ArgV(4);
		}
		return;
	}
	if (step != "go" || argc != 4) return;
	std::string body, json;
	if (pending != g_pending.end()) {
		body = std::move(pending->body);
		g_pending.erase(pending);
	}
	JsonValue request;
	if (!AgentWire::Decode(body, json) || !JsonParse(json, request)
		|| request.type != JsonValue::Type::Array || request.arr.empty()) {
		Refuse(nonce, "The request did not arrive whole");
		return;
	}
	std::vector<std::string> argv{ "mirv_filmmaker", "agent", nonce };
	for (const JsonValue& value : request.arr) {
		if (value.type != JsonValue::Type::String) { Refuse(nonce, "Request arguments must be strings"); return; }
		argv.push_back(value.str);
	}
	RunRequest(nonce, argv);
}

} // namespace Filmmaker
