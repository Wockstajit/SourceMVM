// The line map (UiLinemap.h): baking the contour tile into the font atlas and drawing it.

#include "UiLinemap.h"

#include "UiTheme.h"
#include "UiWidgets.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace Filmmaker {
namespace Ui {

namespace {

LinemapData g_map;

uint32_t Hash(uint32_t x, uint32_t y, uint32_t s) {
	uint32_t h = x * 0x8da6b343u ^ y * 0xd8163841u ^ s * 0xcb1ab31fu;
	h ^= h >> 13;
	h *= 0x85ebca6bu;
	h ^= h >> 16;
	h *= 0xc2b2ae35u;
	h ^= h >> 15;
	return h;
}

// Value noise with period L on [0,1)^2: repeats exactly at the tile's edges.
float Noise(float u, float v, int L, uint32_t seed) {
	const float x = u * (float)L, y = v * (float)L;
	const float fx0 = std::floor(x), fy0 = std::floor(y);
	const float fx = x - fx0, fy = y - fy0;
	auto wrap = [L](int i) { return (uint32_t)(((i % L) + L) % L); };
	const int ix = (int)fx0, iy = (int)fy0;
	auto at = [&](int dx, int dy) { return (float)(Hash(wrap(ix + dx), wrap(iy + dy), seed) & 0xffffffu) / 16777215.0f; };
	auto smooth = [](float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); };
	const float sx = smooth(fx), sy = smooth(fy);
	const float a = at(0, 0) + (at(1, 0) - at(0, 0)) * sx;
	const float b = at(0, 1) + (at(1, 1) - at(0, 1)) * sx;
	return a + (b - a) * sy;
}

// The terrain: three octaves over a warped domain, so the contours swirl like a survey map.
float Height(float u, float v) {
	const float wu = u + 0.16f * (Noise(u, v, 4, 11u) - 0.5f);
	const float wv = v + 0.16f * (Noise(u, v, 4, 23u) - 0.5f);
	return 0.62f * Noise(wu, wv, 3, 5u) + 0.28f * Noise(wu, wv, 6, 7u) + 0.10f * Noise(wu, wv, 12, 13u);
}

} // namespace

void Linemap_Reserve(ImFontAtlas* atlas, float scale, LinemapData& out) {
	out = {};
	if (!atlas) return;
	out.fine = std::max(6, (int)std::lround(8.0f * scale));
	out.tile = out.fine * 48;
	out.rect = atlas->AddCustomRectRegular(out.tile + 2, out.tile + 2);
}

void Linemap_Bake(ImFontAtlas* atlas, LinemapData& data) {
	data.ready = false;
	if (!atlas || data.rect < 0) return;
	const ImFontAtlasCustomRect* rc = atlas->GetCustomRectByIndex(data.rect);
	if (!rc || !rc->IsPacked()) return;
	unsigned char* a8 = atlas->TexPixelsAlpha8;
	unsigned int* rgba = atlas->TexPixelsRGBA32;
	if (!a8 && !rgba) return;

	const int n = data.tile;
	const int fine = data.fine;
	const float px = (float)fine / 8.0f; // line widths follow the UI scale
	std::vector<float> h((size_t)n * (size_t)n);
	for (int y = 0; y < n; ++y)
		for (int x = 0; x < n; ++x) h[(size_t)y * n + x] = Height(((float)x + 0.5f) / (float)n, ((float)y + 0.5f) / (float)n);

	constexpr float kLevels = 16.0f;
	const int coarse = n / 3;
	std::vector<unsigned char> tile((size_t)n * (size_t)n);
	for (int y = 0; y < n; ++y) {
		for (int x = 0; x < n; ++x) {
			auto H = [&](int xx, int yy) { return h[(size_t)(((yy % n) + n) % n) * n + (size_t)(((xx % n) + n) % n)]; };
			const float f = H(x, y) * kLevels;
			const float gx = (H(x + 1, y) - H(x - 1, y)) * 0.5f * kLevels;
			const float gy = (H(x, y + 1) - H(x, y - 1)) * 0.5f * kLevels;
			const float g = std::max(1e-4f, std::sqrt(gx * gx + gy * gy));
			const float level = std::floor(f + 0.5f);
			const float frac = f - std::floor(f);
			const float dist = std::min(frac, 1.0f - frac) / g; // px to the nearest contour
			// Every fifth contour is an index line: wider and brighter, as on a survey map.
			const bool index = ((int)level % 5) == 0;
			const float halfW = (index ? 0.85f : 0.5f) * px;
			const float line = std::clamp(halfW + 0.5f - dist, 0.0f, 1.0f) * (index ? 1.0f : 0.62f);
			float grid = 0.0f;
			if (x % fine == 0 || y % fine == 0) grid = 0.14f;
			if (x % coarse == 0 || y % coarse == 0) grid = 0.34f;
			const float a = 1.0f - (1.0f - line) * (1.0f - grid);
			tile[(size_t)y * n + x] = (unsigned char)std::lround(std::clamp(a, 0.0f, 1.0f) * 255.0f);
		}
	}

	// Into the rect, with a one-pixel border copied from the opposite edge so filtering wraps.
	const int w = atlas->TexWidth;
	for (int y = -1; y <= n; ++y) {
		for (int x = -1; x <= n; ++x) {
			const unsigned char v = tile[(size_t)((y + n) % n) * n + (size_t)((x + n) % n)];
			const size_t at = (size_t)(rc->Y + 1 + y) * (size_t)w + (size_t)(rc->X + 1 + x);
			if (a8) a8[at] = v;
			if (rgba) rgba[at] = IM_COL32(255, 255, 255, v);
		}
	}
	const ImVec2 scaleUv = atlas->TexUvScale;
	data.uv0 = ImVec2((float)(rc->X + 1) * scaleUv.x, (float)(rc->Y + 1) * scaleUv.y);
	data.uv1 = ImVec2((float)(rc->X + 1 + n) * scaleUv.x, (float)(rc->Y + 1 + n) * scaleUv.y);
	data.ready = true;
}

