// The Takes line (Takes::GetHudStatus). Display only.
//
// A small pill at the top centre of the screen that says a take is recording or playing, so the state
// shows with the Config panel closed (offline matches; the feature says nothing during a demo). A
// recording wears a red dot.

#include "HudCommon.h"

#include "../UiText.h"

#include <algorithm>
#include <cmath>

namespace Filmmaker {
namespace Ui {

namespace {

using TK = HudModel::Takes;

// The pill's rect when it last drew (TakesLineRect), and that frame.
Rect s_pill;
int s_pillFrame = -100;

// The widest the line has been in its current state (1080p pixels): the running times would otherwise
// resize the centred pill, and shift its text, every second.
TK::Kind s_widthKind = TK::Kind::None;
float s_widthMax = 0.0f;

const char* LineText(const TK& t) {
	switch (t.kind) {
	case TK::Kind::Recording: return TF("REC {0}  {1} to stop", t.a.c_str(), t.recordKey.c_str());
	case TK::Kind::Playing:
		if (t.b.empty()) return TF("PLAYING {0}  {1} to stop", t.a.c_str(), t.playKey.c_str());
		return TF("PLAYING {0} / {1}  {2} to stop", t.a.c_str(), t.b.c_str(), t.playKey.c_str());
	case TK::Kind::DemoRecording: return TF("DEMO {0} / {1}", t.a.c_str(), t.b.c_str());
	case TK::Kind::AddingBots: return T("Adding bots...");
	case TK::Kind::GettingReady: return T("Getting ready...");
	case TK::Kind::Dead: return TF("You are dead. {0} brings you back", t.playKey.c_str());
	case TK::Kind::DeadPlays: return TF("You are dead. {0} plays and brings you back", t.playKey.c_str());
	default: return "";
	}
}

class TakesLineHudImpl : public Hud {
public:
	const char* Key() const override { return "takes"; }

	bool Visible(PanelCtx& c) override { return c.m.hud.takes.kind != TK::Kind::None; }

	void Draw(PanelCtx& c, const Rect& game) override {
		const TK& t = c.m.hud.takes;
		const char* text = LineText(t);
		if (!*text) return;
		const bool rec = t.kind == TK::Kind::Recording;
		ImDrawList* dl = HudBackground();
		// Digits in fixed cells and the width held at its widest for this state: the pill keeps still
		// while its times count up.
		const ImVec2 sz = TextSize(FontRole::Title, text);
		if (t.kind != s_widthKind) { s_widthKind = t.kind; s_widthMax = 0.0f; }
		s_widthMax = std::max(s_widthMax, TabularTextWidth(FontRole::Title, text) / S(1.0f));
		const float padX = S(12.0f), padY = S(5.0f), dot = rec ? S(10.0f) + S(8.0f) : 0.0f;
		const float w = std::ceil(padX * 2.0f + dot + s_widthMax * S(1.0f)), h = padY * 2.0f + sz.y;
		const float x = std::floor(game.Center().x - w * 0.5f), y = std::floor(game.min.y + S(72.0f));
		// Clear of the bars: Viewfinder's floating top bar, Studio's viewer header.
		const Rect pill = ClearDown(Rect::XYWH(x, y, w, h), game, PanelRects(game));
		s_pill = pill;
		s_pillFrame = ImGui::GetFrameCount();
		const Surface& s = HudSurface();
		FrostedPanel(dl, pill, s, S(s.controlRadius));
		if (rec) dl->AddCircleFilled(ImVec2(pill.min.x + padX + S(5.0f), pill.Center().y), S(5.0f), Ink::Danger);
		TabularText(dl, FontRole::Title, ImVec2(pill.min.x + padX + dot, pill.min.y + padY), Ink::Strong, text);
	}
};

} // namespace

Hud* TakesLineHud() {
	static TakesLineHudImpl s;
	return &s;
}

bool TakesLineRect(Rect& out) {
	if (s_pillFrame != ImGui::GetFrameCount()) return false;
	out = s_pill;
	return true;
}

} // namespace Ui
} // namespace Filmmaker
