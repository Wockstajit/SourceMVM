// Render: the render workspace. One section holds the queue, earlier takes, persistent pre-flight /
// progress / closure strip, and seven sub-tabs: Shot, Passes, Matte, HUD, Output, BLENDER EXPORT, More.
//
// The commands are the render handler's (`mirv_filmmaker render ...`, Render/RenderCommand.cpp); the
// groups are in RenderRangeCamera.cpp, RenderPasses.cpp, RenderOutput.cpp and RenderBlender.cpp, the
// shared pieces in RenderCommon.cpp. Docs/features/filmmaker_render_workspace.md owns what each command does.
//
// The shell sends `mirv_filmmaker render open` when this workspace opens and `render close` when it
// closes: the feature gates its live camera preview and encoder probe on it.

#include "RenderCommon.h"

#include "../UiFonts.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace Filmmaker {
namespace Ui {

using namespace RenderParts;

namespace {

// Session-only state of the groups (never persisted in ShellState).
Local g_local;

ImDrawList* DL() { return ImGui::GetWindowDrawList(); }

const char* QueueCamera(const std::string& token) {
	if (token == "current") return T("Current view");
	if (token == "pov") return T("POV");
	if (token == "thirdperson") return T("Third person");
	if (token == "free") return T("Free camera");
	if (token == "path") return T("Camera path");
	if (token == "follow") return T("Follow camera");
	return HumanizeToken(token.c_str());
}

const char* QueueStatus(const std::string& token) {
	if (token == "queued") return T("queued");
	if (token == "rendering") return T("rendering");
	if (token == "completed") return T("done");
	if (token == "failed") return T("failed");
	if (token == "canceled") return T("canceled");
	if (token == "skipped") return T("skipped");
	return HumanizeToken(token.c_str());
}

// "41,900 -> 43,100  ·  0:17  ·  2 passes  ·  60 fps MP4": the tabular line under a shot.
const char* ShotLine(const PanelCtx& c, int start, int endExcl, int passes, int fps, const std::string& format) {
	const double tickRate = c.m.demo.tickRate > 0.0 ? c.m.demo.tickRate : 64.0;
	return Fmt("%s \xE2\x86\x92 %s  \xC2\xB7  %s  \xC2\xB7  %s  \xC2\xB7  %d fps %s", Digits(start), Digits(endExcl - 1),
		ClockTicks(endExcl - start, tickRate), Plural(passes, "{0} pass", "{0} passes"), fps, UpperAscii(format.c_str()));
}

// A queue entry or an earlier render: two wrapped lines, optional folder open button, and one action
// at the right. actionLabel null draws a close icon button instead of a text one.
struct ShotRowResult {
	bool primary = false;
	bool openFolder = false;
};

ShotRowResult ShotRow(Column& col, const char* line1, ImU32 color1, const char* line2, bool accentBar,
	const char* actionLabel, float actionW, bool actionEnabled, const char* tip, bool showOpenBtn = false,
	const char* openTip = nullptr) {
	const Surface& s = Surf();
	const float padL = S(10.0f), gap = S(6.0f), padR = S(6.0f);
	const float bh = S(s.controlH);
	const float openW = showOpenBtn ? bh : 0.0f;
	const float actionsTotalW = actionW + (showOpenBtn ? openW + gap : 0.0f);
	const float width = col.Right() - col.Left();
	const float textW = std::max(S(40.0f), width - padL - padR - actionsTotalW - gap);
	const char* s1[6];
	const char* e1[6];
	const char* s2[6];
	const char* e2[6];
	const int n1 = WrapLines(FontRole::BodyStrong, line1, textW, s1, e1, 6);
	const int n2 = (line2 && *line2) ? WrapLines(FontRole::NumSmall, line2, textW, s2, e2, 6) : 0;
	const float lh1 = FontDrawSize(FontRole::BodyStrong) * 1.25f;
	const float lh2 = FontDrawSize(FontRole::NumSmall) * 1.3f;
	const float h = (float)n1 * lh1 + (float)n2 * lh2 + S(16.0f);
	const Rect r = col.Row(std::max(46.0f, h / Scale()));
	const float rad = S(s.cardRadius);
	SurfaceBox(DL(), r, rad);
	if (accentBar) {
		const float bw = S(2.5f);
		DL()->AddRectFilled(ImVec2(r.min.x, r.min.y + S(4.0f)), ImVec2(r.min.x + bw, r.max.y - S(4.0f)), Acc().base, bw * 0.5f);
	}
	float y = r.min.y + S(8.0f);
	for (int i = 0; i < n1; ++i) Text(DL(), FontRole::BodyStrong, ImVec2(r.min.x + padL, y + lh1 * (float)i), color1, s1[i], e1[i]);
	y += (float)n1 * lh1;
	for (int i = 0; i < n2; ++i) Text(DL(), FontRole::NumSmall, ImVec2(r.min.x + padL, y + lh2 * (float)i), Ink::Muted, s2[i], e2[i]);

	ShotRowResult out;
	const float cy = r.Center().y;
	float rightX = r.max.x - padR;
	const Rect b(rightX - actionW, cy - bh * 0.5f, rightX, cy + bh * 0.5f);
	if (actionLabel) {
		out.primary = Button("action", b, actionLabel, ButtonKind::Quiet, actionEnabled);
		Tooltip(tip);
	} else {
		out.primary = IconButton("action", b, Icon::Close, ButtonKind::Quiet, actionEnabled, tip);
	}
	if (showOpenBtn) {
		rightX = b.min.x - gap;
		const Rect ob(rightX - openW, cy - bh * 0.5f, rightX, cy + bh * 0.5f);
		out.openFolder = IconButton("openTake", ob, Icon::Folder, ButtonKind::Quiet, true,
			openTip && *openTip ? openTip : T("Open folder"));
	}
	return out;
}

// Persistent top strip visible across all Render sub-tabs: shows determinate active progress + ETA,
// failure / blocker notices with 1-click fix jumps, completed-take Peak-End closure with Open/Copy,
// or compact idle Pre-Flight summary (range, fps, passes, output path).
void TopSummaryStrip(PanelCtx& c, Column& col, const JobView& job, bool onBlenderTab) {
	const RenderModel& m = c.m.render;
	const Surface& s = Surf();
	const double now = ImGui::GetTime();

	// ---- 1. Active native render job: determinate progress + multi-pass + ETA across EVERY tab.
	if (m.jobActive) {
		const RenderModel::Progress& pg = m.prog;
		const float done = pg.framesTotal > 0
			? (float)pg.framesDone / (float)pg.framesTotal
			: (float)std::clamp(pg.percent, 0, 100) / 100.0f;
		std::string detail = pg.phase.empty() ? std::string(T("Rendering")) : pg.phase;
		if (pg.framesTotal > 0)
			detail += std::string("  \xC2\xB7  ") + TF("frame {0} / {1}", pg.framesDone, pg.framesTotal);
		if (pg.rendersPerFrame > 1) {
			if (pg.physicalTotal > 0)
				detail += Fmt("  \xC2\xB7  %d/%d", pg.physicalDone, pg.physicalTotal);
			else
				detail += std::string("  \xC2\xB7  ") + TF("{0} outputs, {1} renders/frame", pg.passes, pg.rendersPerFrame);
		}
		detail += std::string("  \xC2\xB7  ") + TF("tick {0}", pg.curTick);

		std::string etaLine;
		if (g_local.jobStartTime > 0.0 && pg.framesDone >= 2 && pg.framesTotal > pg.framesDone) {
			const double elapsed = now - g_local.jobStartTime;
			if (elapsed >= 1.0) {
				const double frac = (double)pg.framesDone / (double)pg.framesTotal;
				const double eta = elapsed * (1.0 - frac) / std::max(0.001, frac);
				etaLine = TF("render ~{0} left", Duration(eta));
			}
		}

		const float colW = col.Right() - col.Left();
		const float pad = S(10.0f);
		const char* ds[4];
		const char* de[4];
		const int dn = WrapLines(FontRole::NumSmall, detail.c_str(), std::max(S(60.0f), colW - pad * 2.0f), ds, de, 4);
		const float lh = FontDrawSize(FontRole::NumSmall) * 1.28f;
		const float cardH = pad * 2.0f + S(20.0f) + S(4.0f) + (float)dn * lh + (etaLine.empty() ? 0.0f : lh + S(2.0f));
		const Rect card = col.Take(cardH / Scale());
		col.Gap(Metric::SpaceSm);
		SurfaceBox(DL(), card);
		const float bw = S(3.0f);
		DL()->AddRectFilled(ImVec2(card.min.x, card.min.y + S(4.0f)), ImVec2(card.min.x + bw, card.max.y - S(4.0f)),
			g_local.cancelRequested ? Ink::Warn : PrimaryAccent().base, bw * 0.5f);

		const float pctW = TextSize(FontRole::Num, "100%").x + S(8.0f);
		const float th = S(6.0f);
		const float barY = card.min.y + pad + S(10.0f);
		const Rect track(card.min.x + pad, barY - th * 0.5f, card.max.x - pad - pctW, barY + th * 0.5f);
		DL()->AddRectFilled(track.min, track.max, s.track, th * 0.5f);
		const float f = std::clamp(done, 0.0f, 1.0f);
		if (f > 0.0f)
			DL()->AddRectFilled(track.min, ImVec2(track.min.x + track.W() * f, track.max.y),
				g_local.cancelRequested ? Ink::Warn : PrimaryAccent().base, th * 0.5f);
		TabularTextIn(DL(), FontRole::Num, Rect(track.max.x, card.min.y + pad, card.max.x - pad, card.min.y + pad + S(20.0f)),
			Ink::Strong, Fmt("%d%%", std::clamp(pg.percent, 0, 100)), 1.0f);

		float y = card.min.y + pad + S(24.0f);
		for (int i = 0; i < dn; ++i, y += lh)
			Text(DL(), FontRole::NumSmall, ImVec2(card.min.x + pad, y), Ink::Soft, ds[i], de[i]);
		if (!etaLine.empty())
			Text(DL(), FontRole::NumSmall, ImVec2(card.min.x + pad, y + S(2.0f)), Ink::Muted, etaLine.c_str());

		if (job.hidesEditor)
			NoteRow(col, T("The editor hides while this records. Press Esc to cancel."), Ink::Warn);
		return;
	}

	// ---- 2. Active Blender export while viewing another tab: keep progress & jump visible.
	if (m.blender.running) {
		if (!onBlenderTab) {
			if (NoticeBanner("bl.active", col, NoticeTone::Info, job.status.c_str(),
				m.blender.phase.c_str(), T("BLENDER EXPORT"), ButtonKind::Plain))
				ShowGroup(c, "render.blender");
		}
		return;
	}

	// On the dedicated BLENDER EXPORT tab, BlenderGroup owns its own above-the-fold pre-flight strip.
	if (onBlenderTab) return;

	// ---- 3. Failed last render: keep all settings intact and surface full error prominently.
	if (m.sessionState == 12 && !m.prog.lastError.empty()) {
		NoticeBanner("render.fail", col, NoticeTone::Danger, T("Render FAILED"), m.prog.lastError.c_str());
	}

	// ---- 4. Completed last render: 4-part Peak-End Closure with 1-click Open folder & Copy path.
	if (m.sessionState == 11 && m.prog.framesDone > 0 && !m.prog.takeDir.empty()) {
		const std::string doneText = TF("Last render: {0} frame(s) \xE2\x86\x92 {1}.",
			Str(m.prog.framesDone), TailPath(m.prog.takeDir, 37).c_str());
		const float colW = col.Right() - col.Left();
		const float pad = S(10.0f), gap = S(6.0f);
		const float copyW = CopyButtonWidth(T("Copy"), T("Done"));
		const float openW = m.openPath ? ButtonWidth(T("Open folder")) : 0.0f;
		const char* ls[4];
		const char* le[4];
		const int ln = WrapLines(FontRole::Small, doneText.c_str(), std::max(S(60.0f), colW - pad * 2.0f), ls, le, 4);
		const float lh = FontDrawSize(FontRole::Small) * 1.28f;
		const float bh = S(s.controlH);
		const float boxH = pad * 2.0f + (float)ln * lh + S(8.0f) + bh;
		const Rect box = col.Take(boxH / Scale());
		col.Gap(Metric::SpaceSm);
		const float rad = S(s.cardRadius);
		DL()->AddRectFilled(box.min, box.max, Ink::OkTint, rad);
		DL()->AddRect(box.min, box.max, Fade(Ink::Ok, 0.45f), rad, 0, 1.0f);
		const float bw = S(3.0f);
		DL()->AddRectFilled(ImVec2(box.min.x, box.min.y + S(4.0f)), ImVec2(box.min.x + bw, box.max.y - S(4.0f)), Ink::Ok, bw * 0.5f);
		float y = box.min.y + pad;
		for (int i = 0; i < ln; ++i, y += lh)
			Text(DL(), FontRole::Small, ImVec2(box.min.x + pad, y), Ink::Strong, ls[i], le[i]);
		if (ImGui::IsMouseHoveringRect(box.min, ImVec2(box.max.x, y)))
			ImGui::SetTooltip("%s", m.prog.takeDir.c_str());
		y += S(8.0f);
		float x = box.min.x + pad;
		if (m.openPath) {
			if (Button("done.open", Rect(x, y, x + openW, y + bh), T("Open folder"), ButtonKind::Plain))
				m.openPath(m.prog.takeDir.c_str());
			x += openW + gap;
		}
		CopyButton("done.copy", Rect(x, y, x + copyW, y + bh), T("Copy"), T("Done"),
			m.prog.takeDir.c_str(), ButtonKind::Quiet, true);
	}

	// ---- 5. Blocking pre-flight errors with 1-click jump to the fixing group.
	if (!job.canStart) {
		const char* fixLabel = nullptr;
		const char* fixGroup = nullptr;
		if (job.rangeBad) { fixLabel = T("RANGE"); fixGroup = "render.range"; }
		else if (job.folderBad) { fixLabel = T("Folder"); fixGroup = "render.destination"; }
		else if (job.passesBad) { fixLabel = T("Passes"); fixGroup = "render.passes"; }
		else if (job.formatBad) { fixLabel = T("Output"); fixGroup = "render.destination"; }
		else if (job.missingMattePick) { fixLabel = T("Matte"); fixGroup = "render.matte"; }
		if (NoticeBanner("render.block", col, NoticeTone::Danger, job.status.c_str(), job.problem.c_str(),
			fixLabel, ButtonKind::Plain) && fixGroup) {
			ShowGroup(c, fixGroup);
		}
		return;
	}

	// ---- 6. Compact cross-tab Pre-Flight Card (range · fps · passes · output path w/ Open & Copy).
	{
		const float pad = S(9.0f), gap = S(5.0f);
		const float bh = S(24.0f);
		const float lh = FontDrawSize(FontRole::NumSmall) * 1.25f;
		const float cardH = pad * 2.0f + lh + S(6.0f) + bh;
		const Rect card = col.Take(cardH / Scale());
		col.Gap(Metric::SpaceSm);
		SurfaceBox(DL(), card);

		const int passCount = (int)m.pass.list.size();
		const std::string line1 = Fmt("%s  \xC2\xB7  %d fps %s  \xC2\xB7  %s",
			job.range.c_str(), m.out.fps, UpperAscii(m.out.format.c_str()),
			Plural(passCount, "{0} pass", "{0} passes"));
		char cut1[256];
		const float innerW = card.W() - pad * 2.0f;
		const char* shown1 = Ellipsize(FontRole::NumSmall, line1.c_str(), innerW, cut1, sizeof(cut1));
		Text(DL(), FontRole::NumSmall, ImVec2(card.min.x + pad, card.min.y + pad), Ink::Strong, shown1);
		if (ImGui::IsMouseHoveringRect(card.min, ImVec2(card.max.x, card.min.y + pad + lh)))
			ImGui::SetTooltip("%s  \xC2\xB7  %s  \xC2\xB7  %s", job.length.c_str(), job.camera.c_str(), job.format.c_str());

		const float y2 = card.min.y + pad + lh + S(6.0f);
		const float copyW = CopyButtonWidth(T("Copy"), T("Done"));
		const float openW = m.openPath ? bh : 0.0f;
		const float actW = copyW + (openW > 0.0f ? openW + gap : 0.0f);
		const Rect pathR(card.min.x + pad, y2, std::max(card.min.x + pad + S(40.0f), card.max.x - pad - actW - gap), y2 + bh);
		char cutPath[512];
		const char* shownPath = EllipsizeMiddle(FontRole::Small, job.folder.c_str(), pathR.W(), cutPath, sizeof(cutPath));
		TextIn(DL(), FontRole::Small, pathR, job.folderMissingDir ? Ink::Warn : Ink::Muted, shownPath, 0.0f);
		if (!m.out.folder.empty() && ImGui::IsMouseHoveringRect(pathR.min, pathR.max))
			ImGui::SetTooltip("%s", m.out.folder.c_str());

		float x = card.max.x - pad - actW;
		if (openW > 0.0f) {
			if (IconButton("pf.open", Rect(x, y2, x + openW, y2 + bh), Icon::Folder, ButtonKind::Quiet,
				!m.out.folder.empty(), T("Open folder")))
				m.openPath(m.out.folder.c_str());
			x += openW + gap;
		}
		CopyButton("pf.copy", Rect(x, y2, card.max.x - pad, y2 + bh), T("Copy"), T("Done"),
			m.out.folder.empty() ? nullptr : m.out.folder.c_str(), ButtonKind::Quiet, !m.out.folder.empty());
	}

	if (job.folderMissingDir) {
		if (NoticeBanner("pf.mkdir", col, NoticeTone::Warn, T("No folder"), m.out.folder.c_str(),
			T("Choose folder\xE2\x80\xA6"), ButtonKind::Plain))
			c.act.Run("mirv_filmmaker render output folder");
	} else if (m.warnCount > 0) {
		NoticeBanner("pf.warn", col, NoticeTone::Warn, TF("{0} warning(s). The render can still start.", m.warnCount));
	}
	if (job.hidesEditor)
		NoteRow(col, T("The editor hides while this records. Press Esc to cancel."), Ink::Warn);
}

class RenderSection final : public Section {
public:
	Workspace Space() const override { return Workspace::Render; }
	const char* Key() const override { return "render"; }
	const char* Label() const override { return TX("Render"); }
	Icon RailIcon() const override { return Icon::Render; }

