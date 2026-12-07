#pragma once

#include <cctype>
#include <cfloat>
#include <cmath>
#include <string>

namespace Filmmaker {

struct FollowRenderClock {
	int frame = -1;
	double time = 0.0;
	bool initialized = false;
};
struct FollowRenderDelta {
	bool newFrame = false;
	double smoothing = 0.0;
	double playback = 0.0;
};

// Integrate once per rendered frame, using interpolated playback time, never a mixture of
// wall frames and full demo ticks. Paused editing may settle the filter on wall time, but
// cannot generate target velocity. Repeated view passes must reuse the same camera solve.
inline FollowRenderDelta FollowAdvanceRenderClock(FollowRenderClock& clock,
	int frame, double time, double wallDt, bool paused) {
	if (clock.initialized && clock.frame == frame) return {};
	const bool hadTime = clock.initialized;
	const double elapsed = hadTime ? time - clock.time : 0.0;
	clock.frame = frame;
	clock.initialized = std::isfinite(time);
	if (clock.initialized) {
		// A small pause-boundary rewind is not extra playback when time catches up.
		if (!hadTime || paused || elapsed > 0.0 || elapsed < -0.1) clock.time = time;
	}
	const double playback = !paused && hadTime && std::isfinite(elapsed) && elapsed > 0.0 && elapsed <= 0.1
		? elapsed : 0.0;
	const double wall = std::isfinite(wallDt) && wallDt > 0.0 ? (wallDt < 0.1 ? wallDt : 0.1) : 0.0;
	return {true, paused || !hadTime ? wall : playback, playback};
}

// A demo can render many frames per tick. Count each forward tick once; never charge paused
// frames or seek discontinuities to a death hold. The caller resets its window on a seek.
inline bool FollowTickDiscontinuity(int previous, int current) {
	// CS2 can report the preceding tick when pausing at an interpolation boundary.
	return previous >= 0 && (current < previous - 1 || current - previous >= 128);
}
inline double FollowPlaybackDelta(int previous, int current, double interval) {
	if (previous < 0 || current <= previous || FollowTickDiscontinuity(previous, current)) return 0.0;
	if (!std::isfinite(interval) || interval <= 0.00001) interval = 1.0 / 64.0;
	return (current - previous) * interval;
}

struct FollowVec3 {
	double x = 0.0;
	double y = 0.0;
	double z = 0.0;
};

struct FollowAngles {
	double pitch = 0.0;
	double yaw = 0.0;
	double roll = 0.0;
};

// A usable world position: finite, and not the FLT_MAX an engine read leaves when it fails.
inline bool IsFiniteOrigin(const FollowVec3& p) {
	return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z)
		&& std::fabs(p.x) < FLT_MAX && std::fabs(p.y) < FLT_MAX && std::fabs(p.z) < FLT_MAX;
}

double FollowWrapDegrees(double value);
double FollowHalfTimeAlpha(double halfTimeSeconds, double deltaSeconds);
FollowAngles FollowLookAt(const FollowVec3& camera, const FollowVec3& target);
FollowAngles FollowAddAngles(const FollowAngles& base, const FollowAngles& offset);

// Convert an attachment/bone quaternion (x, y, z, w) to engine view angles
// (pitch, yaw, roll in degrees). Used by rigid attach mode so the camera adopts
// the attachment's orientation, not just its position.
FollowAngles FollowQuatToAngles(double x, double y, double z, double w);

// Rotate a LOCAL-space offset (x = forward, y = right, z = up) by the given
// angles into world space. Lets an attach offset stay "behind the muzzle" /
// "above the head" as the target turns, instead of being a fixed world vector.
FollowVec3 FollowRotateVector(const FollowVec3& localOffset, const FollowAngles& angles);
FollowVec3 FollowInverseRotateVector(const FollowVec3& worldOffset, const FollowAngles& angles);

inline FollowAngles FollowAnglesFromBasis(const FollowVec3& forward, const FollowVec3& up) {
	constexpr double radToDeg = 57.29577951308232;
	const double pitch = std::atan2(-forward.z, std::hypot(forward.x, forward.y)) * radToDeg;
	const double yaw = std::atan2(forward.y, forward.x) * radToDeg;
	const FollowAngles level{pitch, yaw, 0.0};
	const FollowVec3 localUp = FollowInverseRotateVector(up, level);
	return {pitch, yaw, std::atan2(localUp.y, localUp.z) * radToDeg};
}

