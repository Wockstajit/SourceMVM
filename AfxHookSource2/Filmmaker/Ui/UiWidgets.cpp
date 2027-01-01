#include "UiWidgets.h"

#include "UiFonts.h"
#include "UiText.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace Filmmaker {
namespace Ui {

namespace {

Scope g_scope;
float g_dt = 1.0f / 60.0f;
int g_wheelFrame = -1; // the frame a scroll area last took the wheel

ImRect R(const Rect& r) { return ImRect(r.min, r.max); }

// Adds an interactive item and runs ImGui's button logic on it. False (and nothing hovered) when the
// item is clipped away or disabled.
bool Behave(ImGuiID id, const Rect& r, bool enabled, bool* hovered, bool* held, ImGuiButtonFlags flags = 0) {
	*hovered = false;
	*held = false;
	if (!ImGui::ItemAdd(R(r), id)) return false;
	if (!enabled) return false;
	return ImGui::ButtonBehavior(R(r), id, hovered, held, flags);
}

// c moved toward white by t, keeping its alpha.
ImU32 Lighten(ImU32 c, float t) { return Mix(c, (c & IM_COL32_A_MASK) | (0xFFFFFFFFu & ~IM_COL32_A_MASK), t); }

ImDrawList* DL() { return ImGui::GetWindowDrawList(); }

Column* g_column = nullptr; // the innermost live Column (its rows share a label column)

float LabelColumn(const char* label) { return RowLabelWidth(label); }

void RowLabel(const Rect& row, const char* label, bool enabled) {
	if (!label || !*label) return;
	TextIn(DL(), FontRole::Body, row, enabled ? Ink::Soft : Fade(Ink::Soft, 0.45f), label, 0.0f);
}

Rect CenterH(const Rect& r, float h) {
	const float y = r.min.y + (r.H() - h) * 0.5f;
	return Rect(r.min.x, y, r.max.x, y + h);
}

} // namespace

void SetScope(const Scope& scope) { g_scope = scope; }
const Scope& CurrentScope() { return g_scope; }
void SetFrameTime(float dt) { g_dt = (dt > 0.0f && dt < 0.5f) ? dt : 1.0f / 60.0f; }

float Tween(ImGuiID id, float target, float duration) {
	ImGuiStorage* st = ImGui::GetStateStorage();
	float* v = st->GetFloatRef(id, target);
	if (g_scope.reducedMotion || duration <= 0.0f) { *v = target; return target; }
	// Exponential approach reaching ~95% in `duration`: an ease-out that survives frame-rate swings.
	const float k = 1.0f - std::exp(-g_dt * 3.0f / duration);
	*v += (target - *v) * k;
	if (std::fabs(target - *v) < 0.001f) *v = target;
	return *v;
}

// ---------------------------------------------------------------------------------------------- Column

Column::Column(const Rect& area, float scrollY, float padX)
	: m_area(area), m_top(area.min.y - scrollY), m_y(area.min.y - scrollY), m_pad(S(padX)) {
	// Last frame's widest label, kept in the window's storage (the window outlives the frame).
	if (ImGui::GetCurrentContext() && ImGui::GetCurrentWindowRead()) {
		m_store = ImGui::GetStateStorage();
		m_labelId = ImGui::GetID("##labelcol");
		m_labelPrev = m_store->GetFloat(m_labelId, 0.0f);
	}
	m_outer = g_column;
	g_column = this;
}

Column::~Column() {
	if (m_store && m_labelMax > 0.0f) m_store->SetFloat(m_labelId, m_labelMax);
	if (g_column == this) g_column = m_outer;
}

void Column::LabelScope(const char* id) {
	if (!m_store || !id) return;
	// A closed group draws no rows: it keeps the width it had open, so it reopens without a jump.
	if (m_labelMax > 0.0f) m_store->SetFloat(m_labelId, m_labelMax);
	ImGui::PushID("##labelcol");
	m_labelId = ImGui::GetID(id);
	ImGui::PopID();
	m_labelPrev = m_store->GetFloat(m_labelId, 0.0f);
	m_labelMax = 0.0f;
}

float Column::LabelWidth(const char* label) {
	if (!label || !*label) return 0.0f;
	const float need = TextSize(FontRole::Body, label).x + S(10.0f);
	const float cap = (Right() - Left()) * 0.42f;
	if (need <= cap) m_labelMax = std::max(m_labelMax, need / Scale());
	const float shared = std::max(S(Metric::LabelW), std::min(S(m_labelPrev), cap));
	return std::max(shared, need);
}

float RowLabelWidth(const char* label) {
	if (!label || !*label) return 0.0f;
	if (g_column) return g_column->LabelWidth(label);
	return std::max(S(Metric::LabelW), TextSize(FontRole::Body, label).x + S(10.0f));
}

Rect Column::Take(float h, bool bare) {
	const float hh = S(h);
	Rect r(bare ? m_area.min.x : m_area.min.x + m_pad, m_y, bare ? m_area.max.x : m_area.max.x - m_pad, m_y + hh);
	m_y += hh;
	return r;
}

Rect Column::Row(float h, bool bare) {
	Rect r = Take(h, bare);
	m_y += S(Metric::RowGap);
	return r;
}

void Column::Gap(float h) { m_y += S(h); }

// ---------------------------------------------------------------------------------------------- Scroll

// A scroll area drawn inside another (the Add node box in a scrolling list) takes the wheel first: each
// frame the last hovered area that can scroll is the innermost one, and the next frame only it scrolls.
static ImGuiID g_wheelTarget = 0, g_wheelTargetNext = 0;
static int g_wheelTargetFrame = -1;

float BeginScroll(const char* id, const Rect& area) {
	ImGui::PushID(id);
	ImGuiStorage* st = ImGui::GetStateStorage();
	const ImGuiID sid = ImGui::GetID("scroll"), hid = ImGui::GetID("content");
	float& scroll = *st->GetFloatRef(sid, 0.0f);
	const float content = st->GetFloat(hid, area.H());
	const float maxScroll = std::max(0.0f, content - area.H());
	ImGuiIO& io = ImGui::GetIO();
	const int frame = ImGui::GetFrameCount();
	if (g_wheelTargetFrame != frame) {
		g_wheelTarget = g_wheelTargetNext;
		g_wheelTargetNext = 0;
		g_wheelTargetFrame = frame;
	}
	const bool over = ImGui::IsMouseHoveringRect(area.min, area.max, true) && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
	if (over && maxScroll > 0.0f) g_wheelTargetNext = sid;
	if (io.MouseWheel != 0.0f && g_wheelFrame != frame && over && maxScroll > 0.0f
		&& (g_wheelTarget == 0 || g_wheelTarget == sid)) {
		scroll -= io.MouseWheel * S(64.0f);
		g_wheelFrame = frame;
	}
	scroll = std::clamp(scroll, 0.0f, maxScroll);
	ImGui::PopID();
	ImGui::PushClipRect(area.min, area.max, true);
	return std::floor(scroll);
}

void EndScroll(const char* id, const Rect& area, float contentH) {
	ImGui::PopClipRect();
	ImGui::PushID(id);
	ImGuiStorage* st = ImGui::GetStateStorage();
	const ImGuiID sid = ImGui::GetID("scroll"), hid = ImGui::GetID("content");
	st->SetFloat(hid, contentH);
	const float scroll = st->GetFloat(sid, 0.0f);
	if (contentH > area.H() + 1.0f) {
		const float trackH = area.H() - S(8.0f);
		const float thumbH = std::max(S(24.0f), trackH * area.H() / contentH);
		const float t = scroll / (contentH - area.H());
		const float y = area.min.y + S(4.0f) + (trackH - thumbH) * t;
		const Rect thumb(area.max.x - S(6.0f), y, area.max.x - S(3.0f), y + thumbH);
		const Rect hit(area.max.x - S(10.0f), area.min.y, area.max.x, area.max.y);
		bool hovered = false, held = false;
		const ImGuiID tid = ImGui::GetID("thumb");
		Behave(tid, hit, true, &hovered, &held, ImGuiButtonFlags_PressedOnClick);
		if (held) {
			const float dy = ImGui::GetIO().MouseDelta.y;
			float& s = *st->GetFloatRef(sid, 0.0f);
			s = std::clamp(s + dy * (contentH - area.H()) / std::max(1.0f, trackH - thumbH), 0.0f, contentH - area.H());
		}
		DL()->AddRectFilled(thumb.min, thumb.max, Rgb(0xffffff, (hovered || held) ? 0x47 : 0x26), S(2.0f));
	}
	ImGui::PopID();
}

// ---------------------------------------------------------------------------------------------- FloatWin

Rect FloatWinRect(FloatWin& f, const Rect& around, ImVec2 defSize, ImVec2 minSize) {
	const ImVec2 disp = ImGui::GetIO().DisplaySize;
	const float k = Scale();
	float* w = f.r;
	if (w[2] <= 0.0f) {
		w[2] = std::min(defSize.x, std::max(minSize.x, around.W() / k - 40.0f));
		w[3] = std::min(defSize.y, std::max(minSize.y, around.H() / k - 40.0f));
		w[0] = around.Center().x / k - w[2] * 0.5f;
		w[1] = around.Center().y / k - w[3] * 0.5f;
	}
	w[2] = std::clamp(w[2], minSize.x, std::max(minSize.x, disp.x / k));
	w[3] = std::clamp(w[3], minSize.y, std::max(minSize.y, disp.y / k));
	w[0] = std::clamp(w[0], 0.0f, std::max(0.0f, disp.x / k - w[2]));
	w[1] = std::clamp(w[1], 0.0f, std::max(0.0f, disp.y / k - w[3]));
	return Rect(std::round(w[0] * k), std::round(w[1] * k), std::round((w[0] + w[2]) * k), std::round((w[1] + w[3]) * k));
}

bool FloatWinHandles(FloatWin& f, const Rect& win, const Rect& head, float headKeep) {
	ImGuiIO& io = ImGui::GetIO();
	const float k = Scale();
	const Rect grip(win.max.x - S(18.0f), win.max.y - S(18.0f), win.max.x, win.max.y);
	const bool hov = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) && !ImGui::IsAnyItemHovered();
	const bool overHead = hov && head.Contains(io.MousePos) && io.MousePos.x < head.max.x - headKeep;
	// The grip is an item, so a canvas submitted after it (the node graph's) does not take its press.
	const ImGuiID gid = ImGui::GetID("##floatwin.grip");
	ImGui::ItemAdd(ImRect(grip.min, grip.max), gid);
	const bool overGrip = ImGui::ItemHoverable(ImRect(grip.min, grip.max), gid, ImGuiItemFlags_None);
	if (!f.drag && (overHead || overGrip) && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
		f.drag = overGrip ? 2 : 1;
		f.start = io.MousePos;
		std::memcpy(f.r0, f.r, sizeof(f.r0));
	}
	if (f.drag) {
		if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) f.drag = 0;
		else {
			const float dx = (io.MousePos.x - f.start.x) / k, dy = (io.MousePos.y - f.start.y) / k;
			if (f.drag == 1) { f.r[0] = f.r0[0] + dx; f.r[1] = f.r0[1] + dy; }
			else { f.r[2] = f.r0[2] + dx; f.r[3] = f.r0[3] + dy; }
		}
	}
	if (overGrip || f.drag == 2) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNWSE);
	else if (overHead || f.drag == 1) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
	// The corner's grip: three short diagonal strokes.
	ImDrawList* dl = ImGui::GetWindowDrawList();
	for (int i = 1; i <= 3; ++i) {
		const float o = S(4.0f * (float)i);
		dl->AddLine(ImVec2(grip.max.x - o - S(3.0f), grip.max.y - S(3.0f)), ImVec2(grip.max.x - S(3.0f), grip.max.y - o - S(3.0f)), Ink::Faint, S(1.2f));
	}
	return f.drag != 0;
}