	bool Escape(PanelCtx&) override {
		if (g_local.queueClearArmed) {
			g_local.queueClearArmed = false;
			return true;
		}
		return false;
	}

	void Leave(PanelCtx&) override {
		g_local.queueClearArmed = false;
		g_local.fpsError.clear();
		g_local.bitrateError.clear();
	}

	// ------------------------------------------------------------------------------------- list
	bool HasList(PanelCtx&) override { return true; }
	const char* ListNote(PanelCtx& c) override {
		const int n = (int)c.m.render.queue.size();
		return n == 0 ? nullptr : Plural(n, "{0} shot", "{0} shots");
	}

	float ListActionsWidth(PanelCtx&) override { return ButtonWidth(T("+ QUEUE")); }
	void ListActions(PanelCtx& c, const Rect& r) override {
		const RenderModel& m = c.m.render;
		const JobView job = MakeJobView(c.m);
		// Gate on valid shot (range, passes, selected-player pick, and queue capacity) so + QUEUE
		// never acts as a dead button silently rejected by RenderQueue.cpp.
		const bool can = !m.jobActive && !m.queueRunning && !m.blender.running
			&& !job.queueFull && job.ticksOk && !job.passesBad && !job.missingMattePick;
		if (Button("addQueue", r, T("+ QUEUE"), ButtonKind::Plain, can)) c.act.Run("mirv_filmmaker render queue add");
		const char* tip = can
			? T("Adds this shot to the queue with every setting on screen now, so you can set up the next one. Render all in the QUEUE list renders them in turn.")
			: (job.missingMattePick ? T("None picked")
				: (!job.problem.empty() ? job.problem.c_str()
					: T("Adds this shot to the queue with every setting on screen now, so you can set up the next one. Render all in the QUEUE list renders them in turn.")));
		Tooltip(tip);
	}

