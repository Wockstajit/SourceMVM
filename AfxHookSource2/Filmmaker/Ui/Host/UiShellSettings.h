#pragma once

// Saves the native UI's ShellState in the filmmaker settings store, as UI keys (`nui.*`), and reads it
// back at start. The layout itself is the store's `layout` key, which UiLayoutSetting.h
// owns; the host keeps ShellState::layout in step with it.
//
//   nui.open, nui.workspace, nui.section.<camera|config|render>
//   nui.flag.<id>, nui.value.<id>         PanelCtx::Flag / Value (ids the store accepts)
//   nui.vf.<status|dock|list|inspector|timeline>   Viewfinder card places, "x y" in 1080p px
//   nui.timelineExpanded, nui.listOpen, nui.uiSize, nui.reducedMotion
//
// Main thread (the settings store is).

#include "../UiShell.h"

namespace Filmmaker {
namespace Ui {

// Fills st from the store; keys never written keep ShellState's defaults.
void LoadShellState(ShellState& st);
// Writes every key whose value changed. The store itself debounces the file write.
void SaveShellState(const ShellState& st);

const char* WorkspaceId(Workspace w);

} // namespace Ui
} // namespace Filmmaker
