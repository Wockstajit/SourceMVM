// The browser host of the CS2 native UI. It plays the part Ui/Host plays in the game: it fills the read
// model from the stand-ins, runs Shell::Frame once a frame, hands every queued console line to the
// stand-ins (the same lines the game would receive), and draws the result with WebGL2 over a
// stand-in game picture. Everything the UI itself does is the engine-free code in Ui/, compiled
// unchanged.
//
// The page (index.html) and the capture script (capture.mjs) drive it through the exported mockup_*
// functions at the bottom.

#include "../AfxHookSource2/Filmmaker/Ui/UiActions.h"
#include "../AfxHookSource2/Filmmaker/Ui/UiDraw.h"
#include "../AfxHookSource2/Filmmaker/Ui/UiFonts.h"
#include "../AfxHookSource2/Filmmaker/Ui/UiModel.h"
#include "../AfxHookSource2/Filmmaker/Ui/UiSection.h"
#include "../AfxHookSource2/Filmmaker/Ui/UiShell.h"
#include "../AfxHookSource2/Filmmaker/Ui/UiText.h"
#include "../AfxHookSource2/Filmmaker/Ui/UiTheme.h"
#include "../AfxHookSource2/Filmmaker/Ui/UiWidgets.h"
#include "mockup-render.h"
#include "standins/Standins.h"

#include <imgui.h>

#include <GLES3/gl3.h>
#include <emscripten.h>
#include <emscripten/html5.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

using namespace Filmmaker::Ui;

extern "C" int mockup_open(const char* key); // below; `ui open <key>` routes to it

namespace {

struct LogEntry {
	unsigned n = 0;
	unsigned frame = 0;
	std::string line;
	std::string by; // empty: nobody took the line
};

struct Host {
	ImGuiContext* imgui = nullptr;
	Mock::Renderer renderer;
	EMSCRIPTEN_WEBGL_CONTEXT_HANDLE gl = 0;

	Model model;
	Actions actions;
	ShellState state;
	Shell shell;

	FontSources fonts;
	bool fontsDirty = true;
	std::string language = "english";

	int width = 1920, height = 1080;
	unsigned frame = 0;
	double lastMs = 0.0;
	float gameAspect = 16.0f / 9.0f;

