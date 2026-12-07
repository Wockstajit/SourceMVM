#include "UiLayoutSetting.h"

#include "../../Config/FilmmakerSettingsStore.h"

#include "../../../../Shared/AfxConsole.h"

#include <atomic>
#include <cstring>

namespace Filmmaker {

namespace {

// The settings store is main-thread only, and MovieMode asks from the input thread: the choice is
// mirrored here once a frame (UiLayout_MainThreadFrame) and on every change made through this file.
std::atomic<bool> g_viewfinder{ false };

const char* LayoutName(bool viewfinder) { return viewfinder ? "viewfinder" : "studio"; }

}  // namespace

bool UiLayout_Viewfinder() { return g_viewfinder.load(std::memory_order_relaxed); }

void UiLayout_SetViewfinder(bool viewfinder) {
	FilmmakerSettings_SetUi("layout", LayoutName(viewfinder));
	g_viewfinder.store(viewfinder, std::memory_order_relaxed);
}

void UiLayout_MainThreadFrame() {
	g_viewfinder.store(FilmmakerSettings_UiString("layout", "studio") == "viewfinder", std::memory_order_relaxed);
}

void UiLayout_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd) {
	const char* arg = (argc >= 3) ? args->ArgV(2) : nullptr;
	if (!arg) {
		advancedfx::Message("%s layout is \"%s\".\nusage: %s layout [studio|viewfinder|toggle]\n",
			cmd, LayoutName(UiLayout_Viewfinder()), cmd);
		return;
	}
	bool viewfinder = UiLayout_Viewfinder();
	if (0 == _stricmp(arg, "viewfinder")) viewfinder = true;
	else if (0 == _stricmp(arg, "studio")) viewfinder = false;
	else if (0 == _stricmp(arg, "toggle")) viewfinder = !viewfinder;
	else {
		advancedfx::Warning("%s layout: unknown \"%s\" (studio|viewfinder|toggle).\n", cmd, arg);
		return;
	}
	UiLayout_SetViewfinder(viewfinder);
	advancedfx::Message("mirv_filmmaker: layout = %s.\n", LayoutName(viewfinder));
}

}  // namespace Filmmaker
