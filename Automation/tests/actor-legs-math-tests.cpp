#include "../../AfxHookSource2/Filmmaker/Takes/ActorLegsMath.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace Filmmaker::ActorAnim;

namespace {
int g_fails = 0;
void Check(bool cond, const char *msg) {
	if (!cond) { std::fprintf(stderr, "FAIL: %s\n", msg); ++g_fails; }
}

// Two straight legs of 17 and 17 under a pelvis at 38, ankles at 4.
constexpr int kBones = 11; // 7 leg cores, two balls, a chest and a gun on it
const int kParents[kBones] = {-1, 0, 1, 2, 0, 4, 5, 3, 6, 0, 9};
const int kCores[kBones] = {0, 15, 16, 17, 18, 19, 20, -1, -1, 4, -1};
const bool kWeapon[kBones] = {false, false, false, false, false, false, false, false, false, false, true};
const float kAt[kBones][3] = {{0, 0, 38},  {0, 4, 38},  {1, 4, 21}, {0, 4, 4}, {0, -4, 38}, {1, -4, 21},
                              {0, -4, 4}, {5, 4, 1},   {5, -4, 1}, {0, 0, 54}, {12, -3, 52}};

void Stand(Pose world[kBones]) {
	for (int i = 0; i < kBones; ++i) {
		world[i] = Pose{};
		for (int k = 0; k < 3; ++k) world[i].p[k] = kAt[i][k];
		QuatIdentity(world[i].q);
	}
}

struct Rig {
	Pose rest[kBones], bind[kCoreBones];
	LegsSkeleton sk;
	Rig() {
		Pose world[kBones];
		Stand(world);
		for (Pose &b : bind) { b = Pose{}; QuatIdentity(b.q); }
		for (int i = 0; i < kBones; ++i) {
			if (kCores[i] >= 0) bind[kCores[i]] = world[i];
			if (kParents[i] < 0) rest[i] = world[i];
			else LocalFromWorld(world[kParents[i]], world[i], rest[i]);
		}
		sk.count = kBones;
		sk.parents = kParents;
		sk.boneToCore = kCores;
		sk.weaponBone = kWeapon;
		sk.ball[0] = 7;
		sk.ball[1] = 8;
		sk.restLocal = rest;
		sk.bind = bind;
	}
};

// A made-up cycle: each foot goes `stride` back in a straight line for half of it and swings forward, lifted,
// for the other half.
GaitClip Cycle(float dir, float stride, float pelvis) {
	GaitClip c;
	c.valid = true;
	c.duration = 1.f;
	c.stride = stride;
	c.dir = dir;
	c.neutral[0][1] = 4.f;
	c.neutral[1][1] = -4.f;
	c.pelvisMean = pelvis;
	for (int i = 0; i < kGaitSamples; ++i) {
		LegPose &p = c.sample[i];
		p.pelvisZ = pelvis;
		for (auto &q : p.q) QuatIdentity(q);
		for (int f = 0; f < 2; ++f) {
			float t = float(i) / float(kGaitSamples) + (f ? 0.5f : 0.f) + 0.25f; // 0.25: mid-stance at phase 0
			t -= std::floor(t);
			const bool down = t < 0.5f;
			const float along = stride * (down ? 0.25f - t : -0.25f + (t - 0.5f));
			p.ankle[f][0] = std::cos(dir) * along;
			p.ankle[f][1] = c.neutral[f][1] + std::sin(dir) * along;
			p.ankle[f][2] = 4.f + (down ? 0.f : 6.f * std::sin((t - 0.5f) * 2.f * kPi));
			p.contact[f] = down ? 1.f : 0.f;
		}
	}
	return c;
}

const GaitLibrary &Gaits() {
	static GaitLibrary g;
	if (!g.ready) {
		for (int d = 0; d < 8; ++d) {
			const float dir = WrapPi(float(d) * kPi * 0.25f);
			g.walk[d] = Cycle(dir, 60.f, 36.5f);
			g.run[d] = Cycle(dir, 100.f, 35.f);
			g.crouch[d] = Cycle(dir, 50.f, 26.f);
		}
		g.ready = true;
	}
	return g;
}

constexpr float kDt = 1.f / 64.f;

struct Walker {
	LegsState s;
	LegsInput in;
	explicit Walker(float duck = 0.f) { in.duck = duck; UpdateLegs(Gaits(), s, in); }
	void Step(float vx, float vy, float turn = 0.f) {
		in.time += kDt;
		in.origin[0] += vx * kDt;
		in.origin[1] += vy * kDt;
		in.yaw += turn * kDt;
		UpdateLegs(Gaits(), s, in);
	}
	void Walk(float vx, float vy, int frames) { while (frames--) Step(vx, vy); }
	void FootWorld(int f, float out[2]) const {
		RotateXY(in.yaw, s.pose.ankle[f], out);
		out[0] += in.origin[0];
		out[1] += in.origin[1];
	}
};

float Distance(const float *a, const float *b, int n = 3) {
	float d = 0.f;
	for (int k = 0; k < n; ++k) d += (a[k] - b[k]) * (a[k] - b[k]);
	return std::sqrt(d);
}

void TestSteps() {
	Check(GaitRunWeight(60.f) == 0.f && GaitRunWeight(160.f) == 1.f, "slow walks, fast runs");
	Check(StrideScale(90.f, 60.f) == 1.f, "at an easy speed the steps keep their own length");
	Check(StrideScale(250.f, 100.f) > 1.f && StrideScale(2000.f, 100.f) <= 1.35f, "a sprint takes longer steps, up to a limit");
	Check(StrideScale(15.f, 60.f) < 1.f && StrideScale(1.f, 60.f) >= 0.45f, "creeping takes shorter steps, down to a limit");

	Walker w;
	w.Walk(200.f, 0.f, 96);
	Check(w.s.weight > 0.95f && w.s.run > 0.95f, "running takes the legs over");
	const float before = w.s.phase;
	const int frames = 13;
	w.Walk(200.f, 0.f, frames);
	const float stride = 100.f * StrideScale(200.f, 100.f);
	float turned = w.s.phase - before;
	turned -= std::floor(turned);
	float want = 200.f * kDt * float(frames) / stride;
	want -= std::floor(want);
	Check(std::fabs(turned - want) < 0.02f, "the feet go round once per stride of ground");

	const LegsState still = w.s;
	UpdateLegs(Gaits(), w.s, w.in);
	Check(w.s.phase == still.phase && w.s.weight == still.weight && w.s.pose.ankle[0][0] == still.pose.ankle[0][0],
	      "a paused game, or a second look at the same frame, changes nothing");

	w.Walk(0.f, 0.f, 96);
	Check(w.s.weight == 0.f, "standing still hands the legs back to CS2");
	w.Walk(200.f, 0.f, 64);
	w.in.allow = false;
	w.Walk(200.f, 0.f, 64);
	Check(w.s.weight == 0.f, "in the air the legs are CS2's");
}

void TestPlantedFeet() {
	for (const float dir : {0.f, 0.4f, 1.57f, 2.6f, -2.f, -0.9f}) for (const float speed : {70.f, 110.f, 230.f}) {
		Walker w;
		const float vx = speed * std::cos(dir), vy = speed * std::sin(dir);
		w.Walk(vx, vy, 96);
		float worst = 0.f, jump = 0.f, held[2][2] = {};
		bool was[2] = {};
		int planted = 0;
		LegPose last = w.s.pose;
		for (int i = 0; i < 256; ++i) {
			w.Step(vx, vy);
			for (int f = 0; f < 2; ++f) {
				float at[2];
				w.FootWorld(f, at);
				if (w.s.foot[f].held) {
					++planted;
					if (was[f]) worst = std::max(worst, Distance(at, held[f], 2));
					held[f][0] = at[0];
					held[f][1] = at[1];
				}
				was[f] = w.s.foot[f].held;
				jump = std::max(jump, Distance(w.s.pose.ankle[f], last.ankle[f]));
			}
			last = w.s.pose;
		}
		Check(planted > 120, "feet spend their time on the ground");
		Check(worst < 0.05f, "a planted foot stays where it came down");
		Check(jump < 3.f * speed * kDt + 1.f, "feet never jump");
	}

	// The direction goes all the way round without a jerk between the eight clips.
	Walker w;
	w.Walk(110.f, 0.f, 96);
	float jump = 0.f;
	LegPose last = w.s.pose;
	for (int i = 0; i < 640; ++i) {
		const float a = 2.f * kPi * float(i) / 640.f;
		w.Step(110.f * std::cos(a), 110.f * std::sin(a));
		for (int f = 0; f < 2; ++f) jump = std::max(jump, Distance(w.s.pose.ankle[f], last.ankle[f]));
		last = w.s.pose;
	}
	Check(jump < 7.f, "changing direction never makes a foot jump");
}

void TestFootLock() {
	FootLock f;
	float at[2] = {10.f, 0.f};
	UpdateFootLock(f, at, 0.f, 1.f, kDt);
	Check(f.held, "a foot with weight on it is held");
	at[0] = 14.f;
	UpdateFootLock(f, at, 0.f, 1.f, kDt);
	Check(f.held && std::fabs(at[0] + f.offset[0] - 10.f) < 1e-4f, "held where it came down");
	at[0] = 30.f;
	UpdateFootLock(f, at, 0.f, 1.f, kDt);
	Check(!f.held && f.spent, "let go when the body went too far");
	UpdateFootLock(f, at, 0.f, 1.f, kDt);
	Check(!f.held, "and not caught again within the same step");
	UpdateFootLock(f, at, 0.f, 0.f, kDt);
	UpdateFootLock(f, at, 0.f, 1.f, kDt);
	Check(f.held, "the next step holds again");

	Walker w;
	w.Walk(110.f, 0.f, 96);
	w.in.origin[0] += 500.f;
	w.Step(0.f, 0.f);
	Check(w.s.weight == 0.f && !w.s.foot[0].held && !w.s.foot[1].held, "a teleport starts over");
}

void TestLayer() {
	const Rig rig;
	Walker w;
	w.Walk(110.f, 0.f, 96);
	float lowest = 0.f;
	for (int i = 0; i < 64; ++i) {
		w.Step(110.f, 0.f);
		Pose was[kBones], now[kBones];
		Stand(was);
		// The body aims up and to the side, as CS2 has it.
		QuatYaw(0.6f, was[9].q);
		was[10].q[0] = 0.3f;
		QuatNorm(was[10].q, was[10].q);
		for (int k = 0; k < kBones; ++k) now[k] = was[k];
		const float shift = ApplyLegsLayer(rig.sk, now, w.s, w.s.weight);
		lowest = std::min(lowest, shift);
		for (const int b : {9, 10}) {
			for (int k = 0; k < 4; ++k) Check(std::fabs(now[b].q[k] - was[b].q[k]) < 1e-5f, "the gun and the chest keep their aim");
			Check(std::fabs(now[b].p[0] - was[b].p[0]) < 1e-4f && std::fabs(now[b].p[1] - was[b].p[1]) < 1e-4f &&
			          std::fabs(now[b].p[2] - was[b].p[2] - shift) < 1e-4f,
			      "and only ride up and down with the hips");
		}
		for (int b = 1; b <= 8; ++b) {
			const float len = Distance(now[b].p, now[kParents[b]].p), own = Distance(was[b].p, was[kParents[b]].p);
			Check(std::fabs(len - own) < 0.02f, "bones keep their length");
		}
		for (int f = 0; f < 2; ++f) {
			const float up = now[f ? 6 : 3].p[2];
			Check(up > 3.5f && up < 12.f, "ankles stay over the floor");
			if (w.s.foot[f].held) Check(std::fabs(up - 4.f) < 1.5f, "a planted foot is on the floor, not over it");
		}
	}
	Check(lowest < -0.5f && lowest > -6.f, "the hips come down into the walk");

	Pose was[kBones], now[kBones];
	Stand(was);
	for (int k = 0; k < kBones; ++k) now[k] = was[k];
	Check(ApplyLegsLayer(rig.sk, now, w.s, 0.f) == 0.f, "no weight, no shift");
	for (int b = 0; b < kBones; ++b) Check(Distance(now[b].p, was[b].p) == 0.f, "no weight leaves CS2's pose alone");
}

bool Step8(void *, const float *, float, float *height, float *normal) {
	*height = 8.f;
	normal[0] = normal[1] = 0.f;
	normal[2] = 1.f;
	return true;
}
bool Cliff(void *, const float *, float, float *height, float *normal) {
	*height = -30.f;
	normal[0] = normal[1] = 0.f;
	normal[2] = 1.f;
	return true;
}

// A ramp that climbs along +x by `*user` per unit.
bool Ramp(void *user, const float *at, float floorZ, float *height, float *normal) {
	const float slope = *static_cast<const float *>(user);
	*height = at[0] * slope - floorZ;
	const float n = 1.f / std::sqrt(1.f + slope * slope);
	normal[0] = -slope * n;
	normal[1] = 0.f;
	normal[2] = n;
	return true;
}
// Stairs of 8 high and 16 deep, along +x.
float StairAt(float x) { return 8.f * std::floor(x / 16.f); }
bool Stairs(void *, const float *at, float floorZ, float *height, float *normal) {
	*height = StairAt(at[0]) - floorZ;
	normal[0] = normal[1] = 0.f;
	normal[2] = 1.f;
	return true;
}

void TestSlopesAndStairs() {
	for (float slope : {0.36f, -0.36f}) for (const float speed : {110.f, 230.f}) {
		Walker w;
		float worst = 0.f;
		for (int i = 0; i < 320; ++i) {
			w.in.time += kDt;
			w.in.origin[0] += speed * kDt;
			w.in.origin[2] = w.in.origin[0] * slope;
			UpdateLegs(Gaits(), w.s, w.in, Ramp, &slope);
			if (i < 96) continue;
			for (int f = 0; f < 2; ++f) {
				if (!w.s.foot[f].held) continue;
				float at[2];
				w.FootWorld(f, at);
				worst = std::max(worst, std::fabs(w.in.origin[2] + w.s.ground[f] - at[0] * slope));
			}
		}
		Check(worst < 0.3f, slope > 0.f ? "feet stand on a ramp going up" : "feet stand on a ramp going down");
	}
	// The body hops a whole stair at once. A foot that stands does not go with it.
	Walker w;
	float worst = 0.f, held[2] = {};
	bool was[2] = {};
	for (int i = 0; i < 320; ++i) {
		w.in.time += kDt;
		w.in.origin[0] += 110.f * kDt;
		const float up = StairAt(w.in.origin[0]) - w.in.origin[2];
		w.in.origin[2] += up;
		UpdateLegs(Gaits(), w.s, w.in, Stairs);
		for (int f = 0; f < 2; ++f) {
			const float z = w.in.origin[2] + w.s.ground[f];
			if (up > 0.f && i > 96 && was[f] && w.s.foot[f].held) worst = std::max(worst, std::fabs(z - held[f]));
			held[f] = z;
			was[f] = w.s.foot[f].held;
		}
	}
	Check(worst < 2.5f, "a standing foot is not carried up by the stair the body takes");
}

void TestGroundAndCrouch() {
	for (const bool cliff : {false, true}) {
		Walker w;
		for (int i = 0; i < 96; ++i) {
			w.in.time += kDt;
			w.in.origin[0] += 110.f * kDt;
			UpdateLegs(Gaits(), w.s, w.in, cliff ? Cliff : Step8);
		}
		const float want = cliff ? 0.f : 8.f;
		Check(std::fabs(w.s.ground[0] - want) < 0.1f && std::fabs(w.s.ground[1] - want) < 0.1f,
		      cliff ? "past an edge the feet stay level" : "feet stand on a stair");
	}
	Walker low(1.f);
	low.Walk(70.f, 0.f, 96);
	Check(std::fabs(low.s.pose.pelvisZ - 26.f) < 0.5f, "crouching walks low");
	low.in.duck = 0.5f;
	low.Walk(70.f, 0.f, 64);
	Check(low.s.pose.pelvisZ > 28.f && low.s.pose.pelvisZ < 35.f, "half way up is half way up");
}

void TestStyles() {
	Check(LegStyleOfClip("hla_heavy_run_fwd") == LegStyle::Heavy, "heavy set");
	Check(LegStyleOfClip("hla_mc_walk_back") == LegStyle::Metrocop, "metrocop set");
	Check(LegStyleOfClip("hla_run_fwd") == LegStyle::Soldier && LegStyleOfClip("hla_sup_sprint_fwd") == LegStyle::Soldier, "soldier set");
	// A set that is missing a direction borrows the soldier's.
	const GaitBlend b = BlendGaits(Gaits(), LegStyle::Heavy, 0.3f, 1.f, 0.f);
	float sum = 0.f;
	for (int i = 0; i < b.count; ++i) { sum += b.weight[i]; Check(b.clip[i]->valid, "never blends a missing clip"); }
	Check(std::fabs(sum - 1.f) < 1e-3f, "weights add up");
}
} // namespace

int main() {
	TestSteps();
	TestPlantedFeet();
	TestFootLock();
	TestLayer();
	TestGroundAndCrouch();
	TestSlopesAndStairs();
	TestStyles();
	if (g_fails == 0) std::printf("ActorLegsMathTests: ALL PASSED\n");
	return g_fails ? 1 : 0;
}
