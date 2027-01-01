// Render: the JOB readout, the RANGE and the CAMERA groups. The commands are the render handler's
// (Render/RenderCommand.cpp): `render range`, `render in`, `render out`, `render clearrange`,
// `render camera` and `render extension`; Docs/features/filmmaker_render_workspace.md owns what each does.
//
// A range mode or a camera source that cannot be used yet stays on screen, and picking it says why
// instead of sending a command that would only warn to a console nobody has open.

#include "RenderCommon.h"

#include "../UiFonts.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace Filmmaker {
namespace Ui {
namespace RenderParts {

namespace {

ImDrawList* DL() { return ImGui::GetWindowDrawList(); }

float LineH(FontRole role) { return TextSize(role, "Ag").y; }

bool RangeBlocked(const RenderModel& r, int mode) {
	if (mode == 2) return r.avail.pathKeys < 2;
	if (mode == 3) return r.avail.pathSel < 0 || r.avail.pathSel + 1 >= r.avail.pathKeys;
	return false;
}

const char* RangeBlockReason(const PanelCtx& c, int mode) {
	if (mode == 2) return TF("Camera Path needs 2+ camera keys. Place them with {0}.", c.m.hud.movie.keyPlace.c_str());
	if (mode == 3) return T("Segment needs a camera key selected that has a NEXT key.");
	return nullptr;
}

// Why a camera source cannot be used right now; nullptr when it can.
const char* CameraBlockReason(const PanelCtx& c, const Local& local, int source) {
	const RenderModel& r = c.m.render;
	const bool spectated = r.avail.spectating || local.everSpectated;
	if ((source == 1 || source == 2) && !spectated) return T("Needs a spectated player \xE2\x80\x94 click one in the preview.");
	if (source == 4 && r.avail.pathKeys < 2) return TF("Needs 2+ camera keys. Place them with {0}.", c.m.hud.movie.keyPlace.c_str());
	if (source == 5 && !r.avail.followReady)
		return T("No follow camera placed yet \xE2\x80\x94 set one up in Camera > Follow.");
	return nullptr;
}

// The line under a camera source: what it resolves to, or (not usable yet) the short form of why not.
const char* CameraSub(const RenderModel& r, int source, bool blocked) {
	if (blocked) {
		switch (source) {
		case 1:
		case 2: return T("Needs a spectated player");
		case 4: return T("Needs 2+ camera keys");
		default: return T("Place a follow camera first");
		}
	}
	switch (source) {
	case 0: return T("What\xE2\x80\x99s on screen now");
	case 1: return T("In-eye on the spectated player");
	case 2: return T("Orbit on the spectated player");
	case 3: return T("Free fly (WASD + mouse)");
	case 4: return Plural(r.avail.pathKeys, "{0} key \xC2\xB7 plays the path", "{0} keys \xC2\xB7 plays the path");
	default: return T("Tracks the follow target");
	}
}

// Moves the span by whole ticks. A step never leaves the demo (demoStart to demoEnd, the last tick it
// plays): a last frame past the end would have the job wait on frames the demo's end hold never plays.
void SetSpan(PanelCtx& c, const JobView& job, int a, int b) {
	const RenderModel& r = c.m.render;
	if (r.demoStart >= 0 && r.demoEnd > r.demoStart) {
		a = std::max(a, r.demoStart);
		b = std::min(b, r.demoEnd + 1);
	} else {
		a = std::max(a, 0);
	}
	if (!(b > a) || (a == job.start && b == job.endExcl)) return;
	c.act.Run("mirv_filmmaker render range custom %d %d", a, b);
}

// The span the current mode resolves to, compact: IN and LAST FRAME side by side, each with its
// one-tick nudges (>=24px hit height); the length and tick count on one tabular line; the span on
// the whole demo with the playhead as a thin bar.
void SpanCard(PanelCtx& c, Column& col, const JobView& job, int mode) {
	const RenderModel& r = c.m.render;
	const double tickRate = c.m.demo.tickRate > 0.0 ? c.m.demo.tickRate : 64.0;
	const Rect card = col.Row(98.0f);
	SurfaceBox(DL(), card, S(Surf().cardRadius));

	const float pad = S(10.0f);
	const float x0 = card.min.x + pad;
	const float inner = card.W() - pad * 2.0f;
	const float half = inner * 0.5f;
	const ImU32 ink = job.ticksOk ? Ink::Strong : Ink::Faint;
	const char* dash = "\xE2\x80\x94";

	// One-tick steps (>=24px height per WCAG 2.5.8).
	const float bw = S(26.0f), bh = S(24.0f), gap = S(3.0f);
	float y = card.min.y + pad;
	struct Side { const char* caption; const char* value; float x; bool in; const char* tipLess; const char* tipMore; };
	const Side sides[2] = {
		{ T("IN"), job.ticksOk ? Digits(job.start) : dash, x0, true, T("Move In one tick earlier."), T("Move In one tick later.") },
		{ T("LAST"), job.ticksOk ? Digits(job.endExcl - 1) : dash, x0 + half, false, T("Move the last frame one tick earlier."),
			T("Move the last frame one tick later.") },
	};
	for (const Side& sd : sides) {
		const float right = sd.x + half - (sd.in ? S(8.0f) : 0.0f);
		const Rect line(sd.x, y, right, y + bh);
		const float bx = right - bw * 2.0f - gap;
		// The tick is what matters: a long caption is cut so the number never runs under the buttons.
		char capBuf[64];
		const char* cap = sd.caption;
		const float capW = CaptionWidth(cap, 1.3f, FontRole::Tiny);
		const float room = bx - S(4.0f) - TextSize(FontRole::Num, sd.value).x - S(6.0f) - sd.x;
		if (capW > room) cap = Ellipsize(FontRole::Tiny, cap, room * TextSize(FontRole::Tiny, cap).x / capW, capBuf, sizeof(capBuf));
		Caption(DL(), ImVec2(sd.x, line.Center().y - LineH(FontRole::Tiny) * 0.5f), Ink::Faint, cap, 1.3f, FontRole::Tiny);
		const float vx = sd.x + CaptionWidth(cap, 1.3f, FontRole::Tiny) + S(6.0f);
		TabularTextIn(DL(), FontRole::Num, Rect(vx, line.min.y, bx - S(4.0f), line.max.y), ink, sd.value, 0.0f);
		ImGui::PushID(sd.in ? "in" : "out");
		for (int k = 0; k < 2; ++k) {
			const int d = k == 0 ? -1 : 1;
			const float x = bx + (float)k * (bw + gap);
			// ASCII minus: the HUD font is not guaranteed to draw U+2212.
			if (Button(k == 0 ? "less" : "more", Rect(x, line.min.y, x + bw, line.max.y), d < 0 ? "-1" : "+1", ButtonKind::Quiet, job.ticksOk))
				SetSpan(c, job, sd.in ? job.start + d : job.start, sd.in ? job.endExcl : job.endExcl + d);
			Tooltip(k == 0 ? sd.tipLess : sd.tipMore);
		}
		ImGui::PopID();
	}

	y += bh + S(8.0f);
	const char* length = job.ticksOk ? ClockTicks(job.ticks, tickRate) : dash;
	const char* ticks = job.ticksOk ? Digits(job.ticks) : dash;
	TextIn(DL(), FontRole::NumSmall, Rect(x0, y, x0 + inner, y + LineH(FontRole::NumSmall)), Ink::Muted,
		TF("{0} long \xC2\xB7 {1} ticks at {2}", length, ticks, std::to_string((int)std::lround(tickRate)).c_str()), 0.0f);

	// The span on the whole demo, with the playhead. Hover explains the active range mode + Out exclusion.
	y += LineH(FontRole::NumSmall) + S(8.0f);
	const int lo = r.demoStart >= 0 ? r.demoStart : 0;
	const int now = c.m.demo.tick;
	const int hi = r.demoEnd > lo ? r.demoEnd : std::max(std::max(job.endExcl, now), lo + 1);
	const float th = S(6.0f);
	const Rect track(x0, y, x0 + inner, y + th);
	DL()->AddRectFilled(track.min, track.max, Surf().track, S(2.0f));
	const float span = (float)(hi - lo > 0 ? hi - lo : 1);
	auto at = [&](int t) { return track.min.x + std::clamp(((float)(t - lo)) / span, 0.0f, 1.0f) * track.W(); };
	if (job.ticksOk) {
		const float fx = at(job.start);
		const float fw = std::max(S(3.0f), at(job.endExcl) - fx);
		DL()->AddRectFilled(ImVec2(fx, track.min.y), ImVec2(std::min(fx + fw, track.max.x), track.max.y), Acc().base, S(2.0f));
	}
	const float hx = at(now);
	DL()->AddRectFilled(ImVec2(hx - S(1.0f), track.min.y - S(3.0f)), ImVec2(hx + S(1.0f), track.max.y + S(3.0f)), Ink::Warn);
	if (ImGui::IsMouseHoveringRect(ImVec2(track.min.x, y - S(14.0f)), ImVec2(track.max.x, track.max.y + S(6.0f))))
		ImGui::SetTooltip("%s %s", RangeTip(mode), T("The Out frame is excluded. Change the span from the playhead bar below."));
}

} // namespace

// ----------------------------------------------------------------------------------------------- JOB

void JobGroup(PanelCtx& c, Column& col, const JobView& job) {
	const RenderModel& r = c.m.render;
	if (!Group(c, col, "render.job", T("JOB"), true, job.status.c_str())) return;
	// Two to a row, so the summary reads at a glance: numeric cells use FontRole::Num (tabular figures).
	struct Cell { const char* caption; const char* value; ImU32 ink; bool num; };
	const Cell cells[6] = {
		{ T("Range"), job.range.c_str(), job.rangeBad ? Ink::Danger : Ink::Strong, true },
		{ T("Length"), job.length.c_str(), Ink::Strong, true },
		{ T("Frames"), job.framesText.c_str(), Ink::Strong, true },
		{ T("Camera"), job.camera.c_str(), Ink::Strong, false },
		{ T("Passes"), job.passes.c_str(), job.passesBad ? Ink::Danger : Ink::Strong, false },
		{ T("Output"), job.format.c_str(), job.formatBad ? Ink::Danger : Ink::Strong, false },
	};
	const float lh = FontDrawSize(FontRole::BodyStrong) * 1.25f;
	for (int i = 0; i < 6; i += 2) {
		const Rect row = col.Take(14.0f + lh / Scale() + 2.0f);
		const float gap = S(12.0f), hw = (row.W() - gap) * 0.5f;
		for (int k = 0; k < 2; ++k) {
			const Cell& cell = cells[i + k];
			const FontRole role = cell.num ? FontRole::Num : FontRole::BodyStrong;
			const Rect half(row.min.x + (float)k * (hw + gap), row.min.y, row.min.x + (float)k * (hw + gap) + hw, row.max.y);
			Caption(DL(), half.min, Ink::Faint, cell.caption, 1.3f, FontRole::Tiny);
			char buf[256];
			const char* shown = Ellipsize(role, cell.value, hw, buf, sizeof(buf));
			Text(DL(), role, ImVec2(half.min.x, half.min.y + S(14.0f)), cell.ink, shown);
			if (shown != cell.value && std::strcmp(shown, cell.value) != 0 && ImGui::IsMouseHoveringRect(half.min, half.max))
				ImGui::SetTooltip("%s", cell.value);
		}
		col.Gap(Metric::RowGap);
	}
	PathReadoutRow(col, "job.folder", T("Folder"), r.out.folder,
		job.folderBad ? Ink::Danger : (job.folderMissingDir ? Ink::Warn : Ink::Strong), r.openPath, !job.folderInvalid);
	if (r.jobActive) {
		const float done = r.prog.framesTotal > 0 ? (float)r.prog.framesDone / (float)r.prog.framesTotal : (float)r.prog.percent / 100.0f;
		Filmmaker::Ui::ProgressBarRow(col, done, Fmt("%d%%", r.prog.percent), PrimaryAccent().base);
	}
}

// --------------------------------------------------------------------------------------------- RANGE

void RangeGroup(PanelCtx& c, Column& col, Local& local, const JobView& job) {
	const RenderModel& r = c.m.render;
	const int mode = std::clamp(r.rangeMode, 0, kRangeModes - 1);

	// The remembered choice, applied once the first time Render is drawn: unless it is Custom (its ticks
	// belong to one demo) or the feature cannot take it right now.
	if (!local.rangeRestored) {
		local.rangeRestored = true;
		const int want = r.rememberedRange;
		if (want >= 0 && want <= 3 && want != mode && !RangeBlocked(r, want))
			c.act.Run("mirv_filmmaker render range %s", kRangeTokens[want]);
	}
	// A refusal stays up until the mode changes.
	if (local.blockedRange >= 0 && mode != local.blockedRangeAt) local.blockedRange = -1;

	const char* summary = Fmt("%s \xC2\xB7 %s", RangeLabel(mode), job.range.c_str());
	if (!Group(c, col, "render.range", T("RANGE"), true, summary)) return;

	const char* labels[kRangeModes];
	for (int i = 0; i < kRangeModes; ++i) labels[i] = RangeLabel(i);
	int pick = mode;
	if (ChoiceRow("mode", col, "", labels, kRangeModes, pick)) {
		if (RangeBlocked(r, pick)) {
			local.blockedRange = pick;
			local.blockedRangeAt = mode;
		} else {
			local.blockedRange = -1;
			c.act.Run("mirv_filmmaker render range %s", kRangeTokens[pick]);
			// Remembered across sessions: the next Render opens on the same choice.
			c.act.Run("mirv_filmmaker settings ui render.range %d", pick);
		}
	}
	if (local.blockedRange >= 0) {
		const bool needsPath = local.blockedRange == 2 || local.blockedRange == 3;
		if (NoticeBanner("rng.blk", col, NoticeTone::Warn, RangeBlockReason(c, local.blockedRange), nullptr,
			needsPath ? T("Path") : nullptr, ButtonKind::Plain) && needsPath)
			NavigateTo(c, "camera.path");
	}

	SpanCard(c, col, job, mode);
	if (!job.ticksOk) {
		const char* why = mode == 4 ? T("No In / Out set. Move the playhead and use Set In and Set Out below.")
			: mode == 0 ? T("Demo bounds unavailable.")
			: mode == 1 ? T("No round markers on the timeline yet.")
			: (RangeBlockReason(c, mode) ? RangeBlockReason(c, mode) : T("Nothing to render in this range."));
		NoteRow(col, why, Ink::Danger);
	}

	// The playhead (tabular digits) and the three actions that act on it.
	Readout(col, T("PLAYHEAD"), Digits(c.m.demo.tick), Ink::Warn, false, true);
	const Rect row = col.Row(Surf().controlH);
	const float gap = S(6.0f);
	const float w = (row.W() - gap * 2.0f) / 3.0f;
	const char* names[3] = { T("Set In"), T("Set Out"), T("Clear") };
	const char* ids[3] = { "setIn", "setOut", "clear" };
	const char* tips[3] = { T("Set the render In flag at the current playhead tick."),
		T("Set the render Out flag just after the current playhead tick."), T("Clear the custom In and Out range.") };
	for (int i = 0; i < 3; ++i) {
		const float x = row.min.x + (w + gap) * (float)i;
		if (Button(ids[i], Rect(x, row.min.y, x + w, row.max.y), names[i], i == 2 ? ButtonKind::Quiet : ButtonKind::Plain,
			i == 2 || c.m.demo.loaded)) {
			if (i == 0) c.act.Run("mirv_filmmaker render in %d", c.m.demo.tick);
			else if (i == 1) c.act.Run("mirv_filmmaker render out %d", c.m.demo.tick + 1);
			else c.act.Run("mirv_filmmaker render clearrange");
		}
		Tooltip(tips[i]);
	}
}

// ------------------------------------------------------------------------------------------- CAMERA

void CameraGroup(PanelCtx& c, Column& col, Local& local) {
	const RenderModel& r = c.m.render;
	const int source = std::clamp(r.cameraSource, 0, kCameraSources - 1);

	// A player has been watched since this demo loaded: picking POV or Third-Person is itself what
	// makes the game switch to the watched player, so once seen it stays reachable.
	if (!c.m.demo.loaded) local.everSpectated = false;
	if (r.avail.spectating) local.everSpectated = true;
	if (local.blockedCamera >= 0 && source != local.blockedCameraAt) local.blockedCamera = -1;

	if (!Group(c, col, "render.camera", T("CAMERA"), true, CameraLabel(source))) return;

	for (int i = 0; i < kCameraSources; ++i) {
		const char* why = CameraBlockReason(c, local, i);
		ImGui::PushID(i);
		if (RadioRow("source", col, CameraLabel(i), CameraSub(r, i, why != nullptr), i == source, why != nullptr)) {
			if (why) {
				local.blockedCamera = i;
				local.blockedCameraAt = source;
			} else {
				local.blockedCamera = -1;
				c.act.Run("mirv_filmmaker render camera %s", kCameraTokens[i]);
			}
		}
		ImGui::PopID();
	}
	if (local.blockedCamera >= 0) {
		const char* why = CameraBlockReason(c, local, local.blockedCamera);
		if (why) {
			const char* jumpLabel = local.blockedCamera == 4 ? T("Path")
				: (local.blockedCamera == 5 ? T("Follow") : nullptr);
			const char* jumpKey = local.blockedCamera == 4 ? "camera.path"
				: (local.blockedCamera == 5 ? "camera.follow" : nullptr);
			if (NoticeBanner("cam.blk", col, NoticeTone::Warn, why, nullptr, jumpLabel, ButtonKind::Plain) && jumpKey)
				NavigateTo(c, jumpKey);
		}
	}

	// Camera Path's own setting, drawn always and live only while it is the source.
	const bool path = source == 4;
	WrapText(col, FontRole::Body, T("If the path is shorter than the range"), path ? Ink::Soft : Fade(Ink::Soft, 0.45f));
	const char* labels[4] = { T("Fail (safe)"), T("Hold first"), T("Hold last"), T("Clamp range") };
	static const char* const tokens[4] = { "fail", "holdfirst", "holdlast", "clamp" };
	int ext = std::clamp(r.extension, 0, 3);
	if (ChoiceRow("extension", col, "", labels, 4, ext, path)) c.act.Run("mirv_filmmaker render extension %s", tokens[ext]);
}

} // namespace RenderParts
} // namespace Ui
} // namespace Filmmaker
