// Fills Ui::RenderModel from the render workspace's own state document, Render_BuildStateJson(): the
// one the Panorama page read every frame. Reading it here keeps the native Render section equal to the
// old page by construction, and reaches the parts the features keep private (the queue, the earlier takes,
// the kill feed names and the matte roster) through the same JSON they already publish.
//
// Called on the main thread once a frame, like every Model fill. The document is rebuilt each time: a
// control reads the value it just wrote back on the next frame, so a cached copy would make a dragged
// slider jump. It is parsed only when its text changed, which on most frames it has not: the parse and
// the model's strings cost more than building the text.

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "UiModelFill.h"

#include "../../Config/FilmmakerSettingsStore.h"
#include "../../Platform/JsonParser.h"
#include "../../Platform/ShellOpen.h"
#include "../../Platform/TextEncoding.h"
#include "../../Render/RenderCommand.h"
#include "../../Render/RenderResolution.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>
#include <utility>

namespace Filmmaker {
namespace Ui {

namespace {

int Int(const JsonValue& o, const char* key, int def = 0) {
	const JsonValue* v = o.Find(key);
	return v ? v->AsInt(def) : def;
}

float Flt(const JsonValue& o, const char* key, float def = 0.0f) {
	const JsonValue* v = o.Find(key);
	return v ? (float)v->AsNumber((double)def) : def;
}

// The state document writes some flags as true / false and some as 0 / 1.
bool Flag(const JsonValue& o, const char* key, bool def = false) {
	const JsonValue* v = o.Find(key);
	if (!v) return def;
	if (v->type == JsonValue::Type::Number) return v->number != 0.0;
	return v->AsBool(def);
}

std::string Str(const JsonValue& o, const char* key, const char* def = "") {
	const JsonValue* v = o.Find(key);
	return v ? v->AsString(def) : std::string(def);
}

// Opens a file (highlighting it via ShowInExplorerAsync) or opens a directory cleanly in Explorer
// on a detached COM-initialized worker thread so the main UI frame never blocks.
void OpenPathInExplorer(const char* utf8Path) {
	if (!utf8Path || !*utf8Path) return;
	const std::wstring wpath = Utf8ToWide(utf8Path);
	if (wpath.empty()) return;
	static std::atomic_bool s_openingDir{ false };
	// Grant foreground before spawning the worker so Explorer raises cleanly over CS2.
	AllowSetForegroundWindow(ASFW_ANY);
	std::thread([wpath] {
		const DWORD attr = GetFileAttributesW(wpath.c_str());
		if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
			// File (e.g. exported .blend): open parent folder with file selected.
			ShowInExplorerAsync(wpath);
			return;
		}
		std::wstring dir = wpath;
		bool exists = (attr != INVALID_FILE_ATTRIBUTES);
		if (!exists) {
			// Walk up to the nearest existing ancestor if the leaf has not been created yet.
			std::filesystem::path p(wpath);
			while (!p.empty() && p != p.parent_path()) {
				p = p.parent_path();
				const DWORD pa = GetFileAttributesW(p.wstring().c_str());
				if (pa != INVALID_FILE_ATTRIBUTES && (pa & FILE_ATTRIBUTE_DIRECTORY)) {
					dir = p.wstring();
					exists = true;
					break;
				}
			}
		}
		if (!exists) return;
		bool expected = false;
		if (!s_openingDir.compare_exchange_strong(expected, true)) return;
		const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
		ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
		if (SUCCEEDED(hr)) CoUninitialize();
		s_openingDir.store(false);
	}).detach();
}

// Cached-on-change folder validation: never hits disk on unchanged frames and avoids blocking UNC probes.
void ValidateFolderCached(const std::string& utf8Folder, int sessionState,
	RenderModel::Output::FolderStatus& outStatus, std::string& outDetail) {
	using FS = RenderModel::Output::FolderStatus;
	static bool s_have = false;
	static std::string s_checkedFolder;
	static int s_checkedSession = -1;
	static FS s_status = FS::Empty;
	static std::string s_detail;

	const bool completedChanged = (sessionState == 11 && s_checkedSession != 11);
	if (s_have && utf8Folder == s_checkedFolder && !completedChanged) {
		outStatus = s_status;
		outDetail = s_detail;
		return;
	}
	s_have = true;
	s_checkedFolder = utf8Folder;
	s_checkedSession = sessionState;
	s_detail.clear();

	if (utf8Folder.empty()) {
		s_status = FS::Empty;
	} else {
		bool badChars = false;
		for (size_t i = 0; i < utf8Folder.size(); ++i) {
			const unsigned char ch = (unsigned char)utf8Folder[i];
			if (ch < 0x20 || ch == '*' || ch == '?' || ch == '"' || ch == '<' || ch == '>' || ch == '|') {
				badChars = true;
				break;
			}
			if (ch == ':' && i != 1) {
				badChars = true;
				break;
			}
		}
		const bool isDrive = utf8Folder.size() >= 3
			&& ((utf8Folder[0] >= 'A' && utf8Folder[0] <= 'Z') || (utf8Folder[0] >= 'a' && utf8Folder[0] <= 'z'))
			&& utf8Folder[1] == ':' && (utf8Folder[2] == '\\' || utf8Folder[2] == '/');
		const bool isUnc = utf8Folder.size() >= 5 && utf8Folder[0] == '\\' && utf8Folder[1] == '\\';
		if (badChars || (!isDrive && !isUnc)) {
			s_status = FS::InvalidSyntax;
			s_detail = utf8Folder;
		} else if (isUnc) {
			// Avoid synchronous main-thread stalls on sleeping network shares.
			s_status = FS::Ok;
		} else {
			wchar_t root[4] = { (wchar_t)utf8Folder[0], L':', L'\\', L'\0' };
			const DWORD rootAttr = GetFileAttributesW(root);
			if (rootAttr == INVALID_FILE_ATTRIBUTES) {
				s_status = FS::MissingRoot;
				s_detail = std::string(1, utf8Folder[0]) + ":\\";
			} else {
				const std::wstring wfolder = Utf8ToWide(utf8Folder);
				const DWORD attr = GetFileAttributesW(wfolder.c_str());
				if (attr == INVALID_FILE_ATTRIBUTES) {
					s_status = FS::MissingDir;
					s_detail = utf8Folder;
				} else if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) {
					s_status = FS::InvalidSyntax;
					s_detail = utf8Folder;
				} else {
					s_status = FS::Ok;
				}
			}
		}
	}
	outStatus = s_status;
	outDetail = s_detail;
}

} // namespace

