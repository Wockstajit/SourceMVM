// ShellState in the settings store. See UiShellSettings.h.

#include "UiShellSettings.h"

#include "../../Config/FilmmakerSettingsStore.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace Filmmaker {
namespace Ui {

namespace {

const char* const kWorkspaceIds[kWorkspaceCount] = { "camera", "config", "render" };

// Resizable panel size keys kept in ShellState::values. Persisted as "-1" when reset to default so
// FilmmakerSettingsStore overwrites any previously saved custom size across restarts.
constexpr const char* kShellSizeKeys[] = {
	"studio.listW", "studio.inspW", "studio.timelineH",
	"vf.inspW", "vf.inspH", "vf.listW", "vf.listH",
};

bool IsShellSizeKey(const std::string& key) {
	for (const char* k : kShellSizeKeys)
		if (key == k) return true;
	return false;
}

// The store takes keys of at most 64 characters of [A-Za-z0-9._-].
bool StorableKey(const std::string& key) {
	if (key.empty() || key.size() > 64) return false;
	for (unsigned char c : key)
		if (!(std::isalnum(c) || c == '.' || c == '_' || c == '-')) return false;
	return true;
}

void Set(const std::string& key, const std::string& value) {
	if (!StorableKey(key) || value.empty()) return;
	FilmmakerSettings_SetUi(key.c_str(), value.c_str());
}

std::string Num(float v) {
	char buf[32];
	snprintf(buf, sizeof(buf), "%.6g", (double)v);
	return buf;
}

std::string Place(const Placement& p) {
	char buf[48];
	snprintf(buf, sizeof(buf), "%.1f %.1f", (double)p.x, (double)p.y);
	return buf;
}

bool ParseBool(const std::string& s) { return s == "1" || s == "true"; }

bool ParseFloat(const std::string& s, float& out) {
	char* end = nullptr;
	const double v = std::strtod(s.c_str(), &end);
	if (end == s.c_str() || !std::isfinite(v)) return false;
	out = (float)v;
	return true;
}

void ParsePlace(const std::string& s, Placement& p) {
	float x = -1.0f, y = -1.0f;
	if (2 == sscanf(s.c_str(), "%f %f", &x, &y) && std::isfinite(x) && std::isfinite(y)) { p.x = x; p.y = y; }
}

bool StartsWith(const std::string& s, const char* prefix, std::string& rest) {
	const size_t n = strlen(prefix);
	if (s.compare(0, n, prefix) != 0) return false;
	rest = s.substr(n);
	return true;
}

} // namespace

const char* WorkspaceId(Workspace w) {
	const int i = (int)w;
	return (i >= 0 && i < kWorkspaceCount) ? kWorkspaceIds[i] : "camera";
}

void LoadShellState(ShellState& st) {
	const auto& ui = FilmmakerSettings_UiMap();
	for (const auto& kv : ui) {
		const std::string& key = kv.first;
		const std::string& value = kv.second;
		std::string rest;
		if (key == "nui.open") st.open = ParseBool(value);
		else if (key == "nui.workspace") {
			for (int i = 0; i < kWorkspaceCount; ++i)
				if (value == kWorkspaceIds[i]) st.workspace = (Workspace)i;
		}
		else if (StartsWith(key, "nui.section.", rest)) {
			for (int i = 0; i < kWorkspaceCount; ++i)
				if (rest == kWorkspaceIds[i]) st.section[i] = value;
		}
		else if (StartsWith(key, "nui.flag.", rest)) { if (!rest.empty()) st.flags[rest] = ParseBool(value); }
		else if (StartsWith(key, "nui.value.", rest)) {
			float v = 0.0f;
			if (!rest.empty() && ParseFloat(value, v)) {
				// Shell splitter size keys use <= 0 (-1) as the "default/unset" sentinel.
				if (!IsShellSizeKey(rest) || v > 0.0f) st.values[rest] = v;
			}
		}
		else if (key == "nui.vf.status") ParsePlace(value, st.status);
		else if (key == "nui.vf.dock") ParsePlace(value, st.dock);
		else if (key == "nui.vf.list") ParsePlace(value, st.list);
		else if (key == "nui.vf.inspector") ParsePlace(value, st.inspector);
		else if (key == "nui.vf.timeline") ParsePlace(value, st.timeline);
		else if (key == "nui.timelineExpanded") st.timelineExpanded = ParseBool(value);
		else if (key == "nui.listOpen") st.listOpen = ParseBool(value);
		else if (key == "nui.uiSize") {
			float v = 1.0f;
			if (ParseFloat(value, v) && v >= 0.5f && v <= 2.0f) st.uiSize = std::clamp(v, 0.75f, 1.5f);
		}
		else if (key == "nui.reducedMotion") st.reducedMotion = ParseBool(value);
	}
}

void SaveShellState(const ShellState& st) {
	Set("nui.open", st.open ? "1" : "0");
	Set("nui.workspace", WorkspaceId(st.workspace));
	for (int i = 0; i < kWorkspaceCount; ++i)
		if (!st.section[i].empty()) Set(std::string("nui.section.") + kWorkspaceIds[i], st.section[i]);
	for (const auto& kv : st.flags) Set("nui.flag." + kv.first, kv.second ? "1" : "0");
	for (const auto& kv : st.values) {
		if (!std::isfinite(kv.second)) continue;
		Set("nui.value." + kv.first, (IsShellSizeKey(kv.first) && kv.second <= 0.0f) ? "-1" : Num(kv.second));
	}
	// Ensure erased/unset shell size keys overwrite any previously saved custom size with "-1".
	for (const char* k : kShellSizeKeys) {
		const auto it = st.values.find(k);
		if (it == st.values.end() || !std::isfinite(it->second) || it->second <= 0.0f)
			Set(std::string("nui.value.") + k, "-1");
	}
	Set("nui.vf.status", Place(st.status));
	Set("nui.vf.dock", Place(st.dock));
	Set("nui.vf.list", Place(st.list));
	Set("nui.vf.inspector", Place(st.inspector));
	Set("nui.vf.timeline", Place(st.timeline));
	Set("nui.timelineExpanded", st.timelineExpanded ? "1" : "0");
	Set("nui.listOpen", st.listOpen ? "1" : "0");
	Set("nui.uiSize", Num(std::clamp(st.uiSize, 0.75f, 1.5f)));
	Set("nui.reducedMotion", st.reducedMotion ? "1" : "0");
}

} // namespace Ui
} // namespace Filmmaker
