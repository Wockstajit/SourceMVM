// The Render stand-in: de_mirage, a 1920x1080 MP4 job of a span inside round 8 (ticks 41900 to 43100 at
// 64 tick) with a beauty and a depth pass, two earlier takes and a queue of one, and every console line
// the Render section queues (`render ...`, `killfeed ...`, `settings ui render.range`, `window size`),
// answered the way the game answers it: the range resolves from its mode, a pass toggles in grid order,
// a format changes its note, Start runs a frozen job at 42% (the mockup has no per-frame hook for this
// surface) and Cancel ends it.

#include "Standins.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace Mock {

namespace {

constexpr const char* kTypes[5] = { "beauty", "depth", "normal", "key", "matte" };
constexpr const char* kElements[6] = { "all", "worldplayers", "world", "players", "player", "gun" };
constexpr const char* kCameras[6] = { "current", "pov", "thirdperson", "free", "path", "follow" };
constexpr const char* kRanges[5] = { "full", "round", "path", "segment", "custom" };

std::vector<std::string> Words(const std::string& line) {
	std::vector<std::string> w;
	std::istringstream in(line);
	std::string s;
	while (in >> s) w.push_back(s);
	return w;
}

bool Is(const std::vector<std::string>& w, size_t i, const char* v) { return i < w.size() && w[i] == v; }
int Int(const std::vector<std::string>& w, size_t i, int def = 0) { return i < w.size() ? std::atoi(w[i].c_str()) : def; }
double Num(const std::vector<std::string>& w, size_t i, double def = 0.0) { return i < w.size() ? std::atof(w[i].c_str()) : def; }

int IndexOf(const char* const* list, int n, const std::string& token) {
	for (int i = 0; i < n; ++i)
		if (token == list[i]) return i;
	return -1;
}

// Mirrors PassAllowed (RenderPassPlan.h).
bool Allowed(int type, int element) {
	const bool isolated = element == 3 || element == 4 || element == 5;
	if (type == 3 || type == 4) return isolated;
	if (type == 0) return !isolated;
	return true;
}

void AddPass(RenderModel& r, int type, int element) {
	RenderModel::Pass p;
	p.type = kTypes[type];
	p.elements = kElements[element];
	p.stream = p.type + "_" + p.elements;
	r.pass.list.push_back(p);
}

// The passes in grid order (a row per group, a column per type), the order the feature keeps them in.
void SortPasses(RenderModel& r) {
	std::vector<RenderModel::Pass> sorted;
	for (int e = 0; e < 6; ++e)
		for (int t = 0; t < 5; ++t)
			if (r.pass.Has(kTypes[t], kElements[e])) {
				RenderModel::Pass p;
				p.type = kTypes[t];
				p.elements = kElements[e];
				p.stream = p.type + "_" + p.elements;
				sorted.push_back(p);
			}
	r.pass.list = sorted;
	int renders = (int)sorted.size();
	for (const RenderModel::Pass& p : sorted)
		if (p.elements == "gun") ++renders; // the muzzle flash is a second render
	r.pass.rendersPerFrame = renders;
}

struct Format { const char* token; const char* name; const char* note; };
constexpr Format kFormats[8] = {
	{ "mp4", "MP4 (H.264)", "H.264 video written through FFmpeg: the smallest files." },
	{ "avi", "AVI", "AVI video: large files that open everywhere." },
	{ "gif", "GIF", "An animated GIF: 256 colours and no sound." },
	{ "exr", "EXR sequence", "One 16-bit float EXR image per frame, for compositing." },
	{ "tga", "TGA sequence", "One TGA image per frame." },
	{ "bmp", "BMP sequence", "One BMP image per frame." },
	{ "png", "PNG sequence", "One PNG image per frame." },
	{ "tiff", "TIFF sequence", "One TIFF image per frame." },
};

void SetFormat(RenderModel& r, const std::string& token) {
	for (const Format& f : kFormats)
		if (token == f.token) {
			r.out.format = f.token;
			r.out.formatName = f.name;
			r.out.formatNote = f.note;
			r.out.formatOk = true;
		}
}

// The span the range mode resolves to right now, the frame count and the problems that stop a start.
void Refresh(Model& m) {
	RenderModel& r = m.render;
	r.avail.pathKeys = (int)m.path.keys.size();
	r.avail.pathSel = m.path.selected;
	r.avail.spectating = !m.demo.spectated.empty();
	r.demoStart = m.demo.loaded ? m.demo.firstTick : -1;
	r.demoEnd = m.demo.loaded ? m.demo.lastTick : -1;

	int a = 0, b = 0;
	bool ok = false;
	switch (r.rangeMode) {
	case 0: a = r.demoStart; b = r.demoEnd + 1; ok = r.demoStart >= 0 && b > a; break;
	case 1: {
		const DemoModel::Round* round = m.demo.RoundAt(m.demo.tick);
		if (round) { a = round->startTick; b = round->endTick + 1; ok = b > a; }
		break;
	}
	case 2:
		if (m.path.keys.size() >= 2) {
			a = b = m.path.keys.front().tick;
			for (const CameraPathModel::Key& k : m.path.keys) { a = std::min(a, k.tick); b = std::max(b, k.tick); }
			++b;
			ok = b > a;
		}
		break;
	case 3:
		if (m.path.selected >= 0 && m.path.selected + 1 < (int)m.path.keys.size()) {
			a = m.path.keys[(size_t)m.path.selected].tick;
			b = m.path.keys[(size_t)m.path.selected + 1].tick + 1;
			ok = b > a;
		}
		break;
	default: a = r.startTick; b = r.endTickExclusive; ok = b > a; break;
	}
	r.resOk = ok;
	r.resStart = ok ? a : 0;
	r.resEnd = ok ? b : 0;
	const double tickRate = m.demo.tickRate > 0.0 ? m.demo.tickRate : 64.0;
	r.framesExact = ok ? (int)std::ceil((double)(b - a) / tickRate * (double)r.out.captureFps - 1e-6) : 0;

	r.fatalCount = 0;
	r.firstFatal.clear();
	auto problem = [&](const char* text) {
		if (r.fatalCount == 0) r.firstFatal = text;
		++r.fatalCount;
	};
	if (!ok) problem("The render range is empty.");
	if (r.out.folder.empty()) problem("No output folder is chosen.");
	if (r.pass.list.empty()) problem("No pass is turned on.");
	if (!r.out.formatOk) problem("This format cannot be written.");
	r.warnCount = 0;
}

std::string CameraToken(const RenderModel& r) { return kCameras[std::clamp(r.cameraSource, 0, 5)]; }

void PlayersInit(Model& m) {
	RenderModel& r = m.render;
	std::vector<std::string> names = m.demo.players;
	static const char* const fallback[10] = { "Ryder", "Okafor", "Lindqvist", "Tanaka", "Moreau", "Silva", "Kowalski", "Haddad", "Novak", "Brandt" };
	for (size_t i = names.size(); i < 10; ++i) names.push_back(fallback[i]);
	names.resize(10);
	for (int i = 0; i < 10; ++i) {
		RenderModel::KillFeedPlayer k;
		k.name = names[(size_t)i];
		if (i == 0) k.shown = "NOSCOPE";
		r.killFeedPlayers.push_back(k);
		RenderModel::MattePlayer p;
		p.controller = i;
		p.team = i < 5 ? 2 : 3;
		p.alive = i != 3 && i != 8;
		p.name = names[(size_t)i];
		r.mattePlayers.push_back(p);
	}
	r.killFeedWatched = m.demo.spectated.empty() ? names[0] : m.demo.spectated;
}

} // namespace