	std::vector<LogEntry> log;
	unsigned logCounter = 0;
	std::string json; // the reply of the last JSON export
	std::unordered_map<std::string, ImageInfo> images; // mockup_set_image
};

Host g;

ImageInfo FindImage(const char* key) {
	const auto it = g.images.find(key ? key : "");
	return it == g.images.end() ? ImageInfo{} : it->second;
}

// --------------------------------------------------------------------------------------------- files

bool ReadFile(const std::string& path, std::vector<unsigned char>& out) {
	FILE* f = std::fopen(path.c_str(), "rb");
	if (!f) return false;
	std::fseek(f, 0, SEEK_END);
	const long n = std::ftell(f);
	std::fseek(f, 0, SEEK_SET);
	out.resize((size_t)std::max(0L, n));
	const size_t got = n > 0 ? std::fread(out.data(), 1, (size_t)n, f) : 0;
	std::fclose(f);
	return got == (size_t)n;
}

FontFile LoadFont(const char* file) {
	FontFile ff;
	ff.name = file;
	if (!ReadFile(std::string("/fonts/") + file, ff.bytes)) ff.bytes.clear();
	return ff;
}

void LoadFonts() {
	g.fonts.regular = LoadFont("stratum2-regular.otf");
	g.fonts.medium = LoadFont("stratum2-medium.otf");
	g.fonts.bold = LoadFont("stratum2-bold.otf");
	g.fonts.numMedium = LoadFont("stratum2_tf_medium.otf");
	g.fonts.numBold = LoadFont("stratum2_tf_bold.otf");
	for (const char* name : { "notosans-regular.ttf", "notosanssymbols-regular.ttf", "notosansjp-regular.ttf", "notosanskr-regular.ttf",
			 "notosanssc-regular.ttf", "notosanstc-regular.ttf", "notosansthai-regular.ttf" }) {
		FontFile ff = LoadFont(name);
		if (ff.Valid()) g.fonts.fallbacks.push_back(std::move(ff));
	}
	const bool stratum = g.fonts.Valid();
	if (!stratum) UseNotoFaces(g.fonts, LoadFont("notosans-bold.ttf")); // the same rule as Ui/Host/UiFontFiles.cpp
	std::printf("fonts: %s, %d fallbacks\n", stratum ? "stratum2" : g.fonts.Valid() ? "noto sans" : "MISSING", (int)g.fonts.fallbacks.size());
}

// --------------------------------------------------------------------------------------------- language

void AppendUtf8(std::string& s, unsigned cp) {
	if (cp < 0x80) s += (char)cp;
	else if (cp < 0x800) { s += (char)(0xC0 | (cp >> 6)); s += (char)(0x80 | (cp & 0x3F)); }
	else if (cp < 0x10000) { s += (char)(0xE0 | (cp >> 12)); s += (char)(0x80 | ((cp >> 6) & 0x3F)); s += (char)(0x80 | (cp & 0x3F)); }
	else { s += (char)(0xF0 | (cp >> 18)); s += (char)(0x80 | ((cp >> 12) & 0x3F)); s += (char)(0x80 | ((cp >> 6) & 0x3F)); s += (char)(0x80 | (cp & 0x3F)); }
}

// A flat key -> string JSON object, as the localization tables are. String values go to the table,
// array values (plural forms, one string per form) to plurals.
std::unordered_map<std::string, std::string> ParseTable(const std::vector<unsigned char>& bytes,
	std::unordered_map<std::string, std::vector<std::string>>& plurals) {
	std::unordered_map<std::string, std::string> table;
	const char* p = (const char*)bytes.data();
	const char* end = p + bytes.size();
	auto ws = [&]() { while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t' || (unsigned char)*p == 0xEF || (unsigned char)*p == 0xBB || (unsigned char)*p == 0xBF)) ++p; };
	auto str = [&](std::string& out) {
		if (p >= end || *p != '"') return false;
		++p;
		out.clear();
		while (p < end && *p != '"') {
			if (*p == '\\' && p + 1 < end) {
				++p;
				switch (*p) {
				case 'n': out += '\n'; break;
				case 't': out += '\t'; break;
				case 'r': out += '\r'; break;
				case 'b': out += '\b'; break;
				case 'f': out += '\f'; break;
				case 'u': {
					auto hex4 = [&](const char* q) {
						unsigned v = 0;
						for (int i = 0; i < 4; ++i) {
							const char c = q[i];
							v = v * 16 + (unsigned)(c >= '0' && c <= '9' ? c - '0' : (c | 32) - 'a' + 10);
						}
						return v;
					};
					if (p + 4 < end) {
						unsigned cp = hex4(p + 1);
						p += 4;
						if (cp >= 0xD800 && cp < 0xDC00 && p + 6 < end && p[1] == '\\' && p[2] == 'u') {
							const unsigned lo = hex4(p + 3);
							cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
							p += 6;
						}
						AppendUtf8(out, cp);
					}
					break;
				}
				default: out += *p; break;
				}
				++p;
			} else {
				out += *p++;
			}
		}
		if (p < end) ++p;
		return true;
	};
	auto skipValue = [&]() {
		int depth = 0;
		while (p < end) {
			if (*p == '"') { std::string tmp; str(tmp); continue; }
			if (*p == '[' || *p == '{') ++depth;
			else if (*p == ']' || *p == '}') { if (depth == 0) return; --depth; }
			else if (*p == ',' && depth == 0) return;
			++p;
		}
	};
	ws();
	if (p < end && *p == '{') ++p;
	std::string key, value;
	while (p < end) {
		ws();
		if (p < end && *p == '}') break;
		if (!str(key)) break;
		ws();
		if (p < end && *p == ':') ++p;
		ws();
		if (p < end && *p == '"') {
			str(value);
			table[key] = value;
		} else if (p < end && *p == '[') {
			++p;
			std::vector<std::string> forms;
			while (p < end) {
				ws();
				if (p < end && *p == ']') { ++p; break; }
				if (p < end && *p == '"') { str(value); forms.push_back(value); }
				else if (p < end) ++p;
				ws();
				if (p < end && *p == ',') ++p;
			}
			if (!forms.empty()) plurals[key] = std::move(forms);
		} else {
			skipValue();
		}
		ws();
		if (p < end && *p == ',') ++p;
	}
	return table;
}

void SetLanguage(const std::string& id) {
	std::unordered_map<std::string, std::string> table;
	std::unordered_map<std::string, std::vector<std::string>> plurals;
	if (id != "english") {
		std::vector<unsigned char> bytes;
		if (ReadFile("/lang/" + id + ".json", bytes)) table = ParseTable(bytes, plurals);
		else std::printf("language %s: table not found\n", id.c_str());
	}
	g.language = id;
	g.model.shell.language = id;
	std::printf("language %s: %d strings, %d plural entries\n", id.c_str(), (int)table.size(), (int)plurals.size());
	SetTable(std::move(table));
	SetPlurals(id, std::move(plurals));
	GlobalFonts().SetSeedText(TableText());
	g.fontsDirty = true;
}

// --------------------------------------------------------------------------------------------- actions

bool Is(const std::string& a, const char* b) { return a == b; }

std::vector<std::string> Words(const std::string& line) {
	std::vector<std::string> w;
	size_t i = 0;
	while (i < line.size()) {
		while (i < line.size() && line[i] == ' ') ++i;
		const size_t s = i;
		while (i < line.size() && line[i] != ' ') ++i;
		if (i > s) w.push_back(line.substr(s, i - s));
	}
	return w;
}

// The lines the host itself answers in the game: the layout, whether the workspaces are up, the
// language. (Everything else belongs to a feature, so a stand-in takes it.)
bool HostHandles(const std::string& line) {
	const std::vector<std::string> w = Words(line);
	if (w.size() < 3 || !Is(w[0], "mirv_filmmaker")) return false;
	if (Is(w[1], "layout")) {
		if (Is(w[2], "studio")) g.state.layout = Layout::Studio;
		else if (Is(w[2], "viewfinder")) g.state.layout = Layout::Viewfinder;
		else if (Is(w[2], "toggle")) g.state.layout = g.state.layout == Layout::Studio ? Layout::Viewfinder : Layout::Studio;
		else return false;
		g.state.Touch();
		return true;
	}
	if (Is(w[1], "editor")) {
		if (Is(w[2], "on") || Is(w[2], "open") || Is(w[2], "1")) g.state.open = true;
		else if (Is(w[2], "off") || Is(w[2], "close") || Is(w[2], "0")) g.state.open = false;
		else if (Is(w[2], "toggle")) g.state.open = !g.state.open;
		else return false;
		g.state.Touch();
		return true;
	}
	if (Is(w[1], "language")) {
		SetLanguage(w[2]);
		return true;
	}
	// `ui open <section key | workspace>` and `ui close`, as NativeUiHost.cpp answers them.
	if (Is(w[1], "ui")) {
		if (Is(w[2], "open") && w.size() >= 4) return mockup_open(w[3].c_str()) != 0;
		if (Is(w[2], "close")) { g.state.open = false; g.state.Touch(); return true; }
		return false;
	}
	return false;
}

const char* Dispatch(const std::string& line) {
	if (HostHandles(line)) return "host";
	if (Mock::Simulate(g.model, line)) return "stand-in";
	return nullptr;
}

void RunLine(const std::string& line) {
	const char* by = Dispatch(line);
	LogEntry e;
	e.n = ++g.logCounter;
	e.frame = g.frame;
	e.line = line;
	e.by = by ? by : "";
	g.log.push_back(std::move(e));
	if (g.log.size() > 1000) g.log.erase(g.log.begin(), g.log.begin() + 200);
	if (!by) std::printf("unhandled: %s\n", line.c_str());
}

// --------------------------------------------------------------------------------------------- frame

void RebuildFonts(float scale) {
	ImGuiIO& io = ImGui::GetIO();
	GlobalFonts().Build(io.Fonts, g.fonts, scale);
	io.Fonts->SetTexID((ImTextureID)(uintptr_t)kTexFont);
	g.renderer.UploadFont(io.Fonts);
	g.fontsDirty = false;
}

void RunFrame(float dt, bool draw) {
	dt = std::clamp(dt, 0.0001f, 0.1f);
	ImGuiIO& io = ImGui::GetIO();
	const float scale = ScaleFor((float)g.height, g.state.uiSize);
	if (g.fontsDirty || GlobalFonts().WantsRebuild() || std::fabs(GlobalFonts().BuiltScale() - scale) > 1e-4f) RebuildFonts(scale);

	io.DisplaySize = ImVec2((float)g.width, (float)g.height);
	io.DeltaTime = dt;
	SetScale(scale);
	SetFrameTime(dt);
	Mock::Tick(g.model, dt);

	ImGui::NewFrame();
	SetBackdrop(ImVec2((float)g.width, (float)g.height), g.gameAspect, true);
	g.shell.Frame(g.model, g.actions, g.state);
	ImGui::Render();

	const Rect game = g.shell.GameRect();
	if (game.Valid()) g.gameAspect = game.W() / game.H();

	Filmmaker::EditOrder::TheClock().NewFrame();
	for (const std::string& line : g.actions.Take()) RunLine(line);
	++g.frame;

	if (draw) {
		static const float clear[3] = { 0.043f, 0.047f, 0.055f };
		g.renderer.SetSize(g.width, g.height);
		g.renderer.Draw(ImGui::GetDrawData(), game.min, game.max, g.shell.GameFramed(), ImGui::GetBackgroundDrawList(),
			g.model.shell.blackout, clear);
	}
}

void Loop() {
	const double now = emscripten_get_now();
	const float dt = g.lastMs > 0.0 ? (float)((now - g.lastMs) / 1000.0) : 1.0f / 60.0f;
	g.lastMs = now;
	RunFrame(dt, true);
}

// --------------------------------------------------------------------------------------------- input

ImGuiKey KeyFromCode(const char* code) {
	struct Entry { const char* code; ImGuiKey key; };
	static const Entry table[] = {
		{ "Tab", ImGuiKey_Tab }, { "ArrowLeft", ImGuiKey_LeftArrow }, { "ArrowRight", ImGuiKey_RightArrow },
		{ "ArrowUp", ImGuiKey_UpArrow }, { "ArrowDown", ImGuiKey_DownArrow }, { "PageUp", ImGuiKey_PageUp },
		{ "PageDown", ImGuiKey_PageDown }, { "Home", ImGuiKey_Home }, { "End", ImGuiKey_End }, { "Insert", ImGuiKey_Insert },
		{ "Delete", ImGuiKey_Delete }, { "Backspace", ImGuiKey_Backspace }, { "Space", ImGuiKey_Space },
		{ "Enter", ImGuiKey_Enter }, { "NumpadEnter", ImGuiKey_KeypadEnter }, { "Escape", ImGuiKey_Escape },
		{ "ControlLeft", ImGuiKey_LeftCtrl }, { "ShiftLeft", ImGuiKey_LeftShift }, { "AltLeft", ImGuiKey_LeftAlt },
		{ "MetaLeft", ImGuiKey_LeftSuper }, { "ControlRight", ImGuiKey_RightCtrl }, { "ShiftRight", ImGuiKey_RightShift },
		{ "AltRight", ImGuiKey_RightAlt }, { "MetaRight", ImGuiKey_RightSuper },
		{ "Quote", ImGuiKey_Apostrophe }, { "Comma", ImGuiKey_Comma }, { "Minus", ImGuiKey_Minus }, { "Period", ImGuiKey_Period },
		{ "Slash", ImGuiKey_Slash }, { "Semicolon", ImGuiKey_Semicolon }, { "Equal", ImGuiKey_Equal },
		{ "BracketLeft", ImGuiKey_LeftBracket }, { "Backslash", ImGuiKey_Backslash }, { "BracketRight", ImGuiKey_RightBracket },
		{ "Backquote", ImGuiKey_GraveAccent }, { "CapsLock", ImGuiKey_CapsLock },
	};
	for (const Entry& e : table)
		if (!std::strcmp(code, e.code)) return e.key;
	if (!std::strncmp(code, "Key", 3) && code[3] >= 'A' && code[3] <= 'Z' && !code[4]) return (ImGuiKey)(ImGuiKey_A + (code[3] - 'A'));
	if (!std::strncmp(code, "Digit", 5) && code[5] >= '0' && code[5] <= '9' && !code[6]) return (ImGuiKey)(ImGuiKey_0 + (code[5] - '0'));
	if (!std::strncmp(code, "Numpad", 6) && code[6] >= '0' && code[6] <= '9' && !code[7]) return (ImGuiKey)(ImGuiKey_Keypad0 + (code[6] - '0'));
	if (code[0] == 'F' && code[1] >= '0' && code[1] <= '9') {
		const int n = std::atoi(code + 1);
		if (n >= 1 && n <= 12) return (ImGuiKey)(ImGuiKey_F1 + (n - 1));
	}
	return ImGuiKey_None;
}

void AppendJsonString(std::string& out, const std::string& s) {
	out += '"';
	for (unsigned char c : s) {
		switch (c) {
		case '"': out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default:
			if (c < 0x20) { char b[8]; std::snprintf(b, sizeof(b), "\\u%04x", c); out += b; }
			else out += (char)c;
		}
	}
	out += '"';
}

} // namespace

// ============================================================================================ exports

extern "C" {

EMSCRIPTEN_KEEPALIVE void mockup_resize(int width, int height) {
	g.width = std::clamp(width, 320, 7680);
	g.height = std::clamp(height, 240, 4320);
	emscripten_set_canvas_element_size("#canvas", g.width, g.height);
	g.renderer.SetSize(g.width, g.height);
}

EMSCRIPTEN_KEEPALIVE void mockup_set_layout(int layout) {
	g.state.layout = layout == 1 ? Layout::Viewfinder : Layout::Studio;
	g.state.Touch();
}

// Opens a workspace and a section by key ("camera.path", "config.camera", "render") or just a
// workspace by name ("camera", "config", "render"). Returns 1 when the key was found.
EMSCRIPTEN_KEEPALIVE int mockup_open(const char* key) {
	Section* s = FindSection(key);
	if (!s) {
		Workspace ws;
		if (!std::strcmp(key, "camera")) ws = Workspace::Camera;
		else if (!std::strcmp(key, "config")) ws = Workspace::Config;
		else if (!std::strcmp(key, "render")) ws = Workspace::Render;
		else return 0;
		s = FirstSection(ws);
	}
	if (!s) return 0;
	g.state.open = true;
	g.state.workspace = s->Space();
	g.state.section[(int)s->Space()] = s->Key();
	g.state.Touch();
	return 1;
}

EMSCRIPTEN_KEEPALIVE void mockup_close() { g.state.open = false; g.state.Touch(); }

// Sets a panel flag or value by id (PanelCtx::Flag / Value): opens a group or card for a capture.
// mockup_flags_json lists the ids once the section has drawn.
EMSCRIPTEN_KEEPALIVE void mockup_set_flag(const char* id, int on) { g.state.flags[id] = on != 0; g.state.Touch(); }
EMSCRIPTEN_KEEPALIVE void mockup_set_value(const char* id, float v) { g.state.values[id] = v; g.state.Touch(); }

EMSCRIPTEN_KEEPALIVE void mockup_set_language(const char* id) { SetLanguage(id); }
EMSCRIPTEN_KEEPALIVE void mockup_set_ui_size(float size) { g.state.uiSize = std::clamp(size, 0.75f, 1.5f); g.state.Touch(); }
EMSCRIPTEN_KEEPALIVE void mockup_set_reduced_motion(int on) { g.state.reducedMotion = on != 0; g.state.Touch(); }

EMSCRIPTEN_KEEPALIVE void mockup_set_game_image(const unsigned char* rgba, int width, int height) {
	g.renderer.SetGameImage(rgba, width, height);
}

// The Customize grid's pictures (the page loads thumbs/ the build wrote): one picture under the key
// the UI asks RequestImage for ("econ/...", "agent:econ/..."), and which stand-in item shows which.
EMSCRIPTEN_KEEPALIVE void mockup_set_image(const char* key, const unsigned char* rgba, int width, int height) {
	ImageInfo& info = g.images[key];
	if (!info.texture) info.texture = kTexFirstImage + g.images.size();
	info.w = width;
	info.h = height;
	g.renderer.SetImage(info.texture, rgba, width, height);
}
EMSCRIPTEN_KEEPALIVE void mockup_set_item_image(const char* name, const char* img) { Mock::SetCustomizeImage(g.model, name, img); }

EMSCRIPTEN_KEEPALIVE unsigned mockup_frame() { return g.frame; }

// Stops (0) or resumes (1) the free-running frame loop. A capture stops it and drives frames with
// mockup_step, so a software-rendered browser is not kept busy between shots.
EMSCRIPTEN_KEEPALIVE void mockup_auto(int on) {
	if (on) { g.lastMs = 0.0; emscripten_resume_main_loop(); }
	else emscripten_pause_main_loop();
}

// Runs n frames of dtMs each back to back (the last one is drawn): settles tweens for a capture.
EMSCRIPTEN_KEEPALIVE void mockup_step(int frames, float dtMs) {
	for (int i = 0; i < frames; ++i) RunFrame(dtMs / 1000.0f, i == frames - 1);
}

// Runs one console line as if a control had queued it.
EMSCRIPTEN_KEEPALIVE void mockup_run(const char* line) { g.actions.RunLine(line); }

// The action log: every line a control queued, with the stand-in that took it ("" = unhandled).
// Only entries after `since` (the last n the caller saw).
EMSCRIPTEN_KEEPALIVE const char* mockup_log_json(unsigned since) {
	std::string& o = g.json;
	o = "[";
	bool first = true;
	for (const LogEntry& e : g.log) {
		if (e.n <= since) continue;
		if (!first) o += ',';
		first = false;
		char head[64];
		std::snprintf(head, sizeof(head), "{\"n\":%u,\"frame\":%u,\"line\":", e.n, e.frame);
		o += head;
		AppendJsonString(o, e.line);
		o += ",\"by\":";
		AppendJsonString(o, e.by);
		o += '}';
	}
	o += ']';
	return o.c_str();
}

EMSCRIPTEN_KEEPALIVE const char* mockup_state_json() {
	const Rect game = g.shell.GameRect();
	const Section* section = FindSection(g.state.section[(int)g.state.workspace].c_str());
	char buf[1024];
	std::snprintf(buf, sizeof(buf),
		"{\"frame\":%u,\"width\":%d,\"height\":%d,\"layout\":\"%s\",\"open\":%s,\"workspace\":%d,\"section\":\"%s\","
		"\"uiSize\":%.2f,\"scale\":%.3f,\"reducedMotion\":%s,\"language\":\"%s\",\"gameRect\":[%.1f,%.1f,%.1f,%.1f],\"framed\":%s,"
		"\"tick\":%d,\"paused\":%s,\"fonts\":%s,\"unhandled\":%d}",
		g.frame, g.width, g.height, g.state.layout == Layout::Studio ? "studio" : "viewfinder", g.state.open ? "true" : "false",
		(int)g.state.workspace, section ? section->Key() : "", g.state.uiSize, Scale(), g.state.reducedMotion ? "true" : "false",
		g.language.c_str(), game.min.x, game.min.y, game.max.x, game.max.y, g.shell.GameFramed() ? "true" : "false", g.model.demo.tick,
		g.model.demo.paused ? "true" : "false", g.fonts.Valid() ? "true" : "false",
		(int)std::count_if(g.log.begin(), g.log.end(), [](const LogEntry& e) { return e.by.empty(); }));
	g.json = buf;
	return g.json.c_str();
}

// Every panel flag drawn so far, sorted: {"camera.path.edit.0":false, ...}. The ids mockup_set_flag takes.
EMSCRIPTEN_KEEPALIVE const char* mockup_flags_json() {
	std::vector<std::pair<std::string, bool>> flags(g.state.flags.begin(), g.state.flags.end());
	std::sort(flags.begin(), flags.end());
	std::string& o = g.json;
	o = "{";
	for (size_t i = 0; i < flags.size(); ++i) {
		if (i) o += ',';
		AppendJsonString(o, flags[i].first);
		o += flags[i].second ? ":true" : ":false";
	}
	o += '}';
	return o.c_str();
}

// Every panel value drawn so far, sorted: {"config.effects.card":0, ...}. The ids mockup_set_value
// takes; a section's selected card is one ("config.<section>.card").
EMSCRIPTEN_KEEPALIVE const char* mockup_values_json() {
	std::vector<std::pair<std::string, float>> values(g.state.values.begin(), g.state.values.end());
	std::sort(values.begin(), values.end());
	std::string& o = g.json;
	o = "{";
	for (size_t i = 0; i < values.size(); ++i) {
		if (i) o += ',';
		AppendJsonString(o, values[i].first);
		char num[32];
		std::snprintf(num, sizeof(num), ":%g", values[i].second);
		o += num;
	}
	o += '}';
	return o.c_str();
}

// Every section in rail order: [{"key":"camera.path","label":"Path","ws":0}, ...] for the page's picker.
EMSCRIPTEN_KEEPALIVE const char* mockup_sections_json() {
	std::string& o = g.json;
	o = "[";
	bool first = true;
	for (const Section* s : Sections()) {
		if (!first) o += ',';
		first = false;
		o += "{\"key\":";
		AppendJsonString(o, s->Key());
		o += ",\"label\":";
		AppendJsonString(o, s->Label());
		o += ",\"ws\":" + std::to_string((int)s->Space()) + "}";
	}
	o += ']';
	return o.c_str();
}

EMSCRIPTEN_KEEPALIVE void mockup_mouse_pos(float x, float y) { ImGui::GetIO().AddMousePosEvent(x, y); }
EMSCRIPTEN_KEEPALIVE void mockup_mouse_leave() { ImGui::GetIO().AddMousePosEvent(-FLT_MAX, -FLT_MAX); }
EMSCRIPTEN_KEEPALIVE void mockup_mouse_button(int button, int down) {
	// DOM: 0 left, 1 middle, 2 right. ImGui: 0 left, 1 right, 2 middle.
	const int b = button == 1 ? 2 : (button == 2 ? 1 : 0);
	ImGui::GetIO().AddMouseButtonEvent(b, down != 0);
}
EMSCRIPTEN_KEEPALIVE void mockup_wheel(float dx, float dy) { ImGui::GetIO().AddMouseWheelEvent(dx, dy); }
// Returns 1 when the key is one the UI knows (the page then keeps the browser from acting on it).
EMSCRIPTEN_KEEPALIVE int mockup_key(const char* code, int down) {
	const ImGuiKey key = KeyFromCode(code);
	if (key == ImGuiKey_None) return 0;
	ImGuiIO& io = ImGui::GetIO();
	// ImGui reads Ctrl / Shift / Alt from their ImGuiMod_ keys (io.KeyCtrl, shortcuts), not from the
	// left and right keys: send both, as the game host does.
	if (key == ImGuiKey_LeftCtrl || key == ImGuiKey_RightCtrl) io.AddKeyEvent(ImGuiMod_Ctrl, down != 0);
	else if (key == ImGuiKey_LeftShift || key == ImGuiKey_RightShift) io.AddKeyEvent(ImGuiMod_Shift, down != 0);
	else if (key == ImGuiKey_LeftAlt || key == ImGuiKey_RightAlt) io.AddKeyEvent(ImGuiMod_Alt, down != 0);
	io.AddKeyEvent(key, down != 0);
	return 1;
}
EMSCRIPTEN_KEEPALIVE void mockup_text(unsigned codepoint) { ImGui::GetIO().AddInputCharacter(codepoint); }
EMSCRIPTEN_KEEPALIVE void mockup_focus(int focused) { ImGui::GetIO().AddFocusEvent(focused != 0); }
EMSCRIPTEN_KEEPALIVE int mockup_wants_mouse() { return ImGui::GetIO().WantCaptureMouse ? 1 : 0; }
EMSCRIPTEN_KEEPALIVE int mockup_wants_keyboard() { return ImGui::GetIO().WantCaptureKeyboard || ImGui::GetIO().WantTextInput ? 1 : 0; }

} // extern "C"

int main() {
	EmscriptenWebGLContextAttributes attrs;
	emscripten_webgl_init_context_attributes(&attrs);
	attrs.majorVersion = 2;
	attrs.minorVersion = 0;
	attrs.alpha = false;
	attrs.depth = false;
	attrs.stencil = false;
	attrs.antialias = false;
	attrs.preserveDrawingBuffer = true;
	g.gl = emscripten_webgl_create_context("#canvas", &attrs);
	if (g.gl <= 0) {
		std::printf("WebGL2 is not available.\n");
		return 1;
	}
	emscripten_webgl_make_context_current(g.gl);
	emscripten_set_canvas_element_size("#canvas", g.width, g.height);
	g.renderer.Init();
	g.renderer.SetSize(g.width, g.height);
	SetImageSource(&FindImage);
	Mock::InstallModelStage();

	g.imgui = ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.LogFilename = nullptr;

	LoadFonts();

	Mock::InitAll(g.model);
	SetLanguage("english");

	// The way the game opens: Studio, Camera workspace, Path section.
	g.state.layout = Layout::Studio;
	g.state.open = true;
	g.state.workspace = Workspace::Camera;
	g.state.section[(int)Workspace::Camera] = "camera.path";

	RebuildFonts(ScaleFor((float)g.height, g.state.uiSize));
	emscripten_set_main_loop(Loop, 0, false);
	return 0;
}
