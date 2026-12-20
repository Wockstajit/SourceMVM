#include "../../AfxHookSource2/Filmmaker/Render/RenderBlenderMath.h"
#include <cstdio>
#include <limits>
#include <random>
#include <cstdlib>
#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "Failed line %d: %s\n", __LINE__, #cond); std::exit(1); } } while(0)
int main() {
	using namespace Filmmaker::RenderBlenderArea;
	const float nan = std::numeric_limits<float>::quiet_NaN();
	const float inf = std::numeric_limits<float>::infinity();
	float out = 0.0f;
	CHECK(ParseNumber("12.5", out) && out == 12.5f);
	CHECK(ParseNumber("-123.125", out) && out == -123.125f);
	CHECK(ParseNumber("+2e-1", out) && out == 0.2f);
	for (const auto* t : {"", " ", "+", "++2", "+-2", "2f", "1,", "1.5m", "nan",
						  "inf", "-Infinity", " 1", "1 ", "0x12", "1e100", "1e-99"}) {
		CHECK(!ParseNumber(t, out) && out == 0.2f);
	}
	CHECK(ValidCenter(-1000000, 0, 1000000));
	CHECK(!ValidCenter(0, inf, 0) && !ValidCenter(nan, 0, 0) && !ValidCenter(0, 0, 1000001));
	CHECK(ValidRadius(4) && ValidRadius(150));
	for (float r : {-4.f, .0001f, 3.99f, 150.01f, 10000.f, inf, nan}) CHECK(!ValidRadius(r));
	CHECK(ExportScope(0, Selected) == FullMap && ExportScope(1, FullMap) == Selected);
	CHECK(ExportScope(2, Shot) == Shot && ExportScope(2, Selected) == Selected);
	CHECK(ExportScope(2, FullMap) == FullMap && ExportScope(2, 3) == -1 && ExportScope(3, 1) == -1);
	const Point center{-518.176, -1482.647, 12.925};
	auto p = Corner(center, 12, 7), q = Corner(center, 12, 0);
	CHECK(std::abs((p.x - q.x) * MetresPerUnit - 24) < 1.e-8);
	CHECK(std::abs((p.y - q.y) * MetresPerUnit - 24) < 1.e-8);
	CHECK(std::abs((p.z - q.z) * MetresPerUnit - 12) < 1.e-8);
	Pixel a{}, b{};
	CHECK(!ClipEdge({0, 0, -1}, {0, 0, 1}, 1280, 720, a, b));
	CHECK(!ClipEdge({3, 0, 2}, {4, 0, 2}, 1280, 720, a, b));
	CHECK(!ClipEdge({0, 0, 3}, {0, 0, nan}, 1280, 720, a, b));
	CHECK(ClipEdge({-4, 0, 2}, {4, 0, 2}, 1280, 720, a, b));
	CHECK(a.x == 0 && b.x == 1280 && a.y == 360 && b.y == 360);
	CHECK(ClipEdge({0, -6, 3}, {0, 6, 3}, 1280, 720, a, b));
	CHECK(a.y == 720 && b.y == 0 && a.x == 640 && b.x == 640);
	CHECK(ClipEdge({0, 1, -5}, {0, 1, 5}, 1280, 720, a, b));
	CHECK(a.y == 180 && b.y == 288);
	View v{};
	CHECK(!MakeView({}, 0, 0, 0, 180, 1280, 720, v));
	CHECK(!MakeView({}, nan, 0, 0, 90, 1280, 720, v));
	CHECK(!MakeView({}, 0, 0, 0, 90, 0, 720, v));
	CHECK(MakeView({}, 0, 0, 0, 90, 1280, 720, v));
	auto onScreen = [](Pixel s, Pixel e) {
		for (auto x : {s, e}) CHECK(x.x >= 0 && x.x <= 1280 && x.y >= 0 && x.y <= 720);
	};
	CHECK(DrawBounds(v, {}, 12, onScreen) == 8);
	CHECK(DrawBounds(v, {2000, 0, 0}, 12, onScreen) == 12);
	CHECK(DrawBounds(v, {-2000, 0, 0}, 12, onScreen) == 0);
	CHECK(DrawBounds(v, {10000, 0, 0}, nan, onScreen) == 0);
	CHECK(MakeView({}, 0, 90, 0, 90, 1280, 720, v));
	CHECK(DrawBounds(v, {0, 2000, 0}, 12, onScreen) == 12);
	CHECK(DrawBounds(v, {0, -2000, 0}, 12, onScreen) == 0);
	CHECK(MakeView({}, -90, 0, 0, 90, 1280, 720, v));
	CHECK(DrawBounds(v, {0, 0, 2000}, 12, onScreen) == 12);
	std::mt19937 g(2938);
	std::uniform_real_distribution<double> r(-20000., 20000.);
	for (int i = 0; i < 50000; ++i) {
		Point s{r(g), r(g), r(g)}, t{r(g), r(g), r(g)};
		Pixel aa{}, bb{};
		bool fwd = ClipEdge(s, t, 1280, 720, a, b);
		bool rev = ClipEdge(t, s, 1280, 720, bb, aa);
		CHECK(fwd == rev);
		if (fwd) {
			onScreen(a, b);
			CHECK(std::abs(a.x-aa.x) < .001 && std::abs(a.y-aa.y) < .001);
			CHECK(std::abs(b.x-bb.x) < .001 && std::abs(b.y-bb.y) < .001);
		} else {
			for (int j=0; j<=10; ++j) {
				const double u = j * 0.1;
				const double z = s.z + u*(t.z-s.z);
				CHECK(z < 2 || std::abs(s.x + u*(t.x-s.x)) > z || std::abs(s.y + u*(t.y-s.y)) > z);
			}
		}
	}
	std::puts("Render Blender: bounds, clipping, scope, validation and 50,000 randomized edges passed.");
}