	float List(PanelCtx& c, const Rect& area, float scroll) override {
		const RenderModel& m = c.m.render;
		const JobView job = MakeJobView(c.m);
		Column col(area, scroll);

		// Auto-disarm queue Clear confirmation after 4 seconds or if the queue shrank.
		const double nowD = ImGui::GetTime();
		if (g_local.queueClearArmed && (m.queue.size() < 2 || m.queueRunning || nowD - g_local.queueClearArmedAt > 4.0))
			g_local.queueClearArmed = false;

		SubCaption(col, T("QUEUE"));
		if (m.queue.empty()) {
			NoteRow(col, T("Adds this shot to the queue with every setting on screen now, so you can set up the next one. Render all in the QUEUE list renders them in turn."), Ink::Muted);
		} else {
			bool hasPending = false;
			for (size_t i = 0; i < m.queue.size(); ++i) {
				const RenderModel::QueueItem& it = m.queue[i];
				if (it.status != "completed") hasPending = true;
				std::string cam = QueueCamera(it.camera);
				if (it.camera == "pov" && !it.player.empty()) cam += "  \xC2\xB7  " + it.player;
				if (it.camera == "path") cam += std::string("  \xC2\xB7  ") + Plural(it.keys, "{0} key", "{0} keys");
				const char* line1 = Fmt("%d.  %s  \xC2\xB7  %s", (int)i + 1, cam.c_str(), QueueStatus(it.status));
				std::string line2 = ShotLine(c, it.start, it.end, it.passes, it.fps, it.format);
				if (!it.note.empty()) line2 += "  \xC2\xB7  " + it.note;
				const bool bad = it.status == "failed" || it.status == "skipped";
				ImGui::PushID((int)i);
				if (ShotRow(col, line1, bad ? Ink::Danger : (it.status == "rendering" ? Acc().base : Ink::Strong), line2.c_str(),
					it.status == "rendering", nullptr, S(28.0f), !m.queueRunning, T("Remove this shot from the queue.")).primary)
					c.act.Run("mirv_filmmaker render queue remove %d", (int)i + 1);
				ImGui::PopID();
			}
			const Rect row = col.Row(Surf().controlH);
			const float gap = S(6.0f);
			if (g_local.queueClearArmed) {
				const float cancelW = ButtonWidth(T("Cancel"));
				const float confirmW = row.W() - cancelW - gap;
				if (Button("clearConfirm", Rect(row.min.x, row.min.y, row.min.x + confirmW, row.max.y),
					T("Clear all"), ButtonKind::DangerFill, !m.queueRunning)) {
					g_local.queueClearArmed = false;
					c.act.Run("mirv_filmmaker render queue clear");
				}
				Tooltip(T("Empties the queue."));
				if (Button("clearCancel", Rect(row.max.x - cancelW, row.min.y, row.max.x, row.max.y),
					T("Cancel"), ButtonKind::Quiet, true))
					g_local.queueClearArmed = false;
			} else {
				const float clearW = ButtonWidth(T("Clear"));
				const float goW = row.W() - clearW - gap;
				const bool canGo = m.queueRunning || (!m.jobActive && !m.blender.running && !job.folderBad && hasPending);
				if (Button("go", Rect(row.min.x, row.min.y, row.min.x + goW, row.max.y), m.queueRunning ? T("Stop") : T("Render all"),
					m.queueRunning ? ButtonKind::Danger : ButtonKind::Plain, canGo))
					c.act.Run(m.queueRunning ? "mirv_filmmaker render queue stop" : "mirv_filmmaker render queue start");
				Tooltip(T("Renders every queued shot in turn. While it runs, Stop ends the queue after the current shot."));
				if (Button("clearQueue", Rect(row.max.x - clearW, row.min.y, row.max.x, row.max.y), T("Clear"), ButtonKind::Danger,
					!m.queueRunning)) {
					if (m.queue.size() >= 2) {
						g_local.queueClearArmed = true;
						g_local.queueClearArmedAt = nowD;
					} else {
						c.act.Run("mirv_filmmaker render queue clear");
					}
				}
				Tooltip(T("Empties the queue."));
			}
		}

		// PREVIOUS RENDERS: this demo's earlier takes, with 1-click Use and Open folder.
		col.Gap(Metric::SpaceMd);
		SubCaption(col, T("PREVIOUS RENDERS"));
		if (m.takes.empty()) NoteRow(col, T("No earlier renders of this demo yet."), Ink::Faint);
		const float now = (float)nowD;
		const float useW = std::max(ButtonWidth(T("Use")), ButtonWidth(T("Loaded")));
		for (size_t i = 0; i < m.takes.size(); ++i) {
			const RenderModel::Take& t = m.takes[i];
			std::string line1 = WhenText(t.when);
			if (!t.camera.empty()) line1 += std::string("  \xC2\xB7  ") + QueueCamera(t.camera);
			if (!t.status.empty() && t.status != "completed") line1 += std::string("  \xC2\xB7  ") + QueueStatus(t.status);
			const char* line2 = ShotLine(c, t.start, t.end, t.passes, t.fps, t.format);
			const bool loaded = g_local.useIndex == (int)i && now - g_local.useAt < 1.5f;
			const std::string takePath = (!t.name.empty() && !m.out.folder.empty())
				? JoinPath(m.out.folder, t.name) : std::string();
			const bool canOpen = !takePath.empty() && m.openPath != nullptr;
			ImGui::PushID(1000 + (int)i);
			const ShotRowResult res = ShotRow(col, line1.c_str(), Ink::Strong, line2, false,
				loaded ? T("Loaded") : T("Use"), useW, !m.jobActive,
				T("Start from this take: its range, camera, passes, frame rate and format."),
				canOpen, canOpen ? takePath.c_str() : nullptr);
			if (res.primary) {
				c.act.Run("mirv_filmmaker render import %d", (int)i);
				g_local.useIndex = (int)i;
				g_local.useAt = now;
			}
			if (res.openFolder && canOpen) m.openPath(takePath.c_str());
			ImGui::PopID();
		}
		return col.Used() + S(8.0f);
	}

