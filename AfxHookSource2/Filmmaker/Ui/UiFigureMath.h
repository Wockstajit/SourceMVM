#pragma once

// The person of the hit area map (Ragdolls). A pose is fifteen joints in units, x the way the person faces,
// y their left, z up from the floor. This is the camera, the body parts and the hit test; UiFigure.cpp
// paints them.
//
// Engine-free, ImGui-free. Tests: Automation/tests/figure-math-tests.cpp.

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace Filmmaker {
namespace Ui {

enum FigureJoint : int {
	kHipL = 0, kKneeL, kHipR, kKneeR, kHead, kPelvis, kChest, kShoulderL, kElbowL, kShoulderR, kElbowR, kHandL, kHandR,
	kAnkleL, kAnkleR, kFigureJoints
};

struct FigurePose {
	float j[kFigureJoints][3] = {};
};

// What a part of the figure is to the hit area picker.
enum class FigurePart : int { None = 0, Head, Neck, Torso, ArmL, ArmR, LegL, LegR, Count };

namespace Figure {

// Bigger than any limb: capsules, and the chest and hips as short wide ones across the body.
struct Bone {
	float a[3], b[3];
	float ra, rb;          // radius at each end, units
	FigurePart part;
};
constexpr int kMaxBones = 24;

inline void Lerp(const float a[3], const float b[3], float t, float out[3]) {
	for (int k = 0; k < 3; ++k) out[k] = a[k] + (b[k] - a[k]) * t;
}
inline float Dot(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
inline float Normalize(float v[3]) {
	const float n = std::sqrt(Dot(v, v));
	if (n > 1e-5f) for (int k = 0; k < 3; ++k) v[k] /= n;
	return n;
}

// The way the hips face. Falls back to +x when the pose has no width (a broken clip).
inline void Facing(const FigurePose& p, float out[3]) {
	float left[3], up[3];
	for (int k = 0; k < 3; ++k) { left[k] = p.j[kHipL][k] - p.j[kHipR][k]; up[k] = p.j[kChest][k] - p.j[kPelvis][k]; }
	out[0] = left[1] * up[2] - left[2] * up[1];
	out[1] = left[2] * up[0] - left[0] * up[2];
	out[2] = left[0] * up[1] - left[1] * up[0];
	if (Normalize(out) <= 1e-5f) { out[0] = 1.0f; out[1] = out[2] = 0.0f; }
}

// The capsules of a pose. Returns how many.
inline int Bones(const FigurePose& p, Bone out[kMaxBones]) {
	int n = 0;
	const auto add = [&](const float* a, const float* b, float ra, float rb, FigurePart part) {
		Bone& o = out[n++];
		for (int k = 0; k < 3; ++k) { o.a[k] = a[k]; o.b[k] = b[k]; }
		o.ra = ra; o.rb = rb; o.part = part;
	};
	float face[3];
	Facing(p, face);

	// Head and neck: the head joint is the base of the skull, so the head carries on past it.
	float up[3];
	for (int k = 0; k < 3; ++k) up[k] = p.j[kHead][k] - p.j[kChest][k];
	Normalize(up);
	float skull[3], crown[3], collar[3];
	for (int k = 0; k < 3; ++k) {
		skull[k] = p.j[kHead][k] + up[k] * 2.6f + face[k] * 0.9f;
		crown[k] = p.j[kHead][k] + up[k] * 5.4f + face[k] * 0.6f;
	}
	float shoulders[3];
	Lerp(p.j[kShoulderL], p.j[kShoulderR], 0.5f, shoulders);
	Lerp(shoulders, p.j[kHead], 0.25f, collar);
	add(collar, p.j[kHead], 2.3f, 2.2f, FigurePart::Neck);
	add(skull, crown, 3.9f, 4.3f, FigurePart::Head);

	// The trunk: both shoulders to the chest, chest to belly, belly to hips.
	float chestL[3], chestR[3], belly[3], hipL[3], hipR[3], seat[3];
	Lerp(p.j[kChest], p.j[kShoulderL], 0.62f, chestL);
	Lerp(p.j[kChest], p.j[kShoulderR], 0.62f, chestR);
	Lerp(p.j[kPelvis], p.j[kChest], 0.45f, belly);
	Lerp(p.j[kPelvis], p.j[kHipL], 0.7f, hipL);
	Lerp(p.j[kPelvis], p.j[kHipR], 0.7f, hipR);
	Lerp(p.j[kPelvis], belly, 0.2f, seat);
	add(chestL, chestR, 5.0f, 5.0f, FigurePart::Torso);
	add(p.j[kChest], belly, 6.2f, 5.6f, FigurePart::Torso);
	add(chestL, belly, 4.6f, 4.4f, FigurePart::Torso);
	add(chestR, belly, 4.6f, 4.4f, FigurePart::Torso);
	add(belly, seat, 5.6f, 5.8f, FigurePart::Torso);
	add(hipL, hipR, 4.8f, 4.8f, FigurePart::Torso);

	const auto limb = [&](int root, int mid, int end, float r0, float r1, float r2, FigurePart part) {
		add(p.j[root], p.j[mid], r0, r1, part);
		add(p.j[mid], p.j[end], r1, r2, part);
	};
	limb(kShoulderL, kElbowL, kHandL, 3.1f, 2.3f, 1.7f, FigurePart::ArmL);
	limb(kShoulderR, kElbowR, kHandR, 3.1f, 2.3f, 1.7f, FigurePart::ArmR);
	limb(kHipL, kKneeL, kAnkleL, 4.4f, 3.1f, 2.0f, FigurePart::LegL);
	limb(kHipR, kKneeR, kAnkleR, 4.4f, 3.1f, 2.0f, FigurePart::LegR);

	// Hands carry on along the forearm; feet point the way the hips face, square to the shin.
	const auto hand = [&](int elbow, int wrist, FigurePart part) {
		float d[3], tip[3];
		for (int k = 0; k < 3; ++k) d[k] = p.j[wrist][k] - p.j[elbow][k];
		Normalize(d);
		for (int k = 0; k < 3; ++k) tip[k] = p.j[wrist][k] + d[k] * 3.6f;
		add(p.j[wrist], tip, 1.9f, 1.5f, part);
	};
	hand(kElbowL, kHandL, FigurePart::ArmL);
	hand(kElbowR, kHandR, FigurePart::ArmR);
	const auto foot = [&](int knee, int ankle, FigurePart part) {
		float shin[3], d[3], heel[3], toe[3];
		for (int k = 0; k < 3; ++k) shin[k] = p.j[ankle][k] - p.j[knee][k];
		Normalize(shin);
		const float along = Dot(face, shin);
		for (int k = 0; k < 3; ++k) d[k] = face[k] - shin[k] * along;
		if (Normalize(d) <= 0.2f) for (int k = 0; k < 3; ++k) d[k] = face[k];
		for (int k = 0; k < 3; ++k) { heel[k] = p.j[ankle][k] + shin[k] * 1.4f; toe[k] = heel[k] + d[k] * 6.4f; }
		add(heel, toe, 2.1f, 1.5f, part);
	};
	foot(kKneeL, kAnkleL, FigurePart::LegL);
	foot(kKneeR, kAnkleR, FigurePart::LegR);
	return n;
}

// The camera: orthographic, turned `yaw` degrees round the person (0 looks them in the face, 90 sees
// their left side... of the body, on the right of the picture they face) and tipped down by `pitch`.
struct Camera {
	float cx = 0.0f, floorY = 0.0f;    // where the point the person stands on lands, pixels
	float scale = 1.0f;                // pixels per unit
	float yawSin = 0.0f, yawCos = 1.0f, pitchSin = 0.0f, pitchCos = 1.0f;
	float ox = 0.0f, oy = 0.0f;        // that point, units
};

inline Camera MakeCamera(float cx, float floorY, float scale, float yawDeg, float pitchDeg, float ox, float oy) {
	constexpr float kRad = 3.14159265f / 180.0f;
	Camera c;
	c.cx = cx; c.floorY = floorY; c.scale = scale; c.ox = ox; c.oy = oy;
	c.yawSin = std::sin(yawDeg * kRad); c.yawCos = std::cos(yawDeg * kRad);
	c.pitchSin = std::sin(pitchDeg * kRad); c.pitchCos = std::cos(pitchDeg * kRad);
	return c;
}

// Screen x and y, and how near the point is to the viewer (bigger is nearer).
inline void Project(const Camera& c, const float p[3], float& x, float& y, float& nearness) {
	const float dx = p[0] - c.ox, dy = p[1] - c.oy;
	const float toward = dx * c.yawCos + dy * c.yawSin;   // out of the screen
	const float across = -dx * c.yawSin + dy * c.yawCos;  // their left is on our right when they face us
	x = c.cx + across * c.scale;
	y = c.floorY - (p[2] * c.pitchCos - toward * c.pitchSin) * c.scale;
	nearness = toward * c.pitchCos + p[2] * c.pitchSin;
}

// How far (px, py) is outside the capsule drawn between a and b, in pixels; 0 or less is inside.
inline float CapsuleDistance(float px, float py, float ax, float ay, float ar, float bx, float by, float br) {
	const float dx = bx - ax, dy = by - ay, len = dx * dx + dy * dy;
	const float t = len > 1e-6f ? std::clamp(((px - ax) * dx + (py - ay) * dy) / len, 0.0f, 1.0f) : 0.0f;
	return std::hypot(px - (ax + dx * t), py - (ay + dy * t)) - (ar + (br - ar) * t);
}

// The part under the point, the nearest to it when none is right under, within `reach` pixels.
inline FigurePart HitPart(const FigurePose& p, const Camera& c, float px, float py, float reach) {
	Bone bones[kMaxBones];
	const int n = Bones(p, bones);
	FigurePart best = FigurePart::None;
	float bestD = reach;
	for (int i = 0; i < n; ++i) {
		float ax, ay, bx, by, z;
		Project(c, bones[i].a, ax, ay, z);
		Project(c, bones[i].b, bx, by, z);
		const float d = CapsuleDistance(px, py, ax, ay, bones[i].ra * c.scale, bx, by, bones[i].rb * c.scale);
		if (d < bestD) { bestD = d; best = bones[i].part; }
	}
	return best;
}

// Standing, arms a little out, so every part can be told from the next one and pointed at.
inline FigurePose Standing() {
	FigurePose p;
	const auto set = [&](int j, float x, float y, float z) { p.j[j][0] = x; p.j[j][1] = y; p.j[j][2] = z; };
	set(kPelvis, 0, 0, 38); set(kChest, 0, 0, 52); set(kHead, 0.5f, 0, 63);
	set(kHipL, 0, 4.6f, 37); set(kKneeL, 0.6f, 6.4f, 20); set(kAnkleL, -0.4f, 7.6f, 3.6f);
	set(kHipR, 0, -4.6f, 37); set(kKneeR, 0.6f, -6.4f, 20); set(kAnkleR, -0.4f, -7.6f, 3.6f);
	set(kShoulderL, 0, 8.6f, 56); set(kElbowL, -0.6f, 14.4f, 46); set(kHandL, 1.0f, 18.6f, 36.5f);
	set(kShoulderR, 0, -8.6f, 56); set(kElbowR, -0.6f, -14.4f, 46); set(kHandR, 1.0f, -18.6f, 36.5f);
	return p;
}

} // namespace Figure
} // namespace Ui
} // namespace Filmmaker
