#pragma once

// Half-Life: Alyx legs under a live CS2 upper body, engine-free.
//
// CS2's own pose stays the source for everything above the hips: how the gun is held, aimed, fired and
// reloaded. The pelvis and the legs come from the Alyx walk, run and crouch-walk clips, driven by how far
// the character really moves, so the feet keep up with the ground:
//  - BuildGaits measures each clip once: the phase of its left mid-stance, how fast its planted foot goes
//    back and which way. Clips can then be blended in step, whatever their own start frame and length.
//  - UpdateLegs advances one phase by the distance covered, blends the two nearest of eight directions and
//    walk, run and crouch, and holds each planted foot where it came down.
//  - ApplyLegsLayer writes the result over a model-space pose. The upper body keeps every rotation exactly
//    and only rides up and down with the pelvis.

#include "ActorAnimationsMath.h"

#pragma push_macro("min")
#pragma push_macro("max")
#undef min
#undef max

namespace Filmmaker::ActorAnim {

inline constexpr int kGaitSamples = 48;
inline constexpr int kLegCores[7] = {0, 15, 16, 17, 18, 19, 20}; // pelvis, then hip, knee, ankle: left, right
inline constexpr float kPi = 3.14159265358979f;

inline float WrapPi(float a) {
	a = std::fmod(a + kPi, 2.f * kPi);
	return (a < 0.f ? a + 2.f * kPi : a) - kPi;
}

inline float YawOf(const float q[4]) {
	return std::atan2(2.f * (q[3] * q[2] + q[0] * q[1]), 1.f - 2.f * (q[1] * q[1] + q[2] * q[2]));
}

inline void QuatYaw(float rad, float out[4]) {
	out[0] = out[1] = 0.f;
	out[2] = std::sin(rad * 0.5f);
	out[3] = std::cos(rad * 0.5f);
}

inline void RotateXY(float rad, const float in[2], float out[2]) {
	const float c = std::cos(rad), s = std::sin(rad), x = in[0], y = in[1];
	out[0] = c * x - s * y;
	out[1] = s * x + c * y;
}

// The legs at one moment. Model space, with the pelvis above x = y = 0 and the floor at z = 0.
struct LegPose {
	float pelvisZ = 0.f;
	float ankle[2][3] = {};
	float contact[2] = {}; // 0..1: how firmly this foot stands on the ground
	float q[7][4] = {};    // world rotations of kLegCores
};

struct GaitClip {
	bool valid = false;
	float duration = 0.f;
	float stride = 0.f;         // ground covered by a planted foot in one whole cycle, inches
	float dir = 0.f;            // the way it walks, radians counter-clockwise from straight ahead
	float neutral[2][2] = {};   // where each foot stands under the body on average
	float pelvisMean = 0.f;
	LegPose sample[kGaitSamples]; // one cycle from the left foot's mid-stance
};

enum class LegStyle : uint8_t { Soldier = 0, Heavy = 1, Metrocop = 2 };

struct GaitLibrary {
	bool ready = false;
	// Eight directions each, every 45 degrees counter-clockwise from forward.
	GaitClip walk[8], run[8], crouch[8], heavyRun[8], copWalk[8];
};

inline constexpr const char *kGaitOctants[8] = {
    "fwd", "fwd_l", "strafe_l", "back_l", "back", "back_r", "strafe_r", "fwd_r"};

// Which set of Alyx clips a locomotion clip asks for. The suppressor's sprint is three uneven cycles in one
// clip, which cannot be blended in step: it runs like a soldier.
inline LegStyle LegStyleOfClip(const std::string &clip) {
	if (HasPrefix(clip, "hla_heavy_run_")) return LegStyle::Heavy;
	if (HasPrefix(clip, "hla_mc_")) return LegStyle::Metrocop;
	return LegStyle::Soldier;
}

// The pelvis and legs of a clip on the CS2 bind pose, grounded like ApplyPoseToSkeleton grounds them.
inline void ClipLegs(const Library &lib, const Clip &clip, float timeSec, LegPose &out) {
	float rotDelta[kCoreBones][4];
	float dir[kCoreBones][3];
	float groundLift = 0.f;
	const size_t nFrames = clip.FrameCount();
	const float dur = clip.Duration();
	if (nFrames == 0 || dur <= 1e-6f) {
		for (int i = 0; i < 7; ++i) {
			const int c = kLegCores[i];
			QuatIdentity(rotDelta[c]);
			dir[c][0] = dir[c][1] = dir[c][2] = 0.f;
		}
	} else {
		float t = std::fmod(timeSec, dur);
		if (t < 0.f) t += dur;
		const float fPos = t * clip.fps;
		const size_t f0 = std::min<size_t>(size_t(std::floor(fPos)), nFrames - 1);
		const size_t f1 = std::min<size_t>(f0 + 1, nFrames - 1);
		const float alpha = std::clamp(fPos - float(f0), 0.f, 1.f);
		const auto &a = clip.FrameAt(f0);
		const auto &b = clip.FrameAt(f1);
		groundLift = a.groundLift + alpha * (b.groundLift - a.groundLift);
		for (int i = 0; i < 7; ++i) {
			const int c = kLegCores[i];
			QuatSlerp(a.rotDelta[c], b.rotDelta[c], alpha, rotDelta[c]);
			if (kCoreChild[c] >= 0) {
				float d[3];
				for (int k = 0; k < 3; ++k) d[k] = a.dir[c][k] + alpha * (b.dir[c][k] - a.dir[c][k]);
				const float n2 = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
				if (n2 > 1e-10f) {
					const float inv = 1.f / std::sqrt(n2);
					for (int k = 0; k < 3; ++k) dir[c][k] = d[k] * inv;
				} else {
					dir[c][0] = dir[c][1] = dir[c][2] = 0.f;
				}
			} else {
				dir[c][0] = dir[c][1] = dir[c][2] = 0.f;
			}
		}
	}
	const Pose *bind = lib.csBind;
	Pose world[kCoreBones];
	float corr[kCoreBones][4];
	for (int i = 0; i < 7; ++i) {
		const int c = kLegCores[i];
		const int parent = c == 0 ? -1 : (c == 15 || c == 18) ? 0 : c - 1;
		if (parent < 0) {
			world[c] = Pose{};
		} else {
			Pose local;
			LocalFromWorld(bind[parent], bind[c], local);
			ComposePose(world[parent], local, world[c]);
		}
		CoreAimCorrection(bind, rotDelta, dir, c, corr);
		float q[4];
		QuatMul(rotDelta[c], bind[c].q, q);
		QuatMul(corr[c], q, world[c].q);
		QuatNorm(world[c].q, world[c].q);
		for (int k = 0; k < 4; ++k) out.q[i][k] = world[c].q[k];
	}
	const float floorZ = std::min(bind[kCoreAnkleL].p[2], bind[kCoreAnkleR].p[2]);
	const float lowest = std::min(world[kCoreAnkleL].p[2], world[kCoreAnkleR].p[2]);
	out.pelvisZ = floorZ + std::max(-1.5f, groundLift) - lowest;
	for (int f = 0; f < 2; ++f) {
		const Pose &a = world[f == 0 ? kCoreAnkleL : kCoreAnkleR];
		out.ankle[f][0] = a.p[0];
		out.ankle[f][1] = a.p[1];
		out.ankle[f][2] = a.p[2] + out.pelvisZ;
	}
}

inline void BlendLegPose(const LegPose &a, const LegPose &b, float t, LegPose &out) {
	out.pelvisZ = a.pelvisZ + t * (b.pelvisZ - a.pelvisZ);
	for (int f = 0; f < 2; ++f) {
		for (int k = 0; k < 3; ++k) out.ankle[f][k] = a.ankle[f][k] + t * (b.ankle[f][k] - a.ankle[f][k]);
		out.contact[f] = a.contact[f] + t * (b.contact[f] - a.contact[f]);
	}
	for (int i = 0; i < 7; ++i) QuatSlerp(a.q[i], b.q[i], t, out.q[i]);
}

inline void BuildGaitClip(const Library &lib, const Clip &clip, float nominalDir, GaitClip &out) {
	out = GaitClip{};
	const float dur = clip.Duration();
	if (dur < 0.1f || !lib.hasBind) return;
	constexpr int kRaw = 96;
	std::vector<LegPose> raw(kRaw);
	for (int i = 0; i < kRaw; ++i) ClipLegs(lib, clip, dur * float(i) / float(kRaw), raw[i]);
	const float floorZ = std::min(lib.csBind[kCoreAnkleL].p[2], lib.csBind[kCoreAnkleR].p[2]);
	const float dt = dur / float(kRaw);
	const auto velocity = [&](int i, int f, float v[2]) {
		const LegPose &a = raw[(i + kRaw - 1) % kRaw], &b = raw[(i + 1) % kRaw];
		for (int k = 0; k < 2; ++k) v[k] = (b.ankle[f][k] - a.ankle[f][k]) / (2.f * dt);
	};
	// A planted foot goes back under the body at the speed the clip walks. The first pass takes every low
	// foot that goes the right way; the next ones drop the frames where it is still landing or lifting.
	const float ahead[2] = {std::cos(nominalDir), std::sin(nominalDir)};
	float mean[2] = {0.f, 0.f};
	for (int pass = 0; pass < 4; ++pass) {
		float sum[2] = {0.f, 0.f};
		int n = 0;
		const float speed = std::sqrt(mean[0] * mean[0] + mean[1] * mean[1]);
		for (int f = 0; f < 2; ++f) for (int i = 0; i < kRaw; ++i) {
			if (raw[i].ankle[f][2] - floorZ > 1.8f) continue;
			float v[2];
			velocity(i, f, v);
			if (v[0] * ahead[0] + v[1] * ahead[1] > -5.f) continue;
			if (pass > 0) {
				const float dx = v[0] - mean[0], dy = v[1] - mean[1];
				if (dx * dx + dy * dy > 0.25f * speed * speed) continue;
			}
			sum[0] += v[0];
			sum[1] += v[1];
			++n;
		}
		if (n < 4) return;
		mean[0] = sum[0] / float(n);
		mean[1] = sum[1] / float(n);
	}
	const float speed = std::sqrt(mean[0] * mean[0] + mean[1] * mean[1]);
	if (speed < 10.f) return;
	out.duration = dur;
	out.stride = speed * dur;
	out.dir = std::atan2(-mean[1], -mean[0]);

	float circ[2] = {0.f, 0.f};
	for (int f = 0; f < 2; ++f) {
		float w = 0.f;
		for (int i = 0; i < kRaw; ++i) {
			float v[2];
			velocity(i, f, v);
			const float dx = v[0] - mean[0], dy = v[1] - mean[1];
			const float off = std::sqrt(dx * dx + dy * dy) / speed;
			const float c = (1.f - SmoothStep01((raw[i].ankle[f][2] - floorZ - 1.f) / 1.5f)) *
			                (1.f - SmoothStep01((off - 0.4f) / 0.4f));
			raw[i].contact[f] = c;
			w += c;
			for (int k = 0; k < 2; ++k) out.neutral[f][k] += c * raw[i].ankle[f][k];
			if (f == 0) {
				const float a = 2.f * kPi * float(i) / float(kRaw);
				circ[0] += c * std::cos(a);
				circ[1] += c * std::sin(a);
			}
		}
		if (w < 1.f) return;
		for (int k = 0; k < 2; ++k) out.neutral[f][k] /= w;
	}
	const float phase0 = std::atan2(circ[1], circ[0]) / (2.f * kPi);
	for (int i = 0; i < kGaitSamples; ++i) {
		float at = (phase0 + float(i) / float(kGaitSamples)) * float(kRaw);
		at -= std::floor(at / float(kRaw)) * float(kRaw);
		const int a = int(at) % kRaw;
		BlendLegPose(raw[a], raw[(a + 1) % kRaw], at - std::floor(at), out.sample[i]);
		out.pelvisMean += out.sample[i].pelvisZ / float(kGaitSamples);
	}
	out.valid = true;
}

inline bool BuildGaits(const Library &lib, GaitLibrary &out) {
	const struct { const char *prefix; GaitClip *set; } sets[5] = {
	    {"hla_walk_", out.walk}, {"hla_run_", out.run}, {"hla_crouch_walk_", out.crouch},
	    {"hla_heavy_run_", out.heavyRun}, {"hla_mc_walk_", out.copWalk}};
	for (const auto &s : sets) for (int d = 0; d < 8; ++d) {
		s.set[d] = GaitClip{};
		if (const Clip *c = lib.Find(std::string(s.prefix) + kGaitOctants[d]))
			BuildGaitClip(lib, *c, WrapPi(float(d) * kPi * 0.25f), s.set[d]);
	}
	out.ready = true;
	for (int d = 0; d < 8; ++d) out.ready = out.ready && out.walk[d].valid && out.run[d].valid && out.crouch[d].valid;
	return out.ready;
}

// 0 walks, 1 runs. In between, the two are blended in step.
inline float GaitRunWeight(float speed) { return SmoothStep01((speed - 70.f) / 80.f); }

// How much longer or shorter than the clips' own a step is taken, so that a sprint does not patter and a
// slow start does not moonwalk. `stride` is the clips' ground per cycle, which holds two steps.
inline float StrideScale(float speed, float stride) {
	if (stride < 1.f) return 1.f;
	const float stepsPerSecond = 2.f * speed / stride;
	if (stepsPerSecond > 3.4f) return std::min(stepsPerSecond / 3.4f, 1.35f);
	if (stepsPerSecond < 1.8f) return std::max(stepsPerSecond / 1.8f, 0.45f);
	return 1.f;
}

struct GaitBlend {
	const GaitClip *clip[6] = {};
	float weight[6] = {};
	int count = 0;
	float stride = 0.f; // the blended stride, unscaled
};

inline GaitBlend BlendGaits(const GaitLibrary &g, LegStyle style, float dir, float runWeight, float duck) {
	GaitBlend out;
	float o = WrapPi(dir) / (kPi * 0.25f);
	if (o < 0.f) o += 8.f;
	const int a = int(std::floor(o)) & 7;
	const float t = SmoothStep01(o - std::floor(o));
	const GaitClip *walk = style == LegStyle::Metrocop ? g.copWalk : g.walk;
	const GaitClip *run = style == LegStyle::Heavy ? g.heavyRun : g.run;
	const auto add = [&](const GaitClip *set, const GaitClip *spare, float w) {
		for (int side = 0; side < 2; ++side) {
			const float ws = w * (side ? t : 1.f - t);
			if (ws <= 1e-4f) continue;
			const int d = (a + side) & 7;
			const GaitClip *c = set[d].valid ? &set[d] : &spare[d];
			out.clip[out.count] = c;
			out.weight[out.count++] = ws;
			out.stride += ws * c->stride;
		}
	};
	duck = std::clamp(duck, 0.f, 1.f);
	add(walk, g.walk, (1.f - duck) * (1.f - runWeight));
	add(run, g.run, (1.f - duck) * runWeight);
	add(g.crouch, g.crouch, duck);
	return out;
}

// The blended legs at `phase` cycles, stepping towards `dir` with steps `scale` times the clips' own length.
inline void SampleGaits(const GaitBlend &b, float phase, float dir, float scale, LegPose &out) {
	out = LegPose{};
	float done = 0.f;
	const float at = (phase - std::floor(phase)) * float(kGaitSamples);
	for (int i = 0; i < b.count; ++i) {
		const GaitClip &c = *b.clip[i];
		LegPose p;
		const int s = int(at) % kGaitSamples;
		BlendLegPose(c.sample[s], c.sample[(s + 1) % kGaitSamples], at - std::floor(at), p);
		// Every clip's step is turned and stretched to the wanted one before blending, so that blended feet
		// agree on where the ground goes.
		const float reach = std::clamp(b.stride * scale / std::max(1.f, c.stride), 0.35f, 1.8f);
		const float lift = std::min(1.f, 0.35f + 0.65f * reach);
		for (int f = 0; f < 2; ++f) {
			const float d[2] = {p.ankle[f][0] - c.neutral[f][0], p.ankle[f][1] - c.neutral[f][1]};
			float r[2];
			RotateXY(WrapPi(dir - c.dir), d, r);
			for (int k = 0; k < 2; ++k) p.ankle[f][k] = c.neutral[f][k] + reach * r[k];
		}
		p.pelvisZ = c.pelvisMean + lift * (p.pelvisZ - c.pelvisMean);
		done += b.weight[i];
		if (i == 0) out = p;
		else BlendLegPose(out, p, b.weight[i] / done, out);
	}
}

// Keeps a planted foot where it came down. `offset` is what the wanted foot has to move by, world space.
struct FootLock {
	bool held = false;
	bool spent = false; // let go because the body went too far; waits for the next step
	float at[2] = {};
	float yaw = 0.f;
	float offset[2] = {};
	float turn = 0.f;
};

inline void UpdateFootLock(FootLock &f, const float wanted[2], float bodyYaw, float contact, float dt) {
	if (contact < 0.25f) {
		f.held = f.spent = false;
	} else if (contact > 0.5f && !f.held && !f.spent) {
		f.held = true;
		for (int k = 0; k < 2; ++k) f.at[k] = wanted[k] + f.offset[k];
		f.yaw = bodyYaw + f.turn;
	}
	if (f.held) {
		const float d[2] = {f.at[0] - wanted[0], f.at[1] - wanted[1]};
		const float turn = WrapPi(f.yaw - bodyYaw);
		if (d[0] * d[0] + d[1] * d[1] > 9.f * 9.f || std::fabs(turn) > 0.7f) {
			f.held = false;
			f.spent = true;
		} else {
			f.offset[0] = d[0];
			f.offset[1] = d[1];
			f.turn = turn;
		}
	}
	if (!f.held) {
		const float keep = std::exp(-std::max(0.f, dt) / 0.06f);
		f.offset[0] *= keep;
		f.offset[1] *= keep;
		f.turn *= keep;
	}
}

struct LegsInput {
	double time = 0.0;       // game seconds
	float origin[3] = {};
	float yaw = 0.f;         // the model's own yaw, radians
	float duck = 0.f;        // 0 stands, 1 crouches
	float pelvisXY[2] = {};  // CS2's pelvis over the ground, model space
	bool allow = true;       // on the ground, alive, not on a ladder
	LegStyle style = LegStyle::Soldier;
};

// What is under a foot: height over the character's own floor, and the ground's upright. World space.
using LegsGroundFn = bool (*)(void *user, const float worldXY[2], float floorZ, float *height, float normal[3]);

struct LegsState {
	bool seen = false;
	double time = 0.0;
	float origin[2] = {};
	float velocity[2] = {};
	float dir = 0.f;
	float phase = 0.f;
	float run = 0.f;
	float duck = 0.f;
	float weight = 0.f;
	float pelvisXY[2] = {};
	float ground[2] = {};
	float normal[2][3] = {{0.f, 0.f, 1.f}, {0.f, 0.f, 1.f}};
	float originZ = 0.f;
	float under[2][2] = {};   // where each foot was over the ground last time, world XY
	bool onGround[2] = {};    // and whether there was ground under it
	FootLock foot[2];
	LegPose pose;          // ready to apply: planted feet and ground heights are in it
	float turn[2] = {};    // how far each planted foot stays behind a turning body, radians

