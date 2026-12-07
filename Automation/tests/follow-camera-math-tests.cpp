#include "../../AfxHookSource2/Filmmaker/Movie/FollowCameraMath.h"

#include <cmath>
#include <cstdlib>
#include <iostream>

using namespace Filmmaker;

namespace {
void Check(bool condition, const char* message) {
	if (!condition) {
		std::cerr << "FAIL: " << message << "\n";
		std::exit(1);
	}
}

bool Near(double a, double b, double epsilon = 1e-6) {
	return std::fabs(a - b) <= epsilon;
}
}

int main() {
	// One second of playback must produce one second of filtering at any render rate.
	for (const int fps : {60, 144, 240}) {
		for (const double speed : {1.0, 0.25}) {
			FollowRenderClock clock;
			FollowAdvanceRenderClock(clock, 0, 100.0, 0.0, false);
			double elapsed = 0.0;
			FollowVec3 filtered{};
			for (int frame = 1; frame <= fps; ++frame) {
				const auto delta = FollowAdvanceRenderClock(clock, frame, 100.0 + frame * speed / fps, 1.0 / fps, false);
				elapsed += delta.smoothing;
				filtered = FollowSmoothPosition(filtered, {10,0,0}, delta.smoothing, 0.1);
				const auto repeat = FollowAdvanceRenderClock(clock, frame, 100.0 + frame * speed / fps, 1.0 / fps, false);
				Check(!repeat.newFrame && Near(repeat.smoothing, 0), "duplicate view pass cannot advance Lock-on");
			}
			Check(Near(elapsed, speed), "Lock-on clock follows playback, independent of FPS");
			Check(Near(filtered.x, 10 * FollowHalfTimeAlpha(0.1, speed)), "Lock-on smoothing is frame-rate independent");
		}
	}
	FollowRenderClock renderClock;
	FollowAdvanceRenderClock(renderClock, 0, 100, 0.0, false);
	const auto frozenFrame = FollowAdvanceRenderClock(renderClock, 1, 100, 0.01, false);
	Check(Near(frozenFrame.smoothing, 0), "repeated playback time cannot double-count wall time");
	const auto pausedEdit = FollowAdvanceRenderClock(renderClock, 2, 100, 0.01, true);
	Check(Near(pausedEdit.smoothing, 0.01) && Near(pausedEdit.playback, 0), "paused edits settle without predicted motion");
	FollowAdvanceRenderClock(renderClock, 3, 99.995, 0.01, false);
	Check(Near(FollowAdvanceRenderClock(renderClock, 4, 100.01, 0.01, false).playback, 0.01), "pause-boundary rewind does not count time twice");
	Check(Near(FollowAdvanceRenderClock(renderClock, 5, 200, 0.01, false).playback, 0), "seek jump is not smoothing time");
	Check(Near(FollowAdvanceRenderClock(renderClock, 6, 200.01, 0.01, false).playback, 0.01), "render clock recovers after seek");
	// A captured camera must retain its complete local frame as a pitched/rolled bone turns.
	// This covers stairs, tilted hand bones, crossing +/-180, and vertical head poses.
	const FollowAngles capturedWorld{31, -147, 26}, captureBase{-23, 114, 78};
	const auto relative = FollowRelativeRotation(capturedWorld, captureBase);
	const auto restoredCamera = FollowComposeRotation(captureBase, relative);
	for (const FollowVec3 axis : {FollowVec3{1,0,0}, FollowVec3{0,0,1}})
		Check(FollowDistance(FollowRotateVector(axis, restoredCamera), FollowRotateVector(axis, capturedWorld)) < 1e-6,
			"capture preserves camera forward and roll on a tilted mount");
	for (const FollowAngles base : {captureBase, FollowAngles{60, 179, 160}, FollowAngles{-90, 45, 17}, FollowAngles{90, -120, -81}, FollowAngles{-15,-179,-175}, captureBase}) {
		const auto moved = FollowComposeRotation(base, relative);
		const auto recovered = FollowRelativeRotation(moved, base);
		const auto offset = FollowRotateVector({-24,12,8}, base);
		Check(FollowDistance(FollowInverseRotateVector(offset, base), {-24,12,8}) < 1e-6, "mount position survives turn and return");
		for (const FollowVec3 axis : {FollowVec3{1,0,0}, FollowVec3{0,0,1}}) {
			Check(FollowDistance(FollowRotateVector(axis, recovered), FollowRotateVector(axis, relative)) < 1e-6,
				"mount rotation survives turn and return without drifting");
			Check(FollowDistance(FollowRotateVector(axis, FollowComposeRotation(base, {})), FollowRotateVector(axis, base)) < 1e-6,
				"zero rotation trim preserves the mount frame including vertical poses");
		}
	}
	Check(Near(FollowPlaybackDelta(100, 100, 1.0 / 64), 0), "paused frames consume no hold time");
	Check(!FollowTickDiscontinuity(100, 99) && Near(FollowPlaybackDelta(100, 99, 1.0 / 64), 0), "pause interpolation rounding keeps the window");
	Check(Near(FollowPlaybackDelta(100, 101, 1.0 / 64), 1.0 / 64), "one tick consumes playback time");
	Check(Near(FollowPlaybackDelta(100, 104, 1.0 / 64), 4.0 / 64), "skipped render frames retain elapsed time");
	Check(Near(FollowPlaybackDelta(-1, 100, 1.0 / 64), 0), "first sample starts a fresh hold");
	Check(FollowTickDiscontinuity(100, 50) && Near(FollowPlaybackDelta(100, 50, 1.0 / 64), 0), "backward seek resets the hold");
	Check(FollowTickDiscontinuity(100, 1000) && Near(FollowPlaybackDelta(100, 1000, 1.0 / 64), 0), "forward seek is not playback");
	double hold = 0.0;
	for (int tick = 0; tick < 192; ++tick) {
		for (int pausedFrame = 0; pausedFrame < 10; ++pausedFrame)
			hold += FollowPlaybackDelta(tick, tick, 1.0 / 64);
		hold += FollowPlaybackDelta(tick, tick + 1, 1.0 / 64);
	}
	Check(Near(hold, 3.0), "3 second hold is independent of slow motion or paused frames");
	for (const FollowAngles pose : {FollowAngles{22, -173, 67}, FollowAngles{-71, 83, -110}, FollowAngles{0, 0, 0}}) {
		const auto forward = FollowRotateVector({1,0,0}, pose);
		const auto up = FollowRotateVector({0,0,1}, pose);
		const auto restored = FollowAnglesFromBasis(forward, up);
		Check(FollowDistance(forward, FollowRotateVector({1,0,0}, restored)) < 1e-6, "ragdoll mount keeps forward direction");
		Check(FollowDistance(up, FollowRotateVector({0,0,1}, restored)) < 1e-6, "ragdoll mount keeps roll through tilted poses");
	}
	Check(Near(FollowWrapDegrees(190.0), -170.0), "wrap +190");
	Check(Near(FollowWrapDegrees(-190.0), 170.0), "wrap -190");
	const FollowAngles east = FollowLookAt({0, 0, 0}, {100, 0, 0});
	Check(Near(east.pitch, 0.0) && Near(east.yaw, 0.0), "look east");
	const FollowAngles north = FollowLookAt({0, 0, 0}, {0, 100, 0});
	Check(Near(north.yaw, 90.0), "look north");
	const FollowAngles up = FollowLookAt({0, 0, 0}, {0, 0, 100});
	Check(Near(up.pitch, -90.0), "look up");
	const FollowAngles mounted = FollowAddAngles({10, 170, -175}, {5, 25, -20});
	Check(Near(mounted.pitch, 15.0) && Near(mounted.yaw, -165.0) && Near(mounted.roll, 165.0),
		"rigid attach angle trim wraps");
	const FollowVec3 nearVerticalCamera{100, 20, 68};
	const FollowVec3 nearVerticalTarget{100.001, 20, 60};
	const FollowAngles singularLook = FollowLookAt(nearVerticalCamera, nearVerticalTarget);
	const FollowAngles rigidNearVertical = FollowAddAngles({12, 45, 3}, {0, 10, 0});
	Check(std::fabs(singularLook.pitch) > 85.0 && Near(rigidNearVertical.yaw, 55.0),
		"rigid attach does not derive yaw from near-vertical look-at");

	Check(Near(FollowHalfTimeAlpha(1.0, 1.0), 0.5), "half-time alpha");
	const FollowAngles halfway = FollowSmoothAngles({0, 0, 0}, {0, 90, 0}, 1.0, 1.0, 0.0, 0.0);
	Check(Near(halfway.yaw, 45.0), "half-time angle smoothing");

	const FollowAngles wrapped = FollowSmoothAngles({0, 170, 0}, {0, -170, 0}, 1.0, 1.0, 0.0, 0.0);
	Check(Near(wrapped.yaw, 180.0), "shortest wrapped arc");

	const FollowAngles deadzone = FollowSmoothAngles({2, 3, 0}, {2.2, 3.2, 0}, 1.0, 0.1, 1.0, 0.0);
	Check(Near(deadzone.pitch, 2.0) && Near(deadzone.yaw, 3.0), "deadzone");

	const FollowAngles limited = FollowSmoothAngles({0, 0, 0}, {0, 180, 0}, 0.1, 0.0, 0.0, 30.0);
	Check(Near(std::fabs(limited.yaw), 3.0), "max turn speed");

	const FollowVec3 p = FollowSmoothPosition({0, 0, 0}, {10, 20, 30}, 1.0, 1.0);
	Check(Near(p.x, 5.0) && Near(p.y, 10.0) && Near(p.z, 15.0), "position smoothing");
	Check(Near(FollowDistance({0, 0, 0}, {3, 4, 0}), 5.0), "distance");

	const FollowVec3 front = FollowRotateVector({72, 0, 8}, {0, 0, 0});
	Check(Near(front.x, 72.0) && Near(front.y, 0.0) && Near(front.z, 8.0), "local front offset");
	const FollowVec3 yawedFront = FollowRotateVector({72, 0, 0}, {0, 90, 0});
	Check(Near(yawedFront.x, 0.0, 1e-5) && Near(yawedFront.y, 72.0, 1e-5), "local offset follows yaw");
	const FollowVec3 localMount{32, -12, 7};
	const FollowAngles mountAngles{15, 70, -20};
	const FollowVec3 worldMount = FollowRotateVector(localMount, mountAngles);
	const FollowVec3 recoveredMount = FollowInverseRotateVector(worldMount, mountAngles);
	Check(Near(recoveredMount.x, localMount.x, 1e-5)
		&& Near(recoveredMount.y, localMount.y, 1e-5)
		&& Near(recoveredMount.z, localMount.z, 1e-5),
		"local attach offset round-trips through inverse rotate");
	const FollowVec3 steppedOffset = FollowRotateVector({40, 0, 0}, {0, 0, 0});
	const FollowVec3 localRebase = FollowInverseRotateVector(steppedOffset, {0, 0, 0});
	const FollowVec3 freshOffset = FollowRotateVector(localRebase, {0, 90, 0});
	Check(Near(freshOffset.x, 0.0, 1e-5) && Near(freshOffset.y, 40.0, 1e-5),
		"render-time attach rebase rotates local offset with fresh mount orientation");
	const FollowVec3 target{100, 20, 60};
	const FollowVec3 camera{172, 20, 68};
	const FollowAngles backAtTarget = FollowLookAt(camera, target);
	Check(Near(backAtTarget.yaw, 180.0) && backAtTarget.pitch > 0.0, "front camera looks back at target");

	const FollowVec3 frozen = FollowSmoothPosition({10, 20, 30}, {100, 200, 300}, 0.0, 0.25);
	Check(Near(frozen.x, 10.0) && Near(frozen.y, 20.0) && Near(frozen.z, 30.0), "zero-dt position hold");
	const FollowAngles frozenAngles = FollowSmoothAngles({4, 5, 6}, {40, 50, 60}, 0.0, 0.25, 0.0, 0.0);
	Check(Near(frozenAngles.pitch, 4.0) && Near(frozenAngles.yaw, 5.0), "zero-dt angle hold");

	// A grenade thrown at 600 u/s forward and 300 up, falling at CS:S's 0.4 of sv_gravity 800.
	const FollowVec3 launch{600, 0, 300};
	Check(Near(FollowGrenadeFlightSeconds(launch, launch, 320.0), 0.0), "grenade just thrown");
	Check(Near(FollowGrenadeFlightSeconds(launch, {600, 0, -20}, 320.0), 1.0), "grenade a second into its flight");
	Check(FollowGrenadeFlightSeconds(launch, {270, 0, 50}, 320.0) < 0.0, "a bounce changed its sideways speed");
	Check(FollowGrenadeFlightSeconds(launch, {600, 0, 400}, 320.0) < 0.0, "rising faster than thrown is no flight");
	Check(FollowGrenadeFlightSeconds(launch, {600, 0, 0}, 0.0) < 0.0, "no gravity, no clock");

	// Vertical-aim lock: a player aiming up or down, or rolling, leaves the camera frame level and
	// turned the way the player faces.
	{
		double held = 0.0; bool haveHeld = false;
		const FollowAngles aimingUp = FollowLevelMount({-55, 30, 12}, true, 32.0, held, haveHeld);
		Check(Near(aimingUp.pitch, 0) && Near(aimingUp.roll, 0) && Near(aimingUp.yaw, 32.0),
			"aim lock keeps the player's heading and drops pitch and roll");
		const FollowAngles tilted = FollowLevelMount({40, -120, -30}, false, 0.0, held, haveHeld);
		Check(Near(tilted.yaw, -120.0) && Near(tilted.pitch, 0), "aim lock uses the mount heading when no view yaw is known");
		// A bone axis pointing straight up has no heading: keep the last one rather than spin.
		const FollowAngles vertical = FollowLevelMount({-89, 75, 0}, false, 0.0, held, haveHeld);
		Check(Near(vertical.yaw, -120.0), "aim lock holds the last heading on a near-vertical mount");
		const FollowAngles wrapped = FollowLevelMount({0, 0, 0}, true, 530.0, held, haveHeld);
		Check(Near(wrapped.yaw, 170.0), "aim lock wraps the heading");
	}

	// Changing the mount frame (lock on/off, a new bone) must not move the camera.
	{
		const FollowVec3 mountPos{50, -20, 64};
		const FollowAngles before{-35, 70, 18}, after{0, 70, 0};
		FollowVec3 offset{-40, 12, 9};
		FollowAngles rotation{8, 175, -4};
		const FollowVec3 camBefore = FollowRotateVector(offset, before);
		const FollowAngles camAngBefore = FollowComposeRotation(before, rotation);
		FollowReframeMount(before, after, offset, rotation);
		const FollowVec3 camAfter = FollowRotateVector(offset, after);
		const FollowAngles camAngAfter = FollowComposeRotation(after, rotation);
		Check(FollowDistance({mountPos.x + camBefore.x, mountPos.y + camBefore.y, mountPos.z + camBefore.z},
			{mountPos.x + camAfter.x, mountPos.y + camAfter.y, mountPos.z + camAfter.z}) < 1e-6,
			"reframing keeps the camera position");
		for (const FollowVec3 axis : {FollowVec3{1,0,0}, FollowVec3{0,0,1}})
			Check(FollowDistance(FollowRotateVector(axis, camAngBefore), FollowRotateVector(axis, camAngAfter)) < 1e-6,
				"reframing keeps the camera direction and roll");
	}

	// Automatic clearance: a camera inside a body part's radius moves along its own view axis to the
	// edge of it, keeps its direction, and a camera outside it does not move at all.
	{
		Check(Near(FollowClearanceRadius("head"), 4.0) && Near(FollowClearanceRadius("bone:Head_0"), 4.0),
			"head mounts keep 4 units");
		Check(Near(FollowClearanceRadius("bone:neck_0"), 3.0) && Near(FollowClearanceRadius("chest"), 5.0)
			&& Near(FollowClearanceRadius("bone:spine_2"), 5.0) && Near(FollowClearanceRadius("bone:hand_R"), 2.0),
			"neck, torso and limb radii");
		Check(FollowClearanceRadius("gun:muzzle_flash") == 0.0 && FollowClearanceRadius("eyes") == 0.0
			&& FollowClearanceRadius("entity") == 0.0 && FollowClearanceRadius("") == 0.0,
			"gun points, eyes and entities have no clearance");

		const FollowVec3 head{100, 200, 64};
		const FollowAngles view{20, 135, 10};
		const FollowVec3 fwd = FollowRotateVector({1, 0, 0}, view);
		const FollowVec3 onBone = FollowApplyClearance(head, head, view, 4.0);
		Check(Near(onBone.x, head.x + fwd.x * 4) && Near(onBone.y, head.y + fwd.y * 4) && Near(onBone.z, head.z + fwd.z * 4),
			"a camera on the head bone moves 4 units forward");
		const FollowVec3 behind{head.x - fwd.x * 1.5, head.y - fwd.y * 1.5, head.z - fwd.z * 1.5};
		const FollowVec3 pulled = FollowApplyClearance(head, behind, view, 4.0);
		Check(Near(pulled.x, head.x - fwd.x * 4) && Near(pulled.y, head.y - fwd.y * 4) && Near(pulled.z, head.z - fwd.z * 4),
			"a camera looking at the bone backs off to the radius");
		const FollowVec3 side = FollowRotateVector({0.5, 3, 0}, view);
		const FollowVec3 sideCam{head.x + side.x, head.y + side.y, head.z + side.z};
		const FollowVec3 sideOut = FollowApplyClearance(head, sideCam, view, 4.0);
		Check(Near(FollowDistance(sideOut, head), 4.0, 1e-9), "an off-axis camera ends on the radius");
		const FollowVec3 moved{sideOut.x - sideCam.x, sideOut.y - sideCam.y, sideOut.z - sideCam.z};
		const double movedLen = std::sqrt(moved.x * moved.x + moved.y * moved.y + moved.z * moved.z);
		Check(movedLen > 0 && Near((moved.x * fwd.x + moved.y * fwd.y + moved.z * fwd.z) / movedLen, 1.0, 1e-9),
			"the push runs along the view axis");
		const FollowVec3 far{head.x + 30, head.y - 5, head.z + 2};
		const FollowVec3 farOut = FollowApplyClearance(head, far, view, 4.0);
		Check(Near(farOut.x, far.x) && Near(farOut.y, far.y) && Near(farOut.z, far.z), "a camera outside the radius stays put");
		const FollowVec3 off = FollowApplyClearance(head, head, view, 0.0);
		Check(Near(off.x, head.x) && Near(off.y, head.y) && Near(off.z, head.z), "radius 0 turns clearance off");
		// Sliding a camera out through the radius has no jump at the edge.
		const FollowVec3 justInside{head.x + side.x / FollowDistance(sideCam, head) * 3.999,
			head.y + side.y / FollowDistance(sideCam, head) * 3.999, head.z + side.z / FollowDistance(sideCam, head) * 3.999};
		Check(FollowDistance(FollowApplyClearance(head, justInside, view, 4.0), justInside) < 0.01,
			"the push is near zero at the edge of the radius");
	}

	// Bone picker overview: the orbit camera always looks at the pivot from its distance, and a
	// drag cannot flip it over the top of the player.
	{
		const FollowVec3 pivot{300, -50, 40};
		for (const FollowOrbit orbit : {FollowOrbit{0, 12, 96}, FollowOrbit{-150, -40, 30}, FollowOrbit{95, 80, 400}}) {
			FollowVec3 pos; FollowAngles ang;
			FollowOrbitView(pivot, orbit, pos, ang);
			Check(Near(FollowDistance(pos, pivot), orbit.distance, 1e-6), "orbit camera sits at its distance");
			const FollowAngles look = FollowLookAt(pos, pivot);
			Check(Near(FollowWrapDegrees(look.yaw - ang.yaw), 0, 1e-6) && Near(look.pitch, ang.pitch, 1e-6),
				"orbit camera looks at the pivot");
		}
		FollowOrbit o{170, 70, 96};
		o = FollowOrbitDrag(o, -100, 200);
		Check(Near(o.pitch, kFollowOrbitMaxPitch) && Near(o.yaw, -160.0), "orbit drag clamps pitch and wraps yaw");
		o.distance = 2.0;
		Check(Near(FollowOrbitClamp(o).distance, kFollowOrbitMinDistance), "orbit distance has a floor");
	}

	std::cout << "FollowCameraMathTests: all checks passed\n";
	return 0;
}
