// Render: the render workspace. The Panorama page had three tabs (RANGE & CAMERA, PASSES, OUTPUT) and a
// JOB column; here one section holds all of it:
//
//   list       the queue of shots and this demo's earlier renders (the JOB column's lower half)
//   head       the job's status, with START RENDER / CANCEL RENDER at its right
//   inspector  six sub-tabs (Tabs below), each a group or two or three: Shot, Passes, Matte, HUD, Output
//              and More
//
// The commands are the render handler's (`mirv_filmmaker render ...`, Render/RenderCommand.cpp); the
// groups are in RenderRangeCamera.cpp, RenderPasses.cpp and RenderOutput.cpp, the shared pieces in
// RenderCommon.cpp. Docs/features/filmmaker_render_workspace.md owns what each command does.
//
// Rules kept from the Panorama page: mutually exclusive settings are segmented controls, and a row never
// appears or disappears as a value changes; a control that does not apply is disabled in place.
//
// The shell sends `mirv_filmmaker render open` when this workspace opens and `render close` when it
// closes (the old page did): the feature gates its live camera preview on it.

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

// Session-only state of the groups (which refusal is showing, which field is the answer).
Local g_local;

ImDrawList* DL() { return ImGui::GetWindowDrawList(); }

const char* QueueCamera(const std::string& token) {
	if (token == "current") return T("Current view");
	if (token == "pov") return T("POV");
	if (token == "thirdperson") return T("Third person");
	if (token == "free") return T("Free camera");
	if (token == "path") return T("Camera path");
	if (token == "follow") return T("Follow camera");
	return Fmt("%s", token.c_str());
}

const char* QueueStatus(const std::string& token) {
	if (token == "queued") return T("queued");
	if (token == "rendering") return T("rendering");
	if (token == "completed") return T("done");
	if (token == "failed") return T("failed");
	if (token == "canceled") return T("canceled");
	if (token == "skipped") return T("skipped");
	return Fmt("%s", token.c_str());
}

// "41,900 \xE2\x86\x92 43,100  \xC2\xB7  0:17  \xC2\xB7  2 passes  \xC2\xB7  60 fps MP4": the line under a shot.
const char* ShotLine(const PanelCtx& c, int start, int endExcl, int passes, int fps, const std::string& format) {
	const double tickRate = c.m.demo.tickRate > 0.0 ? c.m.demo.tickRate : 64.0;
	return Fmt("%s \xE2\x86\x92 %s  \xC2\xB7  %s  \xC2\xB7  %s  \xC2\xB7  %d fps %s", Digits(start), Digits(endExcl - 1),
		ClockTicks(endExcl - start, tickRate), Plural(passes, "{0} pass", "{0} passes"), fps, UpperAscii(format.c_str()));
}

// A queue entry or an earlier render: two wrapped lines and one action at the right. actionLabel null
// draws a close icon button instead of a text one; actionW is the width the action needs. Returns true
// when the action was pressed.
bool ShotRow(Column& col, const char* line1, ImU32 color1, const char* line2, bool accentBar, const char* actionLabel,
	float actionW, bool actionEnabled, const char* tip) {
	const float padL = S(10.0f), gap = S(8.0f), padR = S(6.0f);
	const float width = col.Right() - col.Left();
	const float textW = std::max(S(40.0f), width - padL - padR - actionW - gap);
	const char* s1[6];
	const char* e1[6];
	const char* s2[6];
	const char* e2[6];
	const int n1 = WrapLines(FontRole::BodyStrong, line1, textW, s1, e1, 6);
	const int n2 = (line2 && *line2) ? WrapLines(FontRole::Small, line2, textW, s2, e2, 6) : 0;
	const float lh1 = FontDrawSize(FontRole::BodyStrong) * 1.25f;
	const float lh2 = FontDrawSize(FontRole::Small) * 1.3f;
	const float h = (float)n1 * lh1 + (float)n2 * lh2 + S(16.0f);
	const Rect r = col.Row(std::max(44.0f, h / Scale()));
	const float rad = S(Surf().controlRadius);
	DL()->AddRectFilled(r.min, r.max, Wash(0x07), rad);
	if (accentBar) DL()->AddRectFilled(r.min, ImVec2(r.min.x + S(2.0f), r.max.y), Acc().base);
	float y = r.min.y + S(8.0f);
	for (int i = 0; i < n1; ++i) Text(DL(), FontRole::BodyStrong, ImVec2(r.min.x + padL, y + lh1 * (float)i), color1, s1[i], e1[i]);
	y += (float)n1 * lh1;
	for (int i = 0; i < n2; ++i) Text(DL(), FontRole::Small, ImVec2(r.min.x + padL, y + lh2 * (float)i), Ink::Muted, s2[i], e2[i]);

	const float bh = S(Surf().controlH);
	const float cy = r.Center().y;
	const Rect b(r.max.x - padR - actionW, cy - bh * 0.5f, r.max.x - padR, cy + bh * 0.5f);
	bool pressed = false;
	if (actionLabel) {
		pressed = Button("action", b, actionLabel, ButtonKind::Quiet, actionEnabled);
		Tooltip(tip);
	} else {
		pressed = IconButton("action", b, Icon::Close, ButtonKind::Quiet, actionEnabled, tip);
	}
	return pressed;
}