// ---------------------------------------------------------------------------------------------- Buttons

float ButtonWidth(const char* label, const char* note) {
	float w = TextSize(FontRole::SmallStrong, label).x + S(20.0f);
	if (note && *note) w += S(6.0f) + TextSize(FontRole::Tiny, note).x;
	return std::ceil(w);
}

static void ButtonPaint(const Rect& r, ButtonKind kind, bool hovered, bool held, bool enabled, float hot) {
	const Surface& s = Surf();
	const Accent& a = Acc();
	const float rad = S(s.controlRadius);
	ImU32 fill = 0, line = 0;
	switch (kind) {
	case ButtonKind::Plain: fill = Mix(s.control, s.controlHover, hot); line = s.controlLine; break;
	case ButtonKind::Primary: fill = Lighten(a.base, 0.12f * hot); line = fill; break;
	case ButtonKind::Danger: fill = Rgb(0xff6b6b, (uint32_t)(0x1c * hot)); line = Ink::DangerLine; break;
	case ButtonKind::Quiet: fill = Fade(s.controlHover, hot); line = s.controlLine; break;
	case ButtonKind::Ghost: fill = Fade(s.controlHover, hot); line = 0; break;
	}
	if (held) fill = Mix(fill, IM_COL32(0, 0, 0, 255), 0.12f);
	// A faded accent fill under faded dark ink reads as dark on dark, so an unavailable primary drops to a plain
	// control with an accent outline: it still marks the main action and its label stays readable.
	if (!enabled && kind == ButtonKind::Primary) { fill = s.control; line = Fade(a.base, 0.45f); }
	else if (!enabled) { fill = Fade(fill, 0.45f); line = Fade(line, 0.45f); }
	if (fill & IM_COL32_A_MASK) DL()->AddRectFilled(r.min, r.max, fill, rad);
	if (line & IM_COL32_A_MASK) DL()->AddRect(r.min, r.max, line, rad, 0, 1.0f);
	(void)hovered;
}

static ImU32 ButtonInk(ButtonKind kind, bool enabled) {
	if (!enabled) return kind == ButtonKind::Primary ? Ink::Faint : Fade(kind == ButtonKind::Danger ? Ink::Danger : Ink::Body, 0.45f);
	if (kind == ButtonKind::Primary) return Acc().ink;
	return kind == ButtonKind::Danger ? Ink::Danger : Ink::Body;
}

bool Button(const char* id, const Rect& r, const char* label, ButtonKind kind, bool enabled, const char* note) {
	const ImGuiID iid = ImGui::GetID(id);
	bool hovered, held;
	const bool pressed = Behave(iid, r, enabled, &hovered, &held);
	const float hot = Tween(iid + 1, hovered ? 1.0f : 0.0f, Motion::Hover);
	ButtonPaint(r, kind, hovered, held, enabled, hot);
	const ImU32 ink = ButtonInk(kind, enabled);
	const float nw = (note && *note) ? S(6.0f) + TextSize(FontRole::Tiny, note).x : 0.0f;
	// A long translation in a shared row ends in dots inside the button instead of running over its edges.
	char cut[160];
	label = Ellipsize(FontRole::SmallStrong, label, std::max(S(8.0f), r.W() - nw - S(6.0f)), cut, (int)sizeof(cut));
	const float lw = TextSize(FontRole::SmallStrong, label).x;
	// Centred in the button whatever its width: a compact button (narrower than the label plus the usual
	// padding) used to keep a 10 px left inset and push the label against its right edge.
	const float x = std::floor(r.min.x + std::max(0.0f, (r.W() - lw - nw) * 0.5f));
	TextIn(DL(), FontRole::SmallStrong, Rect(x, r.min.y, x + lw, r.max.y), ink, label, 0.0f);
	if (nw > 0.0f)
		TextIn(DL(), FontRole::Tiny, Rect(x + lw + S(6.0f), r.min.y, r.max.x, r.max.y),
			kind == ButtonKind::Primary ? Fade(ink, 0.7f) : Ink::Faint, note, 0.0f);
	return pressed;
}

bool IconButton(const char* id, const Rect& r, Icon icon, ButtonKind kind, bool enabled, const char* tooltip) {
	const ImGuiID iid = ImGui::GetID(id);
	bool hovered, held;
	const bool pressed = Behave(iid, r, enabled, &hovered, &held);
	const float hot = Tween(iid + 1, hovered ? 1.0f : 0.0f, Motion::Hover);
	ButtonPaint(r, kind, hovered, held, enabled, hot);
	// ButtonInk already dims a disabled button; only the ghost's hover ink still needs it.
	const ImU32 ink = kind == ButtonKind::Ghost ? (enabled ? Mix(Ink::Muted, Ink::Strong, hot) : Fade(Ink::Muted, 0.45f))
		: ButtonInk(kind, enabled);
	DrawIcon(DL(), icon, r.Center(), std::min(r.W(), r.H()) * 0.56f, ink);
	if (tooltip && hovered) Tooltip(tooltip);
	return pressed;
}

// ---------------------------------------------------------------------------------------------- Segmented

