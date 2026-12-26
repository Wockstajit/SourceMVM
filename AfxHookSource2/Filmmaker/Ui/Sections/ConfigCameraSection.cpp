// Config › Camera: the camera effects as eight cards. Smooth View and Handheld Camera move the view;
// Weapon Recoil, Weapon Bob and Viewmodel move and place the gun; Depth of Field, Lens Flare and Lens
// Rain are the lens. The list holds the cards, each with its own on/off switch; the inspector holds
// the selected card's controls (ConfigCameraMotion.cpp and ConfigCameraLens.cpp), and the head holds
// its Reset and master switch. This replaces the CAMERA tab of the Panorama Config panel
// (ConfigHudCameraTabJs.h, ConfigHudLensTabJs.h) with the same controls and the same console lines.
//
// Rules kept from the Panorama cards: a card's master switch and Reset sit in its head, so a card can
// be switched off and reset without reading its rows; a row that does not apply is disabled in place.

#include "ConfigCameraUi.h"
#include "EffectsButtonRow.h"   // ConfirmedButton

namespace Filmmaker {
namespace Ui {

namespace {

enum Card { kSmooth = 0, kHandheld, kRecoil, kBob, kViewmodel, kDof, kFlare, kRain, kCardCount };

// The card's edge colour in the list (UiTheme Edge::).
constexpr ImU32 kEdgeView = Edge::View;
constexpr ImU32 kEdgeRecoil = Edge::Recoil;
constexpr ImU32 kEdgeBob = Edge::Bob;
constexpr ImU32 kEdgeViewmodel = Edge::Viewmodel;
constexpr ImU32 kEdgeFlare = Edge::Flare;
constexpr ImU32 kEdgeRain = Edge::Rain;

struct CardInfo {
	const char* name;      // English; T() at draw
	const char* group;     // the list caption it sits under
	ImU32 edge;
	const char* toggle;    // the master switch's console line, nullptr: the card has none
	const char* tip;       // the switch's tooltip
};

const CardInfo kCards[kCardCount] = {
	{ TX("Smooth view"), TX("Motion"), kEdgeView, "mirv_filmmaker smoothview toggle", TX("Adds breathing, strafe tilt, and movement effects.") },
	{ TX("Handheld camera"), TX("Motion"), kEdgeView, "mirv_filmmaker handheld toggle", TX("Adds natural handheld camera movement.") },
	{ TX("Weapon recoil"), TX("Weapon"), kEdgeRecoil, "mirv_filmmaker weaponrecoil toggle",
		TX("The weapon kicks back and the muzzle climbs with each shot, then it settles.") },
	{ TX("Weapon bob"), TX("Weapon"), kEdgeBob, "mirv_filmmaker weaponbob toggle",
		TX("The gun sways as the player moves, lags and rotates behind the aim, and breathes at rest. Moves the weapon, not the view.") },
	{ TX("Viewmodel"), TX("Weapon"), kEdgeViewmodel, nullptr, nullptr },
	{ TX("Depth of field"), TX("Lens"), kEdgeViewmodel, "mirv_filmmaker lens dof toggle quiet",
		TX("Blurs what is in front of and behind the focus distance.") },
	{ TX("Lens flare"), TX("Lens"), kEdgeFlare, "mirv_filmmaker lens flare toggle quiet",
		TX("Adds lens flare to the brightest small lights in the picture.") },
	{ TX("Lens rain"), TX("Lens"), kEdgeRain, "mirv_filmmaker lens rain toggle quiet", TX("Show water on the lens while scene weather is raining.") },
};

bool CardOn(const ConfigCameraModel& m, int card) {
	switch (card) {
	case kSmooth: return m.smoothView.on;
	case kHandheld: return m.handheld.on;
	case kRecoil: return m.recoil.on;
	case kBob: return m.bob.on;
	case kDof: return m.lens.On(LensModel::DofOn);
	case kFlare: return m.lens.On(LensModel::FlareOn);
	case kRain: return m.lens.On(LensModel::RainOn);
	default: return false;
	}
}

bool CardAtDefault(const ConfigCameraModel& m, int card) {
	switch (card) {
	case kSmooth: return m.smoothView.isDefault;
	case kHandheld: return m.handheld.isDefault;
	case kRecoil: return m.recoil.isDefault;
	case kBob: return m.bob.isDefault;
	case kViewmodel: return m.viewmodel.isDefault;
	case kDof: return m.lens.dofDefault;
	case kFlare: return m.lens.flareDefault;
	default: return m.lens.rainDefault;
	}
}

// A card's Reset: the same lines the Panorama header chip ran, in the same order.
void ResetCard(Actions& act, int card) {
	switch (card) {
	case kSmooth: act.Run("mirv_filmmaker smoothview reset"); act.Run("mirv_filmmaker fisheye off"); break;
	case kHandheld: act.Run("mirv_filmmaker handheld reset quiet"); break;
	case kRecoil:
		act.Run("mirv_filmmaker weaponrecoil reset quiet");
		act.Run("mirv_filmmaker pivot recoil reset");
		act.Run("mirv_filmmaker pivotorb recoil off quiet");
		break;
	case kBob:
		act.Run("mirv_filmmaker weaponbob reset");
		act.Run("mirv_filmmaker pivot bob reset");
		act.Run("mirv_filmmaker pivotorb bob off quiet");
		break;
	case kViewmodel: act.Run("mirv_viewmodel reset"); act.Run("mirv_fov default"); act.Run("mirv_filmmaker legs on"); break;
	case kDof: act.Run("mirv_filmmaker lens reset dof quiet"); break;
	case kFlare: act.Run("mirv_filmmaker lens reset flare quiet"); break;
	default: act.Run("mirv_filmmaker lens reset rain quiet"); break;
	}
}

// ASCII lower-casing, for the shape word inside a sentence (the Panorama summary lower-cased it too).
std::string Lower(const char* s) {
	std::string out = s;
	for (char& ch : out)
		if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
	return out;
}

int Rounded(float v) { return (int)std::lround(v); }

// What the card is doing, in the values you would otherwise open it to read.
std::string CardSummary(const ConfigCameraModel& m, int card) {
	switch (card) {
	case kSmooth: {
		const auto& s = m.smoothView;
		if (!s.on) return T("Off");
		return Fmt("%s \xC2\xB7 %s \xC2\xB7 %s", T("Breathing"), s.tiltEnabled ? TF("tilt {0}", Rounded(s.tilt)) : T("tilt off"),
			(s.falling || s.jumping || s.fisheye) ? T("effects on") : T("effects off"));
	}
	case kHandheld: {
		const auto& h = m.handheld;
		if (!h.on) return T("Off");
		return Fmt("%s \xC2\xB7 %s \xC2\xB7 %s", TF("Drift {0}%", Rounded(h.drift)), TF("curves {0}%", Rounded(h.curve)),
			TF("lock {0}%", Rounded(h.centerLock)));
	}
	case kRecoil: {
		const auto& r = m.recoil;
		if (!r.on) return T("Off");
		return Fmt("%s \xC2\xB7 %s \xC2\xB7 %s", TF("{0}% kick", Rounded(r.amount)),
			r.style == "style2" ? T("snappy") : r.style == "style1" ? T("springy") : T("grounded"), TF("camera {0}%", Rounded(r.camRot)));
	}
	case kBob: {
		const auto& b = m.bob;
		if (!b.on) return T("Off");
		return Fmt("%d%% \xC2\xB7 %s \xC2\xB7 %s", Rounded(b.amount), TF("sway {0}%", Rounded(b.sway)),
			TF("camera share {0}%", Rounded(b.cameraShare)));
	}
	case kViewmodel: {
		const auto& v = m.viewmodel;
		std::string s = v.camFovOn ? Fmt("%d\xC2\xB0 \xC2\xB7 ", Rounded(v.camFov)) : "";
		s += v.perPlayer ? std::string(T("Per-player"))
			: std::string(Fmt("%s \xC2\xB7 %s \xC2\xB7 %s", T("Shared"), TF("weapon FOV {0}", Rounded(v.fov)),
				v.leftHanded ? T("left-handed") : T("right-handed")));
		return s;
	}
	case kDof: {
		const LensModel& L = m.lens;
		if (!L.On(LensModel::DofOn)) return T("Off");
		const bool zone = L.On(LensModel::DofMode);
		const bool follow = L.On(LensModel::DofFollowFov);
		const float focal = (follow && L.focalNow > 0.0f) ? L.focalNow : L[LensModel::DofFocalLength];
		std::string s;
		if (zone) {
			s = T("Zones");
		} else {
			if (L.On(LensModel::DofAuto)) s = std::string(T("Auto")) + " \xC2\xB7 ";
			s += Fmt("%.0fmm f/%.1f", (double)focal, (double)L[LensModel::DofFstop]);
		}
		static const char* const shapes[] = { TX("Circle"), TX("Polygon"), TX("Star"), TX("Heart"), TX("Ring"), TX("Custom") };
		const int shape = std::clamp(Rounded(L[LensModel::DofShape]), 0, 5);
		s += " \xC2\xB7 " + Lower(T(shapes[shape]));
		if (L[LensModel::DofGamma] > 0.0f) s += std::string(" \xC2\xB7 ") + TF("gamma {0}", Fmt("%.1f", (double)L[LensModel::DofGamma]));
		return s;
	}
	case kFlare: {
		const LensModel& L = m.lens;
		if (!L.On(LensModel::FlareOn)) return T("Off");
		const int ghosts = Rounded(L[LensModel::FlareGhosts]);
		return Fmt("%s \xC2\xB7 %s \xC2\xB7 %s \xC2\xB7 %s", TN(ghosts, "{0} ghost", "{0} ghosts"),
			L[LensModel::FlareStreak] > 0.0f ? T("streak on") : T("streak off"),
			L[LensModel::FlareStar] > 0.0f ? T("spikes on") : T("spikes off"),
			TF("from {0}", Fmt("%.2f", (double)L[LensModel::FlareThreshold])));
	}
	default: {
		const LensModel& L = m.lens;
		if (!L.On(LensModel::RainOn)) return T("Off");
		return Fmt("%s %.0f%% \xC2\xB7 %s", T("Amount"), (double)L[LensModel::RainAmount],
			TF("slide {0}", Fmt("%.1f", (double)L[LensModel::RainSlide])));
	}
	}
}

class ConfigCameraSection final : public Section {
public:
	Workspace Space() const override { return Workspace::Config; }
	const char* Key() const override { return "config.camera"; }
	const char* Label() const override { return TX("Camera"); }
	Icon RailIcon() const override { return Icon::Camera; }

