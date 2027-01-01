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

float NormalizeTurn(float deg) {
	deg = std::fmod(deg, 360.0f);
	if (deg > 180.0f) deg -= 360.0f;
	else if (deg <= -180.0f) deg += 360.0f;
	return deg;
}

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

	ImGui::PushID(id);
	if (!has) {
		dl->AddRect(r.min, r.max, s.fieldLine, rad, 0, 1.0f);
		const char* emptyText = (clip.empty && *clip.empty) ? clip.empty : T("Select a clip to preview it");
		TextIn(dl, FontRole::Small, r, Ink::Faint, emptyText, 0.5f);
		ImGui::PopID();
		return;
	}

	ImGuiStorage* store = ImGui::GetStateStorage();
	const ImGuiID stageId = ImGui::GetID("stage");
	const ImGuiID retryId = ImGui::GetID("retry");
	float* turn = store->GetFloatRef(stageId, 0.0f);
	const bool retryNow = store->GetBool(retryId, false);
	if (retryNow) store->SetBool(retryId, false);

	StageRequest q;
	q.rect = stage;
	q.within = ClipRect(dl);
	q.clip = &clip;
	q.turn = *turn;
	q.live = true;
	q.dl = dl;
	q.retry = retryNow;
	const StageReply reply = g_host.stage ? g_host.stage(q) : StageReply();

	if (reply.texture) {
		const float rw = std::max(1.0f, reply.size.x);
		const float rh = std::max(1.0f, reply.size.y);
		// Keep 1:1 sharpness when the capture fits; scale down uniformly when stageH is shorter than the
		// capture (e.g. SceneSection 200px stage) so head and feet never clip.
		const float fit = std::min(1.0f, std::min(stage.W() / rw, stage.H() / rh));
		const ImVec2 mid = stage.Center(), half(rw * fit * 0.5f, rh * fit * 0.5f);
		dl->PushClipRect(stage.min, stage.max, true);
		dl->AddRectFilled(stage.min, stage.max, Tone::Stage, rad, ImDrawFlags_RoundCornersTop);
		dl->AddImageRounded((ImTextureID)reply.texture, ImVec2(mid.x - half.x, mid.y - half.y), ImVec2(mid.x + half.x, mid.y + half.y),
			reply.uv0, reply.uv1, IM_COL32_WHITE, rad, ImDrawFlags_RoundCornersTop);
		dl->PopClipRect();
	} else if (!reply.drawn) {
		dl->AddRectFilled(stage.min, stage.max, Tone::Stage, rad, ImDrawFlags_RoundCornersTop);
		if (reply.stalled) {
			const float bh = std::max(26.0f, S(s.controlH));
			const float bw = std::max(S(76.0f), ButtonWidth(T("Refresh")));
			const float textH = TextSize(FontRole::Small, "Ag").y;
			const float blockH = textH + S(10.0f) + bh;
			const float ty = stage.Center().y - blockH * 0.5f;
			TextIn(dl, FontRole::Small, Rect(stage.min.x + S(12.0f), ty, stage.max.x - S(12.0f), ty + textH), Ink::Muted,
				T("Preview unavailable"), 0.5f);
			const Rect btn = Rect::XYWH(stage.Center().x - bw * 0.5f, ty + textH + S(10.0f), bw, bh);
			if (Button("refresh", btn, T("Refresh"), ButtonKind::Plain)) store->SetBool(retryId, true);
		} else {
			TextIn(dl, FontRole::Small, stage, Ink::Faint, T("Loading the player model\xE2\x80\xA6"), 0.5f);
		}
	}

	// Turning it: drag sideways, double-click or press Reset / R / 0 to face front, arrows for keyboard turn.
	bool hot = false, held = false;
	const bool turned = std::fabs(*turn) > 1.0f;
	if (!reply.stalled) {
		Rect rb;
		if (turned) {
			const float pad = S(8.0f);
			const float bh = std::max(24.0f, S(24.0f));
			const float bw = ButtonWidth(T("Reset"));
			rb = Rect(stage.max.x - pad - bw, stage.min.y + pad, stage.max.x - pad, stage.min.y + pad + bh);
		}
		const bool overReset = turned && rb.Contains(ImGui::GetIO().MousePos);
		ImGui::SetNextItemAllowOverlap();
		ImGui::ItemAdd(ImRect(stage.min, stage.max), stageId);
		const bool focused = ImGui::IsItemFocused();
		if (!overReset || ImGui::GetActiveID() == stageId)
			ImGui::ButtonBehavior(ImRect(stage.min, stage.max), stageId, &hot, &held, ImGuiButtonFlags_AllowOverlap);
		if (hot && !overReset && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) *turn = 0.0f;
		else if (held) *turn = NormalizeTurn(*turn + ImGui::GetIO().MouseDelta.x * 0.6f / std::max(0.5f, Scale()));
		if ((hot || focused) && !ImGui::GetIO().WantTextInput) {
			if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) *turn = NormalizeTurn(*turn - 15.0f);
			if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) *turn = NormalizeTurn(*turn + 15.0f);
			if (ImGui::IsKeyPressed(ImGuiKey_R, false) || ImGui::IsKeyPressed(ImGuiKey_0, false)
				|| ImGui::IsKeyPressed(ImGuiKey_Keypad0, false))
				*turn = 0.0f;
		}
		if ((hot && !overReset) || held) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
		if (ImGui::GetCurrentContext()->NavCursorVisible && focused) FocusRing(dl, stage, rad);
		if (turned) {
			dl->AddRectFilled(rb.min, rb.max, Tone::Chip, rad);
			if (Button("reset", rb, T("Reset"), ButtonKind::Quiet)) *turn = 0.0f;
		}
		if (((hot && !overReset) || held) && (reply.texture || reply.drawn)) {
			const char* hint = std::fabs(*turn) > 1.0f ? Fmt("%+.0f\xC2\xB0", *turn) : T("Rotate");
			const ImVec2 ts = TextSize(FontRole::Tiny, hint);
			const float px = S(7.0f), py = S(3.0f), pad = S(8.0f);
			const Rect pill(stage.max.x - pad - ts.x - px * 2.0f, stage.max.y - pad - ts.y - py * 2.0f,
				stage.max.x - pad, stage.max.y - pad);
			dl->AddRectFilled(pill.min, pill.max, Tone::Chip, S(3.0f));
			dl->AddRect(pill.min, pill.max, s.fieldLine, S(3.0f), 0, 1.0f);
			TextIn(dl, FontRole::Tiny, pill, Ink::Soft, hint, 0.5f);
		}
	}

	dl->AddRect(r.min, r.max, s.fieldLine, rad, 0, 1.0f);

	const Rect bar(stage.min.x + S(12.0f), stage.max.y - S(1.5f), stage.max.x - S(12.0f), stage.max.y + S(1.5f));
	dl->AddRectFilled(bar.min, bar.max, Wash(0x18), bar.H() * 0.5f);
	if (clip.duration > 0.0) {
		const float frac = (float)std::clamp(reply.seconds / clip.duration, 0.0, 1.0);
		if (frac > 0.0f)
			dl->AddRectFilled(bar.min, ImVec2(bar.min.x + bar.W() * frac, bar.max.y), Acc().base, bar.H() * 0.5f);
	}

	const float x = bar.min.x, w = bar.W();
	const float y = stage.max.y + S(8.0f);
	float nameW = w;
	if (clip.duration > 0.0) {
		const char* clock = (reply.texture || reply.drawn)
			? Fmt("%.1fs / %.1fs", std::clamp(reply.seconds, 0.0, clip.duration), clip.duration)
			: Fmt("%.1fs", clip.duration);
		const float cw = TextSize(FontRole::NumSmall, clock).x;
		if (cw + S(10.0f) < w * 0.6f) {
			TextIn(dl, FontRole::NumSmall, Rect(x + w - cw, y, x + w, y + nameLH), Ink::Muted, clock, 1.0f);
			nameW = w - cw - S(8.0f);
		}
	}
	char cut[200];
	const char* title = clip.name ? clip.name : "";
	Text(dl, FontRole::BodyBold, ImVec2(x, y), Ink::Strong, Ellipsize(FontRole::BodyBold, title, nameW, cut, sizeof(cut)));
	if (clip.meta) Text(dl, FontRole::Small, ImVec2(x, y + nameLH + S(1.0f)), Ink::Muted, Ellipsize(FontRole::Small, clip.meta, w, cut, sizeof(cut)));
	ImGui::PopID();
}

float ModelThumbW() { return S(42.0f); }

void ModelThumb(const Rect& row, const StageClip& clip, bool live) {
	const float h = std::min(row.H() - S(4.0f), S(46.0f)), w = S(38.0f);
	const Rect r = Rect::XYWH(row.min.x + S(8.0f), row.Center().y - h * 0.5f, w, h);
	ImDrawList* dl = ImGui::GetWindowDrawList();
	StageRequest q;
	q.within = ClipRect(dl);
	if (!Overlap(r, q.within)) return;
	const float rad = S(3.0f);
	dl->AddRectFilled(r.min, r.max, Tone::Stage, rad);
	q.rect = r;
	q.clip = &clip;
	q.live = live;
	q.dl = dl;
	const StageReply reply = g_host.thumb ? g_host.thumb(q) : StageReply();
	if (reply.texture) dl->AddImageRounded((ImTextureID)reply.texture, r.min, r.max, reply.uv0, reply.uv1, IM_COL32_WHITE, rad);
	dl->AddRect(r.min, r.max, live ? Acc().base : Surf().fieldLine, rad, 0, 1.0f);
}

} // namespace Ui
} // namespace Filmmaker
