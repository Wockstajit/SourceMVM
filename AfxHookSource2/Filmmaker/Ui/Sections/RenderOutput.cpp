// Render: the DESTINATION, PICTURE, ENCODING, EXTRAS, KILL FEED and WHEN THE RENDER ENDS groups. The
// commands are `render output ...`, `render pass ...` (the extras), `render sound ...`, `killfeed ...` and
// `window size` (Render/RenderCommand.cpp, Render/RenderOutput.cpp, Movie/KillFeed.cpp).
//
// A render is always the game resolution: the scene cannot render larger than the game, and a smaller
// size would only be an FFmpeg resample, so the size is changed with the window, not here.

#include "RenderCommon.h"

#include "../UiFonts.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace Filmmaker {
namespace Ui {
namespace RenderParts {

namespace {

ImDrawList* DL() { return ImGui::GetWindowDrawList(); }

// A text field row indented to the control column of a labelled row above it.
Rect FieldRect(const Column& col, const Rect& row, const char* label) {
	(void)col;
	return Rect(row.min.x + LabelWidth(label), row.min.y, row.max.x, row.max.y);
}

// What a kill feed name may hold: the console line is split on quotes and semicolons.
std::string CleanName(const std::string& text) {
	std::string out;
	for (char ch : text)
		if (ch != '"' && ch != ';') out += ch;
	return out;
}

} // namespace

// ------------------------------------------------------------------------------------- DESTINATION

void DestinationGroup(PanelCtx& c, Column& col) {
	const RenderModel::Output& o = c.m.render.out;
	if (!Group(c, col, "render.destination", T("DESTINATION"), true, o.formatName.c_str())) return;

	// Where the take lands.
	{
		const Rect row = col.Row(34.0f);
		const float bw = ButtonWidth(T("Choose folder\xE2\x80\xA6"));
		const float gap = S(6.0f);
		const Rect box(row.min.x, row.min.y, row.max.x - bw - gap, row.max.y);
		const Surface& s = Surf();
		DL()->AddRectFilled(box.min, box.max, s.field, S(s.controlRadius));
		DL()->AddRect(box.min, box.max, o.folder.empty() && !o.folderPending ? Ink::DangerLine : s.fieldLine, S(s.controlRadius), 0, 1.0f);
		char buf[600];
		const char* text = o.folderPending ? T("Choosing\xE2\x80\xA6 (a folder dialog is open)")
			: (o.folder.empty() ? T("No folder chosen yet.")
				: Ellipsize(FontRole::Small, o.folder.c_str(), box.W() - S(20.0f), buf, sizeof(buf)));
		TextIn(DL(), FontRole::Small, Rect(box.min.x + S(10.0f), box.min.y, box.max.x - S(8.0f), box.max.y),
			o.folder.empty() && !o.folderPending ? Ink::Danger : Ink::Strong, text, 0.0f);
		if (Button("folder", Rect(row.max.x - bw, row.min.y, row.max.x, row.max.y), T("Choose folder\xE2\x80\xA6"), ButtonKind::Plain,
			!o.folderPending))
			c.act.Run("mirv_filmmaker render output folder");
	}
	// The take name is what lands on disk.
	NoteRow(col, TF("Take: {0}_<timestamp>", o.project.empty() ? "render" : o.project.c_str()), Ink::Muted);

	// What it is written as: a video, or one image per frame.
	struct Format { const char* token; const char* name; bool sequence; };
	static const Format formats[8] = {
		{ "mp4", "MP4", false }, { "avi", "AVI", false }, { "gif", "GIF", false }, { "exr", "EXR", true },
		{ "tga", "TGA", true }, { "bmp", "BMP", true }, { "png", "PNG", true }, { "tiff", "TIFF", true },
	};
	for (int r = 0; r < 2; ++r) {
		const Rect row = col.Row(40.0f);
		const float gap = S(5.0f);
		const float w = (row.W() - gap * 3.0f) / 4.0f;
		for (int k = 0; k < 4; ++k) {
			const Format& f = formats[r * 4 + k];
			const float x = row.min.x + (w + gap) * (float)k;
			ImGui::PushID(r * 4 + k);
			if (CellButton("format", Rect(x, row.min.y, x + w, row.max.y), f.name, f.sequence ? T("SEQ") : T("VIDEO"), o.format == f.token))
				c.act.Run("mirv_filmmaker render output format %s", f.token);
			Tooltip(f.sequence ? TF("One {0} image per frame.", f.name) : TF("{0} video file.", f.name));
			ImGui::PopID();
		}
	}
	NoteRow(col, o.formatNote.c_str(), o.formatOk ? Ink::Muted : Ink::Danger);
}

// ------------------------------------------------------------------------------------------ PICTURE

void PictureGroup(PanelCtx& c, Column& col, Local& local) {
	const RenderModel& r = c.m.render;
	const RenderModel::Output& o = r.out;

	// What the recorder really gets: the scene target. CS2's FidelityFX setting draws it smaller than the
	// window, and "highest quality" then still reads as a low resolution video.
	const int outW = o.sceneW > 0 ? o.sceneW : o.windowW;
	const int outH = o.sceneH > 0 ? o.sceneH : o.windowH;
	const bool sceneSmall = outW < o.windowW - 2 || outH < o.windowH - 2;
	const bool lowRes = outH < 1080;
	const bool warn = sceneSmall || lowRes;
	const char* dims = Fmt("%d \xC3\x97 %d", outW, outH);
	if (!Group(c, col, "render.picture", T("PICTURE"), true, dims)) return;

	{
		const Rect row = col.Row(24.0f);
		Text(DL(), FontRole::Num, ImVec2(row.min.x, row.Center().y - TextSize(FontRole::Num, dims).y * 0.5f),
			warn ? Ink::Warn : Ink::Strong, dims);
		const char* tag = sceneSmall ? T("BELOW WINDOW SIZE") : (lowRes ? T("LOW RESOLUTION") : T("GAME RESOLUTION"));
		const float capH = TextSize(FontRole::Tiny, "A").y;
		Caption(DL(), ImVec2(row.min.x + TextSize(FontRole::Num, dims).x + S(12.0f), row.Center().y - capH * 0.5f),
			warn ? Ink::Warn : Ink::Ok, tag, 1.0f, FontRole::Tiny);
	}

	// The size presets ask for the same exact window size the Config window card does. Only sizes that
	// fit the monitor are offered: a window past it cannot be seen, and CS2 can refuse it.
	{
		static const int sizes[3][2] = { { 1920, 1080 }, { 2560, 1440 }, { 3840, 2160 } };
		static const char* const names[3] = { "1080p", "1440p", "4K" };
		const char* labels[3];
		int which[3];
		int n = 0, cur = -1;
		for (int i = 0; i < 3; ++i) {
			const bool fits = !(o.monitorW > 0) || (sizes[i][0] <= o.monitorW && sizes[i][1] <= o.monitorH);
			if (!fits) continue;
			labels[n] = names[i];
			which[n] = i;
			if (o.windowW == sizes[i][0] && o.windowH == sizes[i][1]) cur = n;
			++n;
		}
		const bool any = n > 0;
		if (!any) {
			for (int i = 0; i < 3; ++i) { labels[i] = names[i]; which[i] = i; }
			n = 3;
		}
		// Not during a job: the take is the size of the window it started at (the command refuses too).
		if (SegmentedRow("size", col, T("Set size"), labels, n, cur, any && !r.jobActive) && cur >= 0)
			c.act.Run("mirv_filmmaker window size %d %d", sizes[which[cur]][0], sizes[which[cur]][1]);
	}
	NoteRow(col, sceneSmall
		? TF("CS2 is drawing at {0} \xC3\x97 {1} inside a {2} \xC3\x97 {3} window, so that is the video you get. Turn off FidelityFX Super Resolution in Settings > Video.",
			Str(outW), Str(outH), Str(o.windowW), Str(o.windowH))
		: (lowRes ? TF("A render is the size of the game window, whatever the quality setting. This one comes out at {0} \xC3\x97 {1}. Pick a bigger size here, or in Settings > Video.",
			Str(outW), Str(outH))
			: T("A render is the size of the game window, whatever the quality setting.")),
		warn ? Ink::Warn : Ink::Muted);
	// One plain sentence on what the video gets, not how the add-on works.
	NoteRow(col, o.reshade == 2 ? T("Your ReShade look will be in the video.")
		: (o.reshade == 1 ? T("Your ReShade look will not be in the video. To include it, start CS2 from the launcher with Use DLSS 5 on.")
			: T("No ReShade look in this video. To add one, switch on Use DLSS 5 in the launcher.")),
		o.reshade == 1 ? Ink::Warn : Ink::Muted);

	// Frame rate: the presets, or a typed number.
	{
		static const int rates[5] = { 24, 30, 50, 60, 120 };
		int cur = -1;
		for (int i = 0; i < 5; ++i)
			if (o.fps == rates[i]) cur = i;
		const bool custom = local.fpsCustom || cur < 0;
		const char* labels[6] = { Str(rates[0]), Str(rates[1]), Str(rates[2]), Str(rates[3]), Str(rates[4]), T("Custom") };
		int v = custom ? 5 : cur;
		if (SegmentedRow("fps", col, T("Frame rate"), labels, 6, v)) {
			if (v == 5) {
				local.fpsCustom = true;
			} else {
				local.fpsCustom = false;
				c.act.Run("mirv_filmmaker render output fps %d", rates[v]);
			}
		}
		const Rect row = col.Row();
		std::string typed;
		if (TextField("fpsField", FieldRect(col, row, T("Frame rate")), Fmt("%d fps", o.fps), T("type a number, Enter"), true, custom, typed)) {
			const int n = atoi(typed.c_str());
			if (n > 0) c.act.Run("mirv_filmmaker render output fps %d", n);
		}
	}
}

// ---------------------------------------------------------------------------------------- ENCODING

void EncodingGroup(PanelCtx& c, Column& col, Local& local) {
	const RenderModel::Output& o = c.m.render.out;
	const bool mp4 = o.format == "mp4";
	const bool bitrate = local.qualityBitrate || o.bitrateKbps > 0;
	const char* shortName = UpperAscii(o.format.empty() ? "?" : o.format.c_str());
	const char* summary = mp4 ? (o.bitrateKbps > 0 ? Fmt("%d kbps", o.bitrateKbps) : Fmt("CRF %d", o.crf))
		: TF("MP4 ONLY \xC2\xB7 NOW {0}", shortName);
	if (!Group(c, col, "render.encoding", T("ENCODING"), false, summary)) return;

	// Drives MP4 only, so the whole block greys out for the other formats.
	if (!mp4) NoteRow(col, TF("MP4 ONLY \xC2\xB7 NOW {0}", shortName), Ink::Faint);

	{
		static const int crfs[4] = { 14, 18, 23, 28 };
		const char* labels[5] = { T("Highest"), T("High"), T("Medium"), T("Small file"), T("Bitrate") };
		int v = -1;
		if (bitrate) v = 4;
		else
			for (int i = 0; i < 4; ++i)
				if (o.crf == crfs[i]) v = i;
		if (SegmentedRow("quality", col, T("Quality"), labels, 5, v, mp4) && v >= 0) {
			if (v == 4) {
				// Entering bitrate mode is the field going live; the value itself commits on Enter.
				local.qualityBitrate = true;
				if (!(o.bitrateKbps > 0)) c.act.Run("mirv_filmmaker render output bitrate 8000");
			} else {
				local.qualityBitrate = false;
				c.act.Run("mirv_filmmaker render output bitrate 0");
				c.act.Run("mirv_filmmaker render output quality %d", crfs[v]);
			}
		}
		const Rect row = col.Row();
		std::string typed;
		if (TextField("bitrateField", FieldRect(col, row, T("Quality")), o.bitrateKbps > 0 ? Fmt("%d kbps", o.bitrateKbps) : "", "kbps",
			true, mp4 && bitrate, typed)) {
			const int n = atoi(typed.c_str());
			if (n >= 0) c.act.Run("mirv_filmmaker render output bitrate %d", n);
		}
	}

	// Encoder and speed. Auto is the default and the right answer for almost everyone: a GPU encode never
	// holds a frame up, while x264 can.
	{
		const char* labels[3] = { T("Auto"), "CPU", "GPU" };
		static const char* const tokens[3] = { "auto", "cpu", "gpu" };
		int v = o.encoder == 2 ? 0 : (o.encoder == 0 ? 1 : 2);
		if (SegmentedRow("encoder", col, T("Encoder"), labels, 3, v, mp4)) {
			// NVENC unavailable: the note below says why, and the command would only fall back.
			if (!(v == 2 && o.nvenc == 3)) c.act.Run("mirv_filmmaker render output encoder %s", tokens[v]);
		}
	}
	// The speed presets change the CPU encoder's time per frame; on the GPU the three measured the same,
	// so the row is live only when the job will encode on the CPU.
	const bool gpuPath = o.encoder == 1 || (o.encoder == 2 && o.nvenc == 2);
	{
		const char* labels[3] = { T("Best"), T("Balanced"), T("Fastest") };
		static const char* const tokens[3] = { "quality", "balanced", "fast" };
		int v = std::clamp(o.speed, 0, 2);
		if (SegmentedRow("speed", col, T("Speed"), labels, 3, v, mp4 && !gpuPath))
			c.act.Run("mirv_filmmaker render output speed %s", tokens[v]);
	}
	const char* note = (o.encoder == 2 && o.nvenc == 2)
		? T("Auto \xE2\x86\x92 GPU (NVENC). GPU encoding never slows a render down; CPU encoding can.")
		: o.nvencNote.c_str();
	NoteRow(col, note, (o.encoder == 1 && o.nvenc == 3) ? Ink::Danger : Ink::Muted);
}

// -------------------------------------------------------------------------------------------- EXTRAS

void ExtrasGroup(PanelCtx& c, Column& col) {
	const RenderModel::Passes& p = c.m.render.pass;
	if (!Group(c, col, "render.extras", T("EXTRAS"), false, p.cameraData ? T("AE camera") : T("no AE camera"))) return;

	// What a take carries besides its passes.
	bool camData = p.cameraData;
	if (SwitchRow("camdata", col, T("After Effects camera"), camData))
		c.act.Run("mirv_filmmaker render pass cameradata %d", camData ? 1 : 0);
	Tooltip(T("Saves camera_aftereffects.jsx with the take. Run it in After Effects (File > Scripts > Run Script File) to get this shot's camera, so 3D layers sit in the shot without tracking."));

	// Advanced: how the After Effects comp's world is scaled and where it starts.
	float scale = p.aeScale;
	SliderSpec scaleSpec;
	scaleSpec.min = 0.01f; scaleSpec.max = 100.0f; scaleSpec.step = 0.01f; scaleSpec.power = 3.0f;
	if (SliderRow("aescale", col, T("Scale"), scale, scaleSpec, Fmt("%.2f px/u", scale), p.cameraData)) {
		if (scale >= 0.01f && scale <= 100.0f) c.act.Run("mirv_filmmaker render pass aescale %.3f", scale);
	}
	Tooltip(T("After Effects pixels per game unit. 1 keeps the map at its own size; a player is 72 units tall."));
	bool origin = p.aeOrigin;
	if (SwitchRow("aeorigin", col, T("Start at the origin"), origin, nullptr, p.cameraData))
		c.act.Run("mirv_filmmaker render pass aeorigin %d", origin ? 1 : 0);
	Tooltip(T("On: the first frame's camera sits at [0, 0, 0], so new 3D layers land in front of it. Off: map coordinates, the same for every take of the demo."));

	bool blood = p.blood;
	if (SwitchRow("blood", col, T("Blood"), blood)) c.act.Run("mirv_filmmaker render pass blood %d", blood ? 1 : 0);
	Tooltip(T("Off: no blood appears during the render, in any pass."));
}

// ------------------------------------------------------------------------------------------ KILL FEED

void KillFeedGroup(PanelCtx& c, Column& col) {
	const RenderModel& r = c.m.render;
	if (!Group(c, col, "render.killfeed", T("KILL FEED"), false, T("names and filter"))) return;

	bool killFeed = r.pass.killFeed;
	if (SwitchRow("killfeed", col, T("Kill feed"), killFeed)) c.act.Run("mirv_filmmaker render pass killfeed %d", killFeed ? 1 : 0);
	Tooltip(T("With No HUD, the clean plate keeps the kill feed. In-game and Full HUD always have it."));

	// The death notices as the movie needs them: live on screen and in every render. A player can be
	// shown under another name, and the feed can keep only the kills the watched player is in. Names are
	// typed like the numbers above: click, type, Enter.
	bool only = r.killFeedOnlyWatched;
	const char* state = only ? (r.killFeedWatched.empty() ? T("nobody watched") : r.killFeedWatched.c_str()) : nullptr;
	if (SwitchRow("only", col, T("Only the watched player"), only, state)) c.act.Run("mirv_filmmaker killfeed only toggle");
	Tooltip(T("Keeps only the kills the watched player is in: their kills, their assists and their death."));

	const bool shownInRender = r.pass.hud != 0 || r.pass.killFeed;
	const bool any = !r.killFeedPlayers.empty();
	NoteRow(col, !any ? T("The players appear here once the demo plays.")
		: (shownInRender ? T("Type a name and press Enter. The feed shows it live and in the render.")
			: T("No HUD leaves the feed out: switch Kill feed on above to keep it.")),
		(shownInRender || !any) ? Ink::Muted : Ink::Warn);

	const int n = std::min((int)r.killFeedPlayers.size(), RenderModel::kKillFeedRows);
	for (int i = 0; i < n; ++i) {
		const RenderModel::KillFeedPlayer& p = r.killFeedPlayers[(size_t)i];
		const Rect row = col.Row();
		const float gap = S(6.0f);
		const float closeW = S(28.0f);
		const float nameW = row.W() * 0.42f;
		char buf[256];
		TextIn(DL(), FontRole::Small, Rect(row.min.x, row.min.y, row.min.x + nameW - gap, row.max.y), Ink::Soft,
			Ellipsize(FontRole::Small, p.name.c_str(), nameW - gap, buf, sizeof(buf)), 0.0f);
		ImGui::PushID(i);
		std::string typed;
		if (TextField("name", Rect(row.min.x + nameW, row.min.y, row.max.x - closeW - gap, row.max.y), p.shown.c_str(),
			T("their own name"), false, true, typed)) {
			const std::string clean = CleanName(typed);
			if (clean.empty()) c.act.Run("mirv_filmmaker killfeed name %d", i + 1);
			else c.act.Run("mirv_filmmaker killfeed name %d %s", i + 1, clean.c_str());
		}
		const float h = S(Surf().controlH);
		const float y = row.Center().y - h * 0.5f;
		if (IconButton("reset", Rect(row.max.x - closeW, y, row.max.x, y + h), Icon::Close, ButtonKind::Quiet, !p.shown.empty(),
			T("Back to the real name.")))
			c.act.Run("mirv_filmmaker killfeed name %d", i + 1);
		ImGui::PopID();
	}
}

// ------------------------------------------------------------------------------- WHEN THE RENDER ENDS

void WhenEndsGroup(PanelCtx& c, Column& col, Local& local) {
	const RenderModel& r = c.m.render;
	if (!Group(c, col, "render.done", T("WHEN THE RENDER ENDS"), false, r.soundOn ? Fmt("%d%%", r.soundVolume) : T("Off"))) return;

	// The chime: a bell when the job finishes, a lower one when it fails. Cancelling stays silent.
	bool on = r.soundOn;
	if (SwitchRow("sound", col, T("Play a sound"), on)) c.act.Run("mirv_filmmaker render sound toggle");
	Tooltip(T("A chime when the render finishes, a lower one if it fails. Cancelling stays silent."));

	float volume = (float)r.soundVolume;
	SliderSpec spec;
	spec.min = 0.0f; spec.max = 100.0f; spec.step = 1.0f;
	const bool changed = SliderRow("volume", col, T("Volume"), volume, spec, Fmt("%d%%", (int)std::lround(volume)), r.soundOn);
	const bool active = ImGui::IsItemActive();
	if (changed) {
		local.soundDragged = true;
		c.act.Run("mirv_filmmaker render sound volume %d", (int)std::lround(volume));
	}
	// A drag ends with the chime at the new volume.
	if (local.soundWasActive && !active && local.soundDragged) {
		c.act.Run("mirv_filmmaker render sound test");
		local.soundDragged = false;
	}
	local.soundWasActive = active;
	Tooltip(T("How loud the chime is. It plays through Windows, so the game volume does not change it."));

	const char* labels[1] = { T("Play the sound") };
	const ButtonKind kinds[1] = { ButtonKind::Quiet };
	if (ButtonsRow("test", col, "", labels, kinds, 1) == 0) c.act.Run("mirv_filmmaker render sound test");
	Tooltip(T("Hear the chime at this volume."));
}

} // namespace RenderParts
} // namespace Ui
} // namespace Filmmaker
