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

constexpr int kRing = 64;
constexpr int kRingLen = 512;
char g_ring[kRing][kRingLen];
int g_ringPos = 0;

char* NextBuf() {
	char* b = g_ring[g_ringPos];
	g_ringPos = (g_ringPos + 1) % kRing;
	return b;
}

const char* Substitute(const char* pattern, const char* const* args, int nArgs) {
	char* out = NextBuf();
	int o = 0;
	for (const char* p = pattern; *p && o < kRingLen - 1;) {
		if (p[0] == '{' && p[1] >= '0' && p[1] <= '9' && p[2] == '}') {
			const int i = p[1] - '0';
			const char* a = (i < nArgs && args[i]) ? args[i] : "";
			while (*a && o < kRingLen - 1) out[o++] = *a++;
			p += 3;
		} else {
			out[o++] = *p++;
		}
	}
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
	g_lang = lang.empty() ? std::string("english") : lang;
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
		if (it != g_tableView.end()) return it->second;
	}
	const char* mark = strstr(english, "##");
	if (!mark) return english;
	char* out = NextBuf();
	const size_t n = std::min((size_t)(mark - english), (size_t)kRingLen - 1);
	memcpy(out, english, n);
	out[n] = 0;
	return out;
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
	return Substitute(form ? form : "", args, 3);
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
	vsnprintf(out, kRingLen, fmt, ap);
	va_end(ap);
	return out;
}

const char* ClockText(double seconds, bool tenths) {
	if (!(seconds >= 0.0)) seconds = 0.0;
	const int whole = (int)std::floor(seconds);
	const int m = whole / 60, s = whole % 60;
	if (!tenths) return Fmt("%d:%02d", m, s);
	const int t = (int)std::floor((seconds - (double)whole) * 100.0);
	return Fmt("%d:%02d.%02d", m, s, t);
}

} // namespace Ui
} // namespace Filmmaker
