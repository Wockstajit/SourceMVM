#include "UiDraw.h"

#include "UiFonts.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>

namespace Filmmaker {
namespace Ui {

namespace {

ImVec2 g_screen(1920.0f, 1080.0f);
ImVec2 g_uv0(0.0f, 0.0f), g_uv1(1.0f, 1.0f);
bool g_backdrop = false;

ImU32 Gray(float v) {
	const int c = (int)(v * 255.0f + 0.5f);
	const int k = c < 0 ? 0 : (c > 255 ? 255 : c);
	return IM_COL32(k, k, k, 255);
}

// UTF-8 encode cp into out (at most 4 bytes); returns the byte count.
int EncodeUtf8(unsigned cp, char* out) {
	if (cp < 0x80) { out[0] = (char)cp; return 1; }
	if (cp < 0x800) { out[0] = (char)(0xC0 | (cp >> 6)); out[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
	if (cp < 0x10000) {
		out[0] = (char)(0xE0 | (cp >> 12)); out[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[2] = (char)(0x80 | (cp & 0x3F));
		return 3;
	}
	out[0] = (char)(0xF0 | (cp >> 18)); out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
	out[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[3] = (char)(0x80 | (cp & 0x3F));
	return 4;
}

unsigned UpperCp(unsigned c) {
	if (c >= 'a' && c <= 'z') return c - 32;
	if (c < 0x80) return c;
	if (c >= 0xE0 && c <= 0xFE && c != 0xF7) return c - 32;          // Latin-1
	if (c == 0xFF) return 0x178;
	if (c >= 0x100 && c <= 0x17F) {                                    // Latin Extended-A
		const bool oddLower = (c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177);
		const bool evenLower = (c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E);
		if (oddLower && (c & 1)) return c - 1;
		if (evenLower && !(c & 1)) return c - 1;
		return c;
	}
	if (c == 0x3C2) return 0x3A3;                                      // final sigma
	if (c >= 0x3B1 && c <= 0x3C9) return c - 32;                       // Greek
	if (c >= 0x3AC && c <= 0x3AF) {                                    // Greek with tonos
		static const unsigned up[] = { 0x386, 0x388, 0x389, 0x38A };
		return up[c - 0x3AC];
	}
	if (c >= 0x430 && c <= 0x44F) return c - 32;                       // Cyrillic
	if (c >= 0x450 && c <= 0x45F) return c - 80;
	if (c >= 0x460 && c <= 0x4FF && (c & 1)) return c - 1;
	return c;
}

ImageSource g_imageSource = nullptr;

} // namespace

void SetImageSource(ImageSource source) { g_imageSource = source; }

ImageInfo RequestImage(const char* key) {
	if (!g_imageSource || !key || !*key) return ImageInfo();
	return g_imageSource(key);
}

void SetBackdrop(ImVec2 screenSize, float sourceAspect, bool available) {
	g_backdrop = available;
	if (screenSize.x < 1.0f || screenSize.y < 1.0f) return;
	g_screen = screenSize;
	const float screenAspect = screenSize.x / screenSize.y;
	if (!(sourceAspect > 0.1f)) sourceAspect = screenAspect;
	// Cover fit: the part of the source the screen shows, centred.
	if (sourceAspect > screenAspect) {
		const float f = screenAspect / sourceAspect;
		g_uv0 = ImVec2(0.5f - 0.5f * f, 0.0f);
		g_uv1 = ImVec2(0.5f + 0.5f * f, 1.0f);
	} else {
		const float f = sourceAspect / screenAspect;
		g_uv0 = ImVec2(0.0f, 0.5f - 0.5f * f);
		g_uv1 = ImVec2(1.0f, 0.5f + 0.5f * f);
	}
}

bool BackdropAvailable() { return g_backdrop; }

ImVec2 BackdropUv(ImVec2 p) {
	return ImVec2(g_uv0.x + (p.x / g_screen.x) * (g_uv1.x - g_uv0.x),
		g_uv0.y + (p.y / g_screen.y) * (g_uv1.y - g_uv0.y));
}

void Shadow(ImDrawList* dl, const Rect& r, float radius, float spread, ImU32 color) {
	// Layered rounded rects, outermost first: a cheap blur of the card's silhouette, dropped a third
	// of the spread like the boards' `0 10px 30px` shadow.
	const int layers = 6;
	const float dy = spread * 0.33f;
	const float baseA = (float)((color & IM_COL32_A_MASK) >> IM_COL32_A_SHIFT) / 255.0f;
	for (int i = layers; i >= 1; --i) {
		const float t = (float)i / (float)layers;
		const float grow = spread * t;
		const float a = baseA * (1.0f - t) * (1.0f - t) * 0.55f + baseA * 0.04f;
		dl->AddRectFilled(ImVec2(r.min.x - grow, r.min.y - grow + dy), ImVec2(r.max.x + grow, r.max.y + grow + dy),
			Fade(color | IM_COL32_A_MASK, a), radius + grow);
	}
}

void BackdropFill(ImDrawList* dl, const Rect& r, float dim, float radius, ImDrawFlags corners) {
	if (!g_backdrop || !r.Valid()) return;
	dl->AddImageRounded((ImTextureID)kTexBackdrop, r.min, r.max, BackdropUv(r.min), BackdropUv(r.max), Gray(dim), radius,
		corners ? corners : ImDrawFlags_RoundCornersAll);
}

void FrostedPanel(ImDrawList* dl, const Rect& r, const Surface& s, float radius, ImDrawFlags corners, ImU32 fill,
	bool border) {
	if (!r.Valid()) return;
	if (!corners) corners = ImDrawFlags_RoundCornersAll;
	if (s.panelShadow) Shadow(dl, r, radius, S(22.0f), IM_COL32(0, 0, 0, 0x66));
	BackdropFill(dl, r, s.backdropDim, radius, corners);
	dl->AddRectFilled(r.min, r.max, fill ? fill : s.panel, radius, corners);
	if (border) {
		dl->AddRect(r.min, r.max, s.panelLine, radius, corners, 1.0f);
		if (s.panelShadow && (s.topRim & IM_COL32_A_MASK) && r.W() > radius * 2.0f + 4.0f) {
			const float inset = std::max(1.0f, radius * 0.7f);
			dl->AddLine(ImVec2(r.min.x + inset, r.min.y + 0.5f), ImVec2(r.max.x - inset, r.min.y + 0.5f), s.topRim, 1.0f);
		}
	}
}

void ElevatedSurface(ImDrawList* dl, const Rect& r, const Surface& s, float radius, bool shadow, bool topRim) {
	if (!dl || !r.Valid()) return;
	if (shadow) Shadow(dl, r, radius, S(14.0f), IM_COL32(0, 0, 0, 0x80));
	dl->AddRectFilled(r.min, r.max, s.popup, radius);
	dl->AddRect(r.min, r.max, s.panelLine, radius, 0, 1.0f);
	if (topRim && (s.topRim & IM_COL32_A_MASK) && r.W() > radius * 2.0f + 4.0f) {
		const float inset = std::max(1.0f, radius * 0.7f);
		dl->AddLine(ImVec2(r.min.x + inset, r.min.y + 0.5f), ImVec2(r.max.x - inset, r.min.y + 0.5f), s.topRim, 1.0f);
	}
}

void FocusRing(ImDrawList* dl, const Rect& r, float radius, ImU32 color) {
	if (!dl || !r.Valid()) return;
	const ImU32 col = color ? color : Ink::FocusRing;
	const float off = S(Metric::FocusOffset);
	const float thick = std::max(2.0f, S(Metric::FocusWidth));
	const Rect ring(r.min.x - off, r.min.y - off, r.max.x + off, r.max.y + off);
	const float rad = radius > 0.0f ? (radius + off) : S(2.0f);
	dl->AddRect(ring.min, ring.max, col, rad, 0, thick);
}

ImVec2 TextSize(FontRole role, const char* text, const char* end) {
	ImFont* f = Font(role);
	return f->CalcTextSizeA(FontDrawSize(f), FLT_MAX, 0.0f, text, end);
}

void Text(ImDrawList* dl, FontRole role, ImVec2 pos, ImU32 color, const char* text, const char* end) {
	if (!text || !*text) return;
	GlobalFonts().NoteText(text, end);
	ImFont* f = Font(role);
	dl->AddText(f, FontDrawSize(f), ImVec2(std::floor(pos.x + 0.5f), std::floor(pos.y + 0.5f)), color, text, end);
}

void TextIn(ImDrawList* dl, FontRole role, const Rect& r, ImU32 color, const char* text, float align) {
	if (!text || !*text) return;
	const ImVec2 sz = TextSize(role, text);
	const float x = r.min.x + (r.W() - sz.x) * align;
	const float optY = std::strchr(text, '\n') ? 0.0f : FontOpticalOffsetY(role);
	const float y = r.min.y + (r.H() - sz.y) * 0.5f + optY;
	Text(dl, role, ImVec2(x, y), color, text);
}

namespace {

bool IsDigit(char ch) { return ch >= '0' && ch <= '9'; }

float DigitCell(FontRole role, ImFont* f) {
	const float sz = FontDrawSize(f);
	struct Cache { ImFont* font = nullptr; float sz = -1.0f; float w = 0.0f; };
	static Cache s_cache[(int)FontRole::Count];
	const int idx = ((int)role >= 0 && (int)role < (int)FontRole::Count) ? (int)role : 0;
	Cache& c = s_cache[idx];
	if (f == c.font && sz == c.sz) return c.w;
	float w = 0.0f;
	for (char ch = '0'; ch <= '9'; ++ch) w = std::max(w, f->CalcTextSizeA(sz, FLT_MAX, 0.0f, &ch, &ch + 1).x);
	c.font = f;
	c.sz = sz;
	c.w = w;
	return w;
}

// Walks text as runs of non-digits and single digits, each digit in a cell of the widest digit's
// width; each(begin, end, x, inset) is called for every piece. Returns the width.
template <class Fn> float TabularWalk(FontRole role, ImFont* f, const char* text, Fn&& each) {
	const float sz = FontDrawSize(f);
	const float cell = DigitCell(role, f);
	float x = 0.0f;
	const char* run = text;
	for (const char* p = text;; ++p) {
		if (*p && !IsDigit(*p)) continue;
		if (p > run) {
			each(run, p, x, 0.0f);
			x += f->CalcTextSizeA(sz, FLT_MAX, 0.0f, run, p).x;
		}
		if (!*p) break;
		const float dw = f->CalcTextSizeA(sz, FLT_MAX, 0.0f, p, p + 1).x;
		each(p, p + 1, x, (cell - dw) * 0.5f);
		x += cell;
		run = p + 1;
	}
	return x;
}

} // namespace

float TabularTextWidth(FontRole role, const char* text) {
	if (!text || !*text) return 0.0f;
	return TabularWalk(role, Font(role), text, [](const char*, const char*, float, float) {});
}

void TabularText(ImDrawList* dl, FontRole role, ImVec2 pos, ImU32 color, const char* text) {
	if (!text || !*text) return;
	TabularWalk(role, Font(role), text, [&](const char* a, const char* b, float x, float inset) {
		Text(dl, role, ImVec2(pos.x + x + inset, pos.y), color, a, b);
	});
}

void TabularTextIn(ImDrawList* dl, FontRole role, const Rect& r, ImU32 color, const char* text, float align) {
	if (!text || !*text) return;
	const float w = TabularTextWidth(role, text);
	const float h = FontLineHeight(role);
	const float x = r.min.x + (r.W() - w) * align;
	const float y = r.min.y + (r.H() - h) * 0.5f + FontOpticalOffsetY(role);
	TabularText(dl, role, ImVec2(x, y), color, text);
}

void ToUpper(const char* text, char* out, int outSize) {
	if (outSize <= 0) return;
	int o = 0;
	const char* end = text + strlen(text);
	for (const char* p = text; p < end;) {
		unsigned cp = 0;
		const int n = ImTextCharFromUtf8(&cp, p, end);
		p += n > 0 ? n : 1;
		char buf[4];
		const int k = EncodeUtf8(UpperCp(cp), buf);
		if (o + k >= outSize) break;
		memcpy(out + o, buf, (size_t)k);
		o += k;
	}
	out[o] = 0;
}

float CaptionWidth(const char* text, float tracking, FontRole role) {
	char up[512];
	ToUpper(text, up, sizeof(up));
	ImFont* f = Font(role);
	const float ts = GlobalFonts().TextScale();
	float w = 0.0f;
	int chars = 0;
	const char* end = up + strlen(up);
	for (const char* p = up; p < end;) {
		unsigned cp = 0;
		const int n = ImTextCharFromUtf8(&cp, p, end);
		w += f->GetCharAdvance((ImWchar)cp) * ts;
		p += n > 0 ? n : 1;
		++chars;
	}
	return w + (chars > 1 ? (float)(chars - 1) * S(tracking) : 0.0f);
}

void Caption(ImDrawList* dl, ImVec2 pos, ImU32 color, const char* text, float tracking, FontRole role) {
	char up[512];
	ToUpper(text, up, sizeof(up));
	GlobalFonts().NoteText(up);
	ImFont* f = Font(role);
	const float ts = GlobalFonts().TextScale();
	const float sz = FontDrawSize(f);
	float x = std::floor(pos.x + 0.5f);
	const float y = std::floor(pos.y + 0.5f);
	const char* end = up + strlen(up);
	for (const char* p = up; p < end;) {
		unsigned cp = 0;
		const int n = ImTextCharFromUtf8(&cp, p, end);
		const int len = n > 0 ? n : 1;
		dl->AddText(f, sz, ImVec2(std::floor(x + 0.5f), y), color, p, p + len);
		x += f->GetCharAdvance((ImWchar)cp) * ts + S(tracking);
		p += len;
	}
}

const char* Ellipsize(FontRole role, const char* text, float maxW, char* out, int outSize) {
	if (!text) return "";
	ImFont* f = Font(role);
	const float sz = FontDrawSize(f);
	if (f->CalcTextSizeA(sz, FLT_MAX, 0.0f, text).x <= maxW) return text;
	static const char kDots[] = "\xE2\x80\xA6"; // …
	const float dotsW = f->CalcTextSizeA(sz, FLT_MAX, 0.0f, kDots).x;
	const float budget = maxW - dotsW;
	const float ts = GlobalFonts().TextScale();
	const char* end = text + strlen(text);
	const char* cut = text;
	float w = 0.0f;
	for (const char* p = text; p < end;) {
		unsigned cp = 0;
		const int n = ImTextCharFromUtf8(&cp, p, end);
		const char* next = p + (n > 0 ? n : 1);
		w += f->GetCharAdvance((ImWchar)cp) * ts;
		if (w > budget) break;
		cut = next;
		p = next;
	}
	int len = (int)(cut - text);
	if (len > outSize - 4) len = outSize - 4;
	if (len < 0) len = 0;
	memcpy(out, text, (size_t)len);
	memcpy(out + len, kDots, 4);
	return out;
}

const char* EllipsizeMiddle(FontRole role, const char* text, float maxW, char* out, int outSize) {
	if (!text) return "";
	if (!out || outSize <= 0) return text;
	ImFont* f = Font(role);
	const float sz = FontDrawSize(f);
	if (f->CalcTextSizeA(sz, FLT_MAX, 0.0f, text).x <= maxW) return text;
	static const char kDots[] = "\xE2\x80\xA6"; // …
	if (outSize < 4) { out[0] = '\0'; return out; }
	const float dotsW = f->CalcTextSizeA(sz, FLT_MAX, 0.0f, kDots).x;
	const float budget = maxW - dotsW;
	if (budget <= 0.0f) {
		memcpy(out, kDots, 4);
		return out;
	}
	const float ts = GlobalFonts().TextScale();
	const char* end = text + strlen(text);
	auto prevCp = [&](const char* q, unsigned& cp) -> const char* {
		const char* p = q - 1;
		while (p > text && ((unsigned char)*p & 0xC0u) == 0x80u) --p;
		cp = 0;
		ImTextCharFromUtf8(&cp, p, q);
		return p;
	};
	// Favour the tail (~55% budget) so filenames, extensions and trailing IDs remain legible.
	const float tailBudget = budget * 0.55f;
	const char* tailPtr = end;
	float tailW = 0.0f;
	while (tailPtr > text) {
		unsigned cp = 0;
		const char* prev = prevCp(tailPtr, cp);
		const float cw = f->GetCharAdvance((ImWchar)cp) * ts;
		if (tailW + cw > tailBudget) break;
		tailW += cw;
		tailPtr = prev;
	}
	const float headBudget = budget - tailW;
	const char* headPtr = text;
	float headW = 0.0f;
	while (headPtr < tailPtr) {
		unsigned cp = 0;
		const int n = ImTextCharFromUtf8(&cp, headPtr, tailPtr);
		const char* next = headPtr + (n > 0 ? n : 1);
		const float cw = f->GetCharAdvance((ImWchar)cp) * ts;
		if (headW + cw > headBudget) break;
		headW += cw;
		headPtr = next;
	}
	// Give any unused head budget back to the tail.
	while (tailPtr > headPtr) {
		unsigned cp = 0;
		const char* prev = prevCp(tailPtr, cp);
		const float cw = f->GetCharAdvance((ImWchar)cp) * ts;
		if (headW + tailW + cw > budget) break;
		tailW += cw;
		tailPtr = prev;
	}
	// Clamp byte length on UTF-8 codepoint boundaries to fit outSize (including 3-byte ellipsis + NUL).
	const int maxTextBytes = outSize - 4;
	while ((int)(headPtr - text) + (int)(end - tailPtr) > maxTextBytes && headPtr > text) {
		unsigned cp = 0;
		headPtr = prevCp(headPtr, cp);
	}
	while ((int)(headPtr - text) + (int)(end - tailPtr) > maxTextBytes && tailPtr < end) {
		unsigned cp = 0;
		const int n = ImTextCharFromUtf8(&cp, tailPtr, end);
		tailPtr += (n > 0 ? n : 1);
	}
	const int headBytes = (int)(headPtr - text);
	const int tailBytes = (int)(end - tailPtr);
	if (headBytes > 0) memcpy(out, text, (size_t)headBytes);
	memcpy(out + headBytes, kDots, 3);
	if (tailBytes > 0) memcpy(out + headBytes + 3, tailPtr, (size_t)tailBytes);
	out[headBytes + 3 + tailBytes] = '\0';
	return out;
}

int WrapLines(FontRole role, const char* text, float maxW, const char** starts, const char** ends, int maxLines, bool* more) {
	if (more) *more = false;
	if (!text || !*text) return 0;
	const char* end = text + strlen(text);
	int lines = 0;
	const char* p = text;
	while (p < end) {
		while (p < end && (*p == ' ' || *p == '\n')) ++p;
		if (p >= end) break;
		if (lines >= maxLines) {
			if (more) *more = true;
			break;
		}
		// Walk the line: the last break that still fits wins; a newline ends the line there.
		const char* fit = nullptr;   // end of the widest fitting prefix that ends at a break
		const char* chars = nullptr; // end of the widest fitting prefix, any character
		const char* dot = nullptr;   // end of the widest fitting prefix that ends before a " · " separator
		float w = 0.0f, dotW = 0.0f;
		const char* q = p;
		while (q < end && *q != '\n') {
			unsigned cp = 0;
			const int n = ImTextCharFromUtf8(&cp, q, end);
			const char* next = q + (n > 0 ? n : 1);
			w += TextSize(role, q, next).x;
			if (w > maxW) break;
			chars = next;
			if (next >= end || *next == ' ' || *next == '\n' || *q == '_' || *q == '-' || *q == '/') fit = next;
			if (end - next >= 4 && !strncmp(next, " \xC2\xB7 ", 4)) { dot = next; dotW = w; }
			q = next;
		}
		// A line of " · "-separated parts breaks between parts, so "2 passes" never splits into "2" and
		// "passes", unless that would leave the line less than half full.
		if (q < end && *q != '\n' && dot && dotW >= maxW * 0.5f) fit = dot;
		const char* stop = (q >= end || *q == '\n') ? q : (fit ? fit : chars);
		if (!stop || stop == p) { // not even one character fits: take one anyway
			unsigned cp = 0;
			const int n = ImTextCharFromUtf8(&cp, p, end);
			stop = p + (n > 0 ? n : 1);
		}
		starts[lines] = p;
		ends[lines] = stop;
		++lines;
		p = stop;
		// A break at a separator drops it: the next line starts with the next part, not with "·".
		if (end - p >= 4 && !strncmp(p, " \xC2\xB7 ", 4)) p += 4;
	}
	return lines;
}

void Diamond(ImDrawList* dl, ImVec2 c, float h, ImU32 color, bool filled, float thickness) {
	const ImVec2 p[4] = { ImVec2(c.x, c.y - h), ImVec2(c.x + h, c.y), ImVec2(c.x, c.y + h), ImVec2(c.x - h, c.y) };
	if (filled) dl->AddConvexPolyFilled(p, 4, color);
	else dl->AddPolyline(p, 4, color, ImDrawFlags_Closed, thickness);
}

namespace {
#include "UiIconsLucide.inc"
} // namespace

void DrawIcon(ImDrawList* dl, Icon icon, ImVec2 c, float size, ImU32 col, float stroke) {
	const float k = size / 24.0f;
	const float t = stroke * k;
	const float half = t * 0.5f;
	// Pixel-snap the icon centre and apply a single global optical centroid shift for Play triangles
	// (+0.06 * size right) so callers never double-shift transport buttons.
	ImVec2 center(std::floor(c.x + 0.5f), std::floor(c.y + 0.5f));
	if (icon == Icon::Play) center.x += size * 0.06f;
	auto P = [&](const float* f) { return ImVec2(center.x + (f[0] - 12.0f) * k, center.y + (f[1] - 12.0f) * k); };

	// The timeline's marker shapes stay plain geometry.
	switch (icon) {
	case Icon::Diamond: Diamond(dl, center, 7.0f * k, col, true); return;
	case Icon::Circle: dl->AddCircle(center, 7.0f * k, col, 0, t); return;
	case Icon::Dot: dl->AddCircleFilled(center, 3.0f * k, col); return;
	default: break;
	}
	if ((unsigned)icon >= (unsigned)Icon::Count) return;

	using namespace LucideIcons;
	const Glyph& g = kGlyphs[(int)icon];
	ImVec2 buf[kMaxShapePoints];
	for (int s = g.first; s < g.first + g.count; ++s) {
		const Shape& sh = kShapes[s];
		const float* f = kPoints + sh.first * 2;
		const int n = sh.count;
		switch (sh.kind) {
		case kOpen:
		case kClosed:
			// ImGui's thick lines end square and join mitred; the round caps and the round joins at
			// sharp corners are the kCaps discs the generator adds to the glyph.
			for (int i = 0; i < n; ++i) buf[i] = P(f + i * 2);
			dl->AddPolyline(buf, n, col, sh.kind == kClosed ? ImDrawFlags_Closed : 0, t);
			break;
		case kFill: {
			// A filled outline, grown by half the stroke so it covers what Lucide's stroke would, in one
			// fill (a fill plus a stroke would double the alpha of a faded icon along the edge). The
			// outline is convex and wound so (dy, -dx) of each edge points out.
			for (int i = 0; i < n; ++i) {
				const ImVec2 a = P(f + ((i + n - 1) % n) * 2), b = P(f + i * 2), d = P(f + ((i + 1) % n) * 2);
				ImVec2 n1(b.y - a.y, a.x - b.x), n2(d.y - b.y, b.x - d.x);
				const float l1 = std::sqrt(n1.x * n1.x + n1.y * n1.y), l2 = std::sqrt(n2.x * n2.x + n2.y * n2.y);
				if (l1 > 0.0f) n1 = ImVec2(n1.x / l1, n1.y / l1);
				if (l2 > 0.0f) n2 = ImVec2(n2.x / l2, n2.y / l2);
				ImVec2 m(n1.x + n2.x, n1.y + n2.y);
				const float lm = std::sqrt(m.x * m.x + m.y * m.y);
				if (lm > 0.0f) m = ImVec2(m.x / lm, m.y / lm);
				const float cosHalf = m.x * n1.x + m.y * n1.y; // miter scale keeps the offset distance
				const float grow = half / (cosHalf > 0.5f ? cosHalf : 0.5f);
				buf[i] = ImVec2(b.x + m.x * grow, b.y + m.y * grow);
			}
			dl->AddConvexPolyFilled(buf, n, col);
			break;
		}
		case kCircle: {
			const float r = f[2] * k;
			// A circle no wider than its stroke (Lucide's grip dots) is a solid disc.
			if (r <= half) dl->AddCircleFilled(P(f), r + half, col);
			else dl->AddCircle(P(f), r, col, 0, t);
			break;
		}
		case kDots:
			for (int i = 0; i < n; ++i) dl->AddCircleFilled(P(f + i * 2), half, col);
			break;
		case kCaps:
			// A cap disc overlaps its line, which doubles the alpha there when the icon is faded
			// (disabled): a faded icon keeps ImGui's square ends instead, invisible at icon strokes.
			if (((col >> IM_COL32_A_SHIFT) & 0xFF) < 0xF0) break;
			for (int i = 0; i < n; ++i) dl->AddCircleFilled(P(f + i * 2), half, col);
			break;
		default: break;
		}
	}
}

} // namespace Ui
} // namespace Filmmaker
