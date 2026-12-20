// Which part of the world depth the effects after the upscale may read (issue #237).
#include "../../AfxHookSource2/Filmmaker/Render/WorldDepthExtentMath.h"

#include <cstdio>

using Filmmaker::DepthExtent;
using Filmmaker::UsedDepthExtent;

static int g_failures = 0;

static void Check(DepthExtent got, float w, float h, const char* what) {
	if (got.width != w || got.height != h) {
		std::printf("FAIL: %s: got %.0fx%.0f, want %.0fx%.0f\n", what, got.width, got.height, w, h);
		++g_failures;
	}
}

int main() {
	Check(UsedDepthExtent(2560, 1440, { 1506, 847 }), 1506, 847, "FSR Balanced reads only the rendered part");
	Check(UsedDepthExtent(2560, 1440, { 2560, 1440 }), 2560, 1440, "full render scale");
	Check(UsedDepthExtent(1506, 847, { 1506, 847 }), 1506, 847, "depth already sized to the render");
	Check(UsedDepthExtent(2560, 1440, {}), 2560, 1440, "no viewport seen yet");
	Check(UsedDepthExtent(1280, 720, { 2560, 1440 }), 1280, 720, "a viewport larger than the depth is stale");
	Check(UsedDepthExtent(2560, 1440, { 1024, 1024 }), 2560, 1440, "a square pass is not the world's");

	const struct { float min, max; bool world; const char* what; } bands[] = {
		{ 0.f, 0.95f, true, "the world's slice" },
		{ 0.f, 1.f, false, "a full-range pass" },
		{ 0.f, 0.1f, false, "a near slice" },
		{ 0.95f, 1.f, false, "the slice past the world" },
		{ 1.f, 1.f, false, "an empty range" },
	};
	for (const auto& band : bands) {
		if (Filmmaker::IsWorldDepthBand(band.min, band.max) != band.world) {
			std::printf("FAIL: %s\n", band.what);
			++g_failures;
		}
	}

	std::printf(g_failures ?"%d failure(s)\n" : "ok\n", g_failures);
	return g_failures ? 1 : 0;
}