	// ------------------------------------------------------------------------------------- head
	void Head(PanelCtx& c, InspectorHead& h) override {
		const RenderModel& m = c.m.render;
		const JobView job = MakeJobView(c.m);
		m_headTitle = job.status;
		m_headSummary = m.blender.running && !m.jobActive
			? m.blender.phase
			: (job.status + "  \xC2\xB7  " + job.range + "  \xC2\xB7  " + job.format);
		h.caption = m.jobActive ? T("RENDER \xC2\xB7 RUNNING")
			: (m.blender.running ? T("BLENDER EXPORT") : T("RENDER"));
		h.title = m_headTitle.c_str();
		h.titleNote = nullptr;
		h.summary = m_headSummary.c_str();
	}

	float HeadActionsWidth(PanelCtx& c) override {
		const RenderModel& m = c.m.render;
		if (!m.jobActive && m.blender.running) return ButtonWidth(T("Cancel Blender export"));
		return std::max(ButtonWidth(T("Start render")), ButtonWidth(T("Cancel render")));
	}

	void HeadActions(PanelCtx& c, const Rect& r) override {
		const RenderModel& m = c.m.render;
		const JobView job = MakeJobView(c.m);
		const double now = ImGui::GetTime();
		if (m.jobActive) {
			if (g_local.jobStartTime < 0.0) g_local.jobStartTime = now;
		} else {
			g_local.jobStartTime = -1.0;
			g_local.cancelRequested = false;
		}
		if (m.blender.running) {
			if (g_local.blenderStartTime < 0.0) g_local.blenderStartTime = now;
		} else {
			g_local.blenderStartTime = -1.0;
			g_local.blenderCancelRequested = false;
		}

		const float h = S(Surf().controlH);
		const float y = r.Center().y - h * 0.5f;
		const Rect br(r.min.x, y, r.max.x, y + h);
		if (m.jobActive) {
			if (Button("start", br, T("Cancel render"),
				g_local.cancelRequested ? ButtonKind::Danger : ButtonKind::DangerFill, !g_local.cancelRequested)) {
				g_local.cancelRequested = true;
				c.act.Run("mirv_filmmaker render cancel");
			}
			Tooltip(job.hidesEditor ? T("The editor hides while this records. Press Esc to cancel.") : job.problem.c_str());
		} else if (m.blender.running) {
			if (Button("start", br, T("Cancel Blender export"),
				g_local.blenderCancelRequested ? ButtonKind::Danger : ButtonKind::DangerFill, !g_local.blenderCancelRequested)) {
				g_local.blenderCancelRequested = true;
				c.act.Run("mirv_filmmaker render blender cancel");
			}
			Tooltip(m.blender.phase.c_str());
		} else {
			// Single unmistakable Primary CTA (SourceMVM Gold) on render tabs; yield Primary on BLENDER EXPORT tab.
			const ButtonKind kind = m_onBlenderTab ? ButtonKind::Plain : ButtonKind::Primary;
			if (Button("start", br, T("Start render"), kind, job.canStart))
				c.act.Run("mirv_filmmaker render start");
			if (!job.canStart && !job.problem.empty()) Tooltip(job.problem.c_str());
			else Tooltip(Fmt("%s  \xC2\xB7  %s  \xC2\xB7  %s", job.range.c_str(), job.framesText.c_str(), job.format.c_str()));
		}
	}

