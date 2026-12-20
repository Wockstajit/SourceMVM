#pragma once

// Dear ImGui configuration for the CS2 native UI (IMGUI_USER_CONFIG). The game build (D3D11) and the
// browser mockup build (WebGL) both compile ImGui with this file, so the two cannot drift.

#define IMGUI_DISABLE_OBSOLETE_FUNCTIONS
#define IMGUI_DISABLE_DEMO_WINDOWS
#define IMGUI_DISABLE_DEBUG_TOOLS
// The UI never asks the OS for anything: the host feeds input, fonts and the clipboard.
#define IMGUI_DISABLE_WIN32_FUNCTIONS
#define IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS

// Draw lists go well past 64k vertices with the timeline's tracks and the graph editor's curves.
#define ImDrawIdx unsigned int
