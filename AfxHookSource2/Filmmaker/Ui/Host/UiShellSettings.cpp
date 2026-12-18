// ShellState in the settings store. See UiShellSettings.h.

#include "UiShellSettings.h"

#include "../../Config/FilmmakerSettingsStore.h"
#include "../../Platform/JsonParser.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>

namespace Filmmaker {
namespace Ui {

namespace {

const char* const kWorkspaceIds[kWorkspaceCount] = { "camera", "config", "render" };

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
	if (end == s.c_str()) return false;
	out = (float)v;
	return true;
}

void ParsePlace(const std::string& s, Placement& p) {
	float x = -1.0f, y = -1.0f;
	if (2 == sscanf(s.c_str(), "%f %f", &x, &y)) { p.x = x; p.y = y; }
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
	std::ostringstream o;
	FilmmakerSettings_AppendUiJson(o);
	std::string text = o.str(); // ,"ui":{...}
	if (text.size() < 2 || text[0] != ',') return;
	text[0] = '{';
	text += '}';
	JsonValue root;
	if (!JsonParse(text, root)) return;
	const JsonValue* ui = root.Find("ui");
	if (!ui || ui->type != JsonValue::Type::Object) return;

	for (const auto& kv : ui->obj) {
		const std::string& key = kv.first;
		const std::string value = kv.second.AsString("");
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
			if (!rest.empty() && ParseFloat(value, v)) st.values[rest] = v;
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
			if (ParseFloat(value, v) && v >= 0.5f && v <= 2.0f) st.uiSize = v;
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
	for (const auto& kv : st.values) Set("nui.value." + kv.first, Num(kv.second));
	Set("nui.vf.status", Place(st.status));
	Set("nui.vf.dock", Place(st.dock));
	Set("nui.vf.list", Place(st.list));
	Set("nui.vf.inspector", Place(st.inspector));
	Set("nui.vf.timeline", Place(st.timeline));
	Set("nui.timelineExpanded", st.timelineExpanded ? "1" : "0");
	Set("nui.listOpen", st.listOpen ? "1" : "0");
	Set("nui.uiSize", Num(st.uiSize));
	Set("nui.reducedMotion", st.reducedMotion ? "1" : "0");
}

} // namespace Ui
} // namespace Filmmaker
