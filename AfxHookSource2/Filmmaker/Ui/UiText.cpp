#include "UiText.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <unordered_map>

namespace Filmmaker {
namespace Ui {

namespace {

std::unordered_map<std::string, std::string> g_table;
std::unordered_map<std::string_view, const char*> g_tableView;
std::unordered_map<std::string, std::vector<std::string>> g_plurals;
std::unordered_map<std::string_view, const std::vector<std::string>*> g_pluralView;
std::string g_lang = "english";

constexpr int kRing = 128;
constexpr int kRingLen = 1024;
char g_ring[kRing][kRingLen];
int g_ringPos = 0;

char* NextBuf() {
	char* b = g_ring[g_ringPos];
	g_ringPos = (g_ringPos + 1) % kRing;
	return b;
}

// Trims an incomplete trailing UTF-8 sequence when a buffer was truncated at len bytes.
int TrimUtf8Tail(const char* buf, int len) {
	if (len <= 0) return 0;
	int i = len - 1;
	while (i > 0 && ((unsigned char)buf[i] & 0xC0u) == 0x80u) --i;
	const unsigned char lead = (unsigned char)buf[i];
	int expected = 1;
	if ((lead & 0xE0u) == 0xC0u) expected = 2;
	else if ((lead & 0xF0u) == 0xE0u) expected = 3;
	else if ((lead & 0xF8u) == 0xF0u) expected = 4;
	else if ((lead & 0x80u) != 0) return i; // stray continuation byte
	return (len - i < expected) ? i : len;
}

const char* StripSense(const char* text) {
	if (!text) return "";
	const char* mark = std::strstr(text, "##");
	if (!mark) return text;
	char* out = NextBuf();
	int n = (int)std::min((size_t)(mark - text), (size_t)(kRingLen - 1));
	std::memcpy(out, text, (size_t)n);
	n = TrimUtf8Tail(out, n);
	out[n] = '\0';
	return out;
}

bool IsAsciiUpper(unsigned char c) { return c >= 'A' && c <= 'Z'; }
bool IsAsciiLower(unsigned char c) { return c >= 'a' && c <= 'z'; }
char ToAsciiUpper(unsigned char c) { return IsAsciiLower(c) ? (char)(c - 32) : (char)c; }
char ToAsciiLower(unsigned char c) { return IsAsciiUpper(c) ? (char)(c + 32) : (char)c; }

std::string NormalizeLangId(const std::string& raw) {
	std::string lang;
	lang.reserve(raw.size());
	for (unsigned char ch : raw) lang.push_back(ToAsciiLower(ch));
	if (lang.empty()) return "english";
	if (lang == "korean") return "koreana";
	if (lang == "schinese_pw") return "schinese";
	return lang;
}

const char* Substitute(const char* pattern, const char* const* args, int nArgs) {
	char* out = NextBuf();
	int o = 0;
	bool clipped = false;
	for (const char* p = pattern; *p;) {
		if (p[0] == '{' && p[1] >= '0' && p[1] <= '9' && p[2] == '}') {
			const int i = p[1] - '0';
			const char* a = (i < nArgs && args[i]) ? args[i] : "";
			while (*a) {
				if (o >= kRingLen - 1) { clipped = true; break; }
				out[o++] = *a++;
			}
			p += 3;
		} else {
			if (o >= kRingLen - 1) { clipped = true; break; }
			out[o++] = *p++;
		}
		if (clipped) break;
	}
	if (clipped) o = TrimUtf8Tail(out, o);
	out[o] = 0;
	return out;
}

// CLDR cardinal rules for whole numbers, reduced to the index of the form to use; the forms in a
// table entry come in this order. The same rules the Panorama runtime (LocalizationJs.h) used.
int PluralIndex(const std::string& lang, int n) {
	const int d = n % 10, h = n % 100;
	if (lang == "french" || lang == "brazilian") return (n == 0 || n == 1) ? 0 : 1;
	if (lang == "russian" || lang == "ukrainian") {
		if (d == 1 && h != 11) return 0;
		if (d >= 2 && d <= 4 && (h < 12 || h > 14)) return 1;
		return 2;
	}
	if (lang == "polish") {
		if (n == 1) return 0;
		if (d >= 2 && d <= 4 && (h < 12 || h > 14)) return 1;
		return 2;
	}
	if (lang == "czech") return n == 1 ? 0 : (n >= 2 && n <= 4 ? 1 : 2);
	if (lang == "romanian") {
		if (n == 1) return 0;
		if (n == 0 || (h >= 1 && h <= 19)) return 1;
		return 2;
	}
	if (lang == "schinese" || lang == "tchinese" || lang == "japanese" || lang == "koreana" || lang == "thai"
		|| lang == "vietnamese" || lang == "indonesian")
		return 0;
	return n == 1 ? 0 : 1;
}

} // namespace

void SetTable(std::unordered_map<std::string, std::string> table) {
	g_tableView.clear();
	g_table = std::move(table);
	g_tableView.reserve(g_table.size());
	for (const auto& kv : g_table)
		if (!kv.second.empty()) g_tableView.emplace(std::string_view(kv.first), kv.second.c_str());
}

void SetPlurals(const std::string& lang, std::unordered_map<std::string, std::vector<std::string>> plurals) {
	g_lang = NormalizeLangId(lang);
	g_pluralView.clear();
	g_plurals = std::move(plurals);
	g_pluralView.reserve(g_plurals.size());
	for (const auto& kv : g_plurals)
		if (!kv.second.empty()) g_pluralView.emplace(std::string_view(kv.first), &kv.second);
}

std::string TableText() {
	std::string all;
	for (const auto& kv : g_table) all += kv.second;
	for (const auto& kv : g_plurals)
		for (const auto& form : kv.second) all += form;
	return all;
}

const char* T(const char* english) {
	if (!english) return "";
	if (!g_tableView.empty()) {
		auto it = g_tableView.find(std::string_view(english));
		if (it != g_tableView.end()) return StripSense(it->second);
	}
	return StripSense(english);
}

const char* TN(int count, const char* one, const char* other, const char* a1, const char* a2) {
	const int n = count < 0 ? -count : count;
	const char* form = n == 1 ? one : other;
	if (!g_pluralView.empty() && one && other) {
		const size_t l1 = strlen(one), l2 = strlen(other);
		const std::vector<std::string>* formsPtr = nullptr;
		if (l1 + 4 + l2 < 512) {
			char keyBuf[512];
			memcpy(keyBuf, one, l1);
			memcpy(keyBuf + l1, " || ", 4);
			memcpy(keyBuf + l1 + 4, other, l2);
			auto it = g_pluralView.find(std::string_view(keyBuf, l1 + 4 + l2));
			if (it != g_pluralView.end()) formsPtr = it->second;
		} else {
			std::string key = std::string(one) + " || " + other;
			auto it = g_pluralView.find(std::string_view(key));
			if (it != g_pluralView.end()) formsPtr = it->second;
		}
		if (formsPtr && !formsPtr->empty()) {
			const int i = PluralIndex(g_lang, n);
			form = (*formsPtr)[(size_t)std::min(i, (int)formsPtr->size() - 1)].c_str();
		}
	}
	char b0[16];
	snprintf(b0, sizeof(b0), "%d", count);
	const char* args[3] = { b0, a1, a2 };
	return Substitute(StripSense(form ? form : ""), args, 3);
}

const char* TF(const char* english, const char* a0, const char* a1, const char* a2, const char* a3) {
	const char* args[4] = { a0, a1, a2, a3 };
	return Substitute(T(english), args, 4);
}

const char* TF(const char* english, int a0) {
	char b0[16];
	snprintf(b0, sizeof(b0), "%d", a0);
	const char* args[1] = { b0 };
	return Substitute(T(english), args, 1);
}

const char* TF(const char* english, int a0, int a1) {
	char b0[16], b1[16];
	snprintf(b0, sizeof(b0), "%d", a0);
	snprintf(b1, sizeof(b1), "%d", a1);
	const char* args[2] = { b0, b1 };
	return Substitute(T(english), args, 2);
}

const char* TF(const char* english, int a0, int a1, int a2) {
	char b0[16], b1[16], b2[16];
	snprintf(b0, sizeof(b0), "%d", a0);
	snprintf(b1, sizeof(b1), "%d", a1);
	snprintf(b2, sizeof(b2), "%d", a2);
	const char* args[3] = { b0, b1, b2 };
	return Substitute(T(english), args, 3);
}

const char* Fmt(const char* fmt, ...) {
	char* out = NextBuf();
	va_list ap;
	va_start(ap, fmt);
	const int written = vsnprintf(out, kRingLen, fmt, ap);
	va_end(ap);
	if (written >= kRingLen) {
		const int n = TrimUtf8Tail(out, kRingLen - 1);
		out[n] = '\0';
	}
	return out;
}

const char* ClockText(double seconds, bool tenths) {
	if (!std::isfinite(seconds) || seconds < 0.0) seconds = 0.0;
	const int whole = (int)std::floor(seconds);
	const int m = whole / 60, s = whole % 60;
	if (!tenths) return Fmt("%d:%02d", m, s);
	const int t = std::clamp((int)std::floor((seconds - (double)whole) * 100.0 + 1e-6), 0, 99);
	return Fmt("%d:%02d.%02d", m, s, t);
}

const char* HumanizeToken(const char* raw) {
	if (!raw || !*raw) return "";
	while (*raw == ' ' || *raw == '\t' || *raw == '_' || *raw == '-') ++raw;
	if (!*raw) return "";
	// Strip common internal enum prefixes ("STATUS_", "ERR_", "ERROR_", "STATE_", "MODE_", "TYPE_", "kX...").
	static const char* const kPrefixes[] = { "STATUS_", "ERROR_", "STATE_", "MODE_", "TYPE_", "ERR_" };
	for (const char* pre : kPrefixes) {
		const size_t len = std::strlen(pre);
		bool match = true;
		for (size_t i = 0; i < len; ++i) {
			if (!raw[i] || ToAsciiUpper((unsigned char)raw[i]) != pre[i]) { match = false; break; }
		}
		if (match && raw[len]) { raw += len; break; }
	}
	if (raw[0] == 'k' && IsAsciiUpper((unsigned char)raw[1])) ++raw;

	char* out = NextBuf();
	int o = 0;
	bool needSpace = false;
	bool firstWord = true;
	const char* p = raw;
	while (*p && o < kRingLen - 1) {
		while (*p == '_' || *p == '-' || *p == ' ' || *p == '\t') { needSpace = (o > 0); ++p; }
		if (!*p) break;
		// Collect one word (stops at delimiter or camelCase lower->UPPER boundary).
		const char* wStart = p;
		++p;
		while (*p && *p != '_' && *p != '-' && *p != ' ' && *p != '\t') {
			if (IsAsciiLower((unsigned char)p[-1]) && IsAsciiUpper((unsigned char)*p)) break;
			++p;
		}
		const size_t wLen = (size_t)(p - wStart);
		if (needSpace && o < kRingLen - 1) out[o++] = ' ';
		needSpace = true;

		// Preserve short known acronyms in uppercase.
		auto isAcronym = [&](const char* w, size_t n) {
			static const char* const kAcronyms[] = {
				"HUD", "FOV", "FPS", "MP4", "PNG", "TGA", "EXR", "AE", "POV", "CT", "GPU", "CPU", "URL", "ID"
			};
			for (const char* ac : kAcronyms) {
				if (std::strlen(ac) != n) continue;
				bool same = true;
				for (size_t i = 0; i < n; ++i)
					if (ToAsciiUpper((unsigned char)w[i]) != ac[i]) { same = false; break; }
				if (same) return true;
			}
			return false;
		};
		const bool keepUpper = isAcronym(wStart, wLen);
		for (size_t i = 0; i < wLen && o < kRingLen - 1; ++i) {
			const unsigned char ch = (unsigned char)wStart[i];
			if (ch >= 0x80u) out[o++] = (char)ch;
			else if (keepUpper) out[o++] = ToAsciiUpper(ch);
			else if (firstWord && i == 0) out[o++] = ToAsciiUpper(ch);
			else out[o++] = ToAsciiLower(ch);
		}
		firstWord = false;
	}
	o = TrimUtf8Tail(out, o);
	out[o] = '\0';
	return out;
}

} // namespace Ui
} // namespace Filmmaker