void InitRender(Model& m) {
	RenderModel& r = m.render;
	r = RenderModel();

	r.rangeMode = 4;
	r.startTick = 41900;
	r.endTickExclusive = 43101;
	r.cameraSource = 0;
	r.extension = 0;
	r.avail.followReady = false;
	r.rememberedRange = -1;

	r.out.folder = "C:\\Users\\creator\\Videos\\SourceMVM\\mirage_round8";
	r.out.project = "mvm_render";
	r.out.fps = 60;
	r.out.captureFps = 60;
	r.out.encoder = 2;
	r.out.speed = 1;
	r.out.crf = 18;
	r.out.bitrateKbps = 0;
	r.out.nvenc = 2;
	r.out.nvencNote = "GPU encoding (NVENC) is available.";
	r.out.reshade = 2;
	r.out.sceneW = 1920;
	r.out.sceneH = 1080;
	r.out.monitorW = 2560;
	r.out.monitorH = 1440;
	r.out.windowW = 1920;
	r.out.windowH = 1080;
	SetFormat(r, "mp4");

	r.pass.hud = 0;
	r.pass.cameraData = true;
	r.pass.aeScale = 1.0f;
	r.pass.aeOrigin = true;
	r.pass.blood = true;
	AddPass(r, 0, 0);
	AddPass(r, 1, 2);
	SortPasses(r);

	r.soundOn = true;
	r.soundVolume = 60;

	RenderModel::QueueItem q;
	q.camera = "path";
	q.keys = 4;
	q.start = 42000;
	q.end = 42500;
	q.fps = 60;
	q.format = "mp4";
	q.passes = 2;
	q.status = "queued";
	r.queue.push_back(q);

	RenderModel::Take t1;
	t1.when = "2026-10-24T11:17:16";
	t1.status = "completed";
	t1.start = 41900;
	t1.end = 43101;
	t1.fps = 60;
	t1.frames = 1127;
	t1.format = "mp4";
	t1.passes = 2;
	r.takes.push_back(t1);
	RenderModel::Take t2;
	t2.when = "2026-10-23T21:03:40";
	t2.status = "canceled";
	t2.start = 40000;
	t2.end = 41000;
	t2.fps = 30;
	t2.frames = 212;
	t2.format = "png";
	t2.passes = 1;
	r.takes.push_back(t2);

	PlayersInit(m);
	Refresh(m);
}