class RenderSection final : public Section {
public:
	Workspace Space() const override { return Workspace::Render; }
	const char* Key() const override { return "render"; }
	const char* Label() const override { return TX("Render"); }
	Icon RailIcon() const override { return Icon::Render; }

	// ------------------------------------------------------------------------------------- list
	bool HasList(PanelCtx&) override { return true; }
	const char* ListNote(PanelCtx& c) override {
		const int n = (int)c.m.render.queue.size();
		return n == 0 ? nullptr : Plural(n, "{0} shot", "{0} shots");
	}

	float ListActionsWidth(PanelCtx&) override { return ButtonWidth(T("+ QUEUE")); }
	void ListActions(PanelCtx& c, const Rect& r) override {
		const RenderModel& m = c.m.render;
		// Not while a job runs or the queue does: a manual start would take the queue's next slot. The
		// queue holds as many shots as it lists (RenderQueue.cpp kMaxShots).
		const bool can = !m.jobActive && !m.queueRunning && (int)m.queue.size() < RenderModel::kQueueMax;
		if (Button("addQueue", r, T("+ QUEUE"), ButtonKind::Plain, can)) c.act.Run("mirv_filmmaker render queue add");
		Tooltip(T("Adds this shot to the queue with every setting on screen now, so you can set up the next one. Render all in the QUEUE list renders them in turn."));
	}

	float List(PanelCtx& c, const Rect& area, float scroll) override {
		const RenderModel& m = c.m.render;
		Column col(area, scroll);

		// QUEUE: shots lined up to render one after another. + QUEUE copies every setting on screen now
		// (the In / Out, the camera with the watched player for a POV and the keys for a Camera Path, the
		// output and the passes), so the next shot can be set up while the first one waits. Each shot
		// lands in its own take folder.
		SubCaption(col, T("QUEUE"));
		if (m.queue.empty())
			NoteRow(col, T("Adds this shot to the queue with every setting on screen now, so you can set up the next one. Render all in the QUEUE list renders them in turn."), Ink::Muted);
		for (size_t i = 0; i < m.queue.size(); ++i) {
			const RenderModel::QueueItem& it = m.queue[i];
			std::string cam = QueueCamera(it.camera);
			if (it.camera == "pov" && !it.player.empty()) cam += "  \xC2\xB7  " + it.player;
			if (it.camera == "path") cam += std::string("  \xC2\xB7  ") + Plural(it.keys, "{0} key", "{0} keys");
			const char* line1 = Fmt("%d.  %s  \xC2\xB7  %s", (int)i + 1, cam.c_str(), QueueStatus(it.status));
			std::string line2 = ShotLine(c, it.start, it.end, it.passes, it.fps, it.format);
			if (!it.note.empty()) line2 += "  \xC2\xB7  " + it.note;
			const bool bad = it.status == "failed" || it.status == "skipped";
			ImGui::PushID((int)i);
			if (ShotRow(col, line1, bad ? Ink::Danger : (it.status == "rendering" ? Acc().base : Ink::Strong), line2.c_str(),
				it.status == "rendering", nullptr, S(28.0f), !m.queueRunning, T("Remove this shot from the queue.")))
				c.act.Run("mirv_filmmaker render queue remove %d", (int)i + 1);
			ImGui::PopID();
		}
		{
			const Rect row = col.Row(Surf().controlH);
			const float gap = S(6.0f);
			const float clearW = ButtonWidth(T("Clear"));
			const float goW = row.W() - clearW - gap;
			if (Button("go", Rect(row.min.x, row.min.y, row.min.x + goW, row.max.y), m.queueRunning ? T("Stop") : T("Render all"),
				ButtonKind::Plain, !m.queue.empty()))
				c.act.Run(m.queueRunning ? "mirv_filmmaker render queue stop" : "mirv_filmmaker render queue start");
			Tooltip(T("Renders every queued shot in turn. While it runs, Stop ends the queue after the current shot."));
			if (Button("clearQueue", Rect(row.max.x - clearW, row.min.y, row.max.x, row.max.y), T("Clear"), ButtonKind::Quiet,
				!m.queueRunning && !m.queue.empty()))
				c.act.Run("mirv_filmmaker render queue clear");
			Tooltip(T("Empties the queue."));
		}

		// PREVIOUS RENDERS: this demo's earlier takes. Use starts the next job from one (the same range,
		// camera, passes, frame rate and format), to re-render a shot with one change, or to add a pass
		// for exactly the same In / Out.
		col.Gap(10.0f);
		SubCaption(col, T("PREVIOUS RENDERS"));
		if (m.takes.empty()) NoteRow(col, T("No earlier renders of this demo yet."), Ink::Faint);
		const float now = (float)ImGui::GetTime();
		const float useW = std::max(ButtonWidth(T("Use")), ButtonWidth(T("Loaded")));
		for (size_t i = 0; i < m.takes.size(); ++i) {
			const RenderModel::Take& t = m.takes[i];
			std::string line1 = WhenText(t.when);
			if (!t.status.empty() && t.status != "completed") line1 += std::string("  \xC2\xB7  ") + QueueStatus(t.status);
			const char* line2 = ShotLine(c, t.start, t.end, t.passes, t.fps, t.format);
			const bool loaded = g_local.useIndex == (int)i && now - g_local.useAt < 1.5f;
			ImGui::PushID(1000 + (int)i);
			if (ShotRow(col, line1.c_str(), Ink::Strong, line2, false, loaded ? T("Loaded") : T("Use"), useW, !m.jobActive,
				T("Start from this take: its range, camera, passes, frame rate and format."))) {
				c.act.Run("mirv_filmmaker render import %d", (int)i);
				g_local.useIndex = (int)i;
				g_local.useAt = now;
			}
			ImGui::PopID();
		}
		return col.Used() + S(8.0f);
	}

