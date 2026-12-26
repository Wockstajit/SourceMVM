// The player model card and the rows' small players: see UiModelStage.h.

#include "UiModelStage.h"

#include "UiText.h"
#include "UiTheme.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>

namespace Filmmaker {
namespace Ui {

namespace {

StageHost g_host;

Rect ClipRect(ImDrawList* dl) {
	const ImVec2 a = dl->GetClipRectMin(), b = dl->GetClipRectMax();
	return Rect(a.x, a.y, b.x, b.y);
}

bool Overlap(const Rect& a, const Rect& b) { return a.min.x < b.max.x && b.min.x < a.max.x && a.min.y < b.max.y && b.min.y < a.max.y; }

} // namespace

void SetStageHost(const StageHost& host) { g_host = host; }

void ModelStageCard(const char* id, Column& col, const StageClip& clip, float stageH) {
	const bool has = clip.id && *clip.id;
	const float nameLH = TextSize(FontRole::BodyBold, "Ag").y, metaLH = TextSize(FontRole::Small, "Ag").y;
	const Rect r = col.Take(stageH + (nameLH + metaLH) / Scale() + 18.0f);
	col.Gap(Metric::RowGap + 4.0f);
	const Rect stage(r.min.x, r.min.y, r.max.x, r.min.y + S(stageH));
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const Surface& s = Surf();
	const float rad = S(s.controlRadius);
	dl->AddRectFilled(r.min, r.max, s.field, rad);

	// Turning it: a drag sideways, kept while the panel is up.
	const ImGuiID iid = ImGui::GetID(id);
	ImGui::ItemAdd(ImRect(stage.min, stage.max), iid);
	bool hot = false, held = false;
	if (has) ImGui::ButtonBehavior(ImRect(stage.min, stage.max), iid, &hot, &held);
	float* turn = ImGui::GetStateStorage()->GetFloatRef(iid, 0.0f);
	if (held) *turn = std::fmod(*turn + ImGui::GetIO().MouseDelta.x * 0.6f / std::max(0.5f, Scale()), 360.0f);
	if (hot || held) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);

	if (!has) {
		dl->AddRect(r.min, r.max, s.fieldLine, rad, 0, 1.0f);
		TextIn(dl, FontRole::Small, r, Ink::Faint, clip.empty, 0.5f);
		return;
	}

	StageRequest q;
	q.rect = stage;
	q.within = ClipRect(dl);
	q.clip = &clip;
	q.turn = *turn;
	q.live = true;
	q.dl = dl;
	const StageReply reply = g_host.stage ? g_host.stage(q) : StageReply();
	if (reply.texture) {
		const ImVec2 mid = stage.Center(), half(reply.size.x * 0.5f, reply.size.y * 0.5f);
		dl->PushClipRect(stage.min, stage.max, true);
		dl->AddRectFilled(stage.min, stage.max, Rgb(0x11151b), rad, ImDrawFlags_RoundCornersTop);
		dl->AddImageRounded((ImTextureID)reply.texture, ImVec2(mid.x - half.x, mid.y - half.y), ImVec2(mid.x + half.x, mid.y + half.y),
			reply.uv0, reply.uv1, IM_COL32_WHITE, rad, ImDrawFlags_RoundCornersTop);
		dl->PopClipRect();
	} else if (!reply.drawn) {
		TextIn(dl, FontRole::Small, stage, Ink::Faint, T("Loading the player model\xE2\x80\xA6"), 0.5f);
	}
	dl->AddRect(r.min, r.max, s.fieldLine, rad, 0, 1.0f);

	const Rect bar(stage.min.x + S(12.0f), stage.max.y - S(1.0f), stage.max.x - S(12.0f), stage.max.y + S(1.0f));
	dl->AddRectFilled(bar.min, bar.max, Wash(0x18), bar.H() * 0.5f);
	if (clip.duration > 0.0)
		dl->AddRectFilled(bar.min, ImVec2(bar.min.x + bar.W() * (float)std::clamp(reply.seconds / clip.duration, 0.0, 1.0), bar.max.y),
			Acc().base, bar.H() * 0.5f);

	const float x = bar.min.x, w = bar.W();
	const float y = stage.max.y + S(8.0f);
	char cut[200];
	Text(dl, FontRole::BodyBold, ImVec2(x, y), Ink::Strong, Ellipsize(FontRole::BodyBold, clip.name, w, cut, sizeof(cut)));
	if (clip.meta) Text(dl, FontRole::Small, ImVec2(x, y + nameLH), Ink::Muted, Ellipsize(FontRole::Small, clip.meta, w, cut, sizeof(cut)));
}

float ModelThumbW() { return S(42.0f); }

void ModelThumb(const Rect& row, const StageClip& clip, bool live) {
	const float h = std::min(row.H() - S(4.0f), S(46.0f)), w = S(38.0f);
	const Rect r = Rect::XYWH(row.min.x + S(8.0f), row.Center().y - h * 0.5f, w, h);
	ImDrawList* dl = ImGui::GetWindowDrawList();
	StageRequest q;
	q.within = ClipRect(dl);
	if (!Overlap(r, q.within)) return;
	dl->AddRectFilled(r.min, r.max, Rgb(0x1c2430), S(3.0f));
	q.rect = r;
	q.clip = &clip;
	q.live = live;
	q.dl = dl;
	const StageReply reply = g_host.thumb ? g_host.thumb(q) : StageReply();
	if (reply.texture) dl->AddImageRounded((ImTextureID)reply.texture, r.min, r.max, reply.uv0, reply.uv1, IM_COL32_WHITE, S(3.0f));
}

} // namespace Ui
} // namespace Filmmaker