bool Segmented(const char* id, const Rect& rIn, const char* const* labels, int n, int& value, bool enabled,
	const char* const* tips) {
	if (n <= 0) return false;
	const Surface& s = Surf();
	const bool vf = CurrentScope().layout == Layout::Viewfinder;
	const Rect r = CenterH(rIn, std::min(rIn.H(), S(Metric::SegH)));
	ImGui::PushID(id);
	DL()->AddRectFilled(r.min, r.max, s.field, S(s.segRadius));
	if (!vf) DL()->AddRect(r.min, r.max, s.fieldLine, S(s.segRadius), 0, 1.0f);

	// Widths: equal shares, but never narrower than a label needs.
	const float pad = S(2.0f);
	const float inner = r.W() - pad * 2.0f;
	float natural[16], width[16];
	const int m = std::min(n, 16);
	float total = 0.0f;
	for (int i = 0; i < m; ++i) total += natural[i] = TextSize(FontRole::SmallStrong, labels[i]).x + S(16.0f);
	const bool tight = total > inner;
	if (tight) {
		// Long names in a narrow panel: the space around them goes first, then the longest are cut, so the
		// last segment never runs off the panel.
		for (int i = 0; i < m; ++i) natural[i] -= S(10.0f);
		float cap = inner / (float)m;
		for (int pass = 0; pass < m; ++pass) {
			float used = 0.0f;
			int wide = 0;
			for (int i = 0; i < m; ++i) {
				if (natural[i] <= cap) used += natural[i];
				else ++wide;
			}
			if (!wide) break;
			cap = std::max(cap, (inner - used) / (float)wide);
		}
		for (int i = 0; i < m; ++i) natural[i] = std::min(natural[i], cap);
	}
	bool fixed[16] = {};
	float free = inner;
	int left = m;
	for (int pass = 0; pass < m; ++pass) {
		const float share = left > 0 ? free / (float)left : 0.0f;
		bool changed = false;
		for (int i = 0; i < m; ++i)
			if (!fixed[i] && natural[i] > share) { fixed[i] = true; width[i] = natural[i]; free -= natural[i]; --left; changed = true; }
		if (!changed) {
			for (int i = 0; i < m; ++i) if (!fixed[i]) width[i] = share;
			break;
		}
	}
	float x = r.min.x + pad;
	bool changed = false;
	float xs[17];
	for (int i = 0; i < m; ++i) { xs[i] = x; x += width[i]; }
	xs[m] = x;
	const int cur = std::clamp(value, 0, m - 1);
	// The highlight slides between segments: tween the index, not a screen position, so a panel being
	// dragged does not leave it behind.
	const float fi = Tween(ImGui::GetID("seg"), (float)cur, Motion::Switch);
	const int i0 = std::clamp((int)std::floor(fi), 0, m - 1);
	const int i1 = std::min(i0 + 1, m - 1);
	const float f = fi - (float)i0;
	const float ax0 = xs[i0] + (xs[i1] - xs[i0]) * f;
	const float ax1 = xs[i0 + 1] + (xs[i1 + 1] - xs[i0 + 1]) * f;
	if (value >= 0 && value < m)
		DL()->AddRectFilled(ImVec2(ax0, r.min.y + pad), ImVec2(ax1, r.max.y - pad), enabled ? s.segOn : Fade(s.segOn, 0.5f),
			S(s.segInnerRadius));
	for (int i = 0; i < m; ++i) {
		const Rect seg(xs[i], r.min.y, xs[i + 1], r.max.y);
		bool hovered, held;
		ImGui::PushID(i);
		const bool pressed = Behave(ImGui::GetID("s"), seg, enabled, &hovered, &held);
		ImGui::PopID();
		if (tips && tips[i]) Tooltip(tips[i]);
		if (pressed && value != i) { value = i; changed = true; }
		ImU32 ink = (i == value) ? s.segOnInk : (hovered ? Ink::Body : s.segInk);
		if (!enabled) ink = Fade(ink, 0.45f);
		char cut[96];
		const char* shown = tight ? Ellipsize(FontRole::SmallStrong, labels[i], seg.W() - S(4.0f), cut, (int)sizeof(cut)) : labels[i];
		if (shown != labels[i] && !(tips && tips[i])) Tooltip(labels[i]);
		TextIn(DL(), FontRole::SmallStrong, seg, ink, shown, 0.5f);
	}
	ImGui::PopID();
	return changed;
}

// ---------------------------------------------------------------------------------------------- Switch

bool Switch(const char* id, const Rect& r, bool& on, bool enabled) {
	const float w = S(Metric::SwitchW), h = S(Metric::SwitchH);
	const Rect sw(r.max.x - w, r.min.y + (r.H() - h) * 0.5f, r.max.x, r.min.y + (r.H() + h) * 0.5f);
	const ImGuiID iid = ImGui::GetID(id);
	bool hovered, held;
	const bool pressed = Behave(iid, sw.Inset(-S(4.0f)), enabled, &hovered, &held);
	if (pressed) on = !on;
	const float t = Tween(iid + 1, on ? 1.0f : 0.0f, Motion::Switch);
	ImU32 track = Mix(Surf().track, Acc().base, t);
	if (!enabled) track = Fade(track, 0.45f);
	DL()->AddRectFilled(sw.min, sw.max, track, h * 0.5f);
	if (hovered) DL()->AddRect(sw.min, sw.max, Rgb(0xffffff, 0x30), h * 0.5f, 0, 1.0f);
	const float kd = S(Metric::KnobD);
	const float kx = sw.min.x + h * 0.5f + (w - h) * t;
	DL()->AddCircleFilled(ImVec2(kx, sw.Center().y), kd * 0.5f, enabled ? Ink::Strong : Fade(Ink::Strong, 0.6f));
	return pressed;
}

// ---------------------------------------------------------------------------------------------- Slider

static float ToT(float v, const SliderSpec& s) {
	if (s.max <= s.min) return 0.0f;
	float t = std::clamp((v - s.min) / (s.max - s.min), 0.0f, 1.0f);
	if (s.power != 1.0f && s.power > 0.0f) t = std::pow(t, 1.0f / s.power);
	return t;
}

static float FromT(float t, const SliderSpec& s) {
	t = std::clamp(t, 0.0f, 1.0f);
	if (s.power != 1.0f && s.power > 0.0f) t = std::pow(t, s.power);
	float v = s.min + (s.max - s.min) * t;
	if (s.step > 0.0f) v = s.min + std::round((v - s.min) / s.step) * s.step;
	return std::clamp(v, std::min(s.min, s.max), std::max(s.min, s.max));
}

Rect SliderTravel(const Rect& r) {
	const float kr = std::min(S(Metric::KnobD) * 0.5f, r.W() * 0.5f);
	return Rect(r.min.x + kr, r.min.y, r.max.x - kr, r.max.y);
}

// The press a slider is following (the pointer has only one).
//
// A drag is relative: the value moves with the pointer from where it was, one travel of the pointer for
// the whole range, and with Shift a fifth of that. It never jumps to the press, so a nudge stays a
// nudge. A plain click on the track (pressed and let go in place, off the knob) sets the value there.
struct SliderPress {
	ImGuiID id = 0;
	float x = 0.0f;      // the pointer where t was taken
	float t = 0.0f;      // the knob's place then, 0..1 along the travel, before snapping
	float sent = 0.0f;   // the last value handed out: the model answers a frame or more later
	bool fine = false, moved = false, onKnob = false;
};
static SliderPress g_press;
constexpr float kSliderFine = 0.2f;
constexpr float kSliderSlop = 2.0f; // px before a press is a drag and not a click

