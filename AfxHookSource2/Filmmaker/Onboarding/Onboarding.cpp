#include "Onboarding.h"

#include "../Community/ToolVersion.h" // the release this runs on, and What's new, which shows first
#include "../Config/FilmmakerSettingsStore.h" // onboarding.seen
#include "../Debug/MvmDebugLog.h"
#include "../../WrpConsole.h"
#include "../../../Shared/AfxConsole.h"

#include <windows.h>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

namespace Filmmaker {

namespace {

OnboardingState g_state;

// The tour opens by itself once per user. A UI setting holds the version of the tour they have seen;
// nothing older ever wrote it, so everyone who updates to 1.0 sees it once, whatever they did with
// an earlier tutorial. `mvm_onboarding reset` stores kAskedFor, which also lets a dev build or an
// older release open it, to try out the first launch.
constexpr const char* kSeenKey = "onboarding.seen";
constexpr const char* kTourVersion = "1.0";
constexpr const char* kAskedFor = "no";
// The main menu has to stay up this long first: it is still loading for a moment, and a demo
// opened from the command line passes through it.
constexpr unsigned long long kMenuSettleMs = 5000;
// What's new opens on the same menu after an update. The tour follows once it is closed, or after
// this long if it never opened.
constexpr unsigned long long kWhatsNewWaitMs = 180000;
// Up this long counts as seen, so closing CS2 in the middle of the tour does not bring it back.
constexpr unsigned long long kSeenAfterMs = 10000;
// How long he takes to say goodbye. OnboardingJs.h plays it (BYE_MS there is the same number).
constexpr unsigned long long kGoodbyeMs = 2600;

bool g_autoDone = false;           // opened, or found already seen: never look again
unsigned long long g_menuSinceMs = 0;
unsigned long long g_upSinceMs = 0;      // on screen since; 0 = not up
unsigned long long g_leavingSinceMs = 0;
bool g_finished = false;           // the ending has been reached: the next time starts from the opening

// Escape: counted on the window thread, acted on in the main frame.
std::atomic<bool> g_escapeIsOurs{ false }; // the tour is on screen and takes the next Escape
std::atomic<int> g_escapeHits{ 0 };
int g_escapeSeen = 0;
bool g_escapeHeld = false; // window thread: this press was spent on the tour

// Where Clappy is on screen (`asst ...`), in client fractions (x0 y0 x1 y1).
struct ClickZone { float x0, y0, x1, y1; };
std::vector<ClickZone> g_asstZones;
std::mutex g_clickMutex; // the window procedure reads the zones; console commands write them
std::atomic<bool> g_wndOn{ false };

// The routes the panel script has cards for (Panorama/OnboardingRoutesJs.h). Anything else is
// rejected rather than shown as an empty bubble.
const char* const kRoutes[] = { "tour" };
constexpr int kMaxStep = 99; // a sanity bound; the panel knows each route's real length

const char* CanonicalRoute(const char* name) {
	if (!name) return nullptr;
	for (const char* r : kRoutes)
		if (0 == _stricmp(name, r)) return r;
	return nullptr;
}

void Changed(const char* why) {
	++g_state.rev;
	g_wndOn.store(g_state.on && !g_state.leaving, std::memory_order_release);
	if (MvmDebugLog_Active())
		MvmDebugLog_LinefAlways("onboarding", "%s: on=%d leaving=%d route=%s step=%d voice=%d rev=%u",
			why, g_state.on ? 1 : 0, g_state.leaving ? 1 : 0, g_state.route[0] ? g_state.route : "-",
			g_state.step, g_state.voice ? 1 : 0, g_state.rev);
}

void MarkSeen() {
	g_autoDone = true;
	if (FilmmakerSettings_UiString(kSeenKey, "") == kTourVersion) return;
	FilmmakerSettings_SetUi(kSeenKey, kTourVersion);
	// Written now: a user who skips and quits at once must not get it again.
	FilmmakerSettings_Flush();
}

// Opens it on the card it was left on, or on the opening.
void Open(bool fromTheStart, const char* why) {
	if (fromTheStart || g_finished) { g_state.route = ""; g_state.step = 0; g_finished = false; }
	g_state.on = true;
	g_state.leaving = false;
	Changed(why);
}

void ClearClickZones() {
	std::lock_guard<std::mutex> lock(g_clickMutex);
	g_asstZones.clear();
}

// Every way out comes here (Escape, Skip, the close box, Done). He says goodbye first, which takes
// no input and blocks nothing.
void Leave(const char* why) {
	if (!g_state.on || g_state.leaving) return;
	MarkSeen();
	g_state.leaving = true;
	g_leavingSinceMs = GetTickCount64();
	ClearClickZones();
	Changed(why);
}

void Hide(const char* why) {
	if (!g_state.on) return;
	g_state.on = false;
	g_state.leaving = false;
	g_upSinceMs = 0;
	ClearClickZones();
	Changed(why);
}

// The first launch: opens the tour once the main menu has settled.
void FirstLaunch(bool atMainMenu, unsigned long long nowMs) {
	if (g_autoDone) return;
	if (!atMainMenu) { g_menuSinceMs = 0; return; }
	if (!g_menuSinceMs) { g_menuSinceMs = nowMs; return; }
	const unsigned long long waited = nowMs - g_menuSinceMs;
	if (waited < kMenuSettleMs) return;
	const std::string seen = FilmmakerSettings_UiString(kSeenKey, "");
	const bool wanted = seen == kAskedFor || (seen != kTourVersion && ToolVersion_IsReleaseFrom(1, 0));
	if (g_state.on || !wanted) { g_autoDone = true; return; }
	if (waited < kWhatsNewWaitMs && ToolVersion_WhatsNewPending()) return;
	g_autoDone = true;
	Open(true, "first launch");
}

void PrintStatus() {
	advancedfx::Message("onboarding: %s, route=%s step=%d chatter=%s seen=%s\n",
		!g_state.on ? "off" : (g_state.leaving ? "leaving" : "open"),
		g_state.route[0] ? g_state.route : "(opening)", g_state.step, g_state.voice ? "on" : "off",
		FilmmakerSettings_UiString(kSeenKey, "never").c_str());
}

void PrintUsage(const char* cmd) {
	advancedfx::Message(
		"%s                  - open Clappy's tour (on the card you left it on)\n"
		"%s restart          - back to the opening\n"
		"%s off              - end it, as Escape and Skip do\n"
		"%s chatter on|off   - chatter sound while Clappy talks\n"
		"%s go tour <step>   - jump to a card (one past the last is the ending)\n"
		"%s pos reset        - put him back in his own spot after a drag\n"
		"%s reset            - open by itself at the main menu again, as on a first launch\n"
		"%s status\n",
		cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd);
}

} // namespace

const OnboardingState& Onboarding_State() { return g_state; }

void Onboarding_RunFrame(bool atMainMenu, bool onScreen, unsigned long long nowMs) {
	FirstLaunch(atMainMenu, nowMs);

	const int hits = g_escapeHits.load(std::memory_order_acquire);
	if (hits != g_escapeSeen) {
		g_escapeSeen = hits;
		Leave("escape");
	}
	// Nobody sees the goodbye while the panel is hidden.
	if (g_state.leaving && (!onScreen || nowMs - g_leavingSinceMs >= kGoodbyeMs)) Hide("gone");

	const bool up = g_state.on && !g_state.leaving && onScreen;
	if (!up) g_upSinceMs = 0;
	else if (!g_upSinceMs) g_upSinceMs = nowMs;
	else if (nowMs - g_upSinceMs >= kSeenAfterMs) MarkSeen();
	g_escapeIsOurs.store(up, std::memory_order_release);
}

bool Onboarding_OnEscape(unsigned msg, bool repeat, bool elsewhere) {
	if (msg == WM_KEYUP) {
		const bool held = g_escapeHeld;
		g_escapeHeld = false;
		return held;
	}
	if (msg != WM_KEYDOWN) return false;
	if (repeat) return g_escapeHeld; // a held key belongs to whoever took the press
	g_escapeHeld = !elsewhere && g_escapeIsOurs.load(std::memory_order_acquire);
	if (g_escapeHeld) g_escapeHits.fetch_add(1, std::memory_order_release);
	return g_escapeHeld;
}

bool Onboarding_ClickOnAssistant(int clientX, int clientY, int clientW, int clientH) {
	if (!g_wndOn.load(std::memory_order_acquire) || clientW <= 0 || clientH <= 0) return false;
	std::lock_guard<std::mutex> lock(g_clickMutex);
	const float fx = (float)clientX / clientW, fy = (float)clientY / clientH;
	for (const ClickZone& z : g_asstZones)
		if (fx >= z.x0 && fx <= z.x1 && fy >= z.y0 && fy <= z.y1) return true;
	return false;
}

void Onboarding_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd, int firstArg) {
	const char* sub = argc > firstArg ? args->ArgV(firstArg) : "open";
	const char* a1 = argc > firstArg + 1 ? args->ArgV(firstArg + 1) : nullptr;
	const char* a2 = argc > firstArg + 2 ? args->ArgV(firstArg + 2) : nullptr;

	if (0 == _stricmp(sub, "open") || 0 == _stricmp(sub, "on") || 0 == _stricmp(sub, "show")) {
		Open(false, "open");
		PrintStatus();
		return;
	}
	if (0 == _stricmp(sub, "restart")) {
		Open(true, "restart");
		return;
	}
	if (0 == _stricmp(sub, "off")) {
		Leave("off");
		return;
	}
	if (0 == _stricmp(sub, "finished")) {
		// The panel reached the ending.
		g_finished = true;
		MarkSeen();
		return;
	}
	if (0 == _stricmp(sub, "reset")) {
		FilmmakerSettings_SetUi(kSeenKey, kAskedFor);
		FilmmakerSettings_Flush();
		g_autoDone = false;
		g_menuSinceMs = 0;
		advancedfx::Message("onboarding: opens by itself again at the main menu.\n");
		return;
	}
	if (0 == _stricmp(sub, "chatter")) {
		if (!a1 || 0 == _stricmp(a1, "toggle")) g_state.voice = !g_state.voice;
		else g_state.voice = (0 == _stricmp(a1, "on") || 0 == strcmp(a1, "1"));
		// No rev bump: turning chatter on must not restart the line he is in the middle of.
		if (MvmDebugLog_Active()) MvmDebugLog_LinefAlways("onboarding", "chatter=%d", g_state.voice ? 1 : 0);
		return;
	}
	if (0 == _stricmp(sub, "go")) {
		const char* route = CanonicalRoute(a1);
		const int step = a2 ? atoi(a2) : 0;
		if (!route || step < 0 || step > kMaxStep) {
			advancedfx::Warning("usage: %s go tour <step 0..%d>\n", cmd, kMaxStep);
			return;
		}
		g_state.on = true;
		g_state.leaving = false;
		g_state.route = route;
		g_state.step = step;
		g_finished = false;
		Changed("go");
		return;
	}
	if (0 == _stricmp(sub, "pos")) {
		// The panel sends this when a drag ends. No rev bump: moving him is not a new line.
		if (a1 && 0 == _stricmp(a1, "reset")) {
			g_state.posX = g_state.posY = -1.0;
		} else {
			const double x = a1 ? atof(a1) : -1.0, y = a2 ? atof(a2) : -1.0;
			if (!(x >= 0.0 && x <= 1.0 && y >= 0.0 && y <= 1.0)) {
				advancedfx::Warning("usage: %s pos <x 0..1> <y 0..1> | pos reset\n", cmd);
				return;
			}
			g_state.posX = x; g_state.posY = y;
		}
		if (MvmDebugLog_Active())
			MvmDebugLog_LinefAlways("onboarding", "pos=%.4f,%.4f", g_state.posX, g_state.posY);
		return;
	}
	if (0 == _stricmp(sub, "asst")) {
		// asst none | asst <x0 y0 x1 y1>...: where Clappy is, in client fractions.
		std::lock_guard<std::mutex> lock(g_clickMutex);
		g_asstZones.clear();
		for (int arg = firstArg + 1; arg + 3 < argc; arg += 4) {
			ClickZone z;
			z.x0 = (float)atof(args->ArgV(arg)); z.y0 = (float)atof(args->ArgV(arg + 1));
			z.x1 = (float)atof(args->ArgV(arg + 2)); z.y1 = (float)atof(args->ArgV(arg + 3));
			g_asstZones.push_back(z);
		}
		return;
	}
	if (0 == _stricmp(sub, "status")) { PrintStatus(); return; }
	PrintUsage(cmd);
}

} // namespace Filmmaker

CON_COMMAND(mvm_onboarding, "Open Clappy's tour of SOURCE:MVM. mvm_onboarding [restart|off|chatter on|off|reset|status].") {
	Filmmaker::Onboarding_RunCommand(args->ArgC(), args, "mvm_onboarding", 1);
}