void Linemap_Adopt(const LinemapData& data) { g_map = data; }

void Linemap_Reserve(ImFontAtlas* atlas, float scale) { Linemap_Reserve(atlas, scale, g_map); }

void Linemap_Bake(ImFontAtlas* atlas) { Linemap_Bake(atlas, g_map); }

void Linemap_Draw(ImDrawList* dl, const Rect& r, ImU32 tint, double time) {
	if (!g_map.ready || !dl || !r.Valid() || !(tint & IM_COL32_A_MASK)) return;
	const float t = (float)g_map.tile;
	const int tx0 = (int)std::floor(r.min.x / t), tx1 = (int)std::floor((r.max.x - 0.01f) / t);
	const int ty0 = (int)std::floor(r.min.y / t), ty1 = (int)std::floor((r.max.y - 0.01f) / t);
	const int quads = (tx1 - tx0 + 1) * (ty1 - ty0 + 1);
	if (quads <= 0 || quads > 4096) return;

	dl->PushTextureID(ImGui::GetIO().Fonts->TexID);
	dl->PrimReserve(quads * 6, quads * 4);
	for (int ty = ty0; ty <= ty1; ++ty) {
		for (int tx = tx0; tx <= tx1; ++tx) {
			const float x0 = tx * t, y0 = ty * t;
			const ImVec2 a(std::max(x0, r.min.x), std::max(y0, r.min.y));
			const ImVec2 b(std::min(x0 + t, r.max.x), std::min(y0 + t, r.max.y));
			auto uv = [&](ImVec2 p) {
				return ImVec2(g_map.uv0.x + (p.x - x0) / t * (g_map.uv1.x - g_map.uv0.x),
					g_map.uv0.y + (p.y - y0) / t * (g_map.uv1.y - g_map.uv0.y));
			};
			dl->PrimRectUV(a, b, uv(a), uv(b), tint);
		}
	}
	dl->PopTextureID();

	// Respect reducedMotion: keep the static survey contour tile without pulsing cell flashes.
	if (CurrentScope().reducedMotion) return;

	// Cells that light up and fade: one shape per block at most, each block on its own clock.
	const float unit = (float)g_map.fine * 2.0f;
	const float block = unit * 4.0f;
	const int bx0 = (int)std::floor(r.min.x / block), bx1 = (int)std::floor((r.max.x - 0.01f) / block);
	const int by0 = (int)std::floor(r.min.y / block), by1 = (int)std::floor((r.max.y - 0.01f) / block);
	if ((bx1 - bx0 + 1) * (by1 - by0 + 1) > 20000) return;
	constexpr double kPeriod = 5.0; // seconds from lit to dark (calm peripheral cadence)
	for (int by = by0; by <= by1; ++by) {
		for (int bx = bx0; bx <= bx1; ++bx) {
			const uint32_t hb = Hash((uint32_t)bx, (uint32_t)by, 101u);
			const double clock = time / kPeriod + (double)(hb & 0xffffu) / 65536.0;
			const double slot = std::floor(clock);
			const float f = (float)(clock - slot);
			const uint32_t k = Hash((uint32_t)bx * 7u + (uint32_t)(int64_t)slot * 131u, (uint32_t)by * 13u + (uint32_t)(int64_t)slot * 17u, 211u);
			if (k % 100u >= 7u) continue;
			const float env = std::sin(f * 3.14159265f);
			int cx = 0, cy = 0, cw = 4, ch = 4;
			const uint32_t shape = (k >> 8) % 10u;
			if (shape >= 2 && shape < 6) { cw = ch = 2; cx = (int)((k >> 12) % 3u); cy = (int)((k >> 16) % 3u); }
			else if (shape >= 6) { cw = ch = 1; cx = (int)((k >> 12) % 4u); cy = (int)((k >> 16) % 4u); }
			const float x0 = bx * block + cx * unit, y0 = by * block + cy * unit;
			const ImVec2 a(std::max(x0, r.min.x), std::max(y0, r.min.y));
			const ImVec2 b(std::min(x0 + cw * unit, r.max.x), std::min(y0 + ch * unit, r.max.y));
			if (b.x <= a.x || b.y <= a.y) continue;
			dl->AddRectFilled(a, b, Fade(tint, 0.22f * env * env));
		}
	}
}

} // namespace Ui
} // namespace Filmmaker
