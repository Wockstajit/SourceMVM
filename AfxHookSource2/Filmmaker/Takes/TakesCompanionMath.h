#pragma once

// BOT TAKES, a bot that comes along with someone: where it stands around them, where it looks while nothing
// happens, and how it fights an enemy it sees. Engine-free; Takes.cpp feeds it positions and what the map
// lets the bot see, and turns the answer into the bot's next command (Docs/features/bot-takes.md, "Bots that
// come along"). The way around corners is still the leader's own trail (TakesSteerMath.h).

#include "TakesSteerMath.h"

#include <cstring>

namespace Filmmaker::Takes {

struct CompanionState {
	uint32_t random = 0; // 0: not seeded yet
	float jitter = 0.f;  // -1 to 1, this bot's own habit: how wide and how far it stands

	// Standing around the leader
	bool hasHeading = false;
	float heading = 0.f; // the way the leader is going; kept while they stand and look around
	bool hasSpot = false;
	int spotTry = 0;
	float spotOffset[3] = {0, 0, 0}; // from the leader
	bool walking = false;
	int startDelay = 0;
	int stuckTicks = 0;
	int trailTicks = 0; // walks the leader's trail until this runs out

	// Looking around
	int glanceTicks = 0;
	float glanceYaw = 0.f, glancePitch = 0.f;
	float lookYaw = 0.f, lookPitch = 0.f; // where the head is on its way to
	bool hasLook = false;