// Rotation composition uses a right-handed XYZ frame (Y = left). Position sliders use
// Source's forward/right/up basis, whose Y has the opposite sign. Flip Y at that boundary;
// adding/subtracting Euler components only works when the mount rotates around one axis.
inline FollowAngles FollowComposeRotation(const FollowAngles& parent, const FollowAngles& local) {
	const auto forward = FollowRotateVector({1,0,0}, local);
	const auto up = FollowRotateVector({0,0,1}, local);
	return FollowAnglesFromBasis(
		FollowRotateVector({forward.x, -forward.y, forward.z}, parent),
		FollowRotateVector({up.x, -up.y, up.z}, parent));
}

inline FollowAngles FollowRelativeRotation(const FollowAngles& world, const FollowAngles& parent) {
	const auto forward = FollowInverseRotateVector(FollowRotateVector({1,0,0}, world), parent);
	const auto up = FollowInverseRotateVector(FollowRotateVector({0,0,1}, world), parent);
	return FollowAnglesFromBasis({forward.x, -forward.y, forward.z}, {up.x, -up.y, up.z});
}

// LOCK VERTICAL AIM. An attached camera keeps riding the mount's position, but its frame is level:
// no pitch, no roll, only the heading across the ground. A head or gun camera then stops nodding
// every time the player aims up or down.
//
// The heading is the one the caller knows best (a living player's view yaw), else the mount's own
// when its forward axis is far enough from vertical to have one, else the last heading used. A
// skeleton bone whose axis runs up the spine, or a ragdoll tipped onto its back, keeps the camera
// pointing where it pointed instead of spinning with a heading that means nothing.
inline FollowAngles FollowLevelMount(const FollowAngles& mount, bool haveHeading, double headingYaw,
	double& heldYaw, bool& haveHeld) {
	double yaw = 0.0;
	if (haveHeading && std::isfinite(headingYaw)) yaw = headingYaw;
	else if (std::isfinite(mount.pitch) && std::isfinite(mount.yaw) && std::fabs(mount.pitch) <= 75.0) yaw = mount.yaw;
	else if (haveHeld) yaw = heldYaw;
	else if (std::isfinite(mount.yaw)) yaw = mount.yaw;
	heldYaw = FollowWrapDegrees(yaw);
	haveHeld = true;
	return {0.0, heldYaw, 0.0};
}

// Re-expresses an attach framing (local offset + local rotation) in another mount frame, so the
// camera stays exactly where it is when the frame changes under it: turning the vertical-aim lock
// on or off, or snapping onto a different bone.
inline void FollowReframeMount(const FollowAngles& from, const FollowAngles& to,
	FollowVec3& offset, FollowAngles& rotation) {
	const FollowVec3 world = FollowRotateVector(offset, from);
	const FollowAngles worldRotation = FollowComposeRotation(from, rotation);
	offset = FollowInverseRotateVector(world, to);
	rotation = FollowRelativeRotation(worldRotation, to);
}

// AUTOMATIC CLEARANCE. An attached camera keeps a minimum distance from the body point it rides, so a
// close head or hand camera does not end up inside the model. The radius depends on the mount: the
// head keeps at least 4 units, the neck 3, the torso 5, limbs and hands 2. The held gun's points, the
// eye view and plain entities have no clearance: those cameras are meant to sit right on them.
inline double FollowClearanceRadius(const std::string& mountName) {
	std::string mount;
	mount.reserve(mountName.size());
	for (char c : mountName) mount.push_back((char)std::tolower((unsigned char)c));
	if (mount.empty() || mount == "eyes" || mount == "entity" || mount.rfind("gun:", 0) == 0) return 0.0;
	if (mount.rfind("bone:", 0) == 0) mount = mount.substr(5);
	if (mount.find("head") != std::string::npos) return 4.0;
	if (mount.find("neck") != std::string::npos) return 3.0;
	if (mount.find("spine") != std::string::npos || mount.find("chest") != std::string::npos
		|| mount.find("pelvis") != std::string::npos) return 5.0;
	return 2.0;
}