	// ------------------------------------------------------------------------------------- list
	bool HasList(PanelCtx&) override { return true; }

	float List(PanelCtx& c, const Rect& area, float scroll) override {
		const ConfigCameraModel& m = c.m.configCamera;
		const float rowH = S(Metric::ListRowH);
		float y = area.min.y - scroll;
		const int sel = Selected(c);
		ImDrawList* dl = ImGui::GetWindowDrawList();
		const char* lastGroup = nullptr;
		for (int i = 0; i < kCardCount; ++i) {
			const CardInfo& info = kCards[i];
			if (!lastGroup || strcmp(lastGroup, info.group) != 0) {
				lastGroup = info.group;
				const float capH = S(26.0f);
				const float ty = y + (capH - TextSize(FontRole::Tiny, "A").y) * 0.5f + S(2.0f);
				Caption(dl, ImVec2(area.min.x + S(14.0f), ty), Ink::Faint, T(info.group), 1.6f, FontRole::Tiny);
				y += capH;
			}
			const std::string meta = CardSummary(m, i);
			bool on = CardOn(m, i);
			bool toggled = false;
			ListRowSpec spec;
			spec.name = T(info.name);
			spec.meta = meta.c_str();
			spec.selected = i == sel;
			spec.marker = ListRowSpec::Marker::Square;
			spec.markerColor = info.edge;
			spec.hasSwitch = info.toggle != nullptr;
			spec.switchOn = &on;
			spec.switchChanged = &toggled;
			const float h = std::max(rowH, ListRowHeight(spec, area.W()));
			ImGui::PushID(i);
			const bool clicked = ListRow("card", Rect(area.min.x, y, area.max.x, y + h), spec);
			ImGui::PopID();
			if (clicked && i != sel) {
				c.Value("config.camera.card", 0.0f) = (float)i;
				c.ui.Touch();
			}
			if (toggled && info.toggle) c.act.Run("%s", info.toggle);
			y += h;
		}
		y += S(8.0f);
		return y - (area.min.y - scroll);
	}

