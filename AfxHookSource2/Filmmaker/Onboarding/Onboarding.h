#pragma once

// Onboarding: Clappy the clapperboard shows a new user around in a short tour. It opens by itself
// once, at the main menu, the first time a 1.0 or newer release is launched. Escape or Skip ends it
// from any card. `mvm_onboarding` (or `mirv_filmmaker onboarding`) opens it again at any time.
//
// This module owns the tour STATE -- open/paused, route, step, chatter -- so it survives the
// Panorama context switch between the main menu and the in-game HUD. The words, the character and
// every animation live in the panel script (Panorama/OnboardingJs.h); its buttons come back here
// as console commands. Main/UI thread only: the console dispatch and the HUD pump both run there.

namespace advancedfx { class ICommandArgs; }

namespace Filmmaker {

struct OnboardingState {
	bool on = false;       // the guide is up
	bool leaving = false;  // still up, but waving goodbye: takes no input and is gone in a moment
	bool voice = true;     // chatter sound while he talks (on until the user turns it off)
	const char* route = ""; // "" (the opening) or "tour"
	int step = 0;          // card; one past the last card is the ending
	unsigned rev = 0;      // bumps on every change that should make him say his line again
	// Where the user dragged him: the panel's bottom-left corner as screen fractions. Negative
	// means "not placed", and the panel picks its own spot on the left.
	double posX = -1.0, posY = -1.0;
};

const OnboardingState& Onboarding_State();

// Every main-thread frame, before the panel reads the state: opens the tour on the first launch once
// the main menu has been up for a few seconds, and ends it on Escape and after the goodbye.
// `atMainMenu` is false while a level is loaded or loading, or a render runs. `onScreen` is false
// while the panel has to stay out of a recording or off a cleared screen (F8); Escape is not the
// tour's then.
void Onboarding_RunFrame(bool atMainMenu, bool onScreen, unsigned long long nowMs);

// Window-proc thread, for VK_ESCAPE's WM_KEYDOWN / WM_KEYUP only: ends the tour from any card. True
// when the key was spent on that. `elsewhere`: the key belongs to the console, a text field or CS2's
// Esc menu (EasterEggs_KeyboardElsewhere). `repeat`: the key is held.
bool Onboarding_OnEscape(unsigned msg, bool repeat, bool elsewhere);

// True when (x, y) is on Clappy himself (his bubble or the clapper). Such a press belongs to
// Panorama alone: the window procedure keeps it from the preview's click-to-steer, the free
// camera's click swallow and CS2.
bool Onboarding_ClickOnAssistant(int clientX, int clientY, int clientW, int clientH);

// `firstArg` is the index of the subcommand: 1 for mvm_onboarding, 2 for mirv_filmmaker onboarding.
void Onboarding_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd, int firstArg);

} // namespace Filmmaker
