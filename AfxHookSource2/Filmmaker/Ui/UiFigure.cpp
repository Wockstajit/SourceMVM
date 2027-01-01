// The body map's person: see UiFigure.h.

#include "UiFigure.h"

#include "UiTheme.h"
#include "UiWidgets.h"

#include <algorithm>
#include <cmath>

namespace Filmmaker {
namespace Ui {

namespace {

// A capsule with a different radius at each end, one convex shape so it has no seam and no double alpha.
void Capsule(ImDrawList* dl, ImVec2 a, float ra, ImVec2 b, float rb, ImU32 color) {
	const float dx = b.x - a.x, dy = b.y - a.y, len = std::sqrt(dx * dx + dy * dy);
	if (len <= std::fabs(ra - rb) + 0.05f) {
		dl->AddCircleFilled(ra > rb ? a : b, std::max(ra, rb), color);
		return;
	}
	// The straight sides touch both circles: they lean by the difference of the radii.
	const float base = std::atan2(dy, dx), lean = std::acos(std::clamp((ra - rb) / len, -1.0f, 1.0f));
	dl->PathArcTo(b, rb, base - lean, base + lean);
	dl->PathArcTo(a, ra, base + lean, base + 2.0f * 3.14159265f - lean);
	dl->PathFillConvex(color);
}

} // namespace

Figure::Camera FigureCamera(const Rect& r, const FigureLook& look, float room) {
	const float scale = r.H() / room;
	return Figure::MakeCamera(r.Center().x, r.max.y - 4.0f * scale, scale, look.yaw, look.pitch, 0.0f, 0.0f);
}

void DrawFigure(ImDrawList* dl, const Rect& clip, const FigurePose& pose, const Figure::Camera& cam, const FigureLook& look) {
	dl->PushClipRect(clip.min, clip.max, true);
	{
		const float under[3] = { pose.j[kPelvis][0], pose.j[kPelvis][1], 0.0f };
		float x, y, z;
		Figure::Project(cam, under, x, y, z);
		for (int i = 0; i < 3; ++i) {
			const float rx = (13.0f + 5.0f * (float)i) * cam.scale;
			dl->AddEllipseFilled(ImVec2(x, y), ImVec2(rx, rx * std::max(0.12f, cam.pitchSin * 1.4f)), Fade(Ink::OnFill, 0.22f));
		}
	}

	Figure::Bone bones[Figure::kMaxBones];
	const int n = Figure::Bones(pose, bones);
	struct Item { ImVec2 a, b; float ra, rb; FigurePart part; };
	Item items[Figure::kMaxBones];
	for (int i = 0; i < n; ++i) {
		float ax, ay, bx, by, z;
		Figure::Project(cam, bones[i].a, ax, ay, z);
		Figure::Project(cam, bones[i].b, bx, by, z);
		items[i] = { ImVec2(ax, ay), ImVec2(bx, by), bones[i].ra * cam.scale, bones[i].rb * cam.scale, bones[i].part };
	}
	// Seen flat on, where depth says nothing: each part is one shape, the trunk over the limbs.
	const auto layer = [](FigurePart p) { return p == FigurePart::Torso ? 1 : p == FigurePart::Neck ? 2 : p == FigurePart::Head ? 3 : 0; };
	std::stable_sort(items, items + n, [&](const Item& a, const Item& b) {
		return layer(a.part) != layer(b.part) ? layer(a.part) < layer(b.part) : a.part < b.part;
	});

	const ImU32 baseNeutral = Mix(Surf().control, Ink::Faint, 0.45f);
	const ImU32 edgeQuiet = Fade(Ink::OnFill, 0.85f);
	const float rim = std::max(0.75f, 0.55f * cam.scale);
	const auto inkOf = [&](FigurePart part) {
		const bool hot = part == look.hovered;
		const ImU32 quiet = look.allSelected ? Mix(baseNeutral, Acc().base, 0.26f) : baseNeutral;
		if (part == look.selected) return hot ? AccentHover(Acc()) : Acc().base;
		return hot ? Mix(quiet, Acc().base, 0.72f) : quiet;
	};
	const auto edgeOf = [&](FigurePart part) {
		if (part == look.hovered) return Fade(Ink::Strong, 0.65f);
		if (part == look.selected) return AccentLine(Acc());
		return edgeQuiet;
	};
	// A part's pieces are outlined together, so a joint shows no line across it.
	for (int i = 0; i < n;) {
		int e = i + 1;
		while (e < n && items[e].part == items[i].part) ++e;
		const ImU32 edge = edgeOf(items[i].part);
		const float rRim = (items[i].part == look.hovered || items[i].part == look.selected) ? rim * 1.45f : rim;
		for (int k = i; k < e; ++k) Capsule(dl, items[k].a, items[k].ra + rRim, items[k].b, items[k].rb + rRim, edge);
		for (int k = i; k < e; ++k) Capsule(dl, items[k].a, items[k].ra, items[k].b, items[k].rb, inkOf(items[k].part));
		i = e;
	}
	dl->PopClipRect();
}

} // namespace Ui
} // namespace Filmmaker
