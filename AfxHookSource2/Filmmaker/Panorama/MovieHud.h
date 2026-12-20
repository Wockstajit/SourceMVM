#pragma once

// MovieHud: whether the MOVIE DIRECTOR and CONTROLS cards are wanted. The cards themselves are drawn
// by the native UI (Ui/Huds/MovieHud.cpp), which reads this through MovieHud_Visible(). This is only
// the switch: `mirv_filmmaker hud`, F8 outside a demo, and the panels that cover the game.
//
// It stays in Panorama/ because the Panorama CONFIG panel and Camera Editor still hide the cards
// through HideFor while they are open.

namespace Filmmaker {

class MovieHud {
public:
	void SetVisible(bool v) { m_visible = v; }
	void Toggle() { m_visible = !m_visible; }
	bool Visible() const { return m_visible; }

	// Panels that cover the game (CONFIG, the Camera Editor) hide the cards while they do. Each one
	// holds its own bit: the cards stay hidden while any bit is set and come back as they were before
	// the first one hid them when the last one lets go, whatever order they open and close in.
	enum Hider : unsigned { HiderConfig = 1u, HiderEditor = 2u };
	void HideFor(Hider who, bool hide);

private:
	bool m_visible = true;           // shown by default while in a demo
	unsigned m_hiders = 0;           // HideFor bits
	bool m_visibleBeforeHide = true; // restored when the last hider lets go
};

MovieHud& MovieHudRef();

} // namespace Filmmaker