bool Slider(const char* id, const Rect& r, float& v, const SliderSpec& spec, bool enabled) {
	const ImGuiID iid = ImGui::GetID(id);
	const float kd = S(Metric::KnobD);
	// The knob's centre runs across the travel, so the whole knob stays inside r at both ends instead of
	// hanging into the label or value beside the slider.
	const Rect travel = SliderTravel(r);
	bool hovered, held;
	const bool pressed = Behave(iid, r, enabled, &hovered, &held, ImGuiButtonFlags_PressedOnClick);
	bool changed = false;
	const float mx = ImGui::GetIO().MousePos.x, span = std::max(1.0f, travel.W());
	if (pressed) {
		g_press.id = iid;
		g_press.x = mx;
		g_press.t = ToT(v, spec);
		g_press.sent = v;
		g_press.fine = ImGui::GetIO().KeyShift;
		g_press.moved = false;
		g_press.onKnob = std::fabs(mx - (travel.min.x + travel.W() * g_press.t)) <= kd * 0.5f + S(3.0f);
	}
	if (held && g_press.id == iid) {
		if (std::fabs(mx - g_press.x) > kSliderSlop) g_press.moved = true;
		if (g_press.moved) {
			const float t = std::clamp(g_press.t + (mx - g_press.x) / span * (g_press.fine ? kSliderFine : 1.0f), 0.0f, 1.0f);
			if (g_press.fine != ImGui::GetIO().KeyShift) {
				// Shift went down or up: the new scale starts from here, so nothing jumps.
				g_press.fine = !g_press.fine;
				g_press.t = t;
				g_press.x = mx;
			}
			v = FromT(t, spec);
			changed = v != g_press.sent;
			g_press.sent = v;
		}
	} else if (g_press.id == iid) {
		g_press.id = 0;
		// Only a release the UI saw counts as a click: one lost while the UI was hidden (UiInput.cpp,
		// InputDiscard) must not move the slider when it comes back.
		if (enabled && !g_press.moved && !g_press.onKnob && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
			const float nv = FromT((mx - travel.min.x) / span, spec);
			changed = nv != v;
			v = nv;
		}
	}
	const float cy = r.Center().y;
	const float th = S(Metric::TrackH);
	const Accent& a = Acc();
	const Surface& s = Surf();
	DL()->AddRectFilled(ImVec2(r.min.x, cy - th * 0.5f), ImVec2(r.max.x, cy + th * 0.5f), s.track, th * 0.5f);
	const float t = ToT(v, spec);
	const float kx = travel.min.x + travel.W() * t;
	float f0 = r.min.x;
	if (spec.fillFromZero && spec.min < 0.0f && spec.max > 0.0f) f0 = travel.min.x + travel.W() * ToT(0.0f, spec);
	const ImU32 fill = enabled ? a.base : Fade(a.base, 0.4f);
	DL()->AddRectFilled(ImVec2(std::min(f0, kx), cy - th * 0.5f), ImVec2(std::max(f0, kx), cy + th * 0.5f), fill, th * 0.5f);
	const float grow = Tween(iid + 1, (hovered || held) ? 1.0f : 0.0f, Motion::Hover);
	if (CurrentScope().layout == Layout::Studio)
		DL()->AddCircleFilled(ImVec2(kx, cy), kd * 0.5f + S(3.0f), Rgb(0x0c0d10));
	if (grow > 0.0f) DL()->AddCircleFilled(ImVec2(kx, cy), kd * 0.5f + S(5.0f) * grow, Fade(a.base, 0.25f * grow));
	DL()->AddCircleFilled(ImVec2(kx, cy), kd * 0.5f, enabled ? Ink::Strong : Fade(Ink::Strong, 0.6f));
	return changed;
}

// ---------------------------------------------------------------------------------------------- Rows

// The value column of a slider row: wide enough for the longest number its range can show, so the
// slider never shrinks or grows while it is dragged. Num draws every digit at one width, so the text
// with its first run of digits widened to the range's largest whole part (and a minus when the range
// goes below zero) is the widest it gets. A text that is not the slider's own value (a percentage of a
// 0..1 range) can still pass that, so the row also keeps the widest it has drawn.
static float ValueColumnWidth(const char* id, const char* text, const SliderSpec& spec) {
	float w = S(Metric::ValueW);
	if (!text || !*text) return w;
	char widest[128];
	widest[0] = '\0';
	const char* p = text;
	while (*p && !(*p >= '0' && *p <= '9')) ++p;
	if (*p) {
		const char* q = p;
		while (*q >= '0' && *q <= '9') ++q;
		const double big = std::max(std::fabs((double)spec.min), std::fabs((double)spec.max));
		int digits = 1;
		for (double b = big; b >= 10.0 && digits < 9; b /= 10.0) ++digits;
		const bool hasMinus = std::strchr(text, '-') || std::strstr(text, "\xE2\x88\x92");
		const size_t preLen = (size_t)(p - text);
		const size_t digLen = (size_t)std::max<std::ptrdiff_t>(q - p, digits);
		const size_t sufLen = std::strlen(q);
		const size_t minusLen = (spec.min < 0.0f && !hasMinus) ? 1u : 0u;
		if (preLen + minusLen + digLen + sufLen < sizeof(widest)) {
			char* dst = widest;
			if (preLen) { std::memcpy(dst, text, preLen); dst += preLen; }
			if (minusLen) *dst++ = '-';
			std::memset(dst, '0', digLen); dst += digLen;
			if (sufLen) { std::memcpy(dst, q, sufLen); dst += sufLen; }
			*dst = '\0';
		}
	}
	w = std::max(w, TextSize(FontRole::Num, text).x + S(4.0f));
	if (widest[0]) w = std::max(w, TextSize(FontRole::Num, widest).x + S(4.0f));
	ImGuiStorage* st = ImGui::GetStateStorage();
	const ImGuiID key = ImGui::GetID(id) ^ 0x76616c77u; // "valw"
	const float unit = S(1.0f);
	w = std::max(w, st->GetFloat(key, 0.0f) * unit);
	st->SetFloat(key, w / unit);
	return std::ceil(w);
}

// The number being typed into a slider row's value (one field at a time).
struct ValueTyping {
	ImGuiID id = 0;
	char buf[24] = {};
	char was[24] = {};   // what the field opened with: leaving it unchanged changes nothing
	int frame = 0;       // the last frame its row drew
	int opened = 0;
	bool active = false; // the field has had the keyboard
};
static ValueTyping g_typing;

// The number at the start of a readout, without its unit: "−1.6°" gives "-1.6". Empty when there is none
// ("Auto").
static void ReadoutNumber(const char* text, char* out, size_t size) {
	size_t n = 0;
	const char* p = text ? text : "";
	bool minus = false;
	for (; *p && !(*p >= '0' && *p <= '9'); ++p)
		if (*p == '-' || std::strncmp(p, "\xE2\x88\x92", 3) == 0) minus = true;
	if (*p && minus && n + 1 < size) out[n++] = '-';
	for (; ((*p >= '0' && *p <= '9') || *p == '.' || *p == ':') && n + 1 < size; ++p) out[n++] = *p;
	out[n] = '\0';
}

// Reads a typed number: a comma works as the decimal point, "14:30" is 14.5 (the clock rows), and a unit
// after the number is ignored.
static bool ParseTyped(const char* text, float& out) {
	char s[32];
	size_t n = 0;
	for (const char* p = text; *p && n + 1 < sizeof(s); ++p) {
		if (*p == ' ') continue;
		if (std::strncmp(p, "\xE2\x88\x92", 3) == 0) { s[n++] = '-'; p += 2; continue; }
		s[n++] = *p == ',' ? '.' : *p;
	}
	s[n] = '\0';
	const char* d = s;
	if (*d == '-' || *d == '+') ++d;
	if (*d == '.') ++d;
	if (!(*d >= '0' && *d <= '9')) return false; // also keeps out "inf" and "nan"
	char* end = nullptr;
	double v = std::strtod(s, &end);
	if (*end == ':') v += (s[0] == '-' ? -1.0 : 1.0) * std::strtod(end + 1, nullptr) / 60.0;
	if (!std::isfinite(v)) return false;
	out = (float)v;
	return true;
}

// A slider row's value. Double-click or Ctrl+click opens it as a field: Enter (or a click elsewhere)
// applies the number, held to the slider's range, and Esc leaves the value as it was. True when a
// number was applied to v.
static bool ValueField(const char* id, const Rect& r, const char* text, float& v, const SliderSpec& spec, bool enabled) {
	ImGui::PushID(id);
	const ImGuiID iid = ImGui::GetID("value");
	const int frame = ImGui::GetFrameCount();
	ValueTyping& ty = g_typing;
	if (ty.id == iid && (!enabled || ty.frame < frame - 1)) ty.id = 0; // its row went away meanwhile
	const float h = std::min(r.H(), S(Metric::SegH));
	const Rect box(r.min.x - S(4.0f), r.Center().y - h * 0.5f, r.max.x + S(4.0f), r.Center().y + h * 0.5f);
	const float rad = S(Surf().controlRadius);
	bool applied = false;
	if (ty.id != iid) {
		bool hovered, held;
		Behave(iid, box, enabled, &hovered, &held, ImGuiButtonFlags_PressedOnClick);
		if (hovered) DL()->AddRectFilled(box.min, box.max, Surf().field, rad);
		TextIn(DL(), FontRole::Num, r, enabled ? Ink::Strong : Fade(Ink::Strong, 0.45f), text, 1.0f);
		if (enabled) Tooltip(T("Double-click or Ctrl+click to type a number. Hold Shift while dragging a slider for finer steps."));
		if (hovered && (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)
				|| (ImGui::GetIO().KeyCtrl && ImGui::IsMouseClicked(ImGuiMouseButton_Left)))) {
			ty = ValueTyping();
			ty.id = iid;
			ty.frame = ty.opened = frame;
			ReadoutNumber(text, ty.buf, sizeof(ty.buf));
			if (!ty.buf[0]) std::snprintf(ty.buf, sizeof(ty.buf), "%.4g", (double)v);
			std::memcpy(ty.was, ty.buf, sizeof(ty.was));
		}
		ImGui::PopID();
		return false;
	}
	ty.frame = frame;
	DL()->AddRectFilled(box.min, box.max, Surf().field, rad);
	DL()->AddRect(box.min, box.max, Acc().base, rad, 0, 1.0f);
	ImGui::PushFont(Font(FontRole::Num));
	ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
	ImGui::PushStyleColor(ImGuiCol_Text, Ink::Strong);
	ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, Fade(Acc().base, 0.35f));
	ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
	ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
	ImGui::SetCursorScreenPos(ImVec2(box.min.x + S(6.0f), r.Center().y - ImGui::GetFontSize() * 0.5f));
	ImGui::SetNextItemWidth(std::max(S(20.0f), box.W() - S(12.0f)));
	if (!ty.active) ImGui::SetKeyboardFocusHere();
	ImGui::InputText("##type", ty.buf, sizeof(ty.buf), ImGuiInputTextFlags_AutoSelectAll);
	if (ImGui::IsItemActive()) ty.active = true;
	const bool done = ty.active ? ImGui::IsItemDeactivated() : frame - ty.opened > 30;
	ImGui::PopStyleVar(2);
	ImGui::PopStyleColor(3);
	ImGui::PopFont();
	if (done) {
		float typed = 0.0f;
		if (ty.active && !ImGui::IsKeyPressed(ImGuiKey_Escape, false) && std::strcmp(ty.buf, ty.was) != 0 && ParseTyped(ty.buf, typed)) {
			if (spec.step >= 1.0f) typed = std::round(typed); // a whole-number slider
			typed = std::clamp(typed, std::min(spec.min, spec.max), std::max(spec.min, spec.max));
			applied = typed != v;
			v = typed;
		}
		ty.id = 0;
	}
	ImGui::PopID();
	return applied;
}