bool SimulateRender(Model& m, const std::string& line) {
	const std::vector<std::string> w = Words(line);
	if (w.size() < 2 || w[0] != "mirv_filmmaker") return false;
	RenderModel& r = m.render;

	// Remembered across sessions, and the window size the Picture group asks for.
	if (w[1] == "settings") {
		if (Is(w, 2, "ui") && Is(w, 3, "render.range")) { r.rememberedRange = Int(w, 4, -1); return true; }
		return false;
	}
	if (w[1] == "window") {
		if (Is(w, 2, "size") && w.size() >= 5) {
			r.out.windowW = r.out.sceneW = Int(w, 3);
			r.out.windowH = r.out.sceneH = Int(w, 4);
			return true;
		}
		return false;
	}

	// The kill feed: who is shown under which name, and the watched-only filter.
	if (w[1] == "killfeed") {
		if (Is(w, 2, "only")) { r.killFeedOnlyWatched = Is(w, 3, "watched") || (Is(w, 3, "toggle") && !r.killFeedOnlyWatched); return true; }
		if (Is(w, 2, "name")) {
			const int n = Int(w, 3) - 1;
			if (n >= 0 && n < (int)r.killFeedPlayers.size()) {
				std::string text;
				for (size_t i = 4; i < w.size(); ++i) text += (i > 4 ? " " : "") + w[i];
				r.killFeedPlayers[(size_t)n].shown = text;
			}
			return true;
		}
		return false;
	}
	if (w[1] != "render" || w.size() < 3) return false;

	const std::string& sub = w[2];
	if (sub == "open" || sub == "close" || sub == "tab" || sub == "validate") {
		return true;
	} else if (sub == "range") {
		const int mode = IndexOf(kRanges, 5, w.size() > 3 ? w[3] : "");
		if (mode < 0) return true;
		// The same refusals the game gives: a path needs two keys, a segment a key with a next one.
		if (mode == 2 && m.path.keys.size() < 2) return true;
		if (mode == 3 && !(m.path.selected >= 0 && m.path.selected + 1 < (int)m.path.keys.size())) return true;
		r.rangeMode = mode;
		if (mode == 4 && w.size() >= 6) { r.startTick = Int(w, 4); r.endTickExclusive = Int(w, 5); }
		Refresh(m);
		if (mode != 4 && mode != 1) { r.startTick = r.resStart; r.endTickExclusive = r.resEnd; }
		if (mode == 2) r.cameraSource = 4; // rendering the path's span means rendering the path
	} else if (sub == "in") {
		r.rangeMode = 4;
		r.startTick = Int(w, 3);
		if (r.endTickExclusive <= r.startTick) r.endTickExclusive = r.startTick + 1;
	} else if (sub == "out") {
		r.rangeMode = 4;
		r.endTickExclusive = Int(w, 3);
		if (r.startTick >= r.endTickExclusive) r.startTick = std::max(0, r.endTickExclusive - 1);
	} else if (sub == "clearrange") {
		r.rangeMode = 4;
		r.startTick = r.endTickExclusive = 0;
	} else if (sub == "camera") {
		const int src = IndexOf(kCameras, 6, w.size() > 3 ? w[3] : "");
		if (src >= 0) r.cameraSource = src;
	} else if (sub == "extension") {
		static const char* const tokens[4] = { "fail", "holdfirst", "holdlast", "clamp" };
		const int e = IndexOf(tokens, 4, w.size() > 3 ? w[3] : "");
		if (e >= 0) r.extension = e;
	} else if (sub == "pass") {
		const std::string what = w.size() > 3 ? w[3] : "";
		if (what == "toggle" && w.size() >= 6) {
			const int t = IndexOf(kTypes, 5, w[4]), e = IndexOf(kElements, 6, w[5]);
			if (t >= 0 && e >= 0 && Allowed(t, e)) {
				if (r.pass.Has(kTypes[t], kElements[e])) {
					r.pass.list.erase(std::remove_if(r.pass.list.begin(), r.pass.list.end(),
						[&](const RenderModel::Pass& p) { return p.type == kTypes[t] && p.elements == kElements[e]; }), r.pass.list.end());
				} else {
					AddPass(r, t, e);
				}
				SortPasses(r);
			}
		} else if (what == "preview") {
			if (Is(w, 4, "off")) { r.pass.previewType = "beauty"; r.pass.previewElements = "all"; }
			else if (w.size() >= 6) { r.pass.previewType = w[4]; r.pass.previewElements = w[5]; }
		} else if (what == "hud") {
			static const char* const tokens[3] = { "none", "game", "full" };
			const int h = IndexOf(tokens, 3, w.size() > 4 ? w[4] : "");
			if (h >= 0) r.pass.hud = h;
		} else if (what == "cameradata") { r.pass.cameraData = Int(w, 4) != 0;
		} else if (what == "aescale") { r.pass.aeScale = (float)Num(w, 4, 1.0);
		} else if (what == "aeorigin") { r.pass.aeOrigin = Int(w, 4) != 0;
		} else if (what == "killfeed") { r.pass.killFeed = Int(w, 4) != 0;
		} else if (what == "blood") { r.pass.blood = Int(w, 4) != 0;
		} else if (what == "keysky") { r.pass.keySky = Int(w, 4) != 0;
		} else if (what == "key" && w.size() >= 7) {
			r.pass.key[0] = Int(w, 4); r.pass.key[1] = Int(w, 5); r.pass.key[2] = Int(w, 6);
		} else if (what == "depth" && w.size() >= 6) {
			r.pass.depthNear = (float)Num(w, 4); r.pass.depthFar = (float)Num(w, 5);
		}
	} else if (sub == "player") {
		const std::string what = w.size() > 3 ? w[3] : "";
		auto pick = [&](int controller) {
			for (const RenderModel::MattePlayer& p : r.mattePlayers)
				if (p.controller == controller) { r.matteController = controller; r.matteName = p.name; }
		};
		if (what == "pick") pick(Int(w, 4, -1));
		else if (what == "spectated") {
			for (const RenderModel::MattePlayer& p : r.mattePlayers)
				if (p.name == r.killFeedWatched) pick(p.controller);
		} else if (what == "clear" || what == "off") { r.matteController = -1; r.matteName.clear(); }
		else if (what == "highlight") {
			const std::string v = w.size() > 4 ? w[4] : "";
			if (v == "on") r.matteHighlight = true;
			else if (v == "off") r.matteHighlight = false;
			else if (v == "toggle") r.matteHighlight = !r.matteHighlight;
			else if (v == "dim") r.matteDim = (float)Num(w, 5);
			else if (v == "desat") r.matteDesat = (float)Num(w, 5);
			else if (v == "outline") r.matteOutline = (float)Num(w, 5);
		}
	} else if (sub == "output") {
		const std::string what = w.size() > 3 ? w[3] : "";
		if (what == "folder") r.out.folder = "C:\\Users\\creator\\Videos\\SourceMVM\\mirage_round8";
		else if (what == "format" && w.size() > 4) SetFormat(r, w[4]);
		else if (what == "fps") { r.out.fps = std::max(1, Int(w, 4, 60)); r.out.captureFps = r.out.fps; }
		else if (what == "bitrate") r.out.bitrateKbps = std::max(0, Int(w, 4));
		else if (what == "quality") r.out.crf = Int(w, 4, 18);
		else if (what == "encoder") r.out.encoder = Is(w, 4, "cpu") ? 0 : (Is(w, 4, "gpu") ? 1 : 2);
		else if (what == "speed") r.out.speed = Is(w, 4, "quality") ? 0 : (Is(w, 4, "balanced") ? 1 : 2);
	} else if (sub == "sound") {
		const std::string what = w.size() > 3 ? w[3] : "";
		if (what == "toggle") r.soundOn = !r.soundOn;
		else if (what == "on") r.soundOn = true;
		else if (what == "off") r.soundOn = false;
		else if (what == "volume") r.soundVolume = std::clamp(Int(w, 4, 60), 0, 100);
	} else if (sub == "queue") {
		const std::string what = w.size() > 3 ? w[3] : "";
		if (what == "add" && (int)r.queue.size() < RenderModel::kQueueMax && !r.jobActive) {
			Refresh(m);
			RenderModel::QueueItem q;
			q.camera = CameraToken(r);
			if (q.camera == "pov") q.player = m.demo.spectated;
			if (q.camera == "path") q.keys = (int)m.path.keys.size();
			q.start = r.resStart;
			q.end = r.resEnd;
			q.fps = r.out.fps;
			q.format = r.out.format;
			q.passes = (int)r.pass.list.size();
			q.status = "queued";
			r.queue.push_back(q);
		} else if (what == "remove") {
			const int n = Int(w, 4) - 1;
			if (!r.queueRunning && n >= 0 && n < (int)r.queue.size()) r.queue.erase(r.queue.begin() + n);
		} else if (what == "clear") {
			if (!r.queueRunning) r.queue.clear();
		} else if (what == "start") {
			if (!r.queue.empty()) {
				r.queueRunning = true;
				r.queue.front().status = "rendering";
			}
		} else if (what == "stop") {
			r.queueRunning = false;
			for (RenderModel::QueueItem& q : r.queue)
				if (q.status == "rendering") q.status = "queued";
		}
	} else if (sub == "import") {
		const int n = Int(w, 3, -1);
		if (n >= 0 && n < (int)r.takes.size()) {
			const RenderModel::Take& t = r.takes[(size_t)n];
			r.rangeMode = 4;
			r.startTick = t.start;
			r.endTickExclusive = t.end;
			r.out.fps = r.out.captureFps = t.fps;
			SetFormat(r, t.format);
		}
	} else if (sub == "start") {
		Refresh(m);
		if (r.fatalCount == 0 && !r.jobActive && !r.queueRunning) {
			r.jobActive = true;
			r.sessionState = 10;
			r.prog.framesTotal = r.framesExact;
			r.prog.framesDone = (int)(r.framesExact * 0.42);
			r.prog.percent = 42;
			r.prog.curTick = r.resStart + (int)((r.resEnd - r.resStart) * 0.42);
			r.prog.passes = (int)r.pass.list.size();
			r.prog.rendersPerFrame = r.pass.rendersPerFrame;
			r.prog.phase = "Rendering";
			r.prog.takeDir = r.out.folder + "\\" + r.out.project + "_20261206-101530";
		}
	} else if (sub == "cancel") {
		r.jobActive = false;
		r.sessionState = 0;
		r.prog = RenderModel::Progress();
	} else {
		return false;
	}
	Refresh(m);
	return true;
}

} // namespace Mock
} // namespace Ui
} // namespace Filmmaker
