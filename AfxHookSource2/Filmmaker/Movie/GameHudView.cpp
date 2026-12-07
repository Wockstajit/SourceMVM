#include "GameHudView.h"

#include <cstring>

namespace Filmmaker {

namespace {

GameHudView g_view = GameHudView::ShowAll; // the user's pick (default: the full game UI)
int g_override = -1;                       // a render job's view for its duration, -1 = none
bool g_debugOverlay = false;
bool g_scaledPreview = true;

} // namespace

GameHudView GameHudView_Get() { return g_override >= 0 ? (GameHudView)g_override : g_view; }
GameHudView GameHudView_User() { return g_view; }
void GameHudView_Set(GameHudView view) { g_view = view; }
void GameHudView_Cycle() { g_view = (GameHudView)(((int)g_view + 1) % 3); }
void GameHudView_SetOverride(GameHudView view) { g_override = (int)view; }
void GameHudView_ClearOverride() { g_override = -1; }

const char* GameHudView_Name() { return GameHudView_SettingName(GameHudView_Get()); }

const char* GameHudView_SettingName(GameHudView view) {
	switch (view) {
	case GameHudView::HideAll: return "hidden";
	case GameHudView::InGame: return "game";
	default: return "full";
	}
}

GameHudView GameHudView_FromSettingName(const char* name) {
	if (name && 0 == std::strcmp(name, "hidden")) return GameHudView::HideAll;
	if (name && 0 == std::strcmp(name, "game")) return GameHudView::InGame;
	return GameHudView::ShowAll;
}

bool GameHudView_DebugOverlay() { return g_debugOverlay; }
void GameHudView_SetDebugOverlay(bool on) { g_debugOverlay = on; }
void GameHudView_ToggleDebugOverlay() { g_debugOverlay = !g_debugOverlay; }

bool GameHudView_ScaledPreview() { return g_scaledPreview; }
void GameHudView_SetScaledPreview(bool on) { g_scaledPreview = on; }
void GameHudView_ToggleScaledPreview() { g_scaledPreview = !g_scaledPreview; }

} // namespace Filmmaker