bool SliderRow(const char* id, Column& col, const char* label, float& v, const SliderSpec& spec, const char* valueText,
	bool enabled) {
	const Rect row = col.Row();
	const float lw = LabelColumn(label);
	RowLabel(row, label, enabled);
	const float vw = ValueColumnWidth(id, valueText, spec);
	const Rect bar(row.min.x + lw + S(4.0f), row.min.y, row.max.x - vw - S(8.0f), row.max.y);
	bool changed = Slider(id, bar, v, spec, enabled);
	if (valueText) {
		// The slider stays the row's last item: callers put its tooltip on it and ask whether it is held.
		const ImGuiLastItemData slider = ImGui::GetCurrentContext()->LastItemData;
		changed = ValueField(id, Rect(row.max.x - vw, row.min.y, row.max.x, row.max.y), valueText, v, spec, enabled) || changed;
		ImGui::GetCurrentContext()->LastItemData = slider;
	}
	return changed;
}

bool SwitchRow(const char* id, Column& col, const char* label, bool& on, const char* stateText, bool enabled) {
	const Rect row = col.Row();
	RowLabel(row, label, enabled);
	const bool pressed = Switch(id, row, on, enabled);
	if (stateText && *stateText) {
		const float sw = S(Metric::SwitchW) + S(10.0f);
		TextIn(DL(), FontRole::Small, Rect(row.min.x, row.min.y, row.max.x - sw, row.max.y), Ink::Muted, stateText, 1.0f);
	}
	return pressed;
}

bool SegmentedRow(const char* id, Column& col, const char* label, const char* const* labels, int n, int& value,
	bool enabled) {
	const Rect row = col.Row();
	const float lw = LabelColumn(label);
	RowLabel(row, label, enabled);
	return Segmented(id, Rect(row.min.x + lw, row.min.y, row.max.x, row.max.y), labels, n, value, enabled);
}

int StepperRow(const char* id, Column& col, const char* label, const char* valueText, bool enabled) {
	const Rect row = col.Row();
	const float lw = LabelColumn(label);
	RowLabel(row, label, enabled);
	const Rect f = CenterH(Rect(row.min.x + lw, row.min.y, row.max.x, row.max.y), S(Metric::SegH));
	const Surface& s = Surf();
	const bool vf = CurrentScope().layout == Layout::Viewfinder;
	DL()->AddRectFilled(f.min, f.max, s.field, S(vf ? s.segRadius : s.controlRadius));
	if (!vf) DL()->AddRect(f.min, f.max, s.fieldLine, S(s.controlRadius), 0, 1.0f);
	ImGui::PushID(id);
	int result = 0;
	const float bw = S(32.0f);
	const Rect minus(f.min.x, f.min.y, f.min.x + bw, f.max.y), plus(f.max.x - bw, f.min.y, f.max.x, f.max.y);
	for (int side = 0; side < 2; ++side) {
		const Rect b = side ? plus : minus;
		bool hovered, held;
		if (Behave(ImGui::GetID(side ? "plus" : "minus"), b, enabled, &hovered, &held)) result = side ? 1 : -1;
		const ImU32 ink = enabled ? (hovered ? Lighten(Acc().base, 0.25f) : Acc().base) : Fade(Acc().base, 0.4f);
		DrawIcon(DL(), side ? Icon::Plus : Icon::Minus, b.Center(), S(14.0f), ink, 2.2f);
	}
	ImGui::PopID();
	if (valueText) TextIn(DL(), FontRole::Num, f, enabled ? Ink::Strong : Fade(Ink::Strong, 0.45f), valueText, 0.5f);
	return result;
}

int Dropdown(const char* id, const Rect& rIn, const char* const* options, int n, int current, bool enabled) {
	const Rect r = CenterH(rIn, S(Metric::SegH));
	const Surface& s = Surf();
	const bool vf = CurrentScope().layout == Layout::Viewfinder;
	ImGui::PushID(id);
	const ImGuiID iid = ImGui::GetID("dd");
	bool hovered, held;
	if (Behave(iid, r, enabled, &hovered, &held)) ImGui::OpenPopup("##list");
	const float rad = S(vf ? s.segRadius : s.controlRadius);
	DL()->AddRectFilled(r.min, r.max, hovered ? Mix(s.field, s.controlHover, 0.6f) : s.field, rad);
	DL()->AddRect(r.min, r.max, s.fieldLine, rad, 0, 1.0f);
	const char* curLabel = (current >= 0 && current < n) ? options[current] : "";
	char buf[256];
	const float chevW = S(22.0f);
	TextIn(DL(), FontRole::BodyStrong, Rect(r.min.x + S(9.0f), r.min.y, r.max.x - chevW, r.max.y),
		enabled ? Ink::Body : Fade(Ink::Body, 0.45f), Ellipsize(FontRole::BodyStrong, curLabel, r.W() - chevW - S(12.0f), buf, sizeof(buf)), 0.0f);
	DrawIcon(DL(), Icon::ChevronDown, ImVec2(r.max.x - S(12.0f), r.Center().y), S(12.0f), Ink::Faint, 2.2f);

	int picked = -1;
	// Only measure options and lay out the popup when it is actually open.
	if (ImGui::IsPopupOpen("##list")) {
		const float rowH = S(28.0f);
		float popupW = r.W();
		for (int i = 0; i < n; ++i) popupW = std::max(popupW, TextSize(FontRole::Body, options[i]).x + S(44.0f));
		const ImVec2 disp = ImGui::GetIO().DisplaySize;
		const float margin = S(6.0f);
		const float popupH = std::min(rowH * (float)n + S(8.0f), std::min(S(360.0f), std::max(S(100.0f), disp.y - margin * 2.0f)));
		popupW = std::min(popupW, std::max(S(120.0f), disp.x - margin * 2.0f));
		float px = std::clamp(r.min.x, margin, std::max(margin, disp.x - popupW - margin));
		float py = r.max.y + S(4.0f);
		if (py + popupH > disp.y - margin) {
			const float above = r.min.y - S(4.0f) - popupH;
			py = above >= margin ? above : std::max(margin, disp.y - margin - popupH);
		}
		ImGui::SetNextWindowPos(ImVec2(px, py));
		ImGui::SetNextWindowSize(ImVec2(popupW, popupH));
		ImGui::PushStyleColor(ImGuiCol_PopupBg, IM_COL32(0, 0, 0, 0));
		ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(0, 0, 0, 0));
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
		ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
		if (ImGui::BeginPopup("##list", ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
			const Rect pr(ImGui::GetWindowPos(), ImVec2(ImGui::GetWindowPos().x + popupW, ImGui::GetWindowPos().y + popupH));
			Shadow(DL(), pr, S(8.0f), S(14.0f), IM_COL32(0, 0, 0, 0x80));
			DL()->AddRectFilled(pr.min, pr.max, vf ? Rgb(0x14171c, 0xf5) : Rgb(0x1a1d22), S(vf ? 8.0f : s.controlRadius));
			DL()->AddRect(pr.min, pr.max, s.panelLine, S(vf ? 8.0f : s.controlRadius), 0, 1.0f);
			const Rect inner = pr.Inset(0.0f, S(4.0f));
			const float scroll = BeginScroll("list", inner);
			const int first = std::max(0, (int)std::floor(scroll / rowH));
			const int last = std::min(n, (int)std::ceil((scroll + inner.H()) / rowH) + 1);
			for (int i = first; i < last; ++i) {
				const Rect row(inner.min.x + S(4.0f), inner.min.y - scroll + rowH * (float)i, inner.max.x - S(4.0f),
					inner.min.y - scroll + rowH * (float)(i + 1));
				bool h, hd;
				ImGui::PushID(i);
				if (Behave(ImGui::GetID("o"), row, true, &h, &hd)) { picked = i; ImGui::CloseCurrentPopup(); }
				ImGui::PopID();
				if (h) DL()->AddRectFilled(row.min, row.max, s.controlHover, S(4.0f));
				if (i == current) DrawIcon(DL(), Icon::Check, ImVec2(row.min.x + S(13.0f), row.Center().y), S(14.0f), Acc().base, 2.4f);
				TextIn(DL(), FontRole::Body, Rect(row.min.x + S(28.0f), row.min.y, row.max.x, row.max.y),
					i == current ? Ink::Strong : Ink::Body, options[i], 0.0f);
			}
			EndScroll("list", inner, rowH * (float)n);
			ImGui::EndPopup();
		}
		ImGui::PopStyleVar(2);
		ImGui::PopStyleColor(2);
	}
	ImGui::PopID();
	return (picked >= 0 && picked != current) ? picked : -1;
}

