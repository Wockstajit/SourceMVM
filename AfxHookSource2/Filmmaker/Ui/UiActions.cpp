#include "UiActions.h"

#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <utility>

namespace Filmmaker {
namespace Ui {

void Actions::Run(const char* fmt, ...) {
	char buf[1024];
	va_list ap, apCopy;
	va_start(ap, fmt);
	va_copy(apCopy, ap);
	const int n = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (n > 0) {
		if (n < (int)sizeof(buf)) {
			m_lines.emplace_back(buf, (size_t)n);
		} else {
			std::string dyn((size_t)n + 1, '\0');
			vsnprintf(&dyn[0], dyn.size(), fmt, apCopy);
			dyn.resize((size_t)n);
			m_lines.push_back(std::move(dyn));
		}
	}
	va_end(apCopy);
}

void Actions::RunLine(const std::string& line) {
	if (!line.empty()) m_lines.push_back(line);
}

std::vector<std::string> Actions::Take() {
	std::vector<std::string> out;
	out.swap(m_lines);
	return out;
}

void Actions::Notify(std::string message, std::string undoCmd, float durationSec, bool isError) {
	if (message.empty()) return;
	if (m_notices.size() >= 16) m_notices.erase(m_notices.begin());
	ActionNotice notice;
	notice.message = std::move(message);
	notice.undoCmd = std::move(undoCmd);
	notice.isError = isError;
	notice.durationSec = durationSec > 0.0f ? durationSec : 5.0f;
	m_notices.push_back(std::move(notice));
}

std::vector<ActionNotice> Actions::TakeNotices() {
	std::vector<ActionNotice> out;
	out.swap(m_notices);
	return out;
}

namespace {

bool StartsNumeric(const std::string& s) {
	if (s.empty()) return false;
	const unsigned char c = (unsigned char)s[0];
	return std::isdigit(c) || c == '-' || c == '.' || c == '+';
}

} // namespace

std::string CoalesceKey(const std::string& line) {
	if (line.find(';') != std::string::npos) return {};
	const char* p = line.c_str();
	auto nextTok = [&](std::string& out) -> bool {
		while (*p == ' ' || *p == '\t') ++p;
		if (!*p) return false;
		const char* s = p;
		while (*p && *p != ' ' && *p != '\t') ++p;
		out.assign(s, (size_t)(p - s));
		return true;
	};
	std::string t0, t1, t2, t3, t4, t5, t6;
	if (!nextTok(t0)) return {};
	if (t0 == "demo_timescale" && nextTok(t1) && !nextTok(t2)) return "demo_timescale";
	if (t0 == "mirv_fov" && nextTok(t1) && StartsNumeric(t1) && !nextTok(t2)) return "mirv_fov";
	if (t0 != "mirv_filmmaker" || !nextTok(t1)) return {};
	if (t1 == "timescale" && nextTok(t2) && StartsNumeric(t2) && !nextTok(t3)) return "filmmaker.timescale";
	if (t1 == "environment" && nextTok(t2)) {
		if ((t2 == "climate" || t2 == "set") && nextTok(t3) && t3 != "reset" && nextTok(t4))
			return "env." + t2 + "." + t3;
		if (t2 == "object" && nextTok(t3) && nextTok(t4) && nextTok(t5))
			return "env.obj." + t3 + "." + t4;
		return {};
	}
	if (t1 == "props" && nextTok(t2) && t2 == "hoverat") return "props.hoverat";
	if (t1 == "nodes" && nextTok(t2) && t2 == "param" && nextTok(t3) && nextTok(t4))
		return "nodes.param." + t3 + "." + t4;
	if (t1 == "world" && nextTok(t2)) {
		if (t2 == "modulate" && nextTok(t3) && t3 != "reset") return "world.mod." + t3;
		if (t2 == "smoke" && nextTok(t3) && t3 == "appearance" && nextTok(t4) && t4 != "toggle" && t4 != "reset" && nextTok(t5))
			return "world.smoke." + t4;
		// `exposure <EV>`, or one of its own settings (auto, adapt, speed, compensation): "auto" and "adapt off"
		// go out together, and one must not swallow the other.
		if (t2 == "exposure" && nextTok(t3)) return "world.exposure." + (std::isalpha((unsigned char)t3[0]) ? t3 : std::string());
		return {};
	}
	if (t1 == "worldwarp" && nextTok(t2) && t2 == "set" && nextTok(t3) && nextTok(t4)) return "worldwarp." + t3;
	if (t1 == "camtl" && nextTok(t2) && t2 == "setvalpreview" && nextTok(t3) && nextTok(t4)) return "camtl.prev." + t3 + "." + t4;
	if (t1 == "grapheditor" && nextTok(t2) && t2 == "playhead" && nextTok(t3) && t3 != "release") return "graph.playhead";
	if (t1 == "altenv" && nextTok(t2) && t2 == "align") return "altenv.align";
	if (t1 == "heatmap" && nextTok(t2) && t2 == "radius") return "heatmap.radius";
	if (t1 == "lens" && nextTok(t2) && t2 == "set" && nextTok(t3) && nextTok(t4)) return "lens." + t3;
	if (t1 == "eventfx" && nextTok(t2) && t2 == "set" && nextTok(t3) && nextTok(t4) && nextTok(t5)) return "eventfx." + t3 + "." + t4;
	if (t1 == "sceneeditor" && nextTok(t2) && t2 == "scrub") return "se.scrub";
	if (t1 == "pivot" && nextTok(t2) && nextTok(t3) && t3 == "set" && nextTok(t4) && nextTok(t5) && nextTok(t6))
		return "pivot." + t2 + "." + t4 + "." + t5;
	if (t1 == "follow" && nextTok(t2)) {
		if (t2 == "picker" && nextTok(t3) && t3 == "distance" && nextTok(t4) && StartsNumeric(t4) && !nextTok(t5))
			return "follow.picker.dist";
		if (t2 != "picker" && t2 != "reset" && t2 != "selecthandle" && t2 != "eventselect"
			&& nextTok(t3) && StartsNumeric(t3) && !nextTok(t4))
			return "follow." + t2;
		return {};
	}
	if (t1 == "decal" && nextTok(t2) && nextTok(t3)
		&& (t3 == "scale" || t3 == "opacity" || t3 == "rot" || t3 == "yaw" || t3 == "pitch" || t3 == "roll")
		&& nextTok(t4) && StartsNumeric(t4) && !nextTok(t5))
		return "decal." + t2 + "." + t3;
	return {};
}

} // namespace Ui
} // namespace Filmmaker
