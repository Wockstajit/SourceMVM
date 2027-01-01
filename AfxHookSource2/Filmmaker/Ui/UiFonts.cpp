#include "UiFonts.h"

#include "UiLinemap.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace Filmmaker {
namespace Ui {

namespace {

// The ranges every build carries, whatever the language: Latin with its extensions, Greek, Cyrillic,
// the punctuation, arrows, maths and geometric shapes the UI draws (− × · … ▾ ▸ ◀ ▶ ← →).
const ImWchar kBaseRanges[] = {
	0x0020, 0x00FF,  // Basic Latin, Latin-1
	0x0100, 0x024F,  // Latin Extended-A, -B
	0x0300, 0x036F,  // combining diacritics
	0x0370, 0x03FF,  // Greek
	0x0400, 0x052F,  // Cyrillic, Cyrillic Supplement
	0x1E00, 0x1EFF,  // Latin Extended Additional (Vietnamese)
	0x2000, 0x206F,  // General Punctuation
	0x20A0, 0x20CF,  // currency
	0x2100, 0x214F,  // letterlike
	0x2190, 0x21FF,  // arrows
	0x2200, 0x22FF,  // maths
	0x2300, 0x23FF,  // misc technical (⌘ ⏎)
	0x25A0, 0x25FF,  // geometric shapes
	0x2600, 0x26FF,  // misc symbols
	0x2700, 0x27BF,  // dingbats (✓ ✕)
	0xFFFD, 0xFFFD,  // replacement character
	0,
};

// Strict numeric/time roles (Clock, Dial) draw ASCII digits/punctuation plus common separators.
const ImWchar kNumericRanges[] = {
	0x0020, 0x007E,  // Basic ASCII (digits, :, ., s, x, space)
	0x00B0, 0x00B0,  // degree sign
	0x00B7, 0x00B7,  // middle dot
	0x00D7, 0x00D7,  // multiplication sign
	0x2013, 0x2014,  // en-dash, em-dash
	0x2026, 0x2026,  // horizontal ellipsis
	0x2192, 0x2192,  // rightwards arrow
	0x2212, 0x2212,  // minus sign
	0xFFFD, 0xFFFD,  // replacement character
	0,
};

bool IsThaiCp(unsigned cp) { return cp >= 0x0E00 && cp <= 0x0E7F; }
bool IsKrCp(unsigned cp) {
	return (cp >= 0x1100 && cp <= 0x11FF) || (cp >= 0x3130 && cp <= 0x318F)
		|| (cp >= 0xA960 && cp <= 0xA97F) || (cp >= 0xAC00 && cp <= 0xD7FF);
}
bool IsCjkCp(unsigned cp) {
	return (cp >= 0x2E80 && cp <= 0x312F) || (cp >= 0x3190 && cp <= 0x9FFF)
		|| (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0xFE30 && cp <= 0xFE4F)
		|| (cp >= 0xFF00 && cp <= 0xFFEF);
}

bool InBaseRanges(unsigned cp) {
	for (int i = 0; kBaseRanges[i]; i += 2)
		if (cp >= kBaseRanges[i] && cp <= kBaseRanges[i + 1]) return true;
	return false;
}

// Decodes one UTF-8 character at p (p < end); returns the bytes used (at least 1).
int DecodeUtf8(const char* p, const char* end, unsigned& cp) {
	unsigned c;
	const int n = ImTextCharFromUtf8(&c, p, end);
	cp = c;
	return n > 0 ? n : 1;
}

uint16_t Be16(const unsigned char* p) { return (uint16_t)((p[0] << 8) | p[1]); }
uint32_t Be32(const unsigned char* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

// CSS sizes text by the em; ImGui sizes it by ascent minus descent (stb_truetype's
// ScaleForPixelHeight over hhea). This returns (ascent - descent) / unitsPerEm read from the font's
// head and hhea tables, so a 13 px CSS size becomes 13 * EmToHeight ImGui pixels and the native text
// matches the concept boards. 1.0 when the tables cannot be read.
float EmToHeight(const FontFile& f) {
	const unsigned char* d = f.bytes.data();
	const size_t n = f.bytes.size();
	if (n < 12) return 1.0f;
	const uint16_t tables = Be16(d + 4);
	if (12u + 16u * tables > n) return 1.0f;
	uint32_t headOff = 0, hheaOff = 0;
	for (uint16_t i = 0; i < tables; ++i) {
		const unsigned char* rec = d + 12 + 16 * i;
		const uint32_t off = Be32(rec + 8);
		if (!memcmp(rec, "head", 4)) headOff = off;
		else if (!memcmp(rec, "hhea", 4)) hheaOff = off;
	}
	if (!headOff || !hheaOff || headOff + 20 > n || hheaOff + 8 > n) return 1.0f;
	const float upem = (float)Be16(d + headOff + 18);
	const float asc = (float)(int16_t)Be16(d + hheaOff + 4);
	const float desc = (float)(int16_t)Be16(d + hheaOff + 6);
	if (upem < 16.0f || asc - desc <= 0.0f) return 1.0f;
	const float k = (asc - desc) / upem;
	return (k > 0.6f && k < 2.0f) ? k : 1.0f;
}

const FontFile& Pick(const FontFile& want, const FontFile& fallback) { return want.Valid() ? want : fallback; }

void BuildRangesFrom(const std::string& seed, const std::unordered_set<unsigned>& extra, ImVector<ImWchar>& out) {
	ImFontGlyphRangesBuilder b;
	b.AddRanges(kBaseRanges);
	if (!seed.empty()) b.AddText(seed.c_str(), seed.c_str() + seed.size());
	for (unsigned cp : extra)
		if (cp <= IM_UNICODE_CODEPOINT_MAX) b.AddChar((ImWchar)cp);
	b.BuildRanges(&out);
}

float MinRasterPx(FontRole role) {
	switch (role) {
	case FontRole::Tiny:
	case FontRole::Caption: return 10.0f;
	case FontRole::Small:
	case FontRole::SmallStrong:
	case FontRole::NumSmall:
	case FontRole::Body:
	case FontRole::BodyStrong:
	case FontRole::BodyBold:
	case FontRole::Num: return 11.0f;
	default: return 13.0f;
	}
}

bool IsHeavyScriptFallback(const std::string& name) {
	return name.find("jp") != std::string::npos || name.find("kr") != std::string::npos
		|| name.find("sc") != std::string::npos || name.find("tc") != std::string::npos
		|| name.find("thai") != std::string::npos;
}

void ComputeOpticalOffsets(ImFont* const fonts[(int)FontRole::Count], float scale, float out[(int)FontRole::Count]) {
	const float limit = 2.0f * (scale > 0.25f ? scale : 1.0f);
	for (int i = 0; i < (int)FontRole::Count; ++i) {
		out[i] = 0.0f;
		ImFont* f = fonts[i];
		if (!f) continue;
		const ImFontGlyph* g = f->FindGlyphNoFallback((ImWchar)'H');
		if (!g) g = f->FindGlyphNoFallback((ImWchar)'A');
		if (!g || !(g->Y1 > g->Y0)) continue;
		const float bias = f->FontSize * 0.5f - (g->Y0 + g->Y1) * 0.5f;
		out[i] = std::clamp(bias, -limit, limit);
	}
}

bool PopulateAtlas(ImFontAtlas* atlas, const FontSources& src, float scale, const std::string& seed,
	const std::unordered_set<unsigned>& extra, ImFont* outFonts[(int)FontRole::Count],
	float outOptical[(int)FontRole::Count], LinemapData& outLinemap) {
	atlas->Clear();
	for (int i = 0; i < (int)FontRole::Count; ++i) {
		outFonts[i] = nullptr;
		outOptical[i] = 0.0f;
	}
	Linemap_Reserve(atlas, scale, outLinemap);

	if (!src.Valid()) {
		ImFontConfig cfg;
		cfg.SizePixels = std::max(11.0f, std::round(13.0f * scale));
		ImFont* f = atlas->AddFontDefault(&cfg);
		for (int i = 0; i < (int)FontRole::Count; ++i) outFonts[i] = f;
		atlas->Build();
		ComputeOpticalOffsets(outFonts, scale, outOptical);
		Linemap_Bake(atlas, outLinemap);
		return false;
	}

	ImVector<ImWchar> ranges;
	BuildRangesFrom(seed, extra, ranges);

	struct RoleFile { FontRole role; const FontFile* file; float rasterMul; };
	const FontFile& regular = src.regular;
	const FontFile& medium = Pick(src.medium, regular);
	const FontFile& bold = Pick(src.bold, medium);
	// On modern CS2 installs without loose Stratum2, UseNotoFaces() leaves medium empty and provides
	// Noto Regular (400) + Noto Bold (700). Map BodyStrong/SmallStrong to Bold (softened slightly) so
	// buttons, tabs and list titles retain clear weight hierarchy over regular Body/Small labels.
	const bool notoNoMedium = !src.medium.Valid() && src.bold.Valid();
	const FontFile& strong = notoNoMedium ? bold : medium;
	const float strongMul = notoNoMedium ? 0.96f : 1.0f;
	const float numSmallMul = notoNoMedium ? 1.06f : 1.0f;
	const RoleFile roles[] = {
		{ FontRole::Body, &regular, 1.0f },
		{ FontRole::BodyStrong, &strong, strongMul },
		{ FontRole::BodyBold, &bold, 1.0f },
		{ FontRole::Small, &regular, 1.0f },
		{ FontRole::SmallStrong, &strong, strongMul },
		{ FontRole::Caption, &bold, 1.0f },
		{ FontRole::Tiny, &bold, 1.0f },
		{ FontRole::Title, &bold, 1.0f },
		{ FontRole::Display, &bold, 1.0f },
		{ FontRole::Num, &Pick(src.numBold, bold), 1.0f },
		{ FontRole::NumSmall, &Pick(src.numMedium, medium), numSmallMul },
		{ FontRole::Clock, &Pick(src.numBold, bold), 1.0f },
		{ FontRole::Dial, &Pick(src.numBold, bold), 1.0f },
		{ FontRole::Heading, &bold, 1.0f },
	};
	static_assert(sizeof(roles) / sizeof(roles[0]) == (size_t)FontRole::Count, "FontRole table mismatch");

	atlas->TexGlyphPadding = 1;
	atlas->Flags |= ImFontAtlasFlags_NoPowerOfTwoHeight;

	for (const RoleFile& rf : roles) {
		const bool numericOnly = (rf.role == FontRole::Clock || rf.role == FontRole::Dial);
		const ImWchar* roleRanges = numericOnly ? kNumericRanges : ranges.Data;
		const float css = FontSize(rf.role) * scale;
		const float minPx = MinRasterPx(rf.role);
		ImFontConfig cfg;
		cfg.FontDataOwnedByAtlas = false;
		cfg.OversampleH = (scale < 1.0f) ? 3 : 2;
		cfg.OversampleV = (scale < 1.0f) ? 2 : 1;
		cfg.PixelSnapH = true;
		cfg.RasterizerMultiply = rf.rasterMul;
		cfg.SizePixels = std::max(minPx, std::round(css * EmToHeight(*rf.file)));
		ImFormatString(cfg.Name, IM_ARRAYSIZE(cfg.Name), "%s %.0fpx", rf.file->name.c_str(), css);
		ImFont* font = atlas->AddFontFromMemoryTTF((void*)rf.file->bytes.data(), (int)rf.file->bytes.size(),
			cfg.SizePixels, &cfg, roleRanges);
		if (!font) continue;
		// Noto for what Stratum2 lacks, scaled to the same em so mixed scripts sit on one line.
		// Strict numeric roles (Clock, Dial) skip merging multi-script fallbacks.
		if (!numericOnly) {
			for (const FontFile& fb : src.fallbacks) {
				if (!fb.Valid()) continue;
				ImFontConfig m;
				m.MergeMode = true;
				m.FontDataOwnedByAtlas = false;
				m.OversampleH = IsHeavyScriptFallback(fb.name) ? 1 : 2;
				m.OversampleV = 1;
				m.PixelSnapH = true;
				m.RasterizerMultiply = rf.rasterMul;
				m.SizePixels = std::max(minPx, std::round(css * EmToHeight(fb)));
				// Noto's line box is taller than Stratum2's; centre its glyphs on Stratum2's line, snapped to integer px.
				m.GlyphOffset.y = std::round((cfg.SizePixels - m.SizePixels) * 0.5f);
				atlas->AddFontFromMemoryTTF((void*)fb.bytes.data(), (int)fb.bytes.size(), m.SizePixels, &m, roleRanges);
			}
		}
		outFonts[(int)rf.role] = font;
	}

	if (!atlas->Build()) return false;
	Linemap_Bake(atlas, outLinemap);
	for (int i = 0; i < (int)FontRole::Count; ++i)
		if (!outFonts[i]) outFonts[i] = atlas->Fonts.empty() ? nullptr : atlas->Fonts[0];
	ComputeOpticalOffsets(outFonts, scale, outOptical);
	return true;
}

} // namespace

void RequiredScriptFallbacks(const std::string& seed, const std::unordered_set<unsigned>& extra,
	const std::unordered_set<unsigned>& pending, bool& needCjk, bool& needKr, bool& needThai) {
	needCjk = needKr = needThai = false;
	auto check = [&](unsigned cp) {
		if (!needThai && IsThaiCp(cp)) needThai = true;
		else if (!needKr && IsKrCp(cp)) needKr = true;
		else if (!needCjk && IsCjkCp(cp)) needCjk = true;
	};
	const char* p = seed.data();
	const char* end = p + seed.size();
	while (p < end && !(needCjk && needKr && needThai)) {
		unsigned cp = 0;
		p += DecodeUtf8(p, end, cp);
		if (cp >= 0x0E00) check(cp);
	}
	for (unsigned cp : extra) { if (cp >= 0x0E00) check(cp); if (needCjk && needKr && needThai) return; }
	for (unsigned cp : pending) { if (cp >= 0x0E00) check(cp); if (needCjk && needKr && needThai) return; }
}

void Fonts::QueryScriptFallbacks(bool& needCjk, bool& needKr, bool& needThai) const {
	RequiredScriptFallbacks(m_seed, m_extra, m_pending, needCjk, needKr, needThai);
}

void UseNotoFaces(FontSources& sources, FontFile&& bold) {
	if (sources.regular.Valid()) return;
	for (size_t i = 0; i < sources.fallbacks.size(); ++i) {
		if (sources.fallbacks[i].name != "notosans-regular.ttf") continue;
		sources.regular = std::move(sources.fallbacks[i]);
		sources.fallbacks.erase(sources.fallbacks.begin() + (std::ptrdiff_t)i);
		// Noto Sans has no medium cut and its figures are already tabular, so bold covers the rest.
		sources.medium = FontFile();
		sources.numMedium = FontFile();
		sources.numBold = FontFile();
		sources.bold = std::move(bold);
		return;
	}
}

FontBuildResult BuildAtlasStandalone(const FontSources& src, float scale, const std::string& seed,
	const std::unordered_set<unsigned>& extra, const std::unordered_set<unsigned>& asked) {
	FontBuildResult res;
	res.atlas = std::make_unique<ImFontAtlas>();
	res.scale = scale;
	res.ok = PopulateAtlas(res.atlas.get(), src, scale, seed, extra, res.fonts, res.opticalOffsetY, res.linemap);
	res.atlas->GetTexDataAsAlpha8(&res.pixels, &res.texW, &res.texH);
	if (ImFont* body = res.fonts[(int)FontRole::Body]) {
		for (unsigned cp : asked)
			if (!body->FindGlyphNoFallback((ImWchar)cp)) res.unavailable.push_back(cp);
	}
	return res;
}

void Fonts::SetSeedText(const std::string& utf8) { m_seed = utf8; }

void Fonts::BuildRanges(ImVector<ImWchar>& out) const { BuildRangesFrom(m_seed, m_extra, out); }

void Fonts::SnapshotInputs(std::string& seed, std::unordered_set<unsigned>& extra, std::unordered_set<unsigned>& asked) {
	for (unsigned cp : m_pending) m_extra.insert(cp);
	asked = m_pending;
	m_pending.clear();
	seed = m_seed;
	extra = m_extra;
}

void Fonts::Adopt(const FontBuildResult& res) {
	for (int i = 0; i < (int)FontRole::Count; ++i) {
		m_fonts[i] = res.fonts[i];
		m_opticalOffsetY[i] = res.opticalOffsetY[i];
	}
	m_scale = res.scale;
	for (unsigned cp : res.unavailable) m_unavailable.insert(cp);
	Linemap_Adopt(res.linemap);
}

bool Fonts::Build(ImFontAtlas* atlas, const FontSources& src, float scale) {
	m_scale = scale;
	for (unsigned cp : m_pending) m_extra.insert(cp);
	const std::unordered_set<unsigned> asked = m_pending;
	m_pending.clear();

	LinemapData lm;
	const bool ok = PopulateAtlas(atlas, src, scale, m_seed, m_extra, m_fonts, m_opticalOffsetY, lm);
	Linemap_Adopt(lm);
	if (!ok) return false;

	// Anything asked for that the build could not supply is not in any font: stop asking.
	if (ImFont* body = m_fonts[(int)FontRole::Body])
		for (unsigned cp : asked)
			if (!body->FindGlyphNoFallback((ImWchar)cp)) m_unavailable.insert(cp);
	return true;
}

ImFont* Fonts::Get(FontRole role) const {
	const int i = (int)role;
	ImFont* f = (i >= 0 && i < (int)FontRole::Count) ? m_fonts[i] : nullptr;
	return f ? f : ImGui::GetFont();
}

float Fonts::OpticalOffsetY(FontRole role) const {
	const int i = (int)role;
	if (i < 0 || i >= (int)FontRole::Count) return 0.0f;
	const float limit = 2.0f * Scale();
	return std::clamp(m_opticalOffsetY[i] * TextScale(), -limit, limit);
}

void Fonts::NoteText(const char* utf8, const char* end) {
	if (!utf8) return;
	ImFont* body = m_fonts[(int)FontRole::Body];
	if (!body) return;
	if (!end) end = utf8 + strlen(utf8);
	for (const char* p = utf8; p < end;) {
		unsigned cp;
		p += DecodeUtf8(p, end, cp);
		if (cp < 0x80 || cp > IM_UNICODE_CODEPOINT_MAX || InBaseRanges(cp)) continue;
		if (body->FindGlyphNoFallback((ImWchar)cp)) continue;
		if (m_unavailable.count(cp) || m_extra.count(cp)) continue;
		m_pending.insert(cp);
	}
}

Fonts& GlobalFonts() {
	static Fonts fonts;
	return fonts;
}

float FontLineHeight(FontRole role) { return FontDrawSize(role); }

float FontOpticalOffsetY(FontRole role) { return GlobalFonts().OpticalOffsetY(role); }

} // namespace Ui
} // namespace Filmmaker