int DropdownRow(const char* id, Column& col, const char* label, const char* const* options, int n, int current,
	bool enabled) {
	const Rect row = col.Row();
	const float lw = LabelColumn(label);
	RowLabel(row, label, enabled);
	return Dropdown(id, Rect(row.min.x + lw, row.min.y, row.max.x, row.max.y), options, n, current, enabled);
}

int ButtonsRow(const char* id, Column& col, const char* label, const char* const* labels, const ButtonKind* kinds, int n,
	const bool* enabled) {
	const Rect row = col.Row();
	const float lw = LabelColumn(label);
	RowLabel(row, label, true);
	ImGui::PushID(id);
	const float gap = S(6.0f);
	const Rect area(row.min.x + lw, row.min.y, row.max.x, row.max.y);
	const float room = area.W() - gap * (float)(n - 1), equal = room / (float)std::max(1, n);
	// Equal buttons, unless a long translation needs more than its share: then the short ones give theirs up.
	float cap = equal, used = 0.0f;
	int wide = 0;
	for (int pass = 0; pass < n; ++pass) {
		used = 0.0f;
		wide = 0;
		for (int i = 0; i < n; ++i) {
			const float need = ButtonWidth(labels[i]);
			if (need <= cap) used += need;
			else ++wide;
		}
		if (!wide) break;
		cap = std::max(equal, (room - used) / (float)wide);
	}
	const bool same = cap <= equal;
	const float spare = wide ? 0.0f : std::max(0.0f, room - used) / (float)std::max(1, n);
	const float h = std::min(row.H(), S(Surf().controlH));
	int clicked = -1;
	float x = area.min.x;
	for (int i = 0; i < n; ++i) {
		const float w = same ? equal : std::min(ButtonWidth(labels[i]), cap) + spare;
		const Rect b = CenterH(Rect(x, row.min.y, x + w, row.max.y), h);
		x += w + gap;
		ImGui::PushID(i);
		if (Button("b", b, labels[i], kinds ? kinds[i] : ButtonKind::Plain, enabled ? enabled[i] : true)) clicked = i;
		ImGui::PopID();
	}
	ImGui::PopID();
	return clicked;
}

void NoteRow(Column& col, const char* text, ImU32 color) {
	if (!text || !*text) return;
	ImFont* f = Font(FontRole::Small);
	const float w = col.Right() - col.Left();
	const char* starts[32];
	const char* ends[32];
	const int lines = WrapLines(FontRole::Small, text, w, starts, ends, 32);
	const float lh = FontDrawSize(f) * 1.3f;
	const Rect r = col.Take(lines * lh / Scale() + 2.0f);
	for (int i = 0; i < lines; ++i) Text(DL(), FontRole::Small, ImVec2(r.min.x, r.min.y + lh * (float)i), color, starts[i], ends[i]);
	col.Gap(Metric::RowGap + 2.0f);
}

// ---------------------------------------------------------------------------------------------- Sections

bool SectionHeader(const char* id, Column& col, const char* title, bool& open, const char* summary, bool foldable) {
	const Rect full = col.Take(Metric::SectionH, true);
	const Rect r(col.Left(), full.min.y, col.Right(), full.max.y);
	DL()->AddLine(ImVec2(full.min.x, full.min.y), ImVec2(full.max.x, full.min.y), Surf().line, 1.0f);
	const ImGuiID iid = ImGui::GetID(id);
	bool hovered = false, held = false, toggled = false;
	if (foldable && Behave(iid, full, true, &hovered, &held)) { open = !open; toggled = true; }
	float x = r.min.x;
	const ImU32 cap = hovered ? Ink::Body : Ink::Muted;
	if (foldable) {
		// The triangle turns from ▸ to ▾ as the section opens.
		const float ang = Tween(iid + 1, open ? 1.0f : 0.0f, Motion::Open) * 1.5707963f;
		const ImVec2 c(x + S(5.0f), r.Center().y);
		const float k = S(3.6f), cs = std::cos(ang), sn = std::sin(ang);
		const ImVec2 base[3] = { ImVec2(-0.6f, -1.0f), ImVec2(1.0f, 0.0f), ImVec2(-0.6f, 1.0f) };
		ImVec2 tri[3];
		for (int i = 0; i < 3; ++i)
			tri[i] = ImVec2(c.x + (base[i].x * cs - base[i].y * sn) * k, c.y + (base[i].x * sn + base[i].y * cs) * k);
		DL()->AddConvexPolyFilled(tri, 3, cap);
		x += S(16.0f);
	}
	const float capH = TextSize(FontRole::Caption, "A").y;
	Caption(DL(), ImVec2(x, r.Center().y - capH * 0.5f), cap, title);
	if (summary && *summary && (!open || !foldable))
		TextIn(DL(), FontRole::Small, r, Ink::Muted, summary, 1.0f);
	if (open) col.Gap(2.0f);
	return toggled;
}

void GroupCaption(Column& col, const char* title) {
	col.Gap(10.0f);
	const Rect r = col.Take(18.0f);
	const float capH = TextSize(FontRole::Tiny, "A").y;
	const float y = r.Center().y - capH * 0.5f;
	Caption(DL(), ImVec2(r.min.x, y), Rgb(0xaab2bd), title, 1.6f, FontRole::Tiny);
	const float w = CaptionWidth(title, 1.6f, FontRole::Tiny);
	DL()->AddLine(ImVec2(r.min.x + w + S(8.0f), r.Center().y), ImVec2(r.max.x, r.Center().y), Surf().line, 1.0f);
	col.Gap(2.0f);
}

// ---------------------------------------------------------------------------------------------- Lists

// Where a list row's text goes, from the row's left and right edges: the text's left x, the right edge
// of the meta line, and the right edge of the name (left of the trailing value).
static void ListRowText(float left, float rightEdge, const ListRowSpec& spec, float& x, float& right, float& nameRight) {
	const float swW = spec.hasSwitch ? S(Metric::SwitchW) + S(14.0f) : 0.0f;
	x = left + S(14.0f) + spec.thumbW;
	switch (spec.marker) {
	case ListRowSpec::Marker::Diamond: x += S(19.0f); break;
	case ListRowSpec::Marker::Square: case ListRowSpec::Marker::Dot: x += S(18.0f); break;
	default: break;
	}
	right = rightEdge - S(14.0f) - swW;
	nameRight = right;
	const float tw = (spec.trailing && *spec.trailing) ? TextSize(FontRole::NumSmall, spec.trailing).x : 0.0f;
	if (tw > 0.0f) nameRight -= tw + S(10.0f);
}

float ListRowHeight(const ListRowSpec& spec, float width) {
	float x, right, nameRight;
	ListRowText(0.0f, width, spec, x, right, nameRight);
	constexpr int kMax = 4;
	const char *ns[kMax], *ne[kMax], *ms[kMax], *me[kMax];
	const int nn = WrapLines(FontRole::BodyStrong, spec.name, nameRight - x, ns, ne, kMax);
	const int mm = (spec.meta && *spec.meta) ? WrapLines(FontRole::Small, spec.meta, right - x, ms, me, kMax) : 0;
	const float need = (float)nn * TextSize(FontRole::BodyStrong, "Ag").y + (float)mm * TextSize(FontRole::Small, "Ag").y + S(14.0f);
	return std::max(S(Metric::ListRowH), std::ceil(need));
}