// What the document does not carry: the remembered range mode, the window's size, cached path check, and host open callback.
static void FillOutside(RenderModel& r) {
	{
		// The mode chosen last time (`settings ui render.range`), synced via UiRevision().
		static uint64_t s_uiRev = ~0ull;
		static int s_remembered = -1;
		const uint64_t rev = FilmmakerSettings_UiRevision();
		if (rev != s_uiRev) {
			s_uiRev = rev;
			const auto& ui = FilmmakerSettings_UiMap();
			const auto it = ui.find("render.range");
			s_remembered = (it == ui.end() || it->second.empty()) ? -1 : std::atoi(it->second.c_str());
		}
		r.rememberedRange = s_remembered;
	}
	// The window the game is drawn in: what a render is the size of. The Panorama page measured its own
	// root panel; the swap chain is the same size as the window the native UI is drawn over.
	unsigned w = 0, h = 0;
	if (RenderResolution_SwapChainSize(w, h) && w > 16 && h > 16) {
		r.out.windowW = (int)w;
		r.out.windowH = (int)h;
	}
	ValidateFolderCached(r.out.folder, r.sessionState, r.out.folderStatus, r.out.folderDetail);
	r.openPath = &OpenPathInExplorer;
}

void FillRenderModel(RenderModel& out) {
	static std::string s_last;
	std::string text = Render_BuildStateJson();
	if (text == s_last) {
		FillOutside(out);
		return;
	}
	JsonValue root;
	if (!JsonParse(text, root)) {
		s_last.clear();
		out = RenderModel();
		return;
	}
	s_last = std::move(text);
	RenderModel r;

	// ---- the job and the range
	r.jobActive = Flag(root, "jobActive");
	r.sessionState = Int(root, "sessionState");
	r.fatalCount = Int(root, "fatalCount");
	r.warnCount = Int(root, "warnCount");
	r.firstFatal = Str(root, "firstFatal");
	r.framesExact = Int(root, "framesExact");
	r.rangeMode = Int(root, "rangeMode");
	r.startTick = Int(root, "startTick");
	r.endTickExclusive = Int(root, "endTickExclusive");
	r.resOk = Flag(root, "resOk");
	r.resStart = Int(root, "resStart");
	r.resEnd = Int(root, "resEnd");
	r.demoStart = Int(root, "demoStart", -1);
	r.demoEnd = Int(root, "demoEnd", -1);

	// ---- the camera
	r.cameraSource = Int(root, "cameraSource");
	r.extension = Int(root, "extension");
	if (const JsonValue* a = root.Find("avail")) {
		r.avail.pathKeys = Int(*a, "pathKeys");
		r.avail.pathSel = Int(*a, "pathSel", -1);
		r.avail.followReady = Flag(*a, "followReady");
		r.avail.spectating = Flag(*a, "spectating");
	}

	// ---- the output
	if (const JsonValue* o = root.Find("out")) {
		r.out.folder = Str(*o, "folder");
		r.out.folderPending = Flag(*o, "folderPending");
		r.out.project = Str(*o, "project", "mvm_render");
		r.out.format = Str(*o, "format", "mp4");
		r.out.formatName = Str(*o, "formatName");
		r.out.formatNote = Str(*o, "formatNote");
		r.out.formatOk = Flag(*o, "formatOk", true);
		r.out.fps = Int(*o, "fps", 60);
		r.out.captureFps = Int(*o, "captureFps", r.out.fps);
		r.out.encoder = Int(*o, "encoder", 2);
		r.out.speed = Int(*o, "speed", 0);
		r.out.crf = Int(*o, "crf", 14);
		r.out.bitrateKbps = Int(*o, "bitrateKbps");
		r.out.nvenc = Int(*o, "nvenc", 2);
		r.out.nvencNote = Str(*o, "nvencNote");
		r.out.reshade = Int(*o, "reshade");
		r.out.sceneW = Int(*o, "sceneW");
		r.out.sceneH = Int(*o, "sceneH");
		r.out.monitorW = Int(*o, "monitorW");
		r.out.monitorH = Int(*o, "monitorH");
	}
	// ---- the passes
	if (const JsonValue* p = root.Find("pass")) {
		r.pass.hud = Int(*p, "hud");
		r.pass.cameraData = Flag(*p, "cameraData", true);
		r.pass.aeScale = Flt(*p, "aeScale", 1.0f);
		r.pass.aeOrigin = Flag(*p, "aeOrigin", true);
		r.pass.killFeed = Flag(*p, "killFeed");
		r.pass.blood = Flag(*p, "blood", true);
		r.pass.keySky = Flag(*p, "keySky");
		if (const JsonValue* k = p->Find("key"))
			for (size_t i = 0; i < 3 && i < k->arr.size(); ++i) r.pass.key[i] = k->arr[i].AsInt();
		r.pass.depthNear = Flt(*p, "depthNear", 8.0f);
		r.pass.depthFar = Flt(*p, "depthFar", 4096.0f);
		if (const JsonValue* pv = p->Find("preview")) {
			r.pass.previewType = Str(*pv, "type", "beauty");
			r.pass.previewElements = Str(*pv, "elements", "all");
		}
		if (const JsonValue* list = p->Find("list"))
			for (const JsonValue& e : list->arr) {
				RenderModel::Pass pass;
				pass.type = Str(e, "type");
				pass.elements = Str(e, "elements");
				pass.stream = Str(e, "stream");
				r.pass.list.push_back(std::move(pass));
			}
		r.pass.rendersPerFrame = Int(*p, "rendersPerFrame");
	}

	// ---- the running job
	if (const JsonValue* g = root.Find("prog")) {
		r.prog.curTick = Int(*g, "curTick");
		r.prog.framesDone = Int(*g, "framesDone");
		r.prog.framesTotal = Int(*g, "framesTotal");
		r.prog.percent = Int(*g, "percent");
		r.prog.passes = Int(*g, "passes");
		r.prog.rendersPerFrame = Int(*g, "rendersPerFrame");
		r.prog.physicalDone = Int(*g, "physicalDone");
		r.prog.physicalTotal = Int(*g, "physicalTotal");
		r.prog.phase = Str(*g, "phase");
		r.prog.lastError = Str(*g, "lastError");
		r.prog.takeDir = Str(*g, "takeDir");
	}

	// ---- the chime, the queue and the earlier takes
	if (const JsonValue* s = root.Find("sound")) {
		r.soundOn = Flag(*s, "on", true);
		r.soundVolume = Int(*s, "volume", 60);
	}
	if (const JsonValue* q = root.Find("queue")) {
		r.queueRunning = Flag(*q, "running");
		if (const JsonValue* items = q->Find("items"))
			for (const JsonValue& e : items->arr) {
				RenderModel::QueueItem it;
				it.camera = Str(e, "camera");
				it.player = Str(e, "player");
				it.keys = Int(e, "keys");
				it.start = Int(e, "start");
				it.end = Int(e, "end");
				it.fps = Int(e, "fps", 60);
				it.format = Str(e, "format");
				it.passes = Int(e, "passes");
				it.status = Str(e, "status");
				it.note = Str(e, "note");
				r.queue.push_back(std::move(it));
			}
	}
	if (const JsonValue* takes = root.Find("takes"))
		for (const JsonValue& e : takes->arr) {
			RenderModel::Take t;
			t.name = Str(e, "name");
			t.when = Str(e, "when");
			t.status = Str(e, "status");
			t.camera = Str(e, "camera");
			t.start = Int(e, "start");
			t.end = Int(e, "end");
			t.fps = Int(e, "fps", 60);
			t.frames = Int(e, "frames");
			t.format = Str(e, "format");
			if (const JsonValue* ps = e.Find("passes")) t.passes = (int)ps->arr.size();
			r.takes.push_back(std::move(t));
		}

	// ---- the kill feed: [real name, shown name] per player
	if (const JsonValue* k = root.Find("killFeed")) {
		r.killFeedOnlyWatched = Flag(*k, "only");
		r.killFeedWatched = Str(*k, "watched");
		if (const JsonValue* players = k->Find("players"))
			for (const JsonValue& e : players->arr) {
				if (e.arr.size() < 2) continue;
				RenderModel::KillFeedPlayer p;
				p.name = e.arr[0].AsString();
				p.shown = e.arr[1].AsString();
				r.killFeedPlayers.push_back(std::move(p));
				if ((int)r.killFeedPlayers.size() >= RenderModel::kKillFeedRows) break;
			}
	}

	// ---- the per-player matte
	if (const JsonValue* m = root.Find("playerMatte")) {
		r.matteController = Int(*m, "controller", -1);
		r.matteName = Str(*m, "name");
		r.matteHighlight = Flag(*m, "highlight");
		r.matteDim = Flt(*m, "dimWorld");
		r.matteDesat = Flt(*m, "desatWorld");
		r.matteOutline = Flt(*m, "outline");
		if (const JsonValue* players = m->Find("players"))
			for (const JsonValue& e : players->arr) {
				RenderModel::MattePlayer p;
				p.controller = Int(e, "controller", -1);
				p.team = Int(e, "team");
				p.alive = Flag(e, "alive", true);
				p.name = Str(e, "name");
				r.mattePlayers.push_back(std::move(p));
			}
	}

	// ---- in-game Blender export
	if (const JsonValue* b = root.Find("blender")) {
		r.blender.mode = Int(*b, "mode", 2);
		r.blender.mapScope = Int(*b, "mapScope", 0);
		r.blender.engine = Int(*b, "engine", 0);
		r.blender.resPreset = Int(*b, "resPreset", 0);
		r.blender.fps = Int(*b, "fps", 64);
		r.blender.lighting = Int(*b, "lighting", 0);
		r.blender.quality = Int(*b, "quality", 1);
		r.blender.packTextures = Flag(*b, "packTextures", true);
		r.blender.matchComparison = Flag(*b, "matchComparison", false);
		if (const JsonValue* ac = b->Find("areaCenter"))
			for (size_t i = 0; i < 3 && i < ac->arr.size(); ++i) r.blender.areaCenter[i] = (float)ac->arr[i].AsNumber(0.0);
		r.blender.areaCenterSet = Flag(*b, "areaCenterSet", false);
		r.blender.areaRadius = Flt(*b, "areaRadius", 24.0f);
		r.blender.areaPreview = Flag(*b, "areaPreview", false);
		r.blender.running = Flag(*b, "running", false);
		r.blender.percent = Int(*b, "percent", 0);
		r.blender.phase = Str(*b, "phase");
		r.blender.lastError = Str(*b, "lastError");
		r.blender.lastOutput = Str(*b, "lastOutput");
		r.blender.mapName = Str(*b, "mapName");
		r.blender.cacheDir = Str(*b, "cacheDir");
		r.blender.toolsReady = Flag(*b, "toolsReady", false);
		r.blender.toolsNote = Str(*b, "toolsNote");
	}

	FillOutside(r);
	out = std::move(r);
}

} // namespace Ui
} // namespace Filmmaker