	// ------------------------------------------------------------------------------------- head
	void Head(PanelCtx& c, InspectorHead& h) override {
		const JobView job = MakeJobView(c.m);
		m_headTitle = job.status;
		m_headSummary = job.status + "  \xC2\xB7  " + job.range + "  \xC2\xB7  " + job.format;
		h.caption = c.m.render.jobActive ? T("RENDER \xC2\xB7 RUNNING") : T("RENDER");
		h.title = m_headTitle.c_str();
		h.titleNote = nullptr;
		h.summary = m_headSummary.c_str();
	}

	float HeadActionsWidth(PanelCtx&) override { return std::max(ButtonWidth(T("Start render")), ButtonWidth(T("Cancel render"))); }
	void HeadActions(PanelCtx& c, const Rect& r) override {
		const RenderModel& m = c.m.render;
		const JobView job = MakeJobView(c.m);
		const float h = S(Surf().controlH);
		const float y = r.Center().y - h * 0.5f;
		// One button: Start render while idle, Cancel render while a job runs. A refused Start stays
		// greyed with the reason at the top of the panel; Cancel is always clickable.
		if (Button("start", Rect(r.min.x, y, r.max.x, y + h), m.jobActive ? T("Cancel render") : T("Start render"),
			m.jobActive ? ButtonKind::Danger : ButtonKind::Primary, m.jobActive || job.canStart))
			c.act.Run(m.jobActive ? "mirv_filmmaker render cancel" : "mirv_filmmaker render start");
	}

	// ------------------------------------------------------------------------------------- inspector
	int Tabs(PanelCtx&, const InspectorTab*& out) override {
		static const InspectorTab tabs[] = {
			{ TX("Shot"), "render.range render.camera render.job", "RANGE" },
			{ TX("Passes"), "render.passes" },
			{ TX("Matte"), "render.matte render.keying", "Depth;Green-screen sky" },
			{ TX("HUD"), "render.hud render.killfeed", "GAME HUD;crosshair;Kill feed" },
			{ TX("Output"), "render.destination render.picture render.encoding", "codec;Encoder;Bitrate;Quality;Frame rate;MP4;Folder" },
			{ TX("More"), "render.extras render.done render.blender", "After Effects camera;Blood;BLENDER EXPORT;Play a sound" },
		};
		out = tabs;
		return (int)(sizeof(tabs) / sizeof(tabs[0]));
	}

	void Inspector(PanelCtx& c, Column& col) override {
		const JobView job = MakeJobView(c.m);
		// Why Start render is greyed, on every tab: the button is.
		WrapText(col, FontRole::Small, job.problem.c_str(), ToneInk(job.problemTone));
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
		BlenderGroup(c, col);
		// A take with the HUD in it hides the editor, so say how to stop it: where the HUD is picked and in
		// the summary, under the rows, so picking a HUD moves nothing.
		const bool hides = c.m.render.pass.hud != 0 || c.m.render.pass.killFeed;
		if (hides && (GroupOnTab("render.hud") || GroupOnTab("render.job")))
			WrapText(col, FontRole::Small, T("The editor hides while this records. Press Esc to cancel."), Ink::Warn);
	}

	// ------------------------------------------------------------------------------------- status
	void Status(PanelCtx& c, StatusLine& s) override {
		const RenderModel& m = c.m.render;
		const JobView job = MakeJobView(c.m);
		m_statusTitle = job.status;
		m_statusDetail = job.range + "  \xC2\xB7  " + job.framesText;
		m_badge = m.jobActive ? Fmt("%d%%", m.prog.percent) : "";
		s.mode = m.jobActive ? T("RENDER \xC2\xB7 RUNNING") : T("RENDER");
		s.badge = m.jobActive ? m_badge.c_str() : nullptr;
		s.headline = m_statusTitle.c_str();
		s.headlineNote = nullptr;
		s.detail = m_statusDetail.c_str();
	}

private:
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
