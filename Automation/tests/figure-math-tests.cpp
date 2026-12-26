// The hit area map's person (Ui/UiFigureMath.h): which side is which, and what a click lands on.

#include "../../AfxHookSource2/Filmmaker/Ui/UiFigureMath.h"

#include <cmath>
#include <cstdio>

using namespace Filmmaker::Ui;

namespace {

int g_fails = 0;
void Check(bool cond, const char* msg) {
	if (!cond) { std::fprintf(stderr, "FAIL: %s\n", msg); ++g_fails; }
}
bool Near(double a, double b, double eps = 1e-3) { return std::fabs(a - b) <= eps; }

// The map as the hit area card shows it: facing the viewer.
Figure::Camera MapCamera() { return Figure::MakeCamera(100.0f, 200.0f, 2.5f, 0.0f, 6.0f, 0.0f, 0.0f); }

FigurePart At(const FigurePose& p, const Figure::Camera& c, int a, int b, float reach = 7.0f) {
	float mid[3], x, y, z;
	Figure::Lerp(p.j[a], p.j[b], 0.5f, mid);
	Figure::Project(c, mid, x, y, z);
	return Figure::HitPart(p, c, x, y, reach);
}

void TestSides() {
	const FigurePose p = Figure::Standing();
	float face[3];
	Figure::Facing(p, face);
	Check(face[0] > 0.99f, "the standing figure faces +x");

	// They face you, so their left hand is on your right.
	const Figure::Camera c = MapCamera();
	float lx, ly, lz, rx, ry, rz;
	Figure::Project(c, p.j[kHandL], lx, ly, lz);
	Figure::Project(c, p.j[kHandR], rx, ry, rz);
	Check(lx > 100.0f && rx < 100.0f, "facing you, their left hand is on the right of the picture");

	// Seen from behind it swaps.
	const Figure::Camera back = Figure::MakeCamera(100.0f, 200.0f, 2.5f, 180.0f, 6.0f, 0.0f, 0.0f);
	Figure::Project(back, p.j[kHandL], lx, ly, lz);
	Check(lx < 100.0f, "from behind, their left hand is on the left of the picture");

	// Up is up, and the front of the body is nearer than the back of it.
	float hx, hy, hz, fx, fy, fz, bx, by, bz;
	Figure::Project(c, p.j[kHead], hx, hy, hz);
	Figure::Project(c, p.j[kAnkleL], lx, ly, lz);
	Check(hy < ly, "the head is above the ankle");
	const float front[3] = { 5, 0, 40 }, behind[3] = { -5, 0, 40 };
	Figure::Project(c, front, fx, fy, fz);
	Figure::Project(c, behind, bx, by, bz);
	Check(fz > bz, "what is in front is nearer");
}

void TestHits() {
	const FigurePose p = Figure::Standing();
	const Figure::Camera c = MapCamera();
	Check(At(p, c, kShoulderL, kElbowL) == FigurePart::ArmL, "the left arm answers as the left arm");
	Check(At(p, c, kElbowR, kHandR) == FigurePart::ArmR, "the right forearm answers as the right arm");
	Check(At(p, c, kKneeL, kAnkleL) == FigurePart::LegL, "the left shin answers as the left leg");
	Check(At(p, c, kHipR, kKneeR) == FigurePart::LegR, "the right thigh answers as the right leg");
	Check(At(p, c, kChest, kPelvis) == FigurePart::Torso, "the belly answers as the torso");
	float x, y, z;
	const float skull[3] = { p.j[kHead][0], 0.0f, p.j[kHead][2] + 5.0f };
	Figure::Project(c, skull, x, y, z);
	Check(Figure::HitPart(p, c, x, y, 7.0f) == FigurePart::Head, "the skull answers as the head");
	const float throat[3] = { p.j[kHead][0], 0.0f, p.j[kHead][2] - 2.0f };
	Figure::Project(c, throat, x, y, z);
	Check(Figure::HitPart(p, c, x, y, 7.0f) == FigurePart::Neck, "the throat answers as the neck");
	Check(Figure::HitPart(p, c, 5.0f, 5.0f, 7.0f) == FigurePart::None, "the empty corner answers as nothing");

	// Just beside a hand still counts, so a thin part is easy to press; further off does not.
	Figure::Project(c, p.j[kHandL], x, y, z);
	Check(Figure::HitPart(p, c, x + 9.0f, y, 7.0f) == FigurePart::ArmL, "a near miss of the hand still picks the arm");
	Check(Figure::HitPart(p, c, x + 30.0f, y, 7.0f) == FigurePart::None, "a wide miss picks nothing");
}

void TestBones() {
	Figure::Bone b[Figure::kMaxBones];
	const FigurePose p = Figure::Standing();
	const int n = Figure::Bones(p, b);
	Check(n > 0 && n <= Figure::kMaxBones, "the capsules fit their array");
	bool seen[(int)FigurePart::Count] = {};
	for (int i = 0; i < n; ++i) {
		seen[(int)b[i].part] = true;
		Check(b[i].ra > 0.0f && b[i].rb > 0.0f, "every capsule has a size");
	}
	for (int k = 1; k < (int)FigurePart::Count; ++k) Check(seen[k], "every part is drawn");

	// A broken pose (every joint in one place) draws something finite rather than nothing at all.
	const FigurePose flat;
	const int m = Figure::Bones(flat, b);
	for (int i = 0; i < m; ++i)
		for (int k = 0; k < 3; ++k) Check(std::isfinite(b[i].a[k]) && std::isfinite(b[i].b[k]), "a collapsed pose stays finite");
}

void TestCapsule() {
	Check(Near(Figure::CapsuleDistance(5, 3, 0, 0, 1, 10, 0, 1), 2.0), "distance is from the capsule's side");
	Check(Near(Figure::CapsuleDistance(13, 0, 0, 0, 1, 10, 0, 1), 2.0), "distance past the end is from its cap");
	Check(Near(Figure::CapsuleDistance(10, 0, 0, 0, 1, 10, 0, 3), -3.0), "the end's own radius counts");
	Check(Near(Figure::CapsuleDistance(0, 4, 0, 0, 1, 0, 0, 1), 3.0), "a capsule of no length is a circle");
}

} // namespace

int main() {
	TestSides();
	TestHits();
	TestBones();
	TestCapsule();
	if (g_fails == 0) std::printf("FigureMathTests: ALL PASSED\n");
	return g_fails ? 1 : 0;
}