	// ------------------------------------------------------------------------------------- head
	void Head(PanelCtx& c, InspectorHead& h) override {
		const int card = Selected(c);
		const CardInfo& info = kCards[card];
		m_caption = std::string(T("Camera")) + " \xC2\xB7 " + T(info.group);
		const std::string note = CardSummary(c.m.configCamera, card);
		m_summary = (info.toggle && CardOn(c.m.configCamera, card)) ? std::string(T("On")) + " \xC2\xB7 " + note : note;
		h.caption = m_caption.c_str();
		h.title = T(info.name);
		h.titleNote = nullptr;
		h.summary = m_summary.c_str();
	}

	float HeadActionsWidth(PanelCtx& c) override {
		const int card = Selected(c);
		const float gap = S(8.0f);
		float w = ButtonWidth(T("Reset"));
		if (kCards[card].toggle) w += gap + S(Metric::SwitchW) + S(6.0f);
		if (card == kRecoil) w += gap + ButtonWidth(T("Test Shot"));
		return w;
	}

	void HeadActions(PanelCtx& c, const Rect& r) override {
		const int card = Selected(c);
		const CardInfo& info = kCards[card];
		const float gap = S(8.0f), h = S(Surf().controlH);
		const float y = r.Center().y - h * 0.5f;
		float x = r.max.x;
		if (info.toggle) {
			bool on = CardOn(c.m.configCamera, card);
			const float w = S(Metric::SwitchW) + S(6.0f);
			if (Switch("master", Rect(x - w, r.min.y, x, r.max.y), on)) c.act.Run("%s", info.toggle);
			Tooltip(T(info.tip));
			x -= w + gap;
		}
		const float rw = ButtonWidth(T("Reset"));
		if (Button("reset", Rect(x - rw, y, x, y + h), T("Reset"), ButtonKind::Quiet, !CardAtDefault(c.m.configCamera, card)))
			ResetCard(c.act, card);
		x -= rw + gap;
		if (card == kRecoil) {
			const float tw = ButtonWidth(T("Test Shot"));
			if (Button("test", Rect(x - tw, y, x, y + h), T("Test Shot"), ButtonKind::Primary, true, nullptr))
				c.act.Run("mirv_filmmaker weaponrecoil test");
			Tooltip(TF("Fires one kick with the settings you are editing. Shortcut: press {0} while Config is open.", c.m.shell.keyRecoilTest.c_str()));
		}
	}