	// Fighting
	uint32_t target = 0; // entity handle, 0 for nobody
	bool sees = false, lineFree = false;
	int seenTicks = 0, lostTicks = 0, reactTicks = 0;
	int burstTicks = 0, restTicks = 0;
	int strafe = 0, strafeTicks = 0;
	int errorTicks = 0;
	float errorSide = 0.f, errorUp = 0.f, wantSide = 0.f, wantUp = 0.f; // units off the point it aims at
	int emptyTicks = 0, biggestClip = 0, reloadDelay = 0;
};

inline float Random01(CompanionState &s) {
	s.random ^= s.random << 13;
	s.random ^= s.random >> 17;
	s.random ^= s.random << 5;
	return float(s.random & 0xffffff) / float(0x1000000);
}

inline float RandomIn(CompanionState &s, float lo, float hi) { return lo + (hi - lo) * Random01(s); }
inline int RandomTicks(CompanionState &s, int lo, int hi) { return lo + int(Random01(s) * float(hi - lo + 1)); }

inline void SeedCompanion(CompanionState &s, uint32_t seed) {
	s = CompanionState{};
	s.random = seed * 2654435761u + 0x9e3779b9u;
	if (!s.random) s.random = 1;
	for (int i = 0; i < 4; ++i) Random01(s);
	s.jitter = RandomIn(s, -1.f, 1.f);
}

// -- Standing around the leader ----------------------------------------------------------------------

// The leader's direction, from how they move. Someone who stands and looks around keeps the last one, or
// the bots would run circles around every mouse movement.
inline void UpdateHeading(CompanionState &s, const float leaderVel[3], float leaderYaw, float dt) {
	if (!s.hasHeading) {
		s.hasHeading = true;
		s.heading = leaderYaw;
	}
	if (Length2(leaderVel[0], leaderVel[1]) < 60.f) return;
	const float want = std::atan2(leaderVel[1], leaderVel[0]) * 57.29577951f;
	s.heading = WrapAngleDeg(s.heading + WrapAngleDeg(want - s.heading) * (std::min)(1.f, dt * 1.6f));
}

// This bot's place around the leader, as an offset from them. `index` counts the bots behind the same
// leader: they fan out left and right, never straight behind. `tryNumber` 0 is the best place; 1 and 2 are
// the other side and closer in, for when the map is in the way.
constexpr int kSpotTries = 4;
inline void SpotAround(const CompanionState &s, int index, float distance, int tryNumber, float out[3]) {
	static constexpr float kAngles[] = {125.f, -125.f, 85.f, -85.f, 155.f, -155.f};
	constexpr int kCount = int(sizeof(kAngles) / sizeof(kAngles[0]));
	float angle = kAngles[index % kCount] + s.jitter * 14.f;
	if (tryNumber & 1) angle = -angle;
	const float radius = (distance * (1.f + 0.18f * s.jitter) + 90.f * float(index / 2)) * (tryNumber >= 2 ? 0.5f : 1.f);
	const float rad = (s.heading + angle) * 0.017453292519943295f;
	out[0] = std::cos(rad) * radius;
	out[1] = std::sin(rad) * radius;
	out[2] = 0.f;
}

// Walks to a place it can go straight to. Sets off a moment after the place moves away, and stops on it,
// so it does not shuffle after every step the leader takes.
inline FollowStep WalkToSpot(CompanionState &s, const float pos[3], float speed, const float spot[3], const float leaderVel[3], float maxSpeed) {
	FollowStep out;
	const float x = spot[0] - pos[0], y = spot[1] - pos[1], gap = Length2(x, y);
	const float pace = Length2(leaderVel[0], leaderVel[1]) / (std::max)(50.f, maxSpeed);
	if (!s.walking) {
		if (gap < 85.f + 30.f * s.jitter) {
			s.startDelay = 0;
			return out;
		}
		if (s.startDelay == 0) s.startDelay = RandomTicks(s, 6, 28);
		if (--s.startDelay > 0) return out;
		s.walking = true;
		s.stuckTicks = 0;
	}
	if (gap < 22.f) {
		s.walking = false;
		s.startDelay = 0;
		return out;
	}
	out.x = out.lookX = x;
	out.y = out.lookY = y;
	out.amount = (std::max)(kSlowestPush, (std::min)(1.f, pace + gap / 260.f));
	s.stuckTicks = speed < 15.f ? s.stuckTicks + 1 : 0;
	if (s.stuckTicks > 48) { // something the map check did not know: go the way the leader went
		s.stuckTicks = 0;
		s.walking = false;
		s.trailTicks = 192;
	}
	return out;
}

// -- Looking around ------------------------------------------------------------------------------------

// Where the head turns while there is nobody to fight: along the way while it walks, with a glance to the
// side now and then, and over its own side of the group while it stands. `outYaw` is the way that faces.
// Turns `pitch` and `yaw` there at an unhurried speed.
inline void LookAround(CompanionState &s, bool walking, float wayYaw, float outYaw, float dt, float &pitch, float &yaw) {
	if (--s.glanceTicks <= 0) {
		const bool glance = !walking || Random01(s) < 0.35f;
		s.glanceTicks = walking ? RandomTicks(s, 28, 90) : RandomTicks(s, 70, 260);
		s.glanceYaw = glance ? RandomIn(s, -1.f, 1.f) * (walking ? 38.f : 75.f) : 0.f;
		s.glancePitch = RandomIn(s, -5.f, 5.f);
	}
	const float want = WrapAngleDeg((walking ? wayYaw : outYaw) + s.glanceYaw);
	const float step = (walking ? 260.f : 130.f) * dt;
	yaw = WrapAngleDeg(yaw + (std::max)(-step, (std::min)(step, WrapAngleDeg(want - yaw))));
	pitch += (std::max)(-step, (std::min)(step, s.glancePitch - pitch));
}

// -- Fighting ------------------------------------------------------------------------------------------

// Whether it would notice someone it has a clear line to: in front of it, or very close.
inline bool Notices(const float eye[3], float yaw, const float point[3]) {
	float p = 0.f, y = yaw;
	AnglesTo(eye, point, p, y);
	return std::fabs(WrapAngleDeg(y - yaw)) < 80.f || Distance3(eye, point) < 350.f;
}

// Someone within `radius` of the line from the gun to what it shoots at, and nearer than that.
inline bool StandsInLine(const float from[3], const float to[3], const float who[3], float radius) {
	const float d[3] = {to[0] - from[0], to[1] - from[1], to[2] - from[2]};
	const float w[3] = {who[0] - from[0], who[1] - from[1], who[2] - from[2]};
	const float len2 = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
	if (len2 < 1.f) return false;
	const float t = (w[0] * d[0] + w[1] * d[1] + w[2] * d[2]) / len2;
	if (t <= 0.f || t >= 1.f) return false;
	const float closest[3] = {from[0] + d[0] * t, from[1] + d[1] * t, from[2] + d[2] * t};
	return Distance3(closest, who) < radius;
}

inline bool IsGun(const char *weapon) {
	static const char *const kNot[] = {"weapon_knife", "weapon_bayonet", "weapon_c4", "weapon_taser", "weapon_hegrenade", "weapon_flashbang",
	                                   "weapon_smokegrenade", "weapon_molotov", "weapon_incgrenade", "weapon_decoy"};
	if (std::strncmp(weapon, "weapon_", 7) != 0) return false;
	for (const char *n : kNot)
		if (std::strncmp(weapon, n, std::strlen(n)) == 0) return false;
	return true;
}

// Keeps firing while the button is held. The others need a press for every shot.
inline bool IsAutomatic(const char *weapon) {
	static const char *const kSingle[] = {"weapon_deagle", "weapon_revolver", "weapon_glock", "weapon_usp_silencer", "weapon_hkp2000", "weapon_p250",
	                                      "weapon_fiveseven", "weapon_tec9", "weapon_elite", "weapon_awp", "weapon_ssg08", "weapon_nova",
	                                      "weapon_sawedoff", "weapon_mag7"};
	for (const char *n : kSingle)
		if (std::strcmp(weapon, n) == 0) return false;
	return true;
}

struct FightInput {
	float distance = 0.f;
	float aimError = 180.f; // degrees between the gun and the target
	int clip = -1;          // rounds in the magazine, or -1 when unknown
	bool gun = false, automatic = false;
};

struct FightStep {
	bool engaged = false; // looks at the target
	bool fire = false, reload = false;
	bool refill = false;  // the gun has nothing left at all: give it a magazine
	int strafe = 0;       // -1 left, 1 right
};

constexpr int kForgetTicks = 64;

// One tick. `s.target`, `s.sees` and `s.lineFree` say who it fights and what the map lets it see.
inline FightStep Fight(CompanionState &s, const FightInput &in) {
	FightStep out;
	s.biggestClip = (std::max)(s.biggestClip, in.clip);
	if (s.reloadDelay > 0) --s.reloadDelay;
	if (in.gun && in.clip == 0) {
		out.refill = ++s.emptyTicks > 320 && s.biggestClip > 0; // a reload takes three seconds at most
		if (s.reloadDelay == 0) {
			out.reload = true;
			s.reloadDelay = 32;
		}
	} else {
		s.emptyTicks = 0;
	}
	if (s.target && s.sees) {
		if (s.seenTicks == 0) {
			s.reactTicks = RandomTicks(s, 14, 34);
			s.burstTicks = s.restTicks = 0;
			s.errorTicks = 0;
			s.errorSide = RandomIn(s, -26.f, 26.f); // the first aim lands beside them
			s.errorUp = RandomIn(s, -14.f, 8.f);
		}
		++s.seenTicks;
		s.lostTicks = 0;
	} else if (s.seenTicks > 0 && ++s.lostTicks > kForgetTicks) {
		s.seenTicks = s.lostTicks = 0;
		s.target = 0;
	}
	if (!s.target || s.seenTicks == 0) {
		// Quiet again: tops up a magazine that is running low.
		if (in.gun && s.reloadDelay == 0 && in.clip > 0 && s.biggestClip > 0 && in.clip * 3 < s.biggestClip) {
			out.reload = true;
			s.reloadDelay = 256;
		}
		return out;
	}
	out.engaged = s.seenTicks * 2 >= s.reactTicks;

	if (--s.errorTicks <= 0) {
		s.errorTicks = RandomTicks(s, 18, 46);
		s.wantSide = RandomIn(s, -9.f, 9.f);
		s.wantUp = RandomIn(s, -9.f, 5.f);
	}
	s.errorSide += (s.wantSide - s.errorSide) * 0.09f;
	s.errorUp += (s.wantUp - s.errorUp) * 0.09f;

	if (--s.strafeTicks <= 0) {
		s.strafeTicks = RandomTicks(s, 26, 70);
		const float roll = Random01(s);
		s.strafe = roll < 0.28f ? -1 : roll < 0.56f ? 1 : 0;
	}
	if (s.sees && !s.lineFree && s.strafe == 0) s.strafe = Random01(s) < 0.5f ? -1 : 1; // someone is in the way
	const float width = std::atan2(26.f, (std::max)(1.f, in.distance)) * 57.29577951f;
	const bool ready = in.gun && in.clip != 0 && s.sees && s.lineFree && s.seenTicks >= s.reactTicks && in.aimError < (std::max)(1.5f, width);
	if (s.restTicks > 0) --s.restTicks;
	if (!ready) {
		if (s.burstTicks > 0) s.restTicks = 10;
		s.burstTicks = 0;
	} else if (s.burstTicks == 0 && s.restTicks == 0) {
		const bool close = in.distance < 500.f;
		s.burstTicks = !in.automatic ? 1 : close ? RandomTicks(s, 24, 56) : RandomTicks(s, 9, 24);
	}
	if (s.burstTicks > 0) {
		out.fire = true;
		if (--s.burstTicks == 0) s.restTicks = in.automatic ? RandomTicks(s, 14, 44) : RandomTicks(s, 14, 34);
	} else if (s.restTicks > 6 || (s.sees && !s.lineFree)) {
		out.strafe = s.strafe; // steps aside between bursts and stands still to shoot
	}
	return out;
}

} // namespace Filmmaker::Takes
