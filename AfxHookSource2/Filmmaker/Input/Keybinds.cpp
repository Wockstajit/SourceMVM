#include "Keybinds.h"

#include "KeybindsMath.h"
#include "../Config/FilmmakerSettingsStore.h"
#include "../Debug/MvmDebugLog.h"

#include "../../../Shared/AfxConsole.h"

#include <atomic>
#include <cstdlib>
#include <cstring>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

namespace Filmmaker {
namespace {

using namespace KeybindsMath;

// Compile-time setting keys ("bind.<id>") so LoadFromSettings/Bind never heap-allocate key strings.
constexpr const char* kSettingKeys[] = {
	"bind.marker.place",
	"bind.marker.delete",
	"bind.marker.edit",
	"bind.path.play",
	"bind.demo.pause",
	"bind.demo.back",
	"bind.demo.forward",
	"bind.hud.hide",
	"bind.roll.right",
	"bind.roll.left",
	"bind.xray",
	"bind.key.ease",
	"bind.recoil.test",
	"bind.takes.record",
	"bind.takes.play",
	"bind.test.menu",
};
static_assert(sizeof(kSettingKeys) / sizeof(kSettingKeys[0]) == kActionCount,
	"kSettingKeys must stay aligned with KeybindsMath::kActions");

// The live table, read on the window-procedure thread. Static-initialized to compile-time defaults
// so every key event avoids std::call_once overhead.
std::atomic<int> g_bound[kActionCount] = {
	{ kActions[0].defaultKey },
	{ kActions[1].defaultKey },
	{ kActions[2].defaultKey },
	{ kActions[3].defaultKey },
	{ kActions[4].defaultKey },
	{ kActions[5].defaultKey },
	{ kActions[6].defaultKey },
	{ kActions[7].defaultKey },
	{ kActions[8].defaultKey },
	{ kActions[9].defaultKey },
	{ kActions[10].defaultKey },
	{ kActions[11].defaultKey },
	{ kActions[12].defaultKey },
	{ kActions[13].defaultKey },
	{ kActions[14].defaultKey },
	{ kActions[15].defaultKey },
};
static_assert(kActionCount == 16, "Update g_bound initializer list when kActions changes");

std::atomic<int> g_capture{ -1 };          // action waiting for a key, or -1
// A key pressed during capture, handed from the window-procedure thread to the main thread
// (which owns the settings store): the action in the high half, the key in the low half.
std::atomic<int> g_pendingCapture{ -1 };
std::atomic<uint64_t> g_revision{ 1 };
std::atomic<bool> g_settingsDirty{ true }; // true at boot so frame 1 loads saved binds once

// Main thread only.
int g_conflictAction = -1, g_conflictWith = -1;
unsigned long long g_lastSettingsPollMs = 0;
// Wall-clock fallback interval until FilmmakerSettingsStore pushes dirty/UiRevision directly.
constexpr unsigned long long kSettingsFallbackPollMs = 1000;

// Reads the stored binds into the live table. A stored key that is reserved, or that an earlier
// action already holds, falls back to the default so a hand-edited file cannot bind two actions
// to one key.
void LoadFromSettings() {
	int next[kActionCount];
	for (size_t i = 0; i < kActionCount; ++i) {
		const std::string stored = FilmmakerSettings_UiString(kSettingKeys[i], "");
		const int key = stored.empty() ? 0 : std::atoi(stored.c_str());
		next[i] = (key > 0 && !Reserved(key)) ? key : kActions[i].defaultKey;
	}
	for (size_t i = 0; i < kActionCount; ++i) {
		if (Conflict(next, next[i], static_cast<int>(i)) >= 0) next[i] = kActions[i].defaultKey;
	}
	bool changed = false;
	for (size_t i = 0; i < kActionCount; ++i) {
		if (g_bound[i].load(std::memory_order_relaxed) != next[i]) {
			g_bound[i].store(next[i], std::memory_order_relaxed);
			changed = true;
		}
	}
	if (changed) g_revision.fetch_add(1, std::memory_order_relaxed);
}

void Snapshot(int* out) {
	for (size_t i = 0; i < kActionCount; ++i) out[i] = g_bound[i].load(std::memory_order_relaxed);
}

// Main thread. Puts `action` on `key` unless that is not allowed; records the clash for the page.
bool Bind(int action, int key) {
	int bound[kActionCount];
	Snapshot(bound);
	g_conflictAction = g_conflictWith = -1;
	if (Reserved(key)) { g_conflictAction = action; g_revision.fetch_add(1, std::memory_order_relaxed); return false; }
	const int other = Conflict(bound, key, action);
	if (other >= 0) {
		g_conflictAction = action; g_conflictWith = other;
		g_revision.fetch_add(1, std::memory_order_relaxed);
		return false;
	}
	FilmmakerSettings_SetUi(kSettingKeys[action], std::to_string(key).c_str());
	g_bound[action].store(key, std::memory_order_relaxed);
	g_revision.fetch_add(1, std::memory_order_relaxed);
	if (MvmDebugLog_Active()) MvmDebugLog_Linef("keybind", "%s -> vk %d", kActions[action].id, key);
	return true;
}

void SetCapture(int action) {
	g_capture.store(action, std::memory_order_relaxed);
	g_revision.fetch_add(1, std::memory_order_relaxed);
}

} // namespace

void Keybinds_MarkSettingsDirty() {
	g_settingsDirty.store(true, std::memory_order_release);
}

void Keybinds_MainThreadFrame() {
	if (g_pendingCapture.load(std::memory_order_relaxed) >= 0) {
		const int pending = g_pendingCapture.exchange(-1, std::memory_order_relaxed);
		if (pending >= 0) {
			const int action = pending >> 16, key = pending & 0xFFFF;
			if (action >= 0 && action < static_cast<int>(kActionCount)) Bind(action, key);
		}
	}
	// Reload immediately when notified (including frame 1), plus a low-rate wall-clock fallback
	// until FilmmakerSettingsStore pushes FilmmakerSettings_UiRevision() / Keybinds_MarkSettingsDirty().
	const bool dirty = g_settingsDirty.load(std::memory_order_acquire)
		&& g_settingsDirty.exchange(false, std::memory_order_acq_rel);
	const unsigned long long now = GetTickCount64();
	if (dirty || (now - g_lastSettingsPollMs) >= kSettingsFallbackPollMs) {
		g_lastSettingsPollMs = now;
		LoadFromSettings();
	}
}

int Keybinds_Dispatch(int pressedKey, int* out) {
	int bound[kActionCount];
	Snapshot(bound);
	return Dispatch(bound, pressedKey, out);
}

int Keybinds_FreeCamKey(int pressedKey) {
	static const int rollRight = FindAction("roll.right"), rollLeft = FindAction("roll.left");
	const int rr = g_bound[rollRight].load(std::memory_order_relaxed);
	const int rl = g_bound[rollLeft].load(std::memory_order_relaxed);
	if (rr == pressedKey) return 0x58;
	if (rl == pressedKey) return 0x5A;
	return (pressedKey == 0x58 || pressedKey == 0x5A) ? kUnboundKey : pressedKey;
}

bool Keybinds_OnKeyDown(int pressedKey) {
	const int action = g_capture.load(std::memory_order_relaxed);
	if (action < 0) return false;
	// A modifier on its way to nothing is not an answer; wait for a real key.
	if (pressedKey == 0x10 || pressedKey == 0x11 || pressedKey == 0x12 || (pressedKey >= 0xA0 && pressedKey <= 0xA5)) return true;
	g_capture.store(-1, std::memory_order_relaxed);
	if (pressedKey != 0x1B) g_pendingCapture.store((action << 16) | (pressedKey & 0xFFFF), std::memory_order_relaxed);
	g_revision.fetch_add(1, std::memory_order_relaxed);
	return true;
}

uint64_t Keybinds_Revision() { return g_revision.load(std::memory_order_relaxed); }

std::string Keybinds_NamesJson() {
	int bound[kActionCount];
	Snapshot(bound);
	std::string json = "{";
	char name[24];
	for (size_t i = 0; i < kActionCount; ++i) {
		KeyName(bound[i], name, sizeof(name));
		if (i) json += ',';
		json += '"'; json += kActions[i].id; json += "\":\""; json += name; json += '"';
	}
	json += '}';
	return json;
}

int Keybinds_Key(const char* action) {
	for (size_t i = 0; i < kActionCount; ++i)
		if (std::strcmp(kActions[i].id, action) == 0) return g_bound[i].load(std::memory_order_relaxed);
	return 0;
}

bool Keybinds_Uses(int vk) {
	for (const std::atomic<int>& key : g_bound)
		if (key.load(std::memory_order_relaxed) == vk) return true;
	return false;
}

std::string Keybinds_PageJson() {
	int bound[kActionCount];
	Snapshot(bound);
	std::string json = "{\"rows\":[";
	char name[24];
	for (size_t i = 0; i < kActionCount; ++i) {
		KeyName(bound[i], name, sizeof(name));
		if (i) json += ',';
		json += "[\""; json += kActions[i].id; json += "\",\""; json += name; json += "\",";
		json += bound[i] == kActions[i].defaultKey ? '1' : '0';
		json += ']';
	}
	const int capture = g_capture.load(std::memory_order_relaxed);
	json += "],\"capture\":\"";
	if (capture >= 0 && capture < static_cast<int>(kActionCount)) json += kActions[capture].id;
	json += "\",\"conflict\":[\"";
	if (g_conflictAction >= 0) json += kActions[g_conflictAction].id;
	json += "\",\"";
	if (g_conflictWith >= 0) json += kActions[g_conflictWith].id;
	json += "\"]}";
	return json;
}

void Keybinds_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd) {
	const char* arg = (argc >= 3) ? args->ArgV(2) : nullptr;
	if (!arg) {
		int bound[kActionCount];
		Snapshot(bound);
		char name[24];
		for (size_t i = 0; i < kActionCount; ++i) {
			KeyName(bound[i], name, sizeof(name));
			advancedfx::Message("  %-14s vk %3d  %s%s\n", kActions[i].id, bound[i], name,
				bound[i] == kActions[i].defaultKey ? "" : "  (changed)");
		}
		advancedfx::Message("usage: %s keybind <action> <vk|default> | capture <action> | cancel | reset\n", cmd);
		return;
	}
	if (0 == _stricmp(arg, "cancel")) { SetCapture(-1); return; }
	if (0 == _stricmp(arg, "reset")) {
		for (size_t i = 0; i < kActionCount; ++i) {
			FilmmakerSettings_SetUi(kSettingKeys[i], std::to_string(kActions[i].defaultKey).c_str());
			g_bound[i].store(kActions[i].defaultKey, std::memory_order_relaxed);
		}
		g_conflictAction = g_conflictWith = -1;
		SetCapture(-1);
		advancedfx::Message("mirv_filmmaker: shortcuts reset to their defaults.\n");
		return;
	}
	const bool capture = 0 == _stricmp(arg, "capture");
	const char* id = capture ? (argc >= 4 ? args->ArgV(3) : nullptr) : arg;
	const int action = FindAction(id);
	if (action < 0) { advancedfx::Warning("%s keybind: unknown action \"%s\".\n", cmd, id ? id : ""); return; }
	if (capture) { g_conflictAction = g_conflictWith = -1; SetCapture(action); return; }
	const char* value = (argc >= 4) ? args->ArgV(3) : nullptr;
	if (!value) { advancedfx::Warning("usage: %s keybind %s <vk|default>\n", cmd, id); return; }
	const int key = (0 == _stricmp(value, "default")) ? kActions[action].defaultKey : std::atoi(value);
	if (Bind(action, key)) advancedfx::Message("mirv_filmmaker: %s = vk %d.\n", id, key);
	else advancedfx::Warning("%s keybind: vk %d is reserved or already used.\n", cmd, key);
}

} // namespace Filmmaker