	// ------------------------------------------------------------------------------------- inspector
	const char* CardWords(int card) override {
		switch (card) {
		case kSmooth: return "Smooth view;Fisheye Lens;Strafe Tilt;Breathing";
		case kHandheld: return "Handheld camera";
		case kRecoil: return "Weapon recoil";
		case kBob: return "Weapon bob";
		case kViewmodel: return "Viewmodel;Field of view;Weapon FOV;First-person legs;Left-handed";
		case kDof: return "Depth of field";
		case kFlare: return "Lens flare";
		case kRain: return "Lens rain";
		default: return nullptr;
		}
	}

	int Tabs(PanelCtx& c, const InspectorTab*& out) override {
		static const InspectorTab handheld[] = {
			{ TX("Movement"), "config.camera.hh.general config.camera.hh.movement" },
			{ TX("Curves"), "config.camera.hh.curves" },
			{ TX("Detail"), "config.camera.hh.detail" },
		};
		static const InspectorTab recoil[] = {
			{ TX("Weapon"), "config.camera.wr.scope config.camera.wr.preset config.camera.wr.weapon" },
			{ TX("Camera Shake"), "config.camera.wr.shake" },
			{ TX("Pivot"), "config.camera.wr.pivot" },
		};
		static const InspectorTab bob[] = {
			{ TX("Walk"), "config.camera.wb.walk" },
			{ TX("Look"), "config.camera.wb.look" },
			{ TX("Pivot"), "config.camera.wb.pivot" },
		};
		static const InspectorTab dof[] = {
			{ TX("Focus"), "config.camera.dof.focus", "Focus distance;Aperture;Focal length" },
			{ TX("Bokeh"), "config.camera.dof.bokeh" },
		};
		static const InspectorTab flare[] = {
			{ TX("Look"), "config.camera.flare.look" },
			{ TX("Detail"), "config.camera.flare.detail", "Lens dirt" },
		};
		switch (Selected(c)) {
		case kHandheld: out = handheld; return 3;
		case kRecoil: out = recoil; return 3;
		case kBob: out = bob; return 3;
		case kDof: out = dof; return 2;
		case kFlare: out = flare; return 2;
		default: out = nullptr; return 0;
		}
	}

