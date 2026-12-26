#pragma once

// The onboarding panel: one full-screen Panorama root (#MvmOnboardingRoot) with Clappy, the
// clapperboard guide, and his speech bubble.
//
// Like the easter-egg overlay it lives in WHICHEVER context is up -- the main menu, or the in-game
// HUD once a map or demo is loaded -- and is rebuilt when the context changes. It is built only
// while the tour is open (the first launch, or `mvm_onboarding`: Onboarding/Onboarding.h), so it
// costs nothing otherwise.
//
//   C++ -> JS : attribute "state" (tour state + cursor + dock height), then
//               $.MvmOnboarding.render() every frame while the guide is up.
//   JS  -> C++: the bubble's buttons issue `mirv_filmmaker onboarding ...` console commands.

#include "PanoramaBridge.h"

#include <string>

namespace Filmmaker {

class OnboardingHud {
public:
	// Main/UI thread, once per frame from Filmmaker::RunMainThreadFrame.
	void RunFrame();

private:
	bool BuildIfNeeded();
	void Teardown();

	PanoramaBridge m_bridge;
	void* m_context = nullptr;
	void* m_root = nullptr;
	short m_symState = -1;
	bool m_built = false;
	bool m_wasOn = false;
	std::string m_lastJson;
};

OnboardingHud& OnboardingHudRef();

} // namespace Filmmaker
