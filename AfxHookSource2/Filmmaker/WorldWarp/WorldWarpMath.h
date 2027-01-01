#pragma once

// Pure engine-free math for World Effects (WorldWarp):
//   * Little Planet   -- the ground closes into a small ball that the player stands on
//   * Inception       -- upward-curving city street bending overhead
//   * Rolling Horizon -- bend the far end of a street upward or downward, flat near the subject
//   * World Wave      -- traveling wave along an adjustable direction or radial from a scene origin
//   * World Fold      -- lift one side of the scene around a movable 3D hinge axis
//
// Only the world is bent: no mode touches the camera. A bend is described by WarpConstants, built once
// per frame on the CPU. WarpDelta and EdgeFactor below are the C++ twins of the HLSL in
// WorldWarpShader.h: change both together.

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace Filmmaker::WorldWarp {

inline constexpr float kPi = 3.14159265358979323846f;
inline constexpr float kDegToRad = kPi / 180.0f;

enum class Mode : int {
	Off = 0,
	LittlePlanet = 1,
	Inception = 2,
	RollingHorizon = 3,
	WorldWave = 4,
	WorldFold = 5,
	Count
};

inline const char* ModeToken(Mode m) {
	switch (m) {
	case Mode::Off: return "off";
	case Mode::LittlePlanet: return "littleplanet";
	case Mode::Inception: return "inception";
	case Mode::RollingHorizon: return "horizon";
	case Mode::WorldWave: return "wave";
	case Mode::WorldFold: return "fold";
	default: return "off";
	}
}

inline const char* ModeLabel(Mode m) {
	switch (m) {
	case Mode::Off: return "Off";
	case Mode::LittlePlanet: return "Little Planet";
	case Mode::Inception: return "Inception";
	case Mode::RollingHorizon: return "Rolling Horizon";
	case Mode::WorldWave: return "World Wave";
	case Mode::WorldFold: return "World Fold";
	default: return "Off";
	}
}

inline bool ModeFromToken(const char* s, Mode& out) {
	if (!s) return false;
	for (int i = 0; i < (int)Mode::Count; ++i) {
		if (0 == _stricmp(s, ModeToken((Mode)i))) { out = (Mode)i; return true; }
	}
	if (0 == _stricmp(s, "planet") || 0 == _stricmp(s, "little_planet")) { out = Mode::LittlePlanet; return true; }
	if (0 == _stricmp(s, "rolling_horizon") || 0 == _stricmp(s, "rollinghorizon")) { out = Mode::RollingHorizon; return true; }
	if (0 == _stricmp(s, "world_wave") || 0 == _stricmp(s, "worldwave")) { out = Mode::WorldWave; return true; }
	if (0 == _stricmp(s, "world_fold") || 0 == _stricmp(s, "worldfold")) { out = Mode::WorldFold; return true; }
	return false;
}

struct Vec3 {
	float x = 0.0f, y = 0.0f, z = 0.0f;
};
inline Vec3 operator+(Vec3 a, Vec3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
inline Vec3 operator-(Vec3 a, Vec3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
inline Vec3 operator*(Vec3 a, float s) { return { a.x * s, a.y * s, a.z * s }; }
inline float Dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 Cross(Vec3 a, Vec3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
inline float Length(Vec3 a) { return std::sqrt(Dot(a, a)); }

struct Settings {
	Mode mode = Mode::Off;

	// Little Planet
	float planetRadius = 900.0f;     // 300..4000 world units
	float planetFlatRadius = 200.0f; // 0..1500 world units kept flat on top, where the player stands

	// Rolling Horizon & Inception: the ground follows a circular arc outside the flat radius.
	float horizonBend = 0.85f;       // -2.5 (drops away) .. +2.5 (curls up). Arc radius = 1200 / |bend|
	float horizonFlatRadius = 260.0f;// 0..2500 world units kept flat around subject/origin
	float horizonCurve = 2.0f;       // 1.1..3.5 how gently the bend starts ((curve - 1) * 400 units of onset)

	// World Wave
	float waveHeight = 90.0f;        // 0..600 world units vertical amplitude
	float waveLength = 1400.0f;      // 64..4000 world units per wave cycle
	float waveSpeed = 1.5f;          // -20..20 rad/s traveling speed (synced to demo clock)
	float waveDirection = 0.0f;      // 0..360 compass angle
	bool waveRadial = false;         // false = directional plane wave, true = radial ripple from origin
	float waveFlatRadius = 300.0f;   // 0..1500 units around the camera the wave leaves alone

	// World Fold
	float foldAngle = 72.0f;         // -180..180 deg lift angle (90 = far side stands vertical)
	float foldAxisYaw = 0.0f;        // 0..360 deg compass orientation of the hinge line
	float foldOffset = 280.0f;       // -2500..2500 signed offset from origin along hinge normal
	float foldSoftness = 700.0f;     // 0..2000 length of ground the bend is spread over
	bool foldFlipSide = false;       // lifts the opposite side of the hinge line

	// A place pinned by the user, at eye height. Off: see BendAnchor.
	bool useSceneOrigin = false;
	float origin[3] = { 0.0f, 0.0f, 0.0f };
};

inline float Clamp(float v, float lo, float hi) {
	return v < lo ? lo : (v > hi ? hi : v);
}

inline float Smoothstep(float edge0, float edge1, float x) {
	if (edge1 <= edge0) return x >= edge1 ? 1.0f : 0.0f;
	const float t = Clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
	return t * t * (3.0f - 2.0f * t);
}

inline Settings PresetFor(Mode m) {
	Settings s;
	s.mode = m;
	if (m == Mode::Inception) {
		s.horizonBend = 1.35f;
		s.horizonFlatRadius = 320.0f;
		s.horizonCurve = 2.15f;
	} else if (m == Mode::RollingHorizon) {
		s.horizonBend = 0.75f;
		s.horizonFlatRadius = 300.0f;
		s.horizonCurve = 2.0f;
	} else if (m == Mode::WorldFold) {
		s.foldAngle = 78.0f;
	}
	return s;
}

// The hinge direction that lifts what a camera with this yaw looks at.
inline float FoldYawAhead(float cameraYaw) {
	const float yaw = std::fmod(cameraYaw - 90.0f, 360.0f);
	return yaw < 0.0f ? yaw + 360.0f : yaw;
}

// The way from the hinge to the side that is lifted.
inline void FoldToward(const Settings& s, float out[2]) {
	const float yaw = s.foldAxisYaw * kDegToRad, side = s.foldFlipSide ? -1.0f : 1.0f;
	out[0] = -std::sin(yaw) * side;
	out[1] = std::cos(yaw) * side;
}

// ---- the bend -------------------------------------------------------------------------------------

// A standing player's eye above the ground.
inline constexpr float kEyeHeight = 64.0f;

// Where a bend stands in the world: its middle, with the ground's height as z.
//
// The view has to feel normal, so the bend never moves because the camera looks around, bobs, jumps
// or crouches, and the ground around the player who is being watched is never bent:
//   - the round bends walk along under that player (far from their middle they squeeze the world
//     sideways, which would crush a player who walks away);
//   - the fold gives way when that player walks toward it, or the raised street would fill the view as
//     if the camera stared at the ground, and stays put otherwise.
// Everything else stands still in the map from the moment the effect is switched on.
struct BendAnchor {
	static constexpr float kCut = 256.0f; // a step this long in one frame is a jump to another place

	bool placed = false;
	Vec3 at;
	float seen[2] = {}; // the player's last place
	bool saw = false;

	static bool WalksAlong(Mode m) { return m == Mode::LittlePlanet || m == Mode::Inception || m == Mode::RollingHorizon; }

	// onPlayer: the view is a player's own or follows one. floorBelow(camera) gives the floor's height
	// and is asked only when the bend is placed.
	template <class FloorBelow> Vec3 Update(const Settings& s, Vec3 camera, bool onPlayer, FloorBelow&& floorBelow) {
		if (s.useSceneOrigin) {
			placed = false;
			return { s.origin[0], s.origin[1], s.origin[2] - kEyeHeight };
		}
		const float dx = camera.x - seen[0], dy = camera.y - seen[1];
		if (!placed || (onPlayer && (!saw || dx * dx + dy * dy > kCut * kCut))) {
			at = { camera.x, camera.y, floorBelow(camera) };
			placed = true;
		} else if (onPlayer && WalksAlong(s.mode)) {
			at.x = camera.x;
			at.y = camera.y;
		} else if (onPlayer && s.mode == Mode::WorldFold) {
			float toward[2];
			FoldToward(s, toward);
			const float step = (std::max)(0.0f, (camera.x - at.x) * toward[0] + (camera.y - at.y) * toward[1]);
			at.x += toward[0] * step;
			at.y += toward[1] * step;
		}
		if (onPlayer) {
			seen[0] = camera.x;
			seen[1] = camera.y;
			saw = true;
		}
		return at;
	}
};

// One draw's worth of warp, in the exact layout of cbuffer WorldWarp (b13).
struct WarpConstants {
	float mode = 0, ride = 0, tolerance = 0, depthPull = 0;
	float anchor[3] = {}, ground = 0;
	float a[4] = {};  // round (modes 2 and 3; Little Planet is drawn as 3):
	                  //          signed curvature, flat radius, onset length, angle cap
	                  // wave:    height, wave number, direction xy
	                  // fold:    hinge normal xy, hinge offset, fillet length
	float b[4] = {};  // round:   arc start x, z, angle; arc length of the cap
	                  // wave:    radial, calm radius, ramp end, phase at the anchor
	                  // fold:    signed curvature, 0, 0, 0
	float camera[3] = {}, skyScale = 0; // skyScale > 0: the draw is the 3D skybox at 1/skyScale
	float rideRow[3][4] = {};           // rotation back to the camera's own frame; w = warp shift at the camera
	float curvature = 0, maxSegment = 0, startDistance = 0, maxFactor = 0;
	float knee = 0, limit = 0;          // heights on the inside of the bend are squeezed below limit
	float viewWidth = 0, viewHeight = 0; // debug picture
};
static_assert(sizeof(WarpConstants) == 10 * 16, "cbuffer layout");

// Curvature ramps up over the first `onset` units, so the ground leaves the flat part without a
// crease: angle = c s^2, and its two integrals (Fresnel) as short series, exact to float for the
// angles used here (< 1.6 rad).
inline void OnsetArc(float s, float angle, float& x, float& z) {
	const float q = angle * angle;
	x = s * (1.0f - q * (1.0f / 10.0f - q * (1.0f / 216.0f - q * (1.0f / 9360.0f - q * (1.0f / 685440.0f)))));
	z = s * angle * (1.0f / 3.0f - q * (1.0f / 42.0f - q * (1.0f / 1320.0f - q * (1.0f / 75600.0f))));
}

// Heights on the inside of an arc run toward its centre and would cross over it. Up to `knee` they
// are kept; above it they ease toward `limit`.
inline float SqueezeHeight(float h, float knee, float limit) {
	if (h <= knee) return h;
	const float room = limit - knee;
	return knee + room * (1.0f - std::exp(-(h - knee) / room));
}

// Where the view of a row-major world to clip matrix stands: clip x, y and w are all 0 there. This is
// the camera the picture is really drawn from, shake included. False for a matrix without one.
inline bool CameraFromWorldToClip(const float m[16], double out[3]) {
	const float* r[3] = { m, m + 4, m + 12 };
	const auto det = [&](int swap) {
		double a[3][3];
		for (int i = 0; i < 3; ++i)
			for (int j = 0; j < 3; ++j) a[i][j] = j == swap ? -(double)r[i][3] : (double)r[i][j];
		return a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0])
			+ a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
	};
	const double d = det(-1);
	if (!(std::fabs(d) > 1e-9)) return false;
	for (int i = 0; i < 3; ++i) {
		out[i] = det(i) / d;
		if (!std::isfinite(out[i])) return false;
	}
	return true;
}

// How far the bend moves world point p (before the camera ride).
inline Vec3 BendDelta(const WarpConstants& c, Vec3 p) {
	const int mode = (int)(c.mode + 0.5f);
	const float rx = p.x - c.anchor[0], ry = p.y - c.anchor[1];
	if (mode == 2 || mode == 3) {
		const float d = std::sqrt(rx * rx + ry * ry);
		const float s = d - c.a[1];
		if (s <= 0.0f || c.a[0] == 0.0f) return {};
		const float sign = c.a[0] < 0.0f ? -1.0f : 1.0f, k = std::fabs(c.a[0]);
		float x, z, angle;
		if (s < c.a[2]) {
			angle = 0.5f * k * s * s / c.a[2];
			OnsetArc(s, angle, x, z);
		} else {
			const float arc = (std::min)(s, c.b[3]) - c.a[2];
			angle = c.b[2] + k * arc;
			const float over = (std::max)(s - c.b[3], 0.0f);
			x = c.b[0] + (std::sin(angle) - std::sin(c.b[2])) / k + over * std::cos(angle);
			z = c.b[1] + (std::cos(c.b[2]) - std::cos(angle)) / k + over * std::sin(angle);
		}
		float h = (p.z - c.ground) * sign;
		h += (SqueezeHeight(h, c.knee, c.limit) - h) * Smoothstep(0.0f, 0.35f, angle);
		const float reach = (std::max)(c.a[1] + x - h * std::sin(angle), 0.0f);
		const float scale = reach / d - 1.0f;
		return { rx * scale, ry * scale, sign * (z + h * std::cos(angle)) - (p.z - c.ground) };
	}
	if (mode == 4) {
		const float coord = c.b[0] > 0.5f ? std::sqrt(rx * rx + ry * ry) : rx * c.a[2] + ry * c.a[3];
		const float cx = p.x - c.camera[0], cy = p.y - c.camera[1];
		const float ramp = Smoothstep(c.b[1], c.b[2], std::sqrt(cx * cx + cy * cy));
		return { 0.0f, 0.0f, c.a[0] * std::sin(c.a[1] * coord + c.b[3]) * ramp };
	}
	if (mode == 5) {
		const float u = rx * c.a[0] + ry * c.a[1] - c.a[2];
		if (u <= 0.0f || c.b[0] == 0.0f) return {};
		const float sign = c.b[0] < 0.0f ? -1.0f : 1.0f, k = std::fabs(c.b[0]);
		const float arc = (std::min)(u, c.a[3]), over = u - arc;
		const float angle = k * arc, sn = std::sin(angle), cs = std::cos(angle);
		const float x = sn / k + over * cs, z = (1.0f - cs) / k + over * sn;
		const float t = u / c.a[3];
		float h = (p.z - c.ground) * sign;
		h += (SqueezeHeight(h, c.knee, c.limit) - h) * Smoothstep(0.0f, 0.25f, t) * Smoothstep(0.0f, 0.25f, 1.0f - t);
		const float du = x - h * sn - u;
		return { c.a[0] * du, c.a[1] * du, sign * (z + h * cs) - (p.z - c.ground) };
	}
	return {};
}

// The whole displacement of world point p, camera ride included.
inline Vec3 WarpDelta(const WarpConstants& c, Vec3 p) {
	const Vec3 d = BendDelta(c, p);
	if (c.ride < 0.5f) return d;
	const Vec3 rel{ p.x - c.camera[0], p.y - c.camera[1], p.z - c.camera[2] };
	const Vec3 q{ rel.x + d.x - c.rideRow[0][3], rel.y + d.y - c.rideRow[1][3], rel.z + d.z - c.rideRow[2][3] };
	const auto row = [&](int i) { return c.rideRow[i][0] * q.x + c.rideRow[i][1] * q.y + c.rideRow[i][2] * q.z; };
	return Vec3{ row(0), row(1), row(2) } - rel;
}

// Everything the shaders need for one view.
//   anchor: from BendAnchor.
//   ride: the view is a player's own or follows one. A pinned bend can put that player on its bent
//   part, where arms (never bent) would hang beside a tilted body and floor. The bent world
//   is then turned rigidly so the ground under the camera is level and in place: the player walks the
//   bend and looks around as on flat ground.
inline WarpConstants BuildWarp(const Settings& s, Vec3 camera, Vec3 anchor, double demoTime, bool ride) {
	WarpConstants c;
	if (s.mode <= Mode::Off || s.mode >= Mode::Count) return c;
	const bool planet = s.mode == Mode::LittlePlanet;
	c.mode = planet ? (float)(int)Mode::RollingHorizon : (float)(int)s.mode;
	c.camera[0] = camera.x; c.camera[1] = camera.y; c.camera[2] = camera.z;
	c.anchor[0] = anchor.x; c.anchor[1] = anchor.y; c.anchor[2] = anchor.z + kEyeHeight;
	c.ground = anchor.z;
	c.tolerance = 0.0005f; // half a pixel at 1080p, as a share of the distance
	c.maxFactor = 64.0f;
	c.knee = c.limit = 1e9f;
	const float away[2] = { camera.x - anchor.x, camera.y - anchor.y };

	const auto bendRadius = [&](float radius) { // squeeze only where there is room to do it well
		if (radius >= 200.0f) { c.knee = 0.5f * radius; c.limit = 0.85f * radius; }
	};
	if (planet || s.mode == Mode::Inception || s.mode == Mode::RollingHorizon) {
		const float bend = std::fabs(s.horizonBend);
		if (!planet && bend < 1e-3f) { c.mode = 0.0f; return c; }
		const float radius = planet ? (std::max)(s.planetRadius, 300.0f) : (std::max)(1200.0f / bend, 400.0f);
		// The planet stops short of closing: what lies farther out goes down inside it, out of sight.
		const float cap = (planet ? 165.0f : s.mode == Mode::Inception ? 115.0f : 90.0f) * kDegToRad;
		const float onset = planet ? 0.3f * radius : Clamp((s.horizonCurve - 1.0f) * 400.0f, 1.0f, 1.6f * cap * radius);
		c.a[0] = (planet || s.horizonBend < 0.0f ? -1.0f : 1.0f) / radius;
		c.a[1] = (std::max)(0.0f, planet ? s.planetFlatRadius : s.horizonFlatRadius);
		c.a[2] = onset;
		c.a[3] = cap;
		c.b[2] = 0.5f * onset / radius;
		OnsetArc(onset, c.b[2], c.b[0], c.b[1]);
		c.b[3] = onset + (cap - c.b[2]) * radius;
		c.curvature = 2.0f / radius;
		c.maxSegment = 0.25f * radius;
		c.startDistance = (std::max)(0.0f, c.a[1] - std::sqrt(away[0] * away[0] + away[1] * away[1]));
		bendRadius(radius);
	} else if (s.mode == Mode::WorldWave) {
		const float length = (std::max)(s.waveLength, 64.0f);
		const double k = 2.0 * 3.14159265358979323846 / length;
		const float dir = s.waveDirection * kDegToRad;
		c.a[0] = s.waveHeight; c.a[1] = (float)k;
		c.a[2] = std::cos(dir); c.a[3] = std::sin(dir);
		c.b[0] = s.waveRadial ? 1.0f : 0.0f;
		c.b[1] = (std::max)(0.0f, s.waveFlatRadius);
		c.b[2] = c.b[1] + (std::max)(0.5f * length, 1.0f);
		// A plane wave belongs to the map, wherever the anchor is.
		double phase = -(double)s.waveSpeed * demoTime;
		if (!s.waveRadial)
			phase += k * ((double)anchor.x * c.a[2] + (double)anchor.y * c.a[3]);
		c.b[3] = (float)std::remainder(phase, 2.0 * 3.14159265358979323846);
		const float ramp = c.b[2] - c.b[1];
		c.curvature = std::fabs(s.waveHeight) * ((float)(k * k) + 6.0f / (ramp * ramp) + 3.0f * (float)k / ramp);
		c.maxSegment = length / 12.0f;
		c.startDistance = c.b[1];
	} else {
		const float angle = Clamp(s.foldAngle, -180.0f, 180.0f) * kDegToRad;
		if (std::fabs(angle) < 1e-3f) { c.mode = 0.0f; return c; }
		FoldToward(s, c.a);
		c.a[2] = s.foldOffset;
		c.a[3] = (std::max)(s.foldSoftness, 1.0f);
		c.b[0] = angle / c.a[3];
		const float radius = 1.0f / std::fabs(c.b[0]);
		c.curvature = 1.0f / radius;
		c.maxSegment = 0.3f * radius;
		c.startDistance = (std::max)(0.0f, s.foldOffset - away[0] * c.a[0] - away[1] * c.a[1]);
		bendRadius(radius);
	}

	if (ride && s.mode != Mode::WorldWave) {
		// The bent ground's own up direction under the camera, by central differences.
		const Vec3 foot{ camera.x, camera.y, c.ground };
		const auto bent = [&](Vec3 p) { return p + BendDelta(c, p); };
		const float e = 0.5f;
		const Vec3 ex = bent({ foot.x + e, foot.y, foot.z }) - bent({ foot.x - e, foot.y, foot.z });
		const Vec3 ey = bent({ foot.x, foot.y + e, foot.z }) - bent({ foot.x, foot.y - e, foot.z });
		Vec3 up = Cross(ex, ey);
		const float len = Length(up);
		if (len > 1e-6f) up = up * (1.0f / len);
		// On the flat part there is nothing to turn.
		if (len > 1e-6f && (up.z < 0.999999f || Length(BendDelta(c, camera)) > 1e-3f)) {
			// The smallest turn that takes `up` back to world up.
			const Vec3 axis = Cross(up, { 0.0f, 0.0f, 1.0f });
			const float cs = up.z, f = cs > -0.9999f ? 1.0f / (1.0f + cs) : 0.0f;
			const float m[3][3] = {
				{ cs + axis.x * axis.x * f, axis.x * axis.y * f - axis.z, axis.x * axis.z * f + axis.y },
				{ axis.y * axis.x * f + axis.z, cs + axis.y * axis.y * f, axis.y * axis.z * f - axis.x },
				{ axis.z * axis.x * f - axis.y, axis.z * axis.y * f + axis.x, cs + axis.z * axis.z * f } };
			const Vec3 shift = BendDelta(c, camera);
			const float w[3] = { shift.x, shift.y, shift.z };
			for (int i = 0; i < 3; ++i) {
				for (int j = 0; j < 3; ++j) c.rideRow[i][j] = m[i][j];
				c.rideRow[i][3] = w[i];
			}
			c.ride = 1.0f;
			c.startDistance = 0.0f;
		}
	}
	return c;
}

// The 3D skybox stands around the map. A bend upward raises the map in front of it; a drop or a wave
// would leave it hanging, so it has to follow.
inline bool SkyboxFollows(const Settings& s) {
	switch (s.mode) {
	case Mode::LittlePlanet: return true;
	case Mode::Inception:
	case Mode::RollingHorizon: return s.horizonBend < 0.0f;
	case Mode::WorldWave: return true;
	case Mode::WorldFold: return s.foldAngle < 0.0f;
	default: return false;
	}
}

// ---- subdivision ----------------------------------------------------------------------------------

// True when both ends of an edge lie where the bend is flat or rigid (both regions are convex), so
// the straight edge stays straight.
inline bool EdgeStaysStraight(const WarpConstants& c, Vec3 p, Vec3 q) {
	const int mode = (int)(c.mode + 0.5f);
	if (mode == 0) return true;
	if (mode == 4) {
		const auto calm = [&](Vec3 v) {
			const float x = v.x - c.camera[0], y = v.y - c.camera[1];
			return x * x + y * y <= c.b[1] * c.b[1];
		};
		return calm(p) && calm(q);
	}
	if (mode == 5) {
		const auto along = [&](Vec3 v) { return (v.x - c.anchor[0]) * c.a[0] + (v.y - c.anchor[1]) * c.a[1] - c.a[2]; };
		const float u = along(p), v = along(q);
		return (u <= 0.0f && v <= 0.0f) || (u >= c.a[3] && v >= c.a[3]);
	}
	const auto flat = [&](Vec3 v) {
		const float x = v.x - c.anchor[0], y = v.y - c.anchor[1];
		return x * x + y * y <= c.a[1] * c.a[1];
	};
	return flat(p) && flat(q);
}

// Segments an edge needs so its bent chords stay within the tolerance. The ends are ordered first:
// two triangles sharing the edge, whichever way round, must get the same bits or a crack opens.
inline float EdgeFactor(const WarpConstants& c, Vec3 p, Vec3 q) {
	if (EdgeStaysStraight(c, p, q)) return 1.0f;
	const bool swap = p.x != q.x ? p.x > q.x : (p.y != q.y ? p.y > q.y : p.z > q.z);
	if (swap) std::swap(p, q);
	const Vec3 cam{ c.camera[0], c.camera[1], c.camera[2] };
	const Vec3 e = q - p;
	const float len = Length(e);
	if (len < 1e-3f) return 1.0f;
	const float t = Clamp(Dot(cam - p, e) / (len * len), 0.0f, 1.0f);
	const float near0 = Length(p + e * t - cam);
	const float near1 = (std::min)(Length(p + WarpDelta(c, p) - cam), Length(q + WarpDelta(c, q) - cam));
	const float distance = (std::max)((std::min)(near0, near1), c.startDistance);
	const float tolerance = (std::max)(0.02f, distance * c.tolerance);
	const float n = (std::max)(len * std::sqrt(c.curvature / (8.0f * tolerance)), len / c.maxSegment);
	return Clamp(n, 1.0f, c.maxFactor);
}

} // namespace Filmmaker::WorldWarp