bool ListRow(const char* id, const Rect& r, const ListRowSpec& spec) {
	const ImGuiID iid = ImGui::GetID(id);
	const Accent& a = Acc();
	const float swW = spec.hasSwitch ? S(Metric::SwitchW) + S(14.0f) : 0.0f;
	const Rect hitRow(r.min.x, r.min.y, r.max.x - swW, r.max.y);
	bool hovered, held;
	const bool pressed = Behave(iid, hitRow, true, &hovered, &held);
	const float hot = Tween(iid + 1, hovered ? 1.0f : 0.0f, Motion::Hover);
	if (spec.selected) {
		DL()->AddRectFilled(r.min, r.max, a.tint);
		DL()->AddRectFilled(r.min, ImVec2(r.min.x + S(3.0f), r.max.y), a.base);
	} else if (hot > 0.0f) {
		DL()->AddRectFilled(r.min, r.max, Rgb(0xffffff, (uint32_t)(0x08 * hot)));
	}
	float x = r.min.x + S(14.0f) + spec.thumbW;
	const float cy = r.Center().y;
	const ImU32 mc = spec.markerColor ? spec.markerColor : (spec.selected ? a.base : Ink::Soft);
	switch (spec.marker) {
	case ListRowSpec::Marker::Diamond: Diamond(DL(), ImVec2(x + S(4.5f), cy), S(6.2f), mc); x += S(19.0f); break;
	case ListRowSpec::Marker::Square: DL()->AddRectFilled(ImVec2(x, cy - S(4.0f)), ImVec2(x + S(8.0f), cy + S(4.0f)), mc, S(2.0f)); x += S(18.0f); break;
	case ListRowSpec::Marker::Dot: DL()->AddCircleFilled(ImVec2(x + S(4.0f), cy), S(4.0f), mc); x += S(18.0f); break;
	default: break;
	}
	// The trailing value sits on the name line, so the meta line below gets the row's full width.
	const float right = r.max.x - S(14.0f) - swW;
	float nameRight = right;
	const float tw = (spec.trailing && *spec.trailing) ? TextSize(FontRole::NumSmall, spec.trailing).x : 0.0f;
	if (tw > 0.0f) nameRight -= tw + S(10.0f);
	// Long names and meta lines wrap instead of being cut: first in the list fonts, then with the name a
	// size down, and only when even that cannot fit the row is the last line that overflows ellipsized.
	constexpr int kMax = 4;
	const char *ns[kMax], *ne[kMax], *ms[kMax], *me[kMax];
	const bool hasMeta = spec.meta && *spec.meta;
	const float roomH = r.H() - S(4.0f);
	FontRole nameRole = FontRole::BodyStrong;
	int nn = 0, mm = 0;
	bool cutName = false, cutMeta = false;
	float nameLH = 0.0f, metaLH = 0.0f;
	for (const FontRole role : { FontRole::BodyStrong, FontRole::SmallStrong }) {
		nameRole = role;
		nn = WrapLines(role, spec.name, nameRight - x, ns, ne, kMax, &cutName);
		mm = hasMeta ? WrapLines(FontRole::Small, spec.meta, right - x, ms, me, kMax, &cutMeta) : 0;
		nameLH = TextSize(role, "Ag").y;
		metaLH = TextSize(FontRole::Small, "Ag").y;
		if (!cutName && !cutMeta && nn * nameLH + mm * metaLH <= roomH) break;
	}
	// Still too tall: the name keeps what fits (at least one line), the meta gets what is left, and the
	// last line of each that lost text ends in an ellipsis.
	if (cutName || cutMeta || nn * nameLH + mm * metaLH > roomH) {
		const int fitLines = std::max(1, (int)((roomH + 0.5f) / std::max(nameLH, metaLH)));
		const int nameKeep = std::min(nn, std::max(1, hasMeta ? fitLines - 1 : fitLines));
		cutName = cutName || nameKeep < nn;
		nn = nameKeep;
		const int metaKeep = std::min(mm, std::max(0, fitLines - nn));
		cutMeta = cutMeta || metaKeep < mm;
		mm = metaKeep;
	}
	const float top = cy - (nn * nameLH + mm * metaLH) * 0.5f;
	if (tw > 0.0f)
		TextIn(DL(), FontRole::NumSmall, Rect(right - tw, top, right, top + nameLH), Ink::Muted, spec.trailing, 1.0f);
	char cut[256];
	for (int i = 0; i < nn; ++i) {
		const ImVec2 at(x, top + nameLH * (float)i);
		if (cutName && i == nn - 1) Text(DL(), nameRole, at, Ink::Body, Ellipsize(nameRole, ns[i], nameRight - x, cut, sizeof(cut)));
		else Text(DL(), nameRole, at, Ink::Body, ns[i], ne[i]);
	}
	for (int i = 0; i < mm; ++i) {
		const ImVec2 at(x, top + nn * nameLH + metaLH * (float)i);
		if (cutMeta && i == mm - 1) Text(DL(), FontRole::Small, at, Ink::Muted, Ellipsize(FontRole::Small, ms[i], right - x, cut, sizeof(cut)));
		else Text(DL(), FontRole::Small, at, Ink::Muted, ms[i], me[i]);
	}
	if (spec.hasSwitch && spec.switchOn) {
		ImGui::PushID(id);
		const bool t = Switch("sw", Rect(r.max.x - S(14.0f) - S(Metric::SwitchW), r.min.y, r.max.x - S(14.0f), r.max.y), *spec.switchOn);
		ImGui::PopID();
		if (spec.switchChanged) *spec.switchChanged = t;
	}
	return pressed;
}

float KeycapWidth(const char* key) { return std::max(S(20.0f), TextSize(FontRole::Tiny, key).x + S(10.0f)); }

void Keycap(ImDrawList* dl, const Rect& r, const char* key) {
	const Surface& s = Surf();
	dl->AddRectFilled(r.min, r.max, s.keycap, S(3.0f));
	dl->AddRect(r.min, r.max, Rgb(0xffffff, 0x1a), S(3.0f), 0, 1.0f);
	const ImVec2 sz = TextSize(FontRole::Tiny, key);
	Text(dl, FontRole::Tiny, ImVec2(r.Center().x - sz.x * 0.5f, r.Center().y - sz.y * 0.5f), Ink::Body, key);
}

void ShortcutRow(ImDrawList* dl, const Rect& r, const char* const* keys, int nKeys, const char* action) {
	float x = r.min.x;
	const float h = S(18.0f);
	const float y = r.Center().y - h * 0.5f;
	for (int i = 0; i < nKeys; ++i) {
		const float w = KeycapWidth(keys[i]);
		Keycap(dl, Rect(x, y, x + w, y + h), keys[i]);
		x += w + S(i + 1 < nKeys ? 4.0f : 8.0f);
	}
	char cut[120];
	TextIn(dl, FontRole::Small, Rect(x, r.min.y, r.max.x, r.max.y), Ink::Muted, Ellipsize(FontRole::Small, action, r.max.x - x, cut, (int)sizeof(cut)), 0.0f);
}

// ---------------------------------------------------------------------------------------------- Bars

int TabStrip(const char* id, const Rect& r, const char* const* labels, const Workspace* ws, int n, int active) {
	const bool vf = CurrentScope().layout == Layout::Viewfinder;
	ImGui::PushID(id);
	DL()->AddRectFilled(r.min, r.max, vf ? Rgb(0xffffff, 0x0f) : Rgb(0x0b0c0e), vf ? r.H() * 0.5f : S(6.0f));
	if (!vf) DL()->AddRect(r.min, r.max, Rgb(0xffffff, 0x0f), S(6.0f), 0, 1.0f);
	const float pad = S(3.0f);
	float x = r.min.x + pad;
	int clicked = -1;
	for (int i = 0; i < n; ++i) {
		const float w = TextSize(FontRole::BodyBold, labels[i]).x + S(32.0f);
		const Rect t(x, r.min.y + pad, x + w, r.max.y - pad);
		bool hovered, held;
		ImGui::PushID(i);
		if (Behave(ImGui::GetID("t"), t, true, &hovered, &held)) clicked = i;
		ImGui::PopID();
		const Accent& a = AccentFor(ws[i]);
		const bool on = i == active;
		if (on) DL()->AddRectFilled(t.min, t.max, vf ? a.base : a.tint, vf ? t.H() * 0.5f : S(4.0f));
		else if (hovered) DL()->AddRectFilled(t.min, t.max, Rgb(0xffffff, 0x0a), vf ? t.H() * 0.5f : S(4.0f));
		const ImU32 ink = on ? (vf ? a.ink : a.base) : (hovered ? Ink::Body : (vf ? Rgb(0xc9d0d8) : Ink::Muted));
		TextIn(DL(), on ? FontRole::BodyBold : FontRole::BodyStrong, t, ink, labels[i], 0.5f);
		x += w + S(2.0f);
	}
	ImGui::PopID();
	return clicked;
}

