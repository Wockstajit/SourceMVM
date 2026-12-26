#include "CosmeticsCatalogText.h"

#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string_view>

namespace Filmmaker {

namespace {

// The .inc is a run of adjacent raw string literals, so it concatenates into one array here.
const char kCosmeticsCatalog[] =
#include "CosmeticsCatalog.inc"
	;

int HexDigit(char c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

bool ReadHex4(std::string_view s, size_t pos, unsigned int& out) {
	if (pos + 4 > s.size()) return false;
	unsigned int v = 0;
	for (size_t i = 0; i < 4; ++i) {
		int d = HexDigit(s[pos + i]);
		if (d < 0) return false;
		v = (v << 4) | (unsigned int)d;
	}
	out = v;
	return true;
}

void AppendUtf8(std::string& out, unsigned int cp) {
	if (cp <= 0x7Fu) {
		out.push_back((char)cp);
	} else if (cp <= 0x7FFu) {
		out.push_back((char)(0xC0u | (cp >> 6)));
		out.push_back((char)(0x80u | (cp & 0x3Fu)));
	} else if (cp <= 0xFFFFu) {
		out.push_back((char)(0xE0u | (cp >> 12)));
		out.push_back((char)(0x80u | ((cp >> 6) & 0x3Fu)));
		out.push_back((char)(0x80u | (cp & 0x3Fu)));
	} else if (cp <= 0x10FFFFu) {
		out.push_back((char)(0xF0u | (cp >> 18)));
		out.push_back((char)(0x80u | ((cp >> 12) & 0x3Fu)));
		out.push_back((char)(0x80u | ((cp >> 6) & 0x3Fu)));
		out.push_back((char)(0x80u | (cp & 0x3Fu)));
	}
}

bool DecodeJsonString(std::string_view line, size_t openQuote, std::string& out, size_t& endOut) {
	if (openQuote >= line.size() || line[openQuote] != '"') return false;
	out.clear();
	size_t i = openQuote + 1;
	while (i < line.size()) {
		char c = line[i];
		if (c == '"') {
			endOut = i + 1;
			return true;
		}
		if (c == '\\') {
			if (i + 1 >= line.size()) return false;
			char esc = line[++i];
			switch (esc) {
			case '"': case '\\': case '/': out.push_back(esc); break;
			case 'b': out.push_back('\b'); break;
			case 'f': out.push_back('\f'); break;
			case 'n': out.push_back('\n'); break;
			case 'r': out.push_back('\r'); break;
			case 't': out.push_back('\t'); break;
			case 'u': {
				unsigned int cp = 0;
				if (!ReadHex4(line, i + 1, cp)) return false;
				i += 4;
				if (cp >= 0xD800u && cp <= 0xDBFFu && i + 6 < line.size()
					&& line[i + 1] == '\\' && line[i + 2] == 'u') {
					unsigned int low = 0;
					if (ReadHex4(line, i + 3, low) && low >= 0xDC00u && low <= 0xDFFFu) {
						cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
						i += 6;
					}
				}
				AppendUtf8(out, cp);
				break;
			}
			default:
				out.push_back(esc);
				break;
			}
			++i;
			continue;
		}
		out.push_back(c);
		++i;
	}
	return false;
}

bool ReadNumberField(std::string_view line, std::string_view token, double& out) {
	const size_t at = line.find(token);
	if (at == std::string_view::npos) return false;
	const size_t start = at + token.size();
	if (start >= line.size()) return false;
	// Line points directly into null-terminated kCosmeticsCatalog, so strtod terminates safely.
	const char* p = line.data() + start;
	char* e = nullptr;
	const double v = std::strtod(p, &e);
	if (e == p) return false;
	out = v;
	return true;
}

std::string_view ReadStringFieldView(std::string_view line, std::string_view token) {
	const size_t at = line.find(token);
	if (at == std::string_view::npos) return {};
	const size_t s = at + token.size();
	const size_t e = line.find('"', s);
	return e == std::string_view::npos ? std::string_view{} : line.substr(s, e - s);
}

bool ParseCatalogRow(std::string_view line, size_t first, CosmeticCatalogEntry& it) {
	size_t end = 0;
	if (!DecodeJsonString(line, first + 1, it.name, end)) return false;
	const size_t v = line.find('"', end);
	if (v == std::string_view::npos || !DecodeJsonString(line, v, it.value, end)) return false;
	const size_t tier = line.find("rarColor(", end);
	it.tier = tier != std::string_view::npos ? std::atoi(line.data() + tier + 9) : -1;
	double n = 0.0;
	if (ReadNumberField(line, "\"def\":", n)) it.def = (int)n;
	if (ReadNumberField(line, "\"paint\":", n)) it.paint = (int)n;
	if (ReadNumberField(line, "\"wearMin\":", n)) it.wearMin = (float)n;
	if (ReadNumberField(line, "\"wearMax\":", n)) it.wearMax = (float)n;
	const std::string_view team = ReadStringFieldView(line, "\"team\":\"");
	it.team = team == "CT" ? 3 : (team == "T" ? 2 : 0);
	const std::string_view model = ReadStringFieldView(line, "\"model\":\"");
	it.model.assign(model.data(), model.size());
	const std::string_view img = ReadStringFieldView(line, "\"img\":\"");
	it.img.assign(img.data(), img.size());
	return true;
}

constexpr int kSlotCount = static_cast<int>(CosmeticCatalogSlot::Count);
std::vector<CosmeticCatalogEntry> g_catalogSlots[kSlotCount];
std::once_flag g_catalogOnce;

void ParseCatalogOnce() {
	static const char* const kLists[kSlotCount] = {
		"agent: [", "primary: [", "secondary: [", "knife: [", "gloves: ["
	};
	for (int s = 0; s < kSlotCount; ++s) {
		const char* p = std::strstr(kCosmeticsCatalog, kLists[s]);
		if (!p) continue;
		p = std::strchr(p, '\n');
		auto& dst = g_catalogSlots[s];
		while (p && *p) {
			++p;
			const char* end = std::strchr(p, '\n');
			const std::string_view line(p, end ? (size_t)(end - p) : std::strlen(p));
			p = end;
			const size_t first = line.find_first_not_of(" \t\r");
			if (first == std::string_view::npos) continue;
			if (line[first] == ']') break;
			if (first + 2 > line.size() || line[first] != '[' || line[first + 1] != '"') continue;
			CosmeticCatalogEntry entry;
			if (ParseCatalogRow(line, first, entry))
				dst.push_back(std::move(entry));
		}
		dst.shrink_to_fit();
	}
}

} // namespace

const char* CosmeticsCatalog_Text() { return kCosmeticsCatalog; }

const std::vector<CosmeticCatalogEntry>& CosmeticsCatalog_Entries(CosmeticCatalogSlot slot) {
	static const std::vector<CosmeticCatalogEntry> kEmpty;
	const int idx = static_cast<int>(slot);
	if (idx < 0 || idx >= kSlotCount) return kEmpty;
	std::call_once(g_catalogOnce, ParseCatalogOnce);
	return g_catalogSlots[idx];
}

} // namespace Filmmaker