	// ------------------------------------------------------------------------------------- inspector
	int Tabs(PanelCtx&, const InspectorTab*& out) override {
		static const InspectorTab tabs[] = {
			{ TX("Shot"), "render.range render.camera render.job", "RANGE" },
			{ TX("Passes"), "render.passes" },
			{ TX("Matte"), "render.matte render.keying", "Depth;Green-screen sky" },
			{ TX("HUD"), "render.hud render.killfeed", "GAME HUD;crosshair;Kill feed" },
			{ TX("Output"), "render.destination render.picture render.encoding", "codec;Encoder;Bitrate;Quality;Frame rate;MP4;Folder" },
			{ TX("BLENDER EXPORT"), "render.blender", "BLENDER EXPORT" },
			{ TX("More"), "render.extras render.done", "After Effects camera;Blood;Play a sound" },
		};
		out = tabs;
		return (int)(sizeof(tabs) / sizeof(tabs[0]));
	}

	void Inspector(PanelCtx& c, Column& col) override {
		const JobView job = MakeJobView(c.m);
		m_onBlenderTab = GroupOnTab("render.blender");

		TopSummaryStrip(c, col, job, m_onBlenderTab);

		RangeGroup(c, col, g_local, job);
		CameraGroup(c, col, g_local);
		JobGroup(c, col, job);
		PassesGroup(c, col, g_local);
		HudGroup(c, col);
		MatteGroup(c, col);
		KeyingGroup(c, col);
		DestinationGroup(c, col);
		PictureGroup(c, col, g_local);
		EncodingGroup(c, col, g_local);
		ExtrasGroup(c, col);
		KillFeedGroup(c, col);
		WhenEndsGroup(c, col, g_local);
		BlenderGroup(c, col, g_local);
	}