bool RailItem(const char* id, const Rect& r, Icon icon, const char* label, bool selected) {
	const bool vf = CurrentScope().layout == Layout::Viewfinder;
	const ImGuiID iid = ImGui::GetID(id);
	bool hovered, held;
	const bool pressed = Behave(iid, r, true, &hovered, &held);
	const float hot = Tween(iid + 1, hovered ? 1.0f : 0.0f, Motion::Hover);
	const Accent& a = Acc();
	if (vf) {
		if (selected) DL()->AddRectFilled(r.min, r.max, a.tint, S(8.0f));
		else if (hot > 0.0f) DL()->AddRectFilled(r.min, r.max, Rgb(0xffffff, (uint32_t)(0x0c * hot)), S(8.0f));
	} else {
		if (selected) {
			DL()->AddRectFilled(r.min, r.max, Rgb(0xffffff, 0x0a));
			DL()->AddRectFilled(ImVec2(r.min.x, r.min.y + S(10.0f)), ImVec2(r.min.x + S(3.0f), r.max.y - S(10.0f)), a.base, S(2.0f));
		} else if (hot > 0.0f) {
			DL()->AddRectFilled(r.min, r.max, Rgb(0xffffff, (uint32_t)(0x06 * hot)));
		}
	}
	const ImU32 ink = selected ? (vf ? IM_COL32_WHITE : Ink::Strong) : Mix(vf ? Rgb(0xaab2bd) : Ink::Muted, Ink::Body, hot);
	const ImU32 iconInk = selected ? (vf ? IM_COL32_WHITE : a.base) : ink;
	// The label wraps like any UI text ("Scene keys", "Customize player" at the space; a language with
	// no spaces between its characters inside the word), up to three lines; the icon gives way a
	// little for the third.
	const FontRole role = vf ? FontRole::Tiny : FontRole::Caption;
	const float lineH = TextSize(role, "Ag").y;
	const float maxW = r.W() - S(6.0f);
	const char* starts[3] = { label, label, label };
	const char* ends[3] = { label, label, label };
	int lines = std::max(1, WrapLines(role, label, maxW, starts, ends, 3));
	// A word cut in two ("Настройк/а игрока") takes a little of the card's margin instead. Characters
	// of three bytes are the scripts that do break anywhere.
	bool cutWord = false;
	for (int i = 0; vf && i + 1 < lines; ++i)
		cutWord = cutWord || (starts[i + 1] == ends[i] && ends[i] > label && ends[i][-1] != ' ' && (unsigned char)*ends[i] < 0xE0);
	if (cutWord) lines = std::max(1, WrapLines(role, label, r.W() + S(8.0f), starts, ends, 3));
	float iconS = S(lines >= 3 ? (vf ? 15.0f : 16.0f) : (vf ? 18.0f : 20.0f));
	float gap = S(lines >= 3 ? 3.0f : 4.0f);
	// An item shortened to fit a small rail takes a smaller icon, then drops its label for a tooltip.
	if (iconS + gap + lineH * (float)lines > r.H()) { iconS = S(15.0f); gap = S(2.0f); }
	const float total = iconS + gap + lineH * (float)lines;
	if (total > r.H()) {
		DrawIcon(DL(), icon, r.Center(), std::min(S(vf ? 18.0f : 20.0f), r.H() * 0.7f), iconInk);
		Tooltip(label);
		return pressed;
	}
	float y = r.Center().y - total * 0.5f;
	DrawIcon(DL(), icon, ImVec2(r.Center().x, y + iconS * 0.5f), iconS, iconInk);
	y += iconS + gap;
	// Rail labels are sentence case, not captions: tracked text would not fit 72 px.
	for (int i = 0; i < lines; ++i) {
		const float lw = TextSize(role, starts[i], ends[i]).x;
		Text(DL(), role, ImVec2(r.Center().x - lw * 0.5f, y + lineH * (float)i), ink, starts[i], ends[i]);
	}
	return pressed;
}

bool SearchField(const char* id, const Rect& r, char* buf, int bufSize, const char* hint, const char* shortcut,
	bool focusNow) {
	const bool vf = CurrentScope().layout == Layout::Viewfinder;
	const float rad = vf ? r.H() * 0.5f : S(4.0f);
	DL()->AddRectFilled(r.min, r.max, vf ? Rgb(0x000000, 0x59) : Rgb(0x0b0c0e), rad);
	if (!vf) DL()->AddRect(r.min, r.max, Rgb(0xffffff, 0x1a), rad, 0, 1.0f);
	const float ix = r.min.x + S(vf ? 14.0f : 12.0f);
	DrawIcon(DL(), Icon::Search, ImVec2(ix + S(3.0f), r.Center().y), S(14.0f), Ink::Faint, 2.0f);
	float right = r.max.x - S(8.0f);
	if (shortcut && *shortcut) {
		const float w = TextSize(FontRole::Tiny, shortcut).x + S(10.0f);
		const Rect cap(right - w, r.Center().y - S(8.0f), right, r.Center().y + S(8.0f));
		DL()->AddRect(cap.min, cap.max, Rgb(0xffffff, 0x26), S(3.0f), 0, 1.0f);
		TextIn(DL(), FontRole::Tiny, cap, Ink::Muted, shortcut, 0.5f);
		right -= w + S(8.0f);
	}
	const float tx = ix + S(14.0f);
	ImGui::PushID(id);
	ImGui::PushFont(Font(FontRole::Body));
	ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
	ImGui::PushStyleColor(ImGuiCol_Text, Ink::Body);
	ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, Fade(Acc().base, 0.35f));
	ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
	ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
	const float th = ImGui::GetFontSize();
	ImGui::SetCursorScreenPos(ImVec2(tx, r.Center().y - th * 0.5f));
	ImGui::SetNextItemWidth(std::max(S(20.0f), right - tx));
	if (focusNow) ImGui::SetKeyboardFocusHere();
	const bool changed = ImGui::InputText("##q", buf, (size_t)bufSize);
	if (!buf[0] && !ImGui::IsItemActive()) {
		char fit[160];
		DL()->AddText(Font(FontRole::Body), th, ImVec2(tx, r.Center().y - th * 0.5f), Ink::Faint,
			Ellipsize(FontRole::Body, hint, right - tx, fit, sizeof(fit)));
	}
	ImGui::PopStyleVar(2);
	ImGui::PopStyleColor(3);
	ImGui::PopFont();
	ImGui::PopID();
	return changed;
}

void Tooltip(const char* text) {
	if (!text || !*text || !ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_AllowWhenDisabled)) return;
	const ImVec2 m = ImGui::GetIO().MousePos;
	const ImVec2 ds = ImGui::GetIO().DisplaySize;
	// A long tip wraps, so it stays readable and never runs off a narrow screen.
	const char* starts[8];
	const char* ends[8];
	const int lines = std::max(1, WrapLines(FontRole::Small, text, std::min(S(460.0f), ds.x - S(32.0f)), starts, ends, 8));
	const float lineH = TextSize(FontRole::Small, "Ag").y;
	float textW = 0.0f;
	for (int i = 0; i < lines; ++i) textW = std::max(textW, TextSize(FontRole::Small, starts[i], ends[i]).x);
	Rect r = Rect::XYWH(m.x + S(14.0f), m.y + S(18.0f), textW + S(16.0f), lineH * (float)lines + S(10.0f));
	// Kept on screen: a control at the right or bottom edge puts its tip on the other side.
	if (r.max.x > ds.x - S(4.0f)) r = Rect::XYWH(std::max(S(4.0f), m.x - S(8.0f) - r.W()), r.min.y, r.W(), r.H());
	if (r.max.y > ds.y - S(4.0f)) r = Rect::XYWH(r.min.x, m.y - S(8.0f) - r.H(), r.W(), r.H());
	ImDrawList* dl = ImGui::GetForegroundDrawList();
	dl->AddRectFilled(r.min, r.max, Rgb(0x1a1d22, 0xf5), S(4.0f));
	dl->AddRect(r.min, r.max, Rgb(0xffffff, 0x1f), S(4.0f), 0, 1.0f);
	for (int i = 0; i < lines; ++i)
		Text(dl, FontRole::Small, ImVec2(r.min.x + S(8.0f), r.min.y + S(5.0f) + lineH * (float)i), Ink::Body, starts[i], ends[i]);
}

bool AnyHovered() { return ImGui::GetIO().WantCaptureMouse; }

} // namespace Ui
} // namespace Filmmaker
