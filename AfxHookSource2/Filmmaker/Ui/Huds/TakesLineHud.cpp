// The Takes line (Takes::GetHudStatus). Display only.
//
// A high-contrast status pill at the top centre of the screen (below CS2's match clock) that says a
// take is recording or playing, so the state shows with the Config panel closed (offline matches;
// the feature says nothing during a demo). Each state wears a non-color-only badge/icon, semantic
// rim, inline keycap for its stop/respawn key, and a slim progress hairline when length is known.

#include "HudCommon.h"

#include "../UiText.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Filmmaker {
namespace Ui {

namespace {

using TK = HudModel::Takes;

// The pill's rect when it last drew (TakesLineRect), and that frame.
Rect s_pill;
int s_pillFrame = -100;

// The widest the text has been in its current sub-state (1080p pixels): running times would
// otherwise resize the centred pill, and shift its text, every second.
TK::Kind s_widthKind = TK::Kind::None;
bool s_widthHasLen = false;
FontRole s_widthRole = FontRole::Title;
std::string s_widthKey;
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

const std::string& ActiveKey(const TK& t) {
	static const std::string kEmpty;
	switch (t.kind) {
	case TK::Kind::Recording: return t.recordKey;
	case TK::Kind::Playing:
	case TK::Kind::Dead:
	case TK::Kind::DeadPlays: return t.playKey;
	default: return kEmpty;
	}
}

bool IsAsciiWordChar(unsigned char ch) {
	return (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '_';
}

// Finds `key` as a whole token inside `text` so a single-letter key (e.g. "R") never matches inside an
// ASCII word ("REC"), while still matching keys adjacent to CJK/non-ASCII text ("按F6停止").
const char* FindWholeKey(const char* text, const std::string& key) {
	if (!text || key.empty()) return nullptr;
	const size_t klen = key.size();
	for (const char* p = std::strstr(text, key.c_str()); p; p = std::strstr(p + 1, key.c_str())) {
		const bool leftOk = (p == text) || !IsAsciiWordChar((unsigned char)p[-1]);
		const bool rightOk = !IsAsciiWordChar((unsigned char)p[klen]);
		if (leftOk && rightOk) return p;
	}
	return nullptr;
}

// Fallback parser for "m:ss" strings when lengthSec/elapsedSec are unset (e.g. mockup stand-in).
int ParseClockSec(const std::string& s) {
	const size_t colon = s.find(':');
	if (colon == std::string::npos || colon == 0 || colon + 1 >= s.size()) return -1;
	int mins = 0, secs = 0;
	for (size_t i = 0; i < colon; ++i) {
		if (s[i] < '0' || s[i] > '9') return -1;
		mins = mins * 10 + (s[i] - '0');
	}
	for (size_t i = colon + 1; i < s.size(); ++i) {
		if (s[i] < '0' || s[i] > '9') return -1;
		secs = secs * 10 + (s[i] - '0');
	}
	return mins * 60 + secs;
}

float ProgressOf(const TK& t) {
	if (t.kind == TK::Kind::Recording) return 1.0f;
	if (t.kind != TK::Kind::Playing && t.kind != TK::Kind::DemoRecording) return -1.0f;
	int el = t.elapsedSec, len = t.lengthSec;
	if (len <= 0 && !t.b.empty()) {
		el = ParseClockSec(t.a);
		len = ParseClockSec(t.b);
	}
	if (len <= 0 || el < 0) return -1.0f;
	return std::clamp((float)el / (float)len, 0.0f, 1.0f);
}

class TakesLineHudImpl : public Hud {
public:
	const char* Key() const override { return "takes"; }

	bool Visible(PanelCtx& c) override { return c.m.hud.takes.kind != TK::Kind::None; }

	void Draw(PanelCtx& c, const Rect& game) override {
		HudScope scope;
		const TK& t = c.m.hud.takes;
		const char* text = LineText(t);
		if (!*text) return;

		const std::string& key = ActiveKey(t);
		const char* keyAt = FindWholeKey(text, key);
		char before[256] = {};
		const char* after = nullptr;
		if (keyAt) {
			const size_t n = std::min(sizeof(before) - 1, (size_t)(keyAt - text));
			std::memcpy(before, text, n);
			before[n] = '\0';
			after = keyAt + key.size();
		}

		const float padX = S(14.0f), padY = S(7.0f);
		const float badgeW = S(14.0f) + S(8.0f);
		const float capMargin = S(4.0f);
		const float keyCapW = keyAt ? (capMargin * 2.0f + HudKeycapWidth(key.c_str())) : 0.0f;

		auto measureText = [&](FontRole r) {
			if (!keyAt) return TabularTextWidth(r, text);
			return TabularTextWidth(r, before) + keyCapW + TabularTextWidth(r, after);
		};

		const Rect safe = HudSafeRect(game, false);
		const float maxPillW = std::max(S(180.0f), safe.W() - S(16.0f));
		FontRole role = FontRole::Title;
		float textW = measureText(role);
		if (padX * 2.0f + badgeW + textW > maxPillW) {
			role = FontRole::BodyBold;
			textW = measureText(role);
		}

		const bool hasLen = !t.b.empty();
		if (t.kind != s_widthKind || hasLen != s_widthHasLen || role != s_widthRole || key != s_widthKey) {
			s_widthKind = t.kind;
			s_widthHasLen = hasLen;
			s_widthRole = role;
			s_widthKey = key;
			s_widthMax = 0.0f;
		}
		const float unit = std::max(0.25f, S(1.0f));
		s_widthMax = std::max(s_widthMax, textW / unit);

		const float progress = ProgressOf(t);
		const float barExtra = progress >= 0.0f ? S(4.0f) : 0.0f;
		const float lineH = LineH(role);
		const float w = std::min(maxPillW, std::ceil(padX * 2.0f + badgeW + s_widthMax * unit));
		const float h = std::ceil(padY * 2.0f + lineH + barExtra);
		const float x = std::floor(game.Center().x - w * 0.5f);
		// Scales proportionally with game.H() (~73 px at 1080p clear of CS2's 66 px match clock,
		// compact inside Studio's framed viewer), and clears Viewfinder/Live's top bar via ClearDown.
		const float y = std::floor(std::max(safe.min.y, game.min.y + game.H() * 0.068f));
		const Rect pill = ClearDown(Rect::XYWH(x, y, w, h), game, PanelRects(game));
		s_pill = pill;
		s_pillFrame = ImGui::GetFrameCount();

		// Semantic tone & border per state (non-color-only: paired with distinct dot / Play / Warning icon).
		ImU32 tone = Ink::Soft;
		ImU32 border = 0;
		switch (t.kind) {
		case TK::Kind::Recording:     tone = Ink::Danger; border = Ink::DangerLine; break;
		case TK::Kind::Playing:       tone = Ink::Ok;     border = Fade(Ink::Ok, 0.55f); break;
		case TK::Kind::DemoRecording: tone = Acc().base;  border = Fade(Acc().base, 0.55f); break;
		case TK::Kind::Dead:
		case TK::Kind::DeadPlays:     tone = Ink::Warn;   border = Fade(Ink::Warn, 0.65f); break;
		default:                      tone = Ink::Soft;   border = 0; break;
		}

		ImDrawList* dl = HudBackground();
		GlassPill(dl, pill, 1.0f, border);

		const float cy = pill.min.y + (pill.H() - barExtra) * 0.5f;
		const ImVec2 badgeCenter(pill.min.x + padX + S(7.0f), cy);
		switch (t.kind) {
		case TK::Kind::Recording:
			dl->AddCircle(badgeCenter, S(6.5f), Fade(Ink::Danger, 0.45f), 0, std::max(1.0f, S(1.25f)));
			dl->AddCircleFilled(badgeCenter, S(4.25f), Ink::Danger);
			break;
		case TK::Kind::Playing:
			DrawIcon(dl, Icon::Play, badgeCenter, S(13.0f), Ink::Ok);
			break;
		case TK::Kind::DemoRecording:
			dl->AddCircleFilled(badgeCenter, S(4.5f), Acc().base);
			break;
		case TK::Kind::Dead:
		case TK::Kind::DeadPlays:
			DrawIcon(dl, Icon::Warning, badgeCenter, S(14.0f), Ink::Warn);
			break;
		default:
			dl->AddCircle(badgeCenter, S(4.5f), Ink::Soft, 0, std::max(1.0f, S(1.5f)));
			break;
		}

		const float textX = pill.min.x + padX + badgeW;
		const float textY = cy - lineH * 0.5f;
		dl->PushClipRect(ImVec2(textX, pill.min.y), ImVec2(pill.max.x - padX, pill.max.y), true);
		if (!keyAt) {
			TabularText(dl, role, ImVec2(textX, textY), Ink::Strong, text);
		} else {
			float cx = textX;
			if (before[0]) {
				TabularText(dl, role, ImVec2(cx, textY), Ink::Strong, before);
				cx += TabularTextWidth(role, before);
			}
			const float capW = HudKeycapWidth(key.c_str());
			const float capH = std::max(LineH(FontRole::SmallStrong) + S(6.0f), S(20.0f));
			HudKeycap(dl, Rect::XYWH(cx + capMargin, cy - capH * 0.5f, capW, capH), key.c_str());
			cx += capMargin * 2.0f + capW;
			if (after && *after) TabularText(dl, role, ImVec2(cx, textY), Ink::Soft, after);
		}
		dl->PopClipRect();

		if (progress >= 0.0f) HudProgressBar(dl, pill, progress, tone);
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
