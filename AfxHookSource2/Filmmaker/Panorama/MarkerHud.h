#pragma once

// MarkerHud: the camera path preview's clean frame in CS2's own HUD. The marker card and prompt banner
// are drawn by the native UI (Ui/Huds/MarkerHud.cpp). What is left here: while a path preview has
// the HUD hidden (Tab, CameraPath::PreviewHudHidden), every panel in CS2's HUD context is switched off,
// and switched back on when it ends. Those are Panorama panels, and no engine switch clears all of
// them (the HUD views live in the timeline's Panorama script), so this stays a small Panorama script
// with nothing of its own on screen.

#include "PanoramaBridge.h"

namespace Filmmaker {

class MarkerHud {
public:
	// Main/UI thread, once per frame from Filmmaker::RunMainThreadFrame.
	void RunFrame();

private:
	PanoramaBridge m_bridge;
	void* m_hudPanel = nullptr; // HUD context the panels were hidden in
	bool m_hidden = false;      // the panels are hidden there now
};

MarkerHud& MarkerHudRef();

} // namespace Filmmaker
