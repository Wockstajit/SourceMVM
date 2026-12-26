#pragma once

// BOT TAKES, directing a bot after its take was recorded: turning it to look at someone, walking it along
// a path that was pulled aside, and having it follow someone. Engine-free; Takes.cpp feeds it positions
// and turns the answer into the bot's next command (Docs/features/bot-takes.md, "Directing a bot").
//
// Everything here ends in the same three things a player has: where they look, which way they push, and
// which buttons they hold. The game's own movement does the walking, so walls, stairs and slopes work.

#include "TakesMath.h"

#include <deque>

namespace Filmmaker::Takes {

inline float Length2(float x, float y) { return std::sqrt(x * x + y * y); }

inline void AnglesTo(const float eye[3], const float target[3], float &pitch, float &yaw) {
	const float dx = target[0] - eye[0], dy = target[1] - eye[1], dz = target[2] - eye[2];
	const float flat = Length2(dx, dy);
	if (flat > 0.01f) yaw = std::atan2(dy, dx) * 57.29577951f; // straight above or below: keep the yaw
	pitch = (std::max)(-89.f, (std::min)(89.f, -std::atan2(dz, flat) * 57.29577951f));
}

// -- Looking ---------------------------------------------------------------------------------------

// A head that turns: it speeds up, tops out and settles, and never snaps to a target that jumped.
struct AimState {
	bool valid = false;
	float pitch = 0.f, yaw = 0.f;
	float pitchSpeed = 0.f, yawSpeed = 0.f; // degrees per second
};

constexpr float kAimSettle = 0.11f;     // seconds to close most of the way
constexpr float kAimMaxSpeed = 600.f;   // degrees per second, a quick flick

// One axis of a critically damped spring with a speed limit.
inline void SettleAngle(float &angle, float &speed, float target, float dt, bool wrap) {
	const float omega = 2.f / kAimSettle;
	const float x = omega * dt;
	const float decay = 1.f / (1.f + x + 0.48f * x * x + 0.235f * x * x * x);
	const float reach = kAimMaxSpeed * kAimSettle;
	float away = wrap ? WrapAngleDeg(angle - target) : angle - target;
	away = (std::max)(-reach, (std::min)(reach, away));
	const float goal = angle - away;
	const float t = (speed + omega * away) * dt;
	speed = (speed - omega * t) * decay;
	angle = goal + (away + t) * decay;
	if (wrap) angle = WrapAngleDeg(angle);
}

inline void TurnTo(AimState &s, float pitch, float yaw, float dt) {
	if (!s.valid) {
		s = AimState{true, pitch, yaw, 0.f, 0.f};
		return;
	}
	SettleAngle(s.pitch, s.pitchSpeed, pitch, dt, false);
	SettleAngle(s.yaw, s.yawSpeed, yaw, dt, true);
}

// -- Walking ---------------------------------------------------------------------------------------

// The keys that push this way in the world while looking along `yaw`. `amount` is 0 to 1 of a full run.
inline void PushToward(float worldX, float worldY, float yaw, float amount, float &forward, float &left) {
	forward = left = 0.f;
	const float len = Length2(worldX, worldY);
	amount = (std::max)(0.f, (std::min)(1.f, amount));
	if (len < 1e-4f || amount <= 0.f) return;
	const float rad = yaw * 0.017453292519943295f, cs = std::cos(rad), sn = std::sin(rad);
	forward = (worldX * cs + worldY * sn) / len * amount;
	left = (-worldX * sn + worldY * cs) / len * amount;
}

// The same push in the world after the view turned from `fromYaw` to `toYaw`: a bot told to look at
// someone still walks where the recording walked.
inline void TurnPush(float fromYaw, float toYaw, float &forward, float &left) {
	const float rad = (fromYaw - toYaw) * 0.017453292519943295f, cs = std::cos(rad), sn = std::sin(rad);
	const float f = forward * cs - left * sn, l = forward * sn + left * cs;
	const float len = Length2(f, l), scale = len > 1.f ? 1.f / len : 1.f;
	forward = f * scale;
	left = l * scale;
}

// How much a bent walk turned at a tick, so a bot that ran forwards still runs forwards. Fades out for
// someone standing or creeping, whose direction means nothing.
inline float BendTurn(const Track &t, int32_t index) {
	if (t.bends.empty() || t.ticks.empty()) return 0.f;
	const int32_t last = int32_t(t.ticks.size()) - 1;
	const int32_t a = (std::max)(0, index - 8), b = (std::min)(last, index + 8);
	if (a == b) return 0.f;
	float ba[3], bb[3];
	BendAt(t, a, ba);
	BendAt(t, b, bb);
	const float ox = t.ticks[b].pos[0] - t.ticks[a].pos[0], oy = t.ticks[b].pos[1] - t.ticks[a].pos[1];
	const float nx = ox + bb[0] - ba[0], ny = oy + bb[1] - ba[1];
	const float was = Length2(ox, oy) / float(b - a), now = Length2(nx, ny) / float(b - a); // units a tick
	const float sure = (std::min)(1.f, (std::min)(was, now) / 1.5f); // 1.5 a tick is a slow walk
	if (sure < 0.05f) return 0.f;
	return WrapAngleDeg((std::atan2(ny, nx) - std::atan2(oy, ox)) * 57.29577951f) * sure;
}

struct Steer {
	bool walk = false;       // false: nothing to correct, the recorded keys are right as they are
	float x = 0.f, y = 0.f;  // which way to push, in the world
	float amount = 0.f;      // 0 to 1 of a full run
};

// The game's ground friction holds back anyone slower than 80 units a second as if they went 80, so a
// push of less than about a third of a run never gets a standing bot going. This is a walk (Shift).
constexpr float kFrictionSpeed = 80.f;
constexpr float kSlowestPush = 0.52f;

// Keeps a bot on a bent walk: the speed the path has there, plus whatever closes the gap to where it
// should be by now. A bot blocked by a wall leans on it and catches up when the path comes free. Within
// a step of its place on a slow stretch it coasts, and otherwise it pushes hard enough to move.
inline Steer SteerAlong(const float pos[3], const float want[3], const float wantVel[3], float maxSpeed) {
	constexpr float kClose = 5.f; // of the gap, per second
	constexpr float kNear = 8.f;
	const float gapX = want[0] - pos[0], gapY = want[1] - pos[1];
	Steer s;
	s.walk = true;
	s.x = wantVel[0] + gapX * kClose;
	s.y = wantVel[1] + gapY * kClose;
	const float speed = Length2(s.x, s.y);
	if (speed < kFrictionSpeed && Length2(gapX, gapY) < kNear) return s;
	s.amount = (std::max)(kSlowestPush, (std::min)(1.f, speed / (std::max)(50.f, maxSpeed)));
	return s;
}

// The fastest part of a bent walk, in units a second. A knife run is 250: past that the bot falls behind.
inline float FastestOnPath(const Track &t, float tickRate) {
	float top = 0.f;
	const int32_t n = int32_t(t.ticks.size());
	constexpr int32_t kStep = 16;
	for (int32_t i = 0; i + kStep < n; i += kStep / 2) {
		if (t.ticks[i + kStep].flags & kTickJumped) continue;
		float a[3], b[3], v[3], yaw;
		TransformTrackTick(t, i, a, v, yaw);
		TransformTrackTick(t, i + kStep, b, v, yaw);
		top = (std::max)(top, Length2(b[0] - a[0], b[1] - a[1]) * tickRate / float(kStep));
	}
	return top;
}

// -- Following -------------------------------------------------------------------------------------

// The way the leader went. A follower walks that, not a straight line, so it takes the same doors, stairs
// and jumps, and needs no map knowledge.
struct Crumb {
	float pos[3] = {0, 0, 0};
	bool jump = false; // the leader left the ground here
	bool duck = false;
};

struct FollowState {
	std::deque<Crumb> trail; // oldest first; the bot walks to the front one
	bool moving = false;
	bool met = false; // the leader came back to it and is walking past
	bool leaderWasUp = false;
	bool apart = false; // the leader was moved somewhere else: rejoin once they walk clear of where they landed
	int stuckTicks = 0;
};

struct FollowStep {
	float x = 0.f, y = 0.f, amount = 0.f; // the push, in the world
	bool jump = false, duck = false;
	bool lost = false;                    // put the bot at `rejoin`: the leader was moved, or it is stuck for good.
	                                      // The leader stood there and has left, so there is room.
	float rejoin[3] = {0, 0, 0};
	float lookX = 0.f, lookY = 0.f;       // the way it is walking
};

constexpr float kCrumbSpacing = 16.f;
constexpr size_t kCrumbMax = 2048;

inline float TrailLength(const FollowState &s, const float pos[3]) {
	if (s.trail.empty()) return 0.f;
	float total = Length2(s.trail.front().pos[0] - pos[0], s.trail.front().pos[1] - pos[1]);
	for (size_t i = 1; i < s.trail.size(); ++i)
		total += Length2(s.trail[i].pos[0] - s.trail[i - 1].pos[0], s.trail[i].pos[1] - s.trail[i - 1].pos[1]);
	return total;
}

// The leader is right here and the trail is a long way round to them: they turned back and met the bot.
inline bool MetLeader(const FollowState &s, const float pos[3], const float leader[3], float distance) {
	return s.trail.size() > 1 && std::fabs(leader[2] - pos[2]) < 40.f &&
	       Length2(leader[0] - pos[0], leader[1] - pos[1]) < distance && TrailLength(s, pos) > distance * 2.f + 64.f;
}

// One tick. `leader*` is who it follows; `pos` and `speed` are the bot's own. `clear`: nothing stands
// between the two (only asked for when MetLeader), so the bot lets them pass and falls in behind.
inline FollowStep Follow(FollowState &s, const float pos[3], float speed, const float leader[3], const float leaderVel[3], bool leaderDuck,
                         float distance, float maxSpeed, bool clear = false) {
	FollowStep out;
	const bool up = leaderVel[2] > 120.f; // a jump leaves the ground at about 300; stairs do not reach this
	const bool leapt = up && !s.leaderWasUp;
	s.leaderWasUp = up;
	const float step = s.trail.empty() ? 1e9f : Distance3(leader, s.trail.back().pos);
	if (!s.trail.empty() && step > 256.f) { // no run covers this in a tick: a respawn, a teleport, setpos
		s.trail.clear();
		s.trail.push_back(Crumb{{leader[0], leader[1], leader[2]}, false, leaderDuck});
		s.apart = true;
	} else if (step > kCrumbSpacing || leapt) {
		s.trail.push_back(Crumb{{leader[0], leader[1], leader[2]}, leapt, leaderDuck});
		if (s.trail.size() > kCrumbMax) s.trail.pop_front();
	}
	if (s.apart) {
		const Crumb &landed = s.trail.front();
		if (Length2(leader[0] - landed.pos[0], leader[1] - landed.pos[1]) >= distance) {
			s.apart = false;
			out.lost = true;
			std::memcpy(out.rejoin, landed.pos, sizeof(out.rejoin));
		}
		return out;
	}
	if (clear && MetLeader(s, pos, leader, distance)) {
		s.trail.clear();
		s.trail.push_back(Crumb{{leader[0], leader[1], leader[2]}, false, leaderDuck});
		s.met = true;
	}
	if (s.met) { // they walk past while it waits: join their way where it runs closest, not where they met
		size_t nearest = 0;
		float best = 1e9f;
		for (size_t i = 0; i < s.trail.size(); ++i) {
			const float d = Length2(s.trail[i].pos[0] - pos[0], s.trail[i].pos[1] - pos[1]);
			if (d < best) best = d, nearest = i;
		}
		s.trail.erase(s.trail.begin(), s.trail.begin() + nearest);
	}
	// Eat what it has reached. The height must fit too, or a stair above would count as reached from below.
	while (s.trail.size() > 1) {
		const Crumb &c = s.trail.front();
		if (Length2(c.pos[0] - pos[0], c.pos[1] - pos[1]) > 20.f || c.pos[2] - pos[2] > 40.f) break;
		out.jump = out.jump || c.jump;
		s.trail.pop_front();
	}
	const Crumb &next = s.trail.front();
	const float left = TrailLength(s, pos) + Length2(leader[0] - s.trail.back().pos[0], leader[1] - s.trail.back().pos[1]);
	// Starts later than it stops, or it would shuffle its feet behind someone standing still.
	if (s.moving ? left <= distance : left <= distance + 40.f) {
		s.moving = false;
		s.stuckTicks = 0;
		out.duck = leaderDuck;
		out.jump = false;
		return out;
	}
	s.moving = true;
	s.met = false;
	out.x = next.pos[0] - pos[0];
	out.y = next.pos[1] - pos[1];
	if (Length2(out.x, out.y) < 1.f) { // standing on the last crumb
		out.x = leader[0] - pos[0];
		out.y = leader[1] - pos[1];
	}
	out.lookX = out.x;
	out.lookY = out.y;
	// Settles into the leader's own pace, and runs flat out only when far behind.
	const float pace = Length2(leaderVel[0], leaderVel[1]) / (std::max)(50.f, maxSpeed);
	out.amount = (std::max)(kSlowestPush, (std::min)(1.f, pace + (left - distance) / 160.f));
	out.duck = next.duck;
	// A ledge it cannot step onto, or something in the way: jump, and after four seconds give up and rejoin.
	s.stuckTicks = speed < 15.f ? s.stuckTicks + 1 : 0;
	if (s.stuckTicks > 0 && s.stuckTicks % 40 == 0) out.jump = true;
	if (s.stuckTicks > 256) out.lost = true;
	if (out.lost) {
		s.stuckTicks = 0;
		std::memcpy(out.rejoin, next.pos, sizeof(out.rejoin));
	}
	return out;
}

} // namespace Filmmaker::Takes
