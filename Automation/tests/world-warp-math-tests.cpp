// Behaviour of the World Effects bends and of the place they stand at (WorldWarpMath.h).
#include "../../AfxHookSource2/Filmmaker/WorldWarp/WorldWarpMath.h"

#include <cstdio>
#include <initializer_list>
#include <vector>

using namespace Filmmaker::WorldWarp;

namespace {

int g_failed = 0;

void Check(bool ok, const char* what, double a = 0.0, double b = 0.0) {
	if (ok) return;
	++g_failed;
	std::printf("FAILED: %s (%g, %g)\n", what, a, b);
}

const Vec3 kCamera{ 1200.0f, -640.0f, 130.0f };
const Mode kBends[] = { Mode::LittlePlanet, Mode::Inception, Mode::RollingHorizon, Mode::WorldWave, Mode::WorldFold };

Settings Preset(Mode m) { return PresetFor(m); }

float FloorUnder(Vec3 eye) { return eye.z - kEyeHeight; }

// The bend as it is on the frame it is switched on.
WarpConstants Placed(const Settings& s, Vec3 camera, double demoTime, bool onPlayer) {
	BendAnchor bend;
	return BuildWarp(s, camera, bend.Update(s, camera, onPlayer, FloorUnder), demoTime, onPlayer);
}

Vec3 Bent(const WarpConstants& c, Vec3 p) { return p + WarpDelta(c, p); }

Vec3 OnGround(const WarpConstants& c, float distance, float degrees) {
	const float a = degrees * kDegToRad;
	return { kCamera.x + std::cos(a) * distance, kCamera.y + std::sin(a) * distance, c.ground };
}

// The player's own surroundings are never touched, so arms, legs and the floor under them agree.
void NearCameraStaysPut() {
	for (Mode m : kBends) {
		const WarpConstants c = Placed(Preset(m), kCamera, 12.5, true);
		for (float degrees = 0; degrees < 360; degrees += 15)
			for (float distance : { 0.0f, 40.0f, 120.0f, 195.0f }) {
				Vec3 p = OnGround(c, distance, degrees);
				for (float up : { 0.0f, 64.0f, 200.0f }) {
					p.z = c.ground + up;
					Check(Length(WarpDelta(c, p)) == 0.0f, "the area around the camera is left alone", (double)(int)m, distance);
				}
			}
	}
}

// Nearby points stay neighbours: no tear anywhere, however far out, for ground and for tall walls. The
// steepest place is a roof right on the hinge of a fold, which is squeezed to stay off the lifted side.
void BendsAreContinuous() {
	for (Mode m : kBends) {
		const WarpConstants c = Placed(Preset(m), kCamera, 3.0, false);
		for (float degrees = 0; degrees < 360; degrees += 30)
			for (float up : { 0.0f, 300.0f, 900.0f }) {
				Vec3 last{};
				for (int i = 0; i <= 48000; ++i) {
					Vec3 p = OnGround(c, i * 0.5f, degrees);
					p.z += up;
					const Vec3 at = Bent(c, p);
					if (i > 0 && Length(at - last) > 0.5f * (up > 0.0f ? 6.0f : 1.5f)) {
						Check(false, "a half unit step stays a small step", (double)(int)m, i * 0.5);
						break;
					}
					last = at;
				}
			}
	}
}

// Walking along the bent ground covers the same distance as on the flat map, so nothing is stretched.
void GroundKeepsItsLength() {
	for (Mode m : { Mode::Inception, Mode::RollingHorizon, Mode::WorldFold }) {
		const WarpConstants c = Placed(Preset(m), kCamera, 0.0, false);
		for (float degrees : { 0.0f, 90.0f, 200.0f }) {
			double length = 0.0;
			Vec3 last = Bent(c, OnGround(c, 0.0f, degrees));
			for (int i = 1; i <= 2500; ++i) {
				const Vec3 at = Bent(c, OnGround(c, i * 2.0f, degrees));
				length += Length(at - last);
				last = at;
			}
			Check(std::fabs(length - 5000.0) < 25.0, "bent ground keeps its length", (double)(int)m, length);
		}
	}
}

// Inception lifts the street, a negative horizon drops it, a fold stands it up at its own angle.
void BendsGoTheRightWay() {
	const WarpConstants up = Placed(Preset(Mode::Inception), kCamera, 0.0, false);
	Check(WarpDelta(up, OnGround(up, 3000, 0)).z > 500.0f, "Inception curls the far street up");
	Settings s = Preset(Mode::RollingHorizon);
	s.horizonBend = -1.0f;
	const WarpConstants down = Placed(s, kCamera, 0.0, false);
	Check(WarpDelta(down, OnGround(down, 3000, 0)).z < -500.0f, "a negative horizon drops away");

	s = Preset(Mode::WorldFold);
	const WarpConstants fold = Placed(s, kCamera, 0.0, false);
	const float past = s.foldOffset + s.foldSoftness;
	const Vec3 a = OnGround(fold, past + 100, 90), b = OnGround(fold, past + 1100, 90);
	const Vec3 dir = Bent(fold, b) - Bent(fold, a);
	const float angle = std::atan2(dir.z, dir.y) / kDegToRad;
	Check(std::fabs(angle - s.foldAngle) < 0.1f, "the lifted side stands at the fold angle", angle, s.foldAngle);
	Check(std::fabs(Length(dir) - 1000.0f) < 0.5f, "the lifted side is moved as one rigid piece", Length(dir));
	// A wall on it keeps its height and stands square on the lifted ground.
	Vec3 roof = a;
	roof.z += 700.0f;
	const Vec3 wall = Bent(fold, roof) - Bent(fold, a);
	Check(std::fabs(Length(wall) - 700.0f) < 0.5f, "a wall on the lifted side keeps its height", Length(wall));
	Check(std::fabs(Dot(wall, dir)) / (Length(wall) * Length(dir)) < 0.002f, "and stands square on it");
	Check(Length(WarpDelta(fold, OnGround(fold, 2000, 270))) == 0.0f, "the other side of the hinge does not move");
	for (float yaw : { -173.6f, -90.0f, 0.0f, 45.0f, 179.0f }) {
		s.foldAxisYaw = FoldYawAhead(yaw);
		Check(s.foldAxisYaw >= 0.0f && s.foldAxisYaw < 360.0f, "the hinge direction fits its slider", s.foldAxisYaw);
		const WarpConstants ahead = Placed(s, kCamera, 0.0, false);
		Check(WarpDelta(ahead, OnGround(ahead, 2000, yaw)).z > 500.0f, "the preset lifts what the camera looks at", yaw);
		Check(Length(WarpDelta(ahead, OnGround(ahead, 2000, yaw + 180))) == 0.0f, "and leaves what is behind it", yaw);
	}
}

// The ground closes into a ball under the player, and what is on it points away from its middle.
void PlanetIsABallUnderThePlayer() {
	const Settings s = Preset(Mode::LittlePlanet);
	const WarpConstants c = Placed(s, kCamera, 0.0, true);
	const float quarter = s.planetFlatRadius + s.planetRadius * 0.15f + s.planetRadius * 90.0f * kDegToRad;
	for (float degrees = 0; degrees < 360; degrees += 45) {
		const Vec3 side = Bent(c, OnGround(c, quarter, degrees));
		Check(side.z < c.ground - 0.8f * s.planetRadius, "a quarter round the ball the ground is far below", side.z - c.ground);
		Vec3 roof = OnGround(c, quarter, degrees);
		roof.z += 100.0f;
		const Vec3 up = Bent(c, roof) - side;
		Check(std::fabs(up.z) < 25.0f && Length(up) > 60.0f, "a house there points sideways", up.z, Length(up));
		const Vec3 far = Bent(c, OnGround(c, 9000, degrees)) - Vec3{ kCamera.x, kCamera.y, c.ground };
		Check(far.z < -1.5f * s.planetRadius && std::hypot(far.x, far.y) < s.planetRadius, "the far end of the map ends up underneath", far.z);
	}
}

// Looking around, jumping, crouching and a chase camera's height change nothing about the world.
void TheBendStandsStill() {
	for (Mode m : kBends) {
		const Settings s = Preset(m);
		BendAnchor bend;
		const Vec3 start = bend.Update(s, kCamera, true, FloorUnder);
		Check(start.z == kCamera.z - kEyeHeight, "it stands on the floor", start.z);
		for (float up : { -28.0f, 40.0f, 0.0f }) {
			const Vec3 at = bend.Update(s, { kCamera.x, kCamera.y, kCamera.z + up }, true, FloorUnder);
			Check(Length(at - start) == 0.0f, "a jump or crouch does not move it", (double)(int)m, up);
		}
		const Vec3 step{ kCamera.x + 3.0f, kCamera.y - 2.0f, kCamera.z };
		const Vec3 walked = bend.Update(s, step, true, FloorUnder);
		if (BendAnchor::WalksAlong(m)) Check(walked.x == step.x && walked.y == step.y && walked.z == start.z, "a round bend walks along", (double)(int)m);
		else Check(Length(walked - start) == 0.0f, "a fold or wave stays in the map", (double)(int)m);
		const Vec3 flown = bend.Update(s, { kCamera.x + 5000, kCamera.y, kCamera.z + 900 }, false, FloorUnder);
		Check(Length(flown - walked) == 0.0f, "a free camera leaves it where it is", (double)(int)m);
		const Vec3 other{ kCamera.x - 2000, kCamera.y + 700, kCamera.z + 300 };
		const Vec3 jumped = bend.Update(s, other, true, FloorUnder);
		Check(jumped.x == other.x && jumped.z == other.z - kEyeHeight, "another player: placed anew, on their floor", (double)(int)m);
	}
	Settings s = Preset(Mode::WorldFold);
	s.useSceneOrigin = true;
	s.origin[0] = 10; s.origin[1] = 20; s.origin[2] = 164;
	BendAnchor bend;
	const Vec3 pinned = bend.Update(s, kCamera, true, FloorUnder);
	Check(pinned.x == 10 && pinned.y == 20 && pinned.z == 164 - kEyeHeight, "a pinned place wins");
}

void WaveFollowsDemoTimeAndTheMap() {
	const Settings s = Preset(Mode::WorldWave);
	const Vec3 p{ kCamera.x + 3000, kCamera.y + 200, 66 };
	const WarpConstants c = Placed(s, kCamera, 5.0, false);
	Check(WarpDelta(c, p).z == WarpDelta(Placed(s, kCamera, 5.0, false), p).z, "the same demo time gives the same wave");
	const double period = 2.0 * 3.14159265358979323846 / s.waveSpeed;
	Check(std::fabs(WarpDelta(c, p).z - WarpDelta(Placed(s, kCamera, 5.0 + period, false), p).z) < 0.1f, "one period later it is back");
	const Vec3 moved = kCamera + Vec3{ 37, -80, 0 };
	Check(std::fabs(WarpDelta(c, p).z - WarpDelta(Placed(s, moved, 5.0, false), p).z) < 0.2f, "the wave stays on the map while the camera walks");
}

// The raised street never comes closer than where it was put: it gives way to a player walking toward it.
void TheFoldKeepsItsDistance() {
	for (bool flip : { false, true }) {
		Settings s = Preset(Mode::WorldFold);
		s.foldFlipSide = flip;
		const float ahead = flip ? -1.0f : 1.0f; // the preset lifts the +y side
		BendAnchor bend;
		Vec3 eye = kCamera;
		const float floor = bend.Update(s, eye, true, FloorUnder).z;
		for (int i = 0; i < 300; ++i) {
			eye.y += 5.0f * ahead;
			eye.x += 2.0f;
			const WarpConstants c = BuildWarp(s, eye, bend.Update(s, eye, true, FloorUnder), 0.0, true);
			Check(c.ride == 0.0f && c.ground == floor, "nothing has to be turned under the player", i);
			for (float d = 0; d < s.foldOffset - 5.0f; d += 20)
				Check(Length(WarpDelta(c, { eye.x, eye.y + d * ahead, floor })) == 0.0f, "the ground ahead of the player is flat", i, d);
			Check(WarpDelta(c, { eye.x, eye.y + 2000 * ahead, floor }).z > 500.0f, "and the street still stands up beyond", i);
		}
		const Vec3 before = bend.at;
		for (int i = 0; i < 100; ++i) {
			eye.y -= 5.0f * ahead;
			bend.Update(s, eye, true, FloorUnder);
		}
		Check(Length(bend.at - before) == 0.0f, "walking away leaves it where it is");
	}
}

// With a pinned fold a player can walk up the lifted side: level floor, and they stand where they are.
void WalkingUpAPinnedFoldStaysLevel() {
	Settings s = Preset(Mode::WorldFold);
	s.useSceneOrigin = true;
	s.origin[0] = kCamera.x; s.origin[1] = kCamera.y; s.origin[2] = kCamera.z;
	BendAnchor bend;
	Vec3 eye = kCamera;
	Vec3 lastFar{};
	for (int i = 0; i < 600; ++i) {
		eye.y += 4.0f; // the preset lifts the +y side
		const WarpConstants c = BuildWarp(s, eye, bend.Update(s, eye, true, FloorUnder), 0.0, true);
		const Vec3 foot{ eye.x, eye.y, c.ground };
		Check(Length(WarpDelta(c, eye)) < 0.1f, "the eye stays where the game has it", i, Length(WarpDelta(c, eye)));
		for (float dx : { -16.0f, 16.0f }) {
			const float lift = WarpDelta(c, foot + Vec3{ 0, dx, 0 }).z;
			Check(std::fabs(lift) < 1.0f, "the floor by the feet stays level", i, lift);
		}
		const Vec3 far = Bent(c, foot + Vec3{ 0, -1500, 0 }) - eye;
		if (i > 0) Check(Length(far - lastFar) < 25.0f, "the world turns smoothly while walking", i, Length(far - lastFar));
		lastFar = far;
	}
}

// A pinned origin bends the ground the player stands on. In first person that ground is turned level.
void RideKeepsTheGroundUnderThePlayerLevel() {
	for (Mode m : { Mode::Inception, Mode::RollingHorizon, Mode::WorldFold }) {
		Settings s = Preset(m);
		s.useSceneOrigin = true;
		s.origin[0] = kCamera.x - 1300; s.origin[1] = kCamera.y - 900; s.origin[2] = kCamera.z;
		const WarpConstants c = Placed(s, kCamera, 0.0, true);
		Check(c.ride == 1.0f, "the ride is on for a player on the bend");
		Check(Length(WarpDelta(c, kCamera)) < 0.05f, "the eye stays where it is", Length(WarpDelta(c, kCamera)));
		for (float degrees = 0; degrees < 360; degrees += 45) {
			const float lift = WarpDelta(c, OnGround(c, 20, degrees)).z;
			Check(std::fabs(lift) < 1.0f, "the floor by the feet is level", (double)(int)m, lift);
		}
		Check(Placed(s, kCamera, 0.0, false).ride == 0.0f, "a free camera sees the bend as it is");
	}
}

void TurnedDownSettingsAreTheNormalPicture() {
	Settings s = Preset(Mode::RollingHorizon);
	s.horizonBend = 0;
	Check(Placed(s, kCamera, 0, false).mode == 0.0f, "no bend");
	s = Preset(Mode::WorldFold);
	s.foldAngle = 0;
	Check(Placed(s, kCamera, 0, false).mode == 0.0f, "no fold");
	Check(Placed(Preset(Mode::Off), kCamera, 0, false).mode == 0.0f, "off");
}

// Both triangles on an edge must cut it into the same number of pieces, or a crack opens.
void EdgesAreCutTheSameFromBothSides() {
	for (Mode m : kBends) {
		const WarpConstants c = Placed(Preset(m), kCamera, 1.0, false);
		for (float degrees = 0; degrees < 360; degrees += 17)
			for (float distance = 100; distance < 9000; distance *= 1.7f) {
				const Vec3 p = OnGround(c, distance, degrees), q = OnGround(c, distance * 1.2f, degrees + 9);
				const float pq = EdgeFactor(c, p, q), qp = EdgeFactor(c, q, p);
				Check(pq == qp, "an edge has one segment count", pq, qp);
				Check(pq >= 1.0f && pq <= 64.0f, "within what D3D11 can cut", pq);
			}
	}
}

// The chord between two neighbouring cuts stays within a pixel or so of the true curve.
void CutsAreFineEnough() {
	for (Mode m : kBends) {
		const WarpConstants c = Placed(Preset(m), kCamera, 1.0, false);
		for (float degrees = 0; degrees < 360; degrees += 20)
			for (float distance = 320; distance < 5000; distance *= 1.4f) {
				const Vec3 p = OnGround(c, distance, degrees), q = OnGround(c, distance + 400, degrees + 3);
				const int n = (int)std::ceil(EdgeFactor(c, p, q));
				if (n >= 64) continue;
				for (int i = 0; i < n; ++i) {
					const Vec3 a = p + (q - p) * ((float)i / n), b = p + (q - p) * ((float)(i + 1) / n);
					const Vec3 truth = Bent(c, (a + b) * 0.5f);
					if (m == Mode::LittlePlanet && truth.z < c.ground - 1.5f * PresetFor(m).planetRadius) continue; // under the ball
					const float off = Length(truth - (Bent(c, a) + Bent(c, b)) * 0.5f);
					const float far = Length(truth - kCamera);
					Check(off <= (std::max)(0.05f, far * 0.0015f), "no visible facet", (double)(int)m, off / far);
				}
			}
	}
}

void CameraComesBackOutOfTheMatrix() {
	const float p = -17.0f * kDegToRad, y = 133.0f * kDegToRad;
	const Vec3 forward{ std::cos(p) * std::cos(y), std::cos(p) * std::sin(y), -std::sin(p) };
	const Vec3 right{ std::sin(y), -std::cos(y), 0.0f };
	const Vec3 up{ std::sin(p) * std::cos(y), std::sin(p) * std::sin(y), std::cos(p) };
	const float sx = 0.8f, sy = 1.42f;
	const Vec3 rows[3] = { right * sx, up * sy, forward };
	float m[16] = {};
	for (int i = 0; i < 3; ++i) {
		float* r = m + (i == 2 ? 12 : i * 4);
		r[0] = rows[i].x; r[1] = rows[i].y; r[2] = rows[i].z; r[3] = -Dot(rows[i], kCamera);
	}
	double at[3] = {};
	Check(CameraFromWorldToClip(m, at), "a normal view has a camera");
	Check(std::fabs(at[0] - kCamera.x) + std::fabs(at[1] - kCamera.y) + std::fabs(at[2] - kCamera.z) < 0.01, "at the right place", at[0], at[1]);
	const float empty[16] = {};
	Check(!CameraFromWorldToClip(empty, at), "an empty matrix has none");
}

} // namespace

int main() {
	NearCameraStaysPut();
	BendsAreContinuous();
	GroundKeepsItsLength();
	BendsGoTheRightWay();
	WaveFollowsDemoTimeAndTheMap();
	RideKeepsTheGroundUnderThePlayerLevel();
	TurnedDownSettingsAreTheNormalPicture();
	EdgesAreCutTheSameFromBothSides();
	CutsAreFineEnough();
	CameraComesBackOutOfTheMatrix();
	PlanetIsABallUnderThePlayer();
	TheBendStandsStill();
	TheFoldKeepsItsDistance();
	WalkingUpAPinnedFoldStaysLevel();
	if (g_failed) {
		std::printf("%d check(s) failed\n", g_failed);
		return 1;
	}
	std::printf("world warp math: all checks passed\n");
	return 0;
}
