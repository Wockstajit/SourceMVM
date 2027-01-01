// Shared pieces of the Render section: the words and numbers, the job's derived readout and the small
// widgets the shared set does not have yet. See RenderCommon.h.

#include "RenderCommon.h"

#include "../UiFonts.h"

#include <imgui_internal.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <unordered_map>

namespace Filmmaker {
namespace Ui {
namespace RenderParts {

namespace {

ImDrawList* DL() { return ImGui::GetWindowDrawList(); }

// Adds an interactive item and runs ImGui's button logic on it.
bool Hit(ImGuiID id, const Rect& r, bool enabled, bool* hovered, bool* held) {
	*hovered = false;
	*held = false;
	if (!ImGui::ItemAdd(ImRect(r.min, r.max), id)) return false;
	if (!enabled) return false;
	return ImGui::ButtonBehavior(ImRect(r.min, r.max), id, hovered, held);
}

Rect CenterH(const Rect& r, float h) {
	const float y = r.min.y + (r.H() - h) * 0.5f;
	return Rect(r.min.x, y, r.max.x, y + h);
}

bool ItemHasFocusRing(ImGuiID id) {
	ImGuiContext* g = ImGui::GetCurrentContext();
	return g && g->NavCursorVisible && g->NavId == id;
}

} // namespace

// ------------------------------------------------------------------------------------------ words

ImU32 ToneInk(Mood t) {
	switch (t) {
	case Mood::Ok: return Ink::Ok;
	case Mood::Bad: return Ink::Danger;
	case Mood::Warn: return Ink::Warn;
	case Mood::Faint: return Ink::Muted;
	case Mood::Live: return Acc().base;
	default: return Ink::Strong;
	}
}

const char* Td(const char* key) {
	const char* s = T(key);
	const char* h = strstr(s, "##");
	if (!h) return s;
	return Fmt("%.*s", (int)(h - s), s);
}

const char* Plural(int n, const char* oneKey, const char* manyKey) { return TN(n, oneKey, manyKey); }

const char* Str(int v) { return Fmt("%d", v); }

const char* Digits(long long v) {
	char raw[32];
	snprintf(raw, sizeof(raw), "%lld", v < 0 ? -v : v);
	char out[48];
	int o = 0;
	if (v < 0) out[o++] = '-';
	const int len = (int)strlen(raw);
	for (int i = 0; i < len; ++i) {
		if (i > 0 && (len - i) % 3 == 0) out[o++] = ',';
		out[o++] = raw[i];
	}
	out[o] = 0;
	return Fmt("%s", out);
}

const char* ClockTicks(int ticks, double tickRate) {
	const double tr = tickRate > 0.0 ? tickRate : 64.0;
	const int s = std::max(0, (int)std::lround((double)ticks / tr));
	return Fmt("%d:%02d", s / 60, s % 60);
}

const char* Duration(double seconds) {
	if (!(seconds >= 0.0) || !std::isfinite(seconds)) return "\xE2\x80\x94";
	const int m = (int)std::floor(seconds / 60.0);
	const double s = seconds - (double)m * 60.0;
	return m > 0 ? Fmt("%dm %.1fs", m, s) : Fmt("%.1fs", s);
}

std::string SanitizeTakePreview(const std::string& raw) {
	std::string out;
	out.reserve(raw.size());
	bool lastWasSpace = false;
	for (char c : raw) {
		const bool illegal = (c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' ||
			c == '"' || c == '<' || c == '>' || c == '|' || (unsigned char)c < 0x20);
		if (illegal) {
			out.push_back('_');
			lastWasSpace = false;
			continue;
		}
		if (c == ' ' || c == '\t') {
			if (!lastWasSpace && !out.empty()) out.push_back('_');
			lastWasSpace = true;
			continue;
		}
		out.push_back(c);
		lastWasSpace = false;
	}
	while (!out.empty() && (out.back() == '_' || out.back() == '.')) out.pop_back();
	if (out.empty()) return "render";
	if (out.size() > 64) out.resize(64);
	return out;
}

std::string JoinPath(const std::string& dir, const std::string& child) {
	if (dir.empty()) return child;
	if (child.empty()) return dir;
	const char last = dir.back();
	if (last == '\\' || last == '/') return dir + child;
	return dir + "\\" + child;
}

std::string TailPath(const std::string& path, size_t keep) {
	if (path.size() <= keep + 1) return path;
	size_t cut = path.size() - keep;
	while (cut < path.size() && (path[cut] & 0xC0) == 0x80) ++cut;
	return std::string("\xE2\x80\xA6") + path.substr(cut);
}

const char* LowerAscii(const char* s) {
	std::string t = s ? s : "";
	for (char& ch : t)
		if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
	return Fmt("%s", t.c_str());
}

const char* UpperAscii(const char* s) {
	std::string t = s ? s : "";
	for (char& ch : t)
		if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
	return Fmt("%s", t.c_str());
}

const char* WhenText(const std::string& iso) {
	int y = 0, mo = 0, d = 0, h = 0, mi = 0;
	if (sscanf(iso.c_str(), "%d-%d-%dT%d:%d", &y, &mo, &d, &h, &mi) != 5 || mo < 1 || mo > 12) return Fmt("%s", iso.c_str());
	const char* months[12] = { T("Jan"), T("Feb"), T("Mar"), T("Apr"), T("May"), T("Jun"), T("Jul"), T("Aug"), T("Sep"), T("Oct"),
		T("Nov"), T("Dec") };
	return TF("{0} {1}, {2}", months[mo - 1], Str(d), Fmt("%02d:%02d", h, mi));
}

ImU32 TeamInk(int team, bool alive) {
	const ImU32 c = Tone::Team(team);
	return alive ? c : Fade(c, 0.45f);
}

const char* const kRangeTokens[kRangeModes] = { "full", "round", "path", "segment", "custom" };

const char* RangeLabel(int mode) {
	switch (mode) {
	case 0: return T("Full Demo");
	case 1: return T("Round");
	case 2: return T("Camera Path");
	case 3: return T("Segment");
	default: return T("Custom In/Out");
	}
}

const char* RangeTip(int mode) {
	switch (mode) {
	case 0: return T("Render the entire demo from its first to last tick.");
	case 1: return T("Render only the round containing the playhead.");
	case 2: return T("Render from the first camera key through the last camera key.");
	case 3: return T("Render from the selected camera key to the next key.");
	default: return T("Render between the In and Out flags on the timeline.");
	}
}

const char* const kCameraTokens[kCameraSources] = { "current", "pov", "thirdperson", "free", "path", "follow" };

const char* CameraLabel(int source) {
	switch (source) {
	case 0: return T("Current Viewer");
	case 1: return T("First-Person POV");
	case 2: return T("Third-Person");
	case 3: return T("Free Camera");
	case 4: return T("Camera Path");
	case 5: return T("Follow Camera");
	default: return "?";
	}
}

const char* CameraHint(int source) {
	switch (source) {
	case 0: return T("Whatever is on screen right now. Nothing is switched.");
	case 1: return T("Switches to first-person (in-eye) on the spectated player.");
	case 2: return T("Switches to the third-person orbit camera on the spectated player.");
	case 3: return T("Switches to the free fly camera (WASD + mouse in GAME-mouse mode).");
	case 4: return T("Plays your camera path. Needs 2+ camera keys.");
	default: return T("Tracks the follow target. Pick a target in the editor Follow tab first.");
	}
}

const char* PassTypeToken(int i) {
	static const char* const tokens[kPassTypes] = { "beauty", "depth", "normal", "key", "matte" };
	return tokens[std::clamp(i, 0, kPassTypes - 1)];
}

const char* PassTypeLabel(int i) {
	switch (i) {
	case 0: return T("Beauty");
	case 1: return T("Depth");
	case 2: return T("Normal");
	case 3: return Td(TX("Key##chroma key pass"));
	default: return T("Matte");
	}
}

const char* PassElementToken(int i) {
	static const char* const tokens[kPassElements] = { "all", "worldplayers", "world", "players", "player", "gun" };
	return tokens[std::clamp(i, 0, kPassElements - 1)];
}

const char* PassElementLabel(int i) {
	switch (i) {
	case 0: return T("Everything");
	case 1: return T("World + players");
	case 2: return T("World only");
	case 3: return T("Players only");
	case 4: return T("Selected player");
	default: return T("Gun only");
	}
}

const char* PassElementDesc(int i) {
	switch (i) {
	case 0: return T("The scene as the game draws it.");
	case 1: return T("Everything except the first-person gun and its effects.");
	case 2: return T("The map: no players, gear, weapons or viewmodel.");
	case 3: return T("Players and their gear over the background colour.");
	case 4: return T("One player isolated from the crowd. Pick them on the Matte tab.");
	default: return T("The first-person gun and its effects over the background colour.");
	}
}

bool PassAllowed(int type, int element) {
	const bool isolated = element == 3 || element == 4 || element == 5;
	if (type == 3 || type == 4) return isolated; // key, matte
	if (type == 0) return !isolated;             // beauty
	return true;
}

int PassTypeIndex(const std::string& token) {
	for (int i = 0; i < kPassTypes; ++i)
		if (token == PassTypeToken(i)) return i;
	return -1;
}

int PassElementIndex(const std::string& token) {
	for (int i = 0; i < kPassElements; ++i)
		if (token == PassElementToken(i)) return i;
	return -1;
}

// ------------------------------------------------------------------------------------- the job

JobView MakeJobView(const Model& m) {
	const RenderModel& r = m.render;
	JobView v;
	const double tickRate = m.demo.tickRate > 0.0 ? m.demo.tickRate : 64.0;

	v.start = r.resOk ? r.resStart : r.startTick;
	v.endExcl = r.resOk ? r.resEnd : r.endTickExclusive;
	v.ticks = (r.resOk && v.endExcl > v.start) ? v.endExcl - v.start : 0;
	v.ticksOk = v.ticks > 0;

	// The count the job writes; when the feature has none, the same rounding it uses.
	const int sampleFps = r.out.captureFps > 0 ? r.out.captureFps : r.out.fps;
	v.frames = r.framesExact > 0 ? r.framesExact
		: ((v.ticks > 0 && sampleFps > 0) ? (int)std::ceil((double)v.ticks / tickRate * (double)sampleFps - 1e-6) : 0);

	v.range = v.ticksOk ? Fmt("%d  \xE2\x86\x92  %d", v.start, v.endExcl - 1) : T("not set");
	v.rangeBad = !v.ticksOk;
	v.length = (v.ticksOk && v.frames > 0 && r.out.fps > 0)
		? std::string(Duration((double)v.frames / (double)r.out.fps)) + "   \xC2\xB7   " + Plural(v.ticks, "{0} tick", "{0} ticks")
		: std::string("\xE2\x80\x94");
	v.framesText = v.frames > 0
		? std::string(Plural(v.frames, "{0} frame", "{0} frames")) + "   \xC2\xB7   " + Fmt("%d fps", r.out.fps)
		: std::string("\xE2\x80\x94");
	v.camera = CameraLabel(r.cameraSource);

	std::string names;
	bool usesSelectedPlayer = false;
	for (const RenderModel::Pass& p : r.pass.list) {
		if (!names.empty()) names += ", ";
		names += p.stream;
		if (p.elements == "player") usesSelectedPlayer = true;
	}
	const char* hud[] = { T("No HUD"), T("In-game HUD"), T("Full HUD") };
	v.passes = (names.empty() ? std::string(T("none")) : names) + "   \xC2\xB7   " + hud[std::clamp(r.pass.hud, 0, 2)]
		+ "   \xC2\xB7   " + (r.pass.cameraData ? T("AE camera") : T("no AE camera"));
	if (!r.pass.blood) v.passes += std::string("   \xC2\xB7   ") + T("no blood");
	v.passesBad = names.empty();
	v.missingMattePick = usesSelectedPlayer && !r.MattePicked();
	v.hidesEditor = r.pass.hud != 0 || r.pass.killFeed;

	const int outW = r.out.sceneW > 0 ? r.out.sceneW : r.out.windowW;
	const int outH = r.out.sceneH > 0 ? r.out.sceneH : r.out.windowH;
	v.format = (r.out.formatName.empty() ? std::string("?") : r.out.formatName) + "   \xC2\xB7   "
		+ Fmt("%d\xC3\x97%d", outW, outH);
	v.formatBad = !r.out.formatOk;
	using FS = RenderModel::Output::FolderStatus;
	v.folderInvalid = !r.out.folder.empty()
		&& (r.out.folderStatus == FS::InvalidSyntax || r.out.folderStatus == FS::MissingRoot);
	v.folderMissingDir = !r.out.folder.empty() && r.out.folderStatus == FS::MissingDir;
	v.folderBad = r.out.folder.empty() || v.folderInvalid;
	v.folder = r.out.folder.empty() ? std::string(T("not chosen")) : r.out.folder;
	v.blenderActive = r.blender.running;

	v.canStart = r.jobActive || (r.fatalCount == 0 && !r.queueRunning && !r.blender.running && !v.folderInvalid);
	v.queueFull = (int)r.queue.size() >= RenderModel::kQueueMax;

	const RenderModel::Progress& pg = r.prog;
	if (r.jobActive) {
		v.status = TF("RENDERING  {0}%", pg.percent);
		v.statusTone = Mood::Live;
		v.problem = pg.phase + "   \xC2\xB7   " + TF("frame {0} / {1}", pg.framesDone, pg.framesTotal);
		if (pg.rendersPerFrame > 1) v.problem += std::string("   \xC2\xB7   ") + TF("{0} outputs, {1} renders/frame", pg.passes, pg.rendersPerFrame);
		v.problem += std::string("   \xC2\xB7   ") + TF("tick {0}", pg.curTick);
		v.problemTone = Mood::Faint;
	} else if (r.blender.running) {
		v.status = Fmt("%s  %d%%", T("BLENDER EXPORT"), std::clamp(r.blender.percent, 0, 100));
		v.statusTone = Mood::Live;
		v.problem = r.blender.phase;
		v.problemTone = Mood::Faint;
	} else if (r.sessionState == 12 && !pg.lastError.empty()) {
		// Failed: the reason stays until the next start or a change in what is valid.
		v.status = T("Render FAILED");
		v.statusTone = Mood::Bad;
		v.problem = pg.lastError;
		v.problemTone = Mood::Bad;
	} else if (r.fatalCount > 0 || v.folderInvalid) {
		const int count = r.fatalCount + (v.folderInvalid ? 1 : 0);
		v.status = Plural(count, "{0} problem \xE2\x80\x94 cannot start", "{0} problems \xE2\x80\x94 cannot start");
		v.statusTone = Mood::Bad;
		std::string lines;
		auto append = [&](const std::string& s) {
			if (s.empty()) return;
			if (!lines.empty()) lines += "\n";
			lines += s;
		};
		if (!r.resOk) append(T("Choose a range in RANGE, or set In and Out at the playhead."));
		if (r.out.folder.empty()) append(T("Choose an output folder in DESTINATION."));
		else if (v.folderInvalid) append(std::string(T("Unavailable")) + ": " + r.out.folderDetail);
		if (v.passesBad) append(T("Nothing to render \xE2\x80\x94 turn on at least one pass."));
		if (lines.empty() && !r.firstFatal.empty()) append(r.firstFatal);
		v.problem = std::move(lines);
		v.problemTone = Mood::Bad;
	} else {
		const std::string done = (r.sessionState == 11 && pg.framesDone > 0)
			? std::string(TF("Last render: {0} frame(s) \xE2\x86\x92 {1}.", Str(pg.framesDone), TailPath(pg.takeDir, 37).c_str())) + "   "
			: std::string();
		v.status = T("Ready to render");
		v.statusTone = Mood::Ok;
		v.problem = done + (r.warnCount > 0 ? std::string(TF("{0} warning(s). The render can still start.", r.warnCount)) : std::string());
		v.problemTone = Mood::Faint;
	}
	return v;
}

// -------------------------------------------------------------------------------------- widgets

float LabelWidth(const char* label) { return RowLabelWidth(label); }

void WrapText(Column& col, FontRole role, const char* text, ImU32 color) {
	if (!text || !*text) return;
	const char* starts[32];
	const char* ends[32];
	const int lines = WrapLines(role, text, col.Right() - col.Left(), starts, ends, 32);
	const float lh = FontDrawSize(role) * 1.3f;
	const Rect r = col.Take((float)lines * lh / Scale() + 2.0f);
	for (int i = 0; i < lines; ++i) Text(DL(), role, ImVec2(r.min.x, r.min.y + lh * (float)i), color, starts[i], ends[i]);
	col.Gap(Metric::RowGap + 2.0f);
}

void SubCaption(Column& col, const char* text) {
	const Rect r = col.Take(16.0f);
	const float capH = TextSize(FontRole::Tiny, "A").y;
	Caption(DL(), ImVec2(r.min.x, r.Center().y - capH * 0.5f), Ink::Faint, text, 1.3f, FontRole::Tiny);
	col.Gap(2.0f);
}

void Readout(Column& col, const char* caption, const char* value, ImU32 color, bool ellipsize, bool tabular) {
	const FontRole role = tabular ? FontRole::Num : FontRole::BodyStrong;
	const float w = col.Right() - col.Left();
	const char* full = value ? value : "";
	char buf[512];
	const char* shown = full;
	if (ellipsize) shown = EllipsizeMiddle(role, full, w, buf, sizeof(buf));
	const char* starts[8];
	const char* ends[8];
	int lines = WrapLines(role, shown, w, starts, ends, 8);
	if (lines == 0) { starts[0] = shown; ends[0] = shown; lines = 1; }
	const float lh = FontDrawSize(role) * 1.25f;
	const Rect r = col.Take(14.0f + (float)lines * lh / Scale() + 2.0f);
	Caption(DL(), ImVec2(r.min.x, r.min.y), Ink::Faint, caption, 1.3f, FontRole::Tiny);
	for (int i = 0; i < lines; ++i)
		Text(DL(), role, ImVec2(r.min.x, r.min.y + S(14.0f) + lh * (float)i), color, starts[i], ends[i]);
	if (ellipsize && shown != full && std::strcmp(shown, full) != 0 && ImGui::IsMouseHoveringRect(r.min, r.max))
		ImGui::SetTooltip("%s", full);
	col.Gap(Metric::RowGap + 3.0f);
}

void PathReadoutRow(Column& col, const char* id, const char* caption, const std::string& path,
	ImU32 color, void (*openPath)(const char*), bool allowOpen) {
	if (caption && *caption) SubCaption(col, caption);
	const Surface& s = Surf();
	const Rect row = col.Row(std::max(30.0f, s.controlH));
	const float gap = S(5.0f);
	const bool hasPath = !path.empty();
	const bool canOpen = hasPath && allowOpen && openPath != nullptr;
	const float copyW = CopyButtonWidth(T("Copy"), T("Done"));
	const float openW = openPath ? S(std::max(28.0f, s.controlH)) : 0.0f;
	const float actW = copyW + (openW > 0.0f ? openW + gap : 0.0f);
	const float boxMaxX = std::max(row.min.x + S(48.0f), row.max.x - actW - gap);
	const Rect box(row.min.x, row.min.y, std::min(boxMaxX, row.max.x - actW - gap), row.max.y);
	const bool showBox = box.W() >= S(36.0f);
	const float rad = S(s.controlRadius);
	if (showBox) {
		DL()->AddRectFilled(box.min, box.max, s.well, rad);
		DL()->AddRect(box.min, box.max, s.fieldLine, rad, 0, 1.0f);
		char cut[512];
		const char* shown = hasPath
			? EllipsizeMiddle(FontRole::Small, path.c_str(), std::max(S(16.0f), box.W() - S(16.0f)), cut, sizeof(cut))
			: T("not chosen");
		TextIn(DL(), FontRole::Small, Rect(box.min.x + S(8.0f), box.min.y, box.max.x - S(8.0f), box.max.y), color, shown, 0.0f);
		if (hasPath && ImGui::IsMouseHoveringRect(box.min, box.max))
			ImGui::SetTooltip("%s", path.c_str());
	}

	ImGui::PushID(id);
	float x = row.max.x - actW;
	if (openW > 0.0f) {
		if (IconButton("open", Rect(x, row.min.y, x + openW, row.max.y), Icon::Folder, ButtonKind::Quiet, canOpen,
			T("Open folder")))
			openPath(path.c_str());
		x += openW + gap;
	}
	CopyButton("copy", Rect(x, row.min.y, row.max.x, row.max.y), T("Copy"), T("Done"),
		hasPath ? path.c_str() : nullptr, ButtonKind::Quiet, hasPath);
	ImGui::PopID();
}

void ProgressRow(Column& col, float fraction, const char* text) {
	Filmmaker::Ui::ProgressBarRow(col, fraction, text, 0);
}

bool RadioRow(const char* id, Column& col, const char* title, const char* sub, bool on, bool warnSub) {
	const Rect r = col.Row(42.0f);
	const ImGuiID iid = ImGui::GetID(id);
	bool hovered, held;
	const bool pressed = Hit(iid, r, true, &hovered, &held);
	const Surface& s = Surf();
	const float rad = S(s.cardRadius);
	DL()->AddRectFilled(r.min, r.max, on ? Acc().tint : (hovered ? s.cardHover : s.card), rad);
	DL()->AddRect(r.min, r.max, on ? AccentLine(Acc()) : (hovered ? s.controlLine : s.lineFaint), rad, 0, 1.0f);
	if (ItemHasFocusRing(iid)) FocusRing(DL(), r, rad);
	const ImVec2 c(r.min.x + S(18.0f), r.min.y + S(15.0f));
	DL()->AddCircle(c, S(6.5f), on ? Acc().base : s.controlLine, 0, 1.5f);
	if (on) DL()->AddCircleFilled(c, S(3.2f), Acc().base);
	TextIn(DL(), FontRole::BodyStrong, Rect(r.min.x + S(34.0f), r.min.y + S(5.0f), r.max.x - S(8.0f), r.min.y + S(23.0f)),
		on ? Ink::Strong : Ink::Body, title, 0.0f);
	if (sub && *sub)
		TextIn(DL(), FontRole::Small, Rect(r.min.x + S(34.0f), r.min.y + S(22.0f), r.max.x - S(8.0f), r.min.y + S(38.0f)),
			warnSub ? Ink::Warn : Ink::Muted, sub, 0.0f);
	return pressed;
}

bool CellButton(const char* id, const Rect& r, const char* line1, const char* line2, bool on, bool enabled) {
	const ImGuiID iid = ImGui::GetID(id);
	bool hovered, held;
	const bool pressed = Hit(iid, r, enabled, &hovered, &held);
	const Surface& s = Surf();
	const float rad = S(s.controlRadius);
	ImU32 fill = on ? Acc().tint : (hovered ? s.cardHover : s.card);
	ImU32 line = on ? AccentLine(Acc()) : (hovered ? s.controlLine : s.fieldLine);
	if (!enabled) { fill = Fade(fill, 0.45f); line = Fade(line, 0.45f); }
	DL()->AddRectFilled(r.min, r.max, fill, rad);
	DL()->AddRect(r.min, r.max, line, rad, 0, 1.0f);
	if (enabled && ItemHasFocusRing(iid)) FocusRing(DL(), r, rad);
	const ImU32 ink = enabled ? (on ? Ink::Strong : Ink::Body) : Fade(Ink::Body, 0.45f);
	if (line2 && *line2) {
		const float mid = r.Center().y;
		TextIn(DL(), FontRole::BodyBold, Rect(r.min.x, r.min.y + S(3.0f), r.max.x, mid + S(3.0f)), ink, line1, 0.5f);
		TextIn(DL(), FontRole::Tiny, Rect(r.min.x, mid + S(3.0f), r.max.x, r.max.y - S(3.0f)), on ? Ink::Soft : Ink::Faint, line2, 0.5f);
	} else {
		TextIn(DL(), FontRole::BodyBold, r, ink, line1, 0.5f);
	}
	return pressed;
}

bool CheckCell(const char* id, const Rect& r, bool on, bool live) {
	const ImGuiID iid = ImGui::GetID(id);
	bool hovered, held;
	const bool pressed = Hit(iid, r, true, &hovered, &held);
	const Surface& s = Surf();
	const float rad = S(s.controlRadius);
	DL()->AddRectFilled(r.min, r.max, on ? Acc().tint : (hovered ? s.cardHover : s.card), rad);
	DL()->AddRect(r.min, r.max, live ? Ink::Warn : (on ? AccentLine(Acc()) : (hovered ? s.controlLine : s.fieldLine)), rad, 0, 1.0f);
	if (ItemHasFocusRing(iid)) FocusRing(DL(), r, rad);
	const float b = S(14.0f);
	const Rect box(r.Center().x - b * 0.5f, r.Center().y - b * 0.5f, r.Center().x + b * 0.5f, r.Center().y + b * 0.5f);
	if (on) DL()->AddRectFilled(box.min, box.max, Acc().base, S(2.0f));
	else DL()->AddRect(box.min, box.max, s.controlLine, S(2.0f), 0, 1.0f);
	if (on) DrawIcon(DL(), Icon::Check, box.Center(), S(11.0f), Acc().ink, 2.4f);
	if (live) DrawIcon(DL(), Icon::Eye, ImVec2(r.max.x - S(9.0f), r.Center().y), S(11.0f), Ink::Warn, 1.8f);
	return pressed;
}

float ChipWidth(const char* label, bool dot) {
	return std::ceil(TextSize(FontRole::SmallStrong, label).x + S(18.0f) + (dot ? S(12.0f) : 0.0f));
}

bool Chip(const char* id, const Rect& r, const char* label, bool on, bool enabled, ImU32 dot, bool ellipsize) {
	const ImGuiID iid = ImGui::GetID(id);
	bool hovered, held;
	const bool pressed = Hit(iid, r, enabled, &hovered, &held);
	const Surface& s = Surf();
	const float rad = std::min(S(s.controlRadius), r.H() * 0.5f);
	const ImU32 onFill = dot ? dot : Ink::Warn;
	ImU32 fill = on ? onFill : (hovered ? s.controlHover : s.card);
	ImU32 line = on ? onFill : (hovered ? s.controlLine : s.fieldLine);
	ImU32 ink = on ? Ink::OnFill : Ink::Body;
	if (!enabled) { fill = Fade(fill, 0.45f); line = Fade(line, 0.45f); ink = Fade(ink, 0.45f); }
	DL()->AddRectFilled(r.min, r.max, fill, rad);
	DL()->AddRect(r.min, r.max, line, rad, 0, 1.0f);
	if (enabled && ItemHasFocusRing(iid)) FocusRing(DL(), r, rad);
	float x = r.min.x + S(9.0f);
	if (dot) {
		DL()->AddCircleFilled(ImVec2(x + S(3.5f), r.Center().y), S(3.5f), on ? Ink::OnFill : dot);
		x += S(12.0f);
	}
	char buf[256];
	const char* shown = ellipsize ? Ellipsize(FontRole::SmallStrong, label, r.max.x - x - S(6.0f), buf, sizeof(buf)) : label;
	TextIn(DL(), FontRole::SmallStrong, Rect(x, r.min.y, r.max.x, r.max.y), ink, shown, 0.0f);
	return pressed;
}

bool Swatch(const char* id, const Rect& r, ImU32 colour, const char* label, bool on, bool enabled) {
	const ImGuiID iid = ImGui::GetID(id);
	bool hovered, held;
	const bool pressed = Hit(iid, r, enabled, &hovered, &held);
	const Surface& s = Surf();
	const float rad = S(s.controlRadius);
	ImU32 fill = on ? Acc().tint : (hovered ? s.cardHover : s.card);
	ImU32 line = on ? AccentLine(Acc()) : (hovered ? s.controlLine : s.fieldLine);
	if (!enabled) { fill = Fade(fill, 0.45f); line = Fade(line, 0.45f); }
	DL()->AddRectFilled(r.min, r.max, fill, rad);
	DL()->AddRect(r.min, r.max, line, rad, 0, 1.0f);
	if (enabled && ItemHasFocusRing(iid)) FocusRing(DL(), r, rad);
	const float sz = S(14.0f);
	const Rect sw(r.min.x + S(9.0f), r.Center().y - sz * 0.5f, r.min.x + S(9.0f) + sz, r.Center().y + sz * 0.5f);
	DL()->AddRectFilled(sw.min, sw.max, enabled ? colour : Fade(colour, 0.45f), S(2.0f));
	DL()->AddRect(sw.min, sw.max, s.controlLine, S(2.0f), 0, 1.0f);
	TextIn(DL(), FontRole::SmallStrong, Rect(sw.max.x + S(7.0f), r.min.y, r.max.x, r.max.y),
		enabled ? (on ? Ink::Strong : Ink::Body) : Fade(Ink::Body, 0.45f), label, 0.0f);
	return pressed;
}

bool TextField(const char* id, const Rect& rIn, const char* shown, const char* hint, bool numeric, bool enabled,
	std::string& out) {
	const Surface& s = Surf();
	const bool vf = CurrentScope().layout == Layout::Viewfinder;
	const Rect r = CenterH(rIn, std::min(rIn.H(), S(Metric::SegH)));
	const float rad = S(vf ? s.segRadius : s.controlRadius);
	ImGui::PushID(id);
	const ImGuiID inputId = ImGui::GetID("##in");
	struct FieldBuf {
		std::array<char, 96> text{};
		bool wasActive = false;
	};
	static std::unordered_map<ImGuiID, FieldBuf> buffers;
	FieldBuf& fb = buffers[inputId];
	const bool active = ImGui::GetActiveID() == inputId;
	if (!active && !fb.wasActive) snprintf(fb.text.data(), fb.text.size(), "%s", shown ? shown : "");

	DL()->AddRectFilled(r.min, r.max, enabled ? s.well : Fade(s.well, 0.55f), rad);
	bool committed = false;
	bool hovered = false;
	bool nowActive = false;
	const float tx = r.min.x + S(10.0f);
	if (!enabled) {
		fb.wasActive = false;
		TextIn(DL(), FontRole::Body, Rect(tx, r.min.y, r.max.x - S(6.0f), r.max.y), Fade(Ink::Body, 0.45f), fb.text.data(), 0.0f);
	} else {
		ImGui::PushFont(Font(FontRole::Body));
		ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
		ImGui::PushStyleColor(ImGuiCol_Text, Ink::Strong);
		ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, Fade(Acc().base, 0.35f));
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
		ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
		const float th = ImGui::GetFontSize();
		ImGui::SetCursorScreenPos(ImVec2(tx, r.Center().y - th * 0.5f));
		ImGui::SetNextItemWidth(std::max(S(20.0f), r.max.x - S(6.0f) - tx));
		ImGuiInputTextFlags flags = ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll;
		if (numeric) flags |= ImGuiInputTextFlags_CharsDecimal;
		const bool entered = ImGui::InputText("##in", fb.text.data(), fb.text.size(), flags);
		nowActive = ImGui::IsItemActive();
		const bool esc = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
		const bool blurCommit = !entered && !esc && (ImGui::IsItemDeactivatedAfterEdit()
			|| (fb.wasActive && !nowActive && std::strcmp(fb.text.data(), shown ? shown : "") != 0));
		committed = entered || blurCommit;
		fb.wasActive = nowActive;
		hovered = ImGui::IsItemHovered() || ImGui::IsMouseHoveringRect(r.min, r.max, true);
		if (hovered && !nowActive) ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
		if (!fb.text[0] && !nowActive && hint && *hint)
			DL()->AddText(Font(FontRole::Body), th, ImVec2(tx, r.Center().y - th * 0.5f), Ink::Faint, hint);
		ImGui::PopStyleVar(2);
		ImGui::PopStyleColor(3);
		ImGui::PopFont();
	}
	const ImU32 borderCol = !enabled ? Fade(s.fieldLine, 0.45f)
		: (nowActive ? Acc().base : (hovered ? s.controlLine : s.fieldLine));
	DL()->AddRect(r.min, r.max, borderCol, rad, 0, nowActive ? 1.5f : 1.0f);
	if (enabled && ItemHasFocusRing(inputId)) FocusRing(DL(), r, rad);
	ImGui::PopID();
	if (committed) {
		out = fb.text.data();
		return true;
	}
	return false;
}

bool ChoiceRow(const char* id, Column& col, const char* label, const char* const* labels, int n, int& value, bool enabled) {
	float need = S(4.0f);
	for (int i = 0; i < n; ++i) need += TextSize(FontRole::SmallStrong, labels[i]).x + S(16.0f);
	const float avail = col.Right() - col.Left() - LabelWidth(label);
	if (n < 2 || need <= avail) return SegmentedRow(id, col, label, labels, n, value, enabled);
	// Too many labels for one row: two rows, one pick across them.
	const int k = (n + 1) / 2;
	int v0 = value >= 0 && value < k ? value : -1;
	int v1 = value >= k ? value - k : -1;
	bool changed = false;
	ImGui::PushID(id);
	if (SegmentedRow("a", col, label, labels, k, v0, enabled)) { value = v0; changed = true; }
	if (SegmentedRow("b", col, "", labels + k, n - k, v1, enabled)) { value = v1 + k; changed = true; }
	ImGui::PopID();
	return changed;
}

} // namespace RenderParts
} // namespace Ui
} // namespace Filmmaker
