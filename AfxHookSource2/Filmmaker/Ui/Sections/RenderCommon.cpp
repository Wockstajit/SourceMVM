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
	case 4: return T("One picked player isolated from the crowd (pick below).");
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
	for (const RenderModel::Pass& p : r.pass.list) {
		if (!names.empty()) names += ", ";
		names += p.stream;
	}
	const char* hud[] = { T("No HUD"), T("In-game HUD"), T("Full HUD") };
	v.passes = (names.empty() ? std::string(T("none")) : names) + "   \xC2\xB7   " + hud[std::clamp(r.pass.hud, 0, 2)]
		+ "   \xC2\xB7   " + (r.pass.cameraData ? T("AE camera") : T("no AE camera"));
	if (!r.pass.blood) v.passes += std::string("   \xC2\xB7   ") + T("no blood");
	v.passesBad = names.empty();

	v.format = (r.out.formatName.empty() ? std::string("?") : r.out.formatName) + "   \xC2\xB7   "
		+ Fmt("%d\xC3\x97%d", r.out.windowW, r.out.windowH);
	v.formatBad = !r.out.formatOk;
	v.folderBad = r.out.folder.empty();
	v.folder = v.folderBad ? std::string(T("not chosen")) : r.out.folder;

	v.canStart = r.jobActive || (r.fatalCount == 0 && !r.queueRunning);
	v.queueFull = (int)r.queue.size() >= RenderModel::kQueueMax;

	const RenderModel::Progress& pg = r.prog;
	if (r.jobActive) {
		v.status = TF("RENDERING  {0}%", pg.percent);
		v.statusTone = Mood::Live;
		v.problem = pg.phase + "   \xC2\xB7   " + TF("frame {0} / {1}", pg.framesDone, pg.framesTotal);
		if (pg.rendersPerFrame > 1) v.problem += std::string("   \xC2\xB7   ") + TF("{0} outputs, {1} renders/frame", pg.passes, pg.rendersPerFrame);
		v.problem += std::string("   \xC2\xB7   ") + TF("tick {0}", pg.curTick);
		v.problemTone = Mood::Faint;
	} else if (r.sessionState == 12 && !pg.lastError.empty()) {
		// Failed: the reason stays until the next start or a change in what is valid.
		v.status = T("Render FAILED");
		v.statusTone = Mood::Bad;
		v.problem = pg.lastError;
		v.problemTone = Mood::Bad;
	} else if (r.fatalCount > 0) {
		v.status = Plural(r.fatalCount, "{0} problem \xE2\x80\x94 cannot start", "{0} problems \xE2\x80\x94 cannot start");
		v.statusTone = Mood::Bad;
		v.problem = !r.resOk ? std::string(T("Choose a range in RANGE, or set In and Out at the playhead."))
			: (r.out.folder.empty() ? std::string(T("Choose an output folder in OUTPUT.")) : r.firstFatal);
		if (!r.resOk && r.out.folder.empty()) v.problem += std::string("\n") + T("Choose an output folder in OUTPUT.");
		v.problemTone = Mood::Bad;
	} else {
		const std::string done = (r.sessionState == 11 && pg.framesDone > 0)
			? std::string(TF("Last render: {0} frame(s) \xE2\x86\x92 {1}.", Str(pg.framesDone), TailPath(pg.takeDir, 37).c_str())) + "   "
			: std::string();
		v.status = T("Ready to render");
		v.statusTone = Mood::Ok;
		v.problem = done + (r.warnCount > 0 ? std::string(TF("{0} warning(s) \xE2\x80\x94 see: mirv_filmmaker render validate", r.warnCount)) : std::string());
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
	const float lh = Font(role)->FontSize * 1.3f;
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

void Readout(Column& col, const char* caption, const char* value, ImU32 color, bool ellipsize) {
	const float w = col.Right() - col.Left();
	char buf[512];
	if (ellipsize) value = Ellipsize(FontRole::BodyStrong, value, w, buf, sizeof(buf));
	const char* starts[8];
	const char* ends[8];
	int lines = WrapLines(FontRole::BodyStrong, value, w, starts, ends, 8);
	if (lines == 0) { starts[0] = value; ends[0] = value; lines = 1; }
	const float lh = Font(FontRole::BodyStrong)->FontSize * 1.25f;
	const Rect r = col.Take(14.0f + (float)lines * lh / Scale() + 2.0f);
	Caption(DL(), ImVec2(r.min.x, r.min.y), Ink::Faint, caption, 1.3f, FontRole::Tiny);
	for (int i = 0; i < lines; ++i)
		Text(DL(), FontRole::BodyStrong, ImVec2(r.min.x, r.min.y + S(14.0f) + lh * (float)i), color, starts[i], ends[i]);
	col.Gap(Metric::RowGap + 3.0f);
}

void ProgressRow(Column& col, float fraction, const char* text) {
	const Rect row = col.Row(20.0f);
	const float tw = TextSize(FontRole::Num, text).x + S(10.0f);
	const float th = S(6.0f);
	const float cy = row.Center().y;
	const Rect track(row.min.x, cy - th * 0.5f, row.max.x - tw, cy + th * 0.5f);
	DL()->AddRectFilled(track.min, track.max, Surf().track, th * 0.5f);
	const float f = std::clamp(fraction, 0.0f, 1.0f);
	if (f > 0.0f) DL()->AddRectFilled(track.min, ImVec2(track.min.x + track.W() * f, track.max.y), Acc().base, th * 0.5f);
	TextIn(DL(), FontRole::Num, Rect(row.max.x - tw, row.min.y, row.max.x, row.max.y), Ink::Strong, text, 1.0f);
}

bool RadioRow(const char* id, Column& col, const char* title, const char* sub, bool on, bool warnSub) {
	const Rect r = col.Row(44.0f);
	const ImGuiID iid = ImGui::GetID(id);
	bool hovered, held;
	const bool pressed = Hit(iid, r, true, &hovered, &held);
	const float rad = S(Surf().controlRadius);
	DL()->AddRectFilled(r.min, r.max, on ? Acc().tint : (hovered ? Wash(0x0e) : Wash(0x07)), rad);
	DL()->AddRect(r.min, r.max, on ? Fade(Acc().base, 0.55f) : Wash(0x14), rad, 0, 1.0f);
	const ImVec2 c(r.min.x + S(18.0f), r.min.y + S(16.0f));
	DL()->AddCircle(c, S(7.0f), on ? Acc().base : Wash(0x59), 0, 1.5f);
	if (on) DL()->AddCircleFilled(c, S(3.4f), Acc().base);
	TextIn(DL(), FontRole::BodyStrong, Rect(r.min.x + S(34.0f), r.min.y + S(6.0f), r.max.x - S(8.0f), r.min.y + S(24.0f)),
		on ? Ink::Strong : Ink::Body, title, 0.0f);
	if (sub && *sub)
		TextIn(DL(), FontRole::Small, Rect(r.min.x + S(34.0f), r.min.y + S(23.0f), r.max.x - S(8.0f), r.min.y + S(40.0f)),
			warnSub ? Ink::Warn : Ink::Muted, sub, 0.0f);
	return pressed;
}

bool CellButton(const char* id, const Rect& r, const char* line1, const char* line2, bool on, bool enabled) {
	const ImGuiID iid = ImGui::GetID(id);
	bool hovered, held;
	const bool pressed = Hit(iid, r, enabled, &hovered, &held);
	const float rad = S(Surf().controlRadius);
	ImU32 fill = on ? Acc().tint : (hovered ? Wash(0x10) : Wash(0x08));
	ImU32 line = on ? Fade(Acc().base, 0.6f) : Wash(hovered ? 0x40 : 0x1f);
	if (!enabled) { fill = Fade(fill, 0.45f); line = Fade(line, 0.45f); }
	DL()->AddRectFilled(r.min, r.max, fill, rad);
	DL()->AddRect(r.min, r.max, line, rad, 0, 1.0f);
	const ImU32 ink = enabled ? (on ? Ink::Strong : Ink::Body) : Fade(Ink::Body, 0.45f);
	if (line2 && *line2) {
		const float mid = r.Center().y;
		TextIn(DL(), FontRole::BodyBold, Rect(r.min.x, r.min.y + S(3.0f), r.max.x, mid + S(3.0f)), ink, line1, 0.5f);
		TextIn(DL(), FontRole::Tiny, Rect(r.min.x, mid + S(3.0f), r.max.x, r.max.y - S(3.0f)), Ink::Faint, line2, 0.5f);
	} else {
		TextIn(DL(), FontRole::BodyBold, r, ink, line1, 0.5f);
	}
	return pressed;
}

bool CheckCell(const char* id, const Rect& r, bool on, bool live) {
	const ImGuiID iid = ImGui::GetID(id);
	bool hovered, held;
	const bool pressed = Hit(iid, r, true, &hovered, &held);
	const float rad = S(Surf().controlRadius);
	DL()->AddRectFilled(r.min, r.max, on ? Fade(Acc().base, 0.25f) : (hovered ? Wash(0x10) : Wash(0x08)), rad);
	DL()->AddRect(r.min, r.max, live ? Ink::Warn : (on ? Fade(Acc().base, 0.6f) : Wash(hovered ? 0x40 : 0x1a)), rad, 0, 1.0f);
	const float b = S(14.0f);
	const Rect box(r.Center().x - b * 0.5f, r.Center().y - b * 0.5f, r.Center().x + b * 0.5f, r.Center().y + b * 0.5f);
	if (on) DL()->AddRectFilled(box.min, box.max, Acc().base, S(2.0f));
	else DL()->AddRect(box.min, box.max, Wash(0x59), S(2.0f), 0, 1.0f);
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
	const float rad = std::min(S(Surf().controlRadius), r.H() * 0.5f);
	const ImU32 onFill = dot ? dot : Ink::Warn;
	ImU32 fill = on ? onFill : (hovered ? Wash(0x18) : Wash(0x0a));
	ImU32 line = on ? onFill : Wash(hovered ? 0x40 : 0x26);
	ImU32 ink = on ? Ink::OnFill : Ink::Body;
	if (!enabled) { fill = Fade(fill, 0.45f); line = Fade(line, 0.45f); ink = Fade(ink, 0.45f); }
	DL()->AddRectFilled(r.min, r.max, fill, rad);
	DL()->AddRect(r.min, r.max, line, rad, 0, 1.0f);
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
	const float rad = S(Surf().controlRadius);
	ImU32 fill = on ? Acc().tint : (hovered ? Wash(0x10) : Wash(0x08));
	ImU32 line = on ? Fade(Acc().base, 0.6f) : Wash(hovered ? 0x40 : 0x1f);
	if (!enabled) { fill = Fade(fill, 0.45f); line = Fade(line, 0.45f); }
	DL()->AddRectFilled(r.min, r.max, fill, rad);
	DL()->AddRect(r.min, r.max, line, rad, 0, 1.0f);
	const float sz = S(14.0f);
	const Rect sw(r.min.x + S(9.0f), r.Center().y - sz * 0.5f, r.min.x + S(9.0f) + sz, r.Center().y + sz * 0.5f);
	DL()->AddRectFilled(sw.min, sw.max, enabled ? colour : Fade(colour, 0.45f), S(2.0f));
	DL()->AddRect(sw.min, sw.max, Wash(0x26), S(2.0f), 0, 1.0f);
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
	const bool active = ImGui::GetActiveID() == inputId;
	static std::unordered_map<ImGuiID, std::array<char, 96>> buffers;
	std::array<char, 96>& buf = buffers[inputId];
	if (!active) snprintf(buf.data(), buf.size(), "%s", shown ? shown : "");

	DL()->AddRectFilled(r.min, r.max, s.field, rad);
	DL()->AddRect(r.min, r.max, active ? Acc().base : s.fieldLine, rad, 0, 1.0f);
	bool entered = false;
	const float tx = r.min.x + S(10.0f);
	if (!enabled) {
		TextIn(DL(), FontRole::Body, Rect(tx, r.min.y, r.max.x - S(6.0f), r.max.y), Fade(Ink::Body, 0.45f), buf.data(), 0.0f);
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
		entered = ImGui::InputText("##in", buf.data(), buf.size(), flags);
		if (!buf[0] && !ImGui::IsItemActive() && hint && *hint)
			DL()->AddText(Font(FontRole::Body), th, ImVec2(tx, r.Center().y - th * 0.5f), Ink::Faint, hint);
		ImGui::PopStyleVar(2);
		ImGui::PopStyleColor(3);
		ImGui::PopFont();
	}
	ImGui::PopID();
	if (entered) {
		out = buf.data();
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