	float Speed() const { return std::sqrt(velocity[0] * velocity[0] + velocity[1] * velocity[1]); }
};

inline float Ease(float dt, float seconds) { return 1.f - std::exp(-dt / seconds); }

inline void UpdateLegs(const GaitLibrary &gaits, LegsState &s, const LegsInput &in,
                       LegsGroundFn ground = nullptr, void *user = nullptr) {
	if (!gaits.ready) return;
	const float dt = float(in.time - s.time);
	const float moved[2] = {in.origin[0] - s.origin[0], in.origin[1] - s.origin[1]};
	// First sight, a jump on the timeline or a teleport: start over from the CS2 pose.
	if (!s.seen || dt < 0.f || dt > 0.25f || moved[0] * moved[0] + moved[1] * moved[1] > 64.f * 64.f) {
		s = LegsState{};
		s.seen = true;
		s.time = in.time;
		s.origin[0] = in.origin[0];
		s.origin[1] = in.origin[1];
		s.originZ = in.origin[2];
		s.duck = in.duck;
		for (int k = 0; k < 2; ++k) s.pelvisXY[k] = in.pelvisXY[k];
		return;
	}
	if (dt < 1e-5f) return; // paused, or a second look at the same frame
	s.time = in.time;
	const float rose = in.origin[2] - s.originZ;
	s.originZ = in.origin[2];
	for (int k = 0; k < 2; ++k) {
		s.origin[k] = in.origin[k];
		s.velocity[k] += (moved[k] / dt - s.velocity[k]) * Ease(dt, 0.05f);
		s.pelvisXY[k] += (in.pelvisXY[k] - s.pelvisXY[k]) * Ease(dt, 0.12f);
	}
	const float speed = s.Speed();
	s.duck += (in.duck - s.duck) * Ease(dt, 0.05f);
	s.run += (GaitRunWeight(speed) - s.run) * Ease(dt, 0.12f);
	if (speed > 8.f) {
		const float want = WrapPi(std::atan2(s.velocity[1], s.velocity[0]) - in.yaw);
		if (s.weight < 0.05f) s.dir = want;
		else s.dir = WrapPi(s.dir + WrapPi(want - s.dir) * Ease(dt, 0.07f));
	}
	const float target = in.allow ? SmoothStep01((speed - 8.f) / 30.f) : 0.f;
	if (s.weight < 0.01f && target > 0.f) s.phase = 0.2f; // set off with the weight on the left foot
	s.weight += (target - s.weight) * Ease(dt, target > s.weight ? 0.08f : 0.1f);
	if (target <= 0.f && s.weight < 0.005f) {
		s.weight = 0.f;
		s.foot[0] = s.foot[1] = FootLock{};
		s.onGround[0] = s.onGround[1] = false;
		return;
	}

	const GaitBlend blend = BlendGaits(gaits, in.style, s.dir, s.run, s.duck);
	if (blend.count == 0 || blend.stride < 1.f) return;
	const float scale = StrideScale(speed, blend.stride);
	s.phase += speed * dt / (blend.stride * scale);
	s.phase -= std::floor(s.phase);
	SampleGaits(blend, s.phase, s.dir, scale, s.pose);

	for (int f = 0; f < 2; ++f) {
		float *a = s.pose.ankle[f];
		a[0] += s.pelvisXY[0];
		a[1] += s.pelvisXY[1];
		float w[2];
		RotateXY(in.yaw, a, w);
		w[0] += in.origin[0];
		w[1] += in.origin[1];
		UpdateFootLock(s.foot[f], w, in.yaw, s.pose.contact[f], dt);
		float back[2];
		RotateXY(-in.yaw, s.foot[f].offset, back);
		a[0] += back[0];
		a[1] += back[1];
		s.turn[f] = s.foot[f].turn;

		float height = 0.f, normal[3] = {0.f, 0.f, 1.f};
		const bool stood = s.onGround[f];
		s.onGround[f] = false;
		if (ground) {
			const float under[2] = {w[0] + s.foot[f].offset[0], w[1] + s.foot[f].offset[1]};
			float n[3] = {0.f, 0.f, 1.f};
			// A drop or a rise no step could take is a ledge or something the map data does not know.
			if (ground(user, under, in.origin[2], &height, n) && std::fabs(height) <= 19.f && n[2] > 0.6f) {
				float yawed[2];
				RotateXY(-in.yaw, n, yawed);
				normal[0] = yawed[0]; normal[1] = yawed[1]; normal[2] = n[2];
				// The height is over the body's own floor, which climbs with it on a ramp and hops up a
				// stair. Easing alone left the feet behind by that much: over the ground going up, in it
				// going down. So the known part is followed at once and only the rest is eased.
				if (in.allow) {
					if (stood)
						s.ground[f] -= rose + (n[0] * (under[0] - s.under[f][0]) + n[1] * (under[1] - s.under[f][1])) / n[2];
					s.under[f][0] = under[0];
					s.under[f][1] = under[1];
					s.onGround[f] = true;
				}
			} else {
				height = 0.f;
			}
		}
		s.ground[f] += (height - s.ground[f]) * Ease(dt, 0.05f);
		for (int k = 0; k < 3; ++k) s.normal[f][k] += (normal[k] - s.normal[f][k]) * Ease(dt, 0.08f);
		a[2] += s.ground[f];
	}
}

inline constexpr float kPelvisHeightShare = 0.8f; // how much of Alyx's lower stance the body takes on
inline constexpr float kPelvisTurnShare = 0.5f;   // and of how its hips turn
inline constexpr float kLegReach = 0.975f;        // of a straight leg
inline constexpr float kPelvisDropMax = 3.f;      // past this, the heel comes up instead

struct LegsSkeleton {
	int count = 0;
	const int *parents = nullptr;
	const int *boneToCore = nullptr;
	const bool *weaponBone = nullptr; // these go with the hands, whatever they hang from
	int ball[2] = {-1, -1};
	const Pose *restLocal = nullptr;  // for the toes
	const Pose *bind = nullptr;       // Library::csBind
};

// Lays the legs over `world`, a model-space pose, by `weight`. Returns how far the upper body moved, which
// is straight up or down.
inline float ApplyLegsLayer(const LegsSkeleton &sk, Pose *world, const LegsState &legs, float weight) {
	weight = std::clamp(weight, 0.f, 1.f);
	if (weight <= 1e-4f || sk.count <= 0 || sk.count > kMaxSkeletonBones) return 0.f;
	int idx[7];
	for (int &i : idx) i = -1;
	for (int i = 0; i < sk.count; ++i)
		for (int k = 0; k < 7; ++k) if (sk.boneToCore[i] == kLegCores[k]) idx[k] = i;
	for (int i : idx) if (i < 0) return 0.f;
	const LegPose &pose = legs.pose;

	Pose local[kMaxSkeletonBones];
	bool below[kMaxSkeletonBones] = {}; // the pelvis and everything that hangs from it
	bool leg[kMaxSkeletonBones] = {};
	for (int i = 0; i < sk.count; ++i) {
		const int p = sk.parents[i];
		if (p >= 0 && p < i) {
			LocalFromWorld(world[p], world[i], local[i]);
			below[i] = below[p];
			leg[i] = leg[p];
		} else {
			local[i] = world[i];
		}
		if (i == idx[0]) below[i] = true;
		if (i == idx[1] || i == idx[4]) leg[i] = true;
	}

	const Pose was = world[idx[0]];
	Pose pelvis = was;
	// Alyx's soldiers stand side on. The hips take a share of that, never so much that the waist wrings.
	{
		float inv[4], diff[4];
		QuatConj(was.q, inv);
		QuatMul(pose.q[0], inv, diff);
		QuatNorm(diff, diff);
		const float angle = 2.f * std::acos(std::clamp(std::fabs(diff[3]), 0.f, 1.f));
		const float share = kPelvisTurnShare * (angle > 0.7f ? 0.7f / angle : 1.f);
		QuatSlerp(was.q, pose.q[0], weight * share, pelvis.q);
	}
	pelvis.p[2] += weight * kPelvisHeightShare * (pose.pelvisZ - was.p[2]);

	float target[2][3], length[2];
	float drop = 0.f;
	for (int f = 0; f < 2; ++f) {
		const int h = idx[1 + f * 3], kn = idx[2 + f * 3], an = idx[3 + f * 3];
		for (int k = 0; k < 3; ++k) target[f][k] = world[an].p[k] + weight * (pose.ankle[f][k] - world[an].p[k]);
		const auto len = [](const float v[3]) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); };
		length[f] = len(local[kn].p) + len(local[an].p);
		Pose hip;
		ComposePose(pelvis, local[h], hip);
		const float dx = hip.p[0] - target[f][0], dy = hip.p[1] - target[f][1];
		const float reach = kLegReach * length[f];
		const float tall = std::sqrt(std::max(0.f, reach * reach - dx * dx - dy * dy));
		const float need = hip.p[2] - target[f][2] - tall;
		// Rounded off near zero, so that the body never starts to sink with a jerk.
		drop = std::max(drop, 0.5f * (need + std::sqrt(need * need + 0.5f)));
	}
	pelvis.p[2] -= weight * kPelvisDropMax * (1.f - std::exp(-drop / kPelvisDropMax));
	const float shift = pelvis.p[2] - was.p[2];

	Pose out[kMaxSkeletonBones];
	for (int i = 0; i < sk.count; ++i) {
		const int p = sk.parents[i];
		const bool held = sk.weaponBone && sk.weaponBone[i];
		if (i == idx[0]) out[i] = pelvis;
		else if (leg[i]) ComposePose(out[p], local[i], out[i]);
		else if (p == idx[0] && sk.boneToCore[i] < 0 && !held) ComposePose(pelvis, local[i], out[i]); // pouches
		else if (below[i] || held) { out[i] = world[i]; out[i].p[2] += shift; }
		else out[i] = world[i];
	}
	for (int f = 0; f < 2; ++f) {
		const int h = idx[1 + f * 3], kn = idx[2 + f * 3], an = idx[3 + f * 3];
		QuatSlerp(world[h].q, pose.q[1 + f * 3], weight, out[h].q);
		ComposePose(out[h], local[kn], out[kn]);
		QuatSlerp(world[kn].q, pose.q[2 + f * 3], weight, out[kn].q);
		ComposePose(out[kn], local[an], out[an]);

		// The foot: Alyx's own roll, kept from turning with the body while planted, and laid on the slope.
		const int core = f == 0 ? kCoreAnkleL : kCoreAnkleR;
		float turn[4], tilt[4], q[4], inv[4], roll[4];
		QuatYaw(legs.turn[f], turn);
		const float *n = legs.normal[f];
		const float nl = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
		const float up[3] = {0.f, 0.f, 1.f}, unit[3] = {n[0] / nl, n[1] / nl, n[2] / nl};
		QuatFromTo(up, unit, tilt);
		QuatMul(turn, pose.q[3 + f * 3], q);
		QuatMul(tilt, q, q);
		QuatSlerp(world[an].q, q, weight, q);

		// The knee bends towards the toes.
		QuatConj(sk.bind[core].q, inv);
		QuatMul(q, inv, roll);
		float heading[4], bend[3];
		const float ahead[3] = {1.f, 0.f, 0.f};
		QuatYaw(YawOf(roll), heading);
		QuatRotate(heading, ahead, bend);
		SolveLegIK(out[h], out[kn], out[an], target[f], bend);
		for (int k = 0; k < 4; ++k) out[an].q[k] = q[k];

		const int ball = sk.ball[f];
		if (ball >= 0 && sk.parents[ball] == an && sk.restLocal) {
			// A leg that cannot reach lifts its heel: the foot pivots on the ball, which stays where it was.
			float arm[3], from[3], to[3];
			QuatRotate(q, local[ball].p, arm);
			const float reach = std::sqrt(arm[0] * arm[0] + arm[1] * arm[1] + arm[2] * arm[2]);
			float gap = 0.f;
			for (int k = 0; k < 3; ++k) {
				to[k] = target[f][k] + arm[k] - out[an].p[k];
				gap += to[k] * to[k];
			}
			gap = std::sqrt(gap);
			if (reach > 0.5f && gap > 0.5f) {
				for (int k = 0; k < 3; ++k) { from[k] = arm[k] / reach; to[k] /= gap; }
				float pivot[4];
				QuatFromTo(from, to, pivot);
				QuatMul(pivot, q, out[an].q);
				QuatMul(pivot, roll, roll);
			}
			// The toes stay flat on the ground while the heel comes up, and follow the foot in the air.
			float flat[4], rest[4], follow[4], toes[4];
			QuatMul(sk.bind[core].q, sk.restLocal[ball].q, rest);
			for (int k = 0; k < 4; ++k) flat[k] = heading[k];
			QuatMul(flat, rest, flat);
			QuatMul(tilt, flat, flat);
			QuatMul(roll, rest, follow);
			const float lift = target[f][2] - legs.ground[f] - sk.bind[core].p[2];
			QuatSlerp(flat, follow, SmoothStep01((lift - 2.f) / 4.f), toes);
			ComposePose(out[an], local[ball], out[ball]);
			QuatSlerp(out[ball].q, toes, weight, out[ball].q);
		}
	}
	// What hangs from the leg bones (twist helpers, holsters) follows them.
	for (int i = 0; i < sk.count; ++i) {
		if (!leg[i] || i == sk.ball[0] || i == sk.ball[1]) continue;
		bool own = false;
		for (int k = 1; k < 7; ++k) own = own || i == idx[k];
		if (!own) ComposePose(out[sk.parents[i]], local[i], out[i]);
	}
	for (int i = 0; i < sk.count; ++i) world[i] = out[i];
	return shift;
}

} // namespace Filmmaker::ActorAnim

#pragma pop_macro("max")
#pragma pop_macro("min")
