#pragma once

// Which layout CS2's native filmmaker UI uses (Docs/ui/native-ui.md):
//
//   STUDIO      (default) the native UI frames the game in a viewer between docked columns.
//   VIEWFINDER  the game stays full screen and the native UI floats glass cards over it.
//
// The choice is the UI key `layout` in the settings store, "studio" or "viewfinder", so it survives
// restarts. Switch it with `mirv_filmmaker layout [studio|viewfinder|toggle]`; the native UI's own
// layout switch writes it too (NativeUiHost.cpp keeps the two in step). Localization's settings page
// reads it as well.

namespace advancedfx { class ICommandArgs; }

namespace Filmmaker {

// The stored choice. UiLayout_Viewfinder is safe from any thread; the other two run on the main
// thread, and MainThreadFrame (once a frame, before the panels pump) picks up a change written
// straight to the settings store (`mirv_filmmaker settings ui layout viewfinder`, a settings load).
bool UiLayout_Viewfinder();
void UiLayout_SetViewfinder(bool viewfinder);
void UiLayout_MainThreadFrame();

// `mirv_filmmaker layout [studio|viewfinder|toggle]`.
void UiLayout_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd);

}  // namespace Filmmaker