	void Inspector(PanelCtx& c, Column& col) override {
		switch (Selected(c)) {
		case kSmooth: CfgCam::SmoothViewCard(c, col); break;
		case kHandheld: CfgCam::HandheldCard(c, col); break;
		case kRecoil: CfgCam::RecoilCard(c, col, m_recoil); break;
		case kBob: CfgCam::BobCard(c, col); break;
		case kViewmodel: CfgCam::ViewmodelCard(c, col); break;
		case kDof: CfgCam::DofCard(c, col); break;
		case kFlare: CfgCam::FlareCard(c, col); break;
		default: CfgCam::RainCard(c, col); break;
		}

		// The tab's footer: carry these settings into the next demo, and put all of them back.
		col.Gap(12.0f);
		bool keep = c.m.configCamera.keepCamera;
		if (!c.m.shell.Live()) { // a private match loads no demo
			if (SwitchRow("keep", col, T("Keep between demos"), keep, nullptr))
				c.act.Run("mirv_filmmaker effects keep camera %s", keep ? "on" : "off");
			Tooltip(TF("Carries {0} into the next demo you load. Off, each new demo starts from the defaults.",
				T("Smooth View, Handheld, Weapon Bob, recoil, lens effects, Field of view and Viewmodel")));
		}
		if (ConfirmedButton(col, "resetcam", c.Flag("config.camera.confirmreset", false), T("Reset camera"),
			T("Reset every camera setting?"), T("Reset camera")))
			c.act.Run("mirv_filmmaker effects reset camera");
	}

	// ------------------------------------------------------------------------------------- status
	void Status(PanelCtx& c, StatusLine& s) override {
		const DemoModel& d = c.m.demo;
		switch (d.view) {
		case DemoModel::View::ThirdPerson: s.mode = T("Third person"); break;
		case DemoModel::View::FreeCam: s.mode = T("Free cam"); break;
		case DemoModel::View::Path: s.mode = T("Path camera"); break;
		case DemoModel::View::Follow: s.mode = T("Follow"); break;
		default: s.mode = T("First person"); break;
		}
		s.badge = nullptr;
		m_who = d.spectated;
		s.headline = m_who.c_str();
		s.headlineNote = nullptr;
		// Which cards are on, so the picture can be read against them.
		m_on.clear();
		for (int i = 0; i < kCardCount; ++i) {
			if (!kCards[i].toggle || !CardOn(c.m.configCamera, i)) continue;
			if (!m_on.empty()) m_on += " \xC2\xB7 ";
			m_on += TF("{0} on", T(kCards[i].name));
		}
		s.detail = m_on.empty() ? nullptr : m_on.c_str();
	}

	int Shortcuts(PanelCtx& c, const Shortcut*& out) override {
		static Shortcut keys[] = {
			{ { "T" }, 1, TX("Test Shot") },
		};
		keys[0].keys[0] = c.m.shell.keyRecoilTest.c_str();
		out = keys;
		return (int)(sizeof(keys) / sizeof(keys[0]));
	}

private:
	// The selected card: UI-only state, kept with the shell's values so a layout switch keeps it.
	static int Selected(PanelCtx& c) {
		return std::clamp((int)c.Value("config.camera.card", 0.0f), 0, kCardCount - 1);
	}

	CfgCam::RecoilUi m_recoil;
	std::string m_caption, m_summary, m_who, m_on;
};

} // namespace

Section* MakeConfigCameraSection() {
	static ConfigCameraSection s;
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