	// ------------------------------------------------------------------------------------- status
	void Status(PanelCtx& c, StatusLine& s) override {
		const RenderModel& m = c.m.render;
		const JobView job = MakeJobView(c.m);
		m_statusTitle = job.status;
		m_statusDetail = (!m.jobActive && m.blender.running)
			? m.blender.phase
			: (job.range + "  \xC2\xB7  " + job.framesText);
		m_badge = m.jobActive ? Fmt("%d%%", m.prog.percent)
			: (m.blender.running ? Fmt("%d%%", std::clamp(m.blender.percent, 0, 100)) : "");
		s.mode = m.jobActive ? T("RENDER \xC2\xB7 RUNNING")
			: (m.blender.running ? T("BLENDER EXPORT") : T("RENDER"));
		s.badge = (m.jobActive || m.blender.running) ? m_badge.c_str() : nullptr;
		s.headline = m_statusTitle.c_str();
		s.headlineNote = nullptr;
		s.detail = m_statusDetail.c_str();
	}

private:
	bool m_onBlenderTab = false;
	// Text the head and the status line hand to the shell stays valid until the next call.
	std::string m_headTitle, m_headSummary, m_statusTitle, m_statusDetail, m_badge;
};

} // namespace

Section* MakeRenderSection() {
	static RenderSection s;
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