// Moves the camera only along its own view axis, so the framing stays the same and the push reads as
// a short dolly. A camera looking away from the mount is pushed forward until the mount point is the
// radius behind it; a camera looking at the mount is pulled back until it is the radius away. Outside
// the radius nothing moves, and the push is zero at the radius, so a camera crossing it does not jump.
inline FollowVec3 FollowApplyClearance(const FollowVec3& mount, const FollowVec3& camera,
	const FollowAngles& view, double radius) {
	if (!(radius > 0.0) || !std::isfinite(radius)) return camera;
	const FollowVec3 d{camera.x - mount.x, camera.y - mount.y, camera.z - mount.z};
	const double dist2 = d.x * d.x + d.y * d.y + d.z * d.z;
	const double r2 = radius * radius;
	if (!std::isfinite(dist2) || dist2 >= r2) return camera;
	const FollowVec3 fwd = FollowRotateVector({1.0, 0.0, 0.0}, view);
	const double along = d.x * fwd.x + d.y * fwd.y + d.z * fwd.z;
	const double root = std::sqrt(along * along - dist2 + r2);
	// Facing away: travel t >= 0 forward with |d + t*fwd| = radius. Facing it: travel s >= 0 back.
	const double t = along >= 0.0 ? root - along : -(root + along);
	return {camera.x + fwd.x * t, camera.y + fwd.y * t, camera.z + fwd.z * t};
}

// BONE PICKER OVERVIEW. A camera that circles a pivot (the player's chest) and always looks at it.
// Dragging turns it around the player and up or over them; the distance is the zoom.
struct FollowOrbit {
	double yaw = 0.0;       // the direction the camera LOOKS, so the camera sits on the far side
	double pitch = 12.0;    // positive looks down onto the player
	double distance = 96.0;
};
constexpr double kFollowOrbitMinPitch = -80.0, kFollowOrbitMaxPitch = 80.0;
constexpr double kFollowOrbitMinDistance = 12.0, kFollowOrbitMaxDistance = 400.0;
constexpr double kFollowOrbitDegreesPerPixel = 0.3;

inline FollowOrbit FollowOrbitClamp(FollowOrbit o) {
	if (!std::isfinite(o.yaw)) o.yaw = 0.0;
	if (!std::isfinite(o.pitch)) o.pitch = 12.0;
	if (!std::isfinite(o.distance)) o.distance = 96.0;
	o.yaw = FollowWrapDegrees(o.yaw);
	o.pitch = o.pitch < kFollowOrbitMinPitch ? kFollowOrbitMinPitch : (o.pitch > kFollowOrbitMaxPitch ? kFollowOrbitMaxPitch : o.pitch);
	o.distance = o.distance < kFollowOrbitMinDistance ? kFollowOrbitMinDistance
		: (o.distance > kFollowOrbitMaxDistance ? kFollowOrbitMaxDistance : o.distance);
	return o;
}

// A drag of (dx, dy) screen pixels: right turns the camera to the right around the player, down
// raises it to look further down onto them.
inline FollowOrbit FollowOrbitDrag(FollowOrbit o, double dxPixels, double dyPixels) {
	o.yaw -= dxPixels * kFollowOrbitDegreesPerPixel;
	o.pitch += dyPixels * kFollowOrbitDegreesPerPixel;
	return FollowOrbitClamp(o);
}

inline void FollowOrbitView(const FollowVec3& pivot, const FollowOrbit& orbit, FollowVec3& position, FollowAngles& angles) {
	const FollowOrbit o = FollowOrbitClamp(orbit);
	angles = {o.pitch, o.yaw, 0.0};
	const FollowVec3 forward = FollowRotateVector({1, 0, 0}, angles);
	position = {pivot.x - forward.x * o.distance, pivot.y - forward.y * o.distance, pivot.z - forward.z * o.distance};
}
FollowAngles FollowSmoothAngles(
	const FollowAngles& current,
	const FollowAngles& desired,
	double deltaSeconds,
	double halfTimeSeconds,
	double deadzoneDegrees,
	double maxTurnDegreesPerSecond);
FollowVec3 FollowSmoothPosition(
	const FollowVec3& current,
	const FollowVec3& desired,
	double deltaSeconds,
	double halfTimeSeconds);
double FollowDistance(const FollowVec3& a, const FollowVec3& b);

// How long a thrown grenade has flown, from its velocity at the throw and now, for a game that
// networks both but not where it was thrown from (CS:S). Until its first bounce a grenade keeps its
// throw's sideways speed while gravity (units/s^2) slows its climb by the same amount every second.
// -1 once a bounce has changed its sideways speed (a tenth of a unit/s of slack for float
// rounding), or when the numbers do not make a flight.
inline double FollowGrenadeFlightSeconds(const FollowVec3& launch, const FollowVec3& now, double gravity) {
	if (!(gravity > 0.0) || !IsFiniteOrigin(launch) || !IsFiniteOrigin(now)) return -1.0;
	if (std::fabs(now.x - launch.x) > 0.1 || std::fabs(now.y - launch.y) > 0.1) return -1.0;
	const double t = (launch.z - now.z) / gravity;
	return t >= 0.0 && t < 30.0 ? t : -1.0;
}

} // namespace Filmmaker
