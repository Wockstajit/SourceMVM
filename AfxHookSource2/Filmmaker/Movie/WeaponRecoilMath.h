#pragma once
#include "WeaponRecoilStyles.h"
#include <algorithm>
#include <cmath>

namespace Filmmaker {

// Shared spring step used by Weapon Recoil (ARC9 styles: Mw2019 / Mw2022). Punch itself is still
// the old impulse-time scale on the back/up/side channels in WeaponRecoil::Advance -- not a
// post-integration distance multiplier -- so this only owns the ARC9 return force.
inline void RecoilSpringStep(double& offset, double& velocity, const RecoilChannelRef& channel,
    double snap, double recovery, double dt) {
    const double sign = offset > 0.0 ? 1.0 : offset < 0.0 ? -1.0 : 0.0;
    const double acceleration = -offset * std::fabs(offset) * channel.kQuad * snap
        - sign * channel.kMag * snap - velocity * channel.damp * recovery
        - velocity * std::fabs(velocity) * 0.5 * recovery;
    velocity += acceleration * dt;
    double next = offset + velocity * dt;
    // The constant-magnitude pull would chatter across zero forever on its own; once it is the
    // only force left, snap to rest (ARC9 kills the tail the same way with a hard reset
    // threshold). A fast crossing is left alone so the spring can overshoot.
    if (sign != 0.0 && next * sign < 0.0 && std::fabs(velocity) < channel.kMag * 2.0) {
        next = 0.0;
        velocity = 0.0;
    }
    offset = next;
}

// 3D vector-magnitude form of the quadratic return spring (for style1 / style2).
// Using the shared vector magnitude |pos| and |vel| keeps all three axes (pos: back/up/side,
// rot: pitch/yaw/roll) on the same natural frequency so they peak and settle in lockstep
// instead of large channels oscillating much faster than small ones.
inline void RecoilSpringStepVec3(double offsets[3], double vels[3],
    const RecoilChannelRef channels[3], double snap, double recovery, double dt) {
    const double posSq = offsets[0] * offsets[0] + offsets[1] * offsets[1] + offsets[2] * offsets[2];
    const double velSq = vels[0] * vels[0] + vels[1] * vels[1] + vels[2] * vels[2];
    const double posMag = std::sqrt(posSq);
    const double velMag = std::sqrt(velSq);
    if (posMag == 0.0 && velMag == 0.0) return;

    const double invPos = posMag > 1e-12 ? (1.0 / posMag) : 0.0;
    double next[3];
    for (int i = 0; i < 3; ++i) {
        const double dir = offsets[i] * invPos;
        const double acc = -offsets[i] * posMag * channels[i].kQuad * snap
            - dir * channels[i].kMag * snap
            - vels[i] * channels[i].damp * recovery
            - vels[i] * velMag * 0.5 * recovery;
        vels[i] += acc * dt;
        next[i] = offsets[i] + vels[i] * dt;
    }

    // Kill the constant-magnitude tail once the vector crosses or nears rest at low speed.
    const double dot = offsets[0] * next[0] + offsets[1] * next[1] + offsets[2] * next[2];
    const double nextVelMag = std::sqrt(vels[0] * vels[0] + vels[1] * vels[1] + vels[2] * vels[2]);
    const double kMagRef = channels[0].kMag;
    if ((posMag > 0.0 && dot <= 0.0 && nextVelMag < kMagRef * 2.5)
        || (posMag < 1e-4 && nextVelMag < kMagRef * 1.5)) {
        for (int i = 0; i < 3; ++i) {
            offsets[i] = 0.0;
            vels[i] = 0.0;
        }
        return;
    }
    for (int i = 0; i < 3; ++i) offsets[i] = next[i];
}

// Critically-damped implicit spring chasing a moving target (used to smooth camera share on
// legacy styles so instant weapon teleports never jolt the screen on frame 0).
inline void RecoilImplicitFollowStep(double& offset, double& velocity, double target,
    double stiffness, double damping, double dt) {
    if (!(dt > 0.0)) return;
    const double drag = damping * dt;
    const double kDt = stiffness * dt;
    velocity = (velocity - (offset - target) * kDt) / (1.0 + dt * kDt + drag);
    offset += velocity * dt;
    if (std::fabs(offset - target) < 1e-4 && std::fabs(velocity) < 1e-3) {
        offset = target;
        velocity = 0.0;
    }
}

// ---- Grounded procedural recoil math (style3) ----------------------------------------------

// Implicit damped harmonic spring.
// Unconditionally stable at any stiffness/damping, and natural frequency is independent of
// amplitude -- small taps and heavy kicks settle with the exact same rhythm and zero chatter.
// `snap` scales stiffness k; `recovery` scales damping ratio (c * sqrt(snap) * recovery) so
// changing snap speeds up/slows down the response without altering its overshoot character.
inline void RecoilImplicitSpringStep(double& offset, double& velocity,
    double stiffness, double damping, double snap, double recovery, double dt) {
    if (!(dt > 0.0)) return;
    const double s = snap > 0.01 ? snap : 0.01;
    const double r = recovery > 0.01 ? recovery : 0.01;
    const double k = stiffness * s;
    const double c = damping * std::sqrt(s) * r;
    const double drag = c * dt;
    const double kDt = k * dt;
    velocity = (velocity - offset * kDt) / (1.0 + dt * kDt + drag);
    offset += velocity * dt;
    if (std::fabs(offset) < 1e-4 && std::fabs(velocity) < 1e-3) {
        offset = 0.0;
        velocity = 0.0;
    }
}

// 8-segment piecewise cubic pullback curve.
// Input `phase` is normalized shot age in [0, 1]; returns signed envelope in [-1, 1] (peaks ~0.90
// near phase ~0.06, settles smoothly to 0 at phase = 1.0 with zero frame-0 discontinuity).
inline double RecoilPullbackCurve(double phase) {
    if (!(phase > 0.0) || phase >= 1.0) return 0.0;
    struct Seg { double end, c3, c2, c1, c0; };
    static constexpr Seg kSegs[] = {
        { 0.032288, -7712.1147, -160.32086,  40.95293,   1.0      },
        { 0.063454,     0.0,       0.0,      -0.948338,  1.926176 },
        { 0.099240, -4781.082,  1166.7802,  -90.321945,  4.120881 },
        { 0.216000,   553.19324,-284.03055,  40.029884,  0.259611 },
        { 0.363000,   -10.095516, 26.59776, -15.319144,  3.39898  },
        { 0.591560,   -24.465145, 35.465813,-16.076939,  3.192854 },
        { 0.832143,     5.880325,-13.190205,  9.631391, -1.270209 },
        { 1.000000,    -4.082076, 11.531713,-10.817199,  4.367561 },
    };
    const Seg* s = &kSegs[7];
    for (int i = 0; i < 8; ++i) {
        if (phase <= kSegs[i].end) { s = &kSegs[i]; break; }
    }
    const double raw = ((phase * s->c3 + s->c2) * phase + s->c1) * phase + s->c0;
    const double env = raw - 1.0;
    return env < -1.0 ? -1.0 : (env > 1.0 ? 1.0 : env);
}

// Cubic ease-out smooth-in weight.
inline double RecoilPullbackSmoothWeight(double phase) {
    if (phase <= 0.0) return 0.0;
    if (phase >= 1.0) return 1.0;
    const double e = phase - 1.0;
    return e * e * e + 1.0;
}

// Repeated-fire burst tightening: ramps up over ~6 consecutive shots, holds briefly across
// auto-fire intervals, then drains smoothly on trigger release. Tightens spray magnitude
// (1.0 -> 0.68) while stretching pullback duration (0.82 -> 1.00).
struct RecoilShotHeatState {
    double heat = 0.0;      // 0..1
    double sinceShot = 0.0; // seconds since last shot

    void Reset() { heat = 0.0; sinceShot = 0.0; }

    void OnShot() {
        heat += 1.0 / 6.0;
        if (heat > 1.0) heat = 1.0;
        sinceShot = 0.0;
    }

    void Advance(double dt) {
        if (!(dt > 0.0)) return;
        sinceShot += dt;
        // Hold across normal auto-fire spacing (~160 ms), then drain to 0 over 0.45 s.
        constexpr double kHoldSeconds = 0.16;
        constexpr double kDrainSeconds = 0.45;
        if (sinceShot > kHoldSeconds && heat > 0.0) {
            const double drainDt = (sinceShot - dt < kHoldSeconds) ? (sinceShot - kHoldSeconds) : dt;
            heat -= drainDt / kDrainSeconds;
            if (heat < 0.0) heat = 0.0;
        }
    }

    double MagnitudeScale() const { return 1.0 - 0.32 * heat; }
    double DurationScale() const { return 0.82 + 0.18 * heat; }
};

// Smooth pullback envelope state for the back/up channels in Grounded style.
// Blends out of the previous sample over 20 ms on refire so rapid bursts never teleport.
struct RecoilPullbackState {
    bool active = false;
    double elapsed = 0.0;
    double duration = 0.65;
    double amplitude = 0.0;
    double smoothSeconds = 0.02;
    double prevValue = 0.0;
    double current = 0.0;

    void Reset() {
        active = false;
        elapsed = 0.0;
        amplitude = 0.0;
        prevValue = 0.0;
        current = 0.0;
    }

    void OnShot(double newAmplitude, double newDuration, double smoothSec = 0.02) {
        prevValue = current;
        amplitude = newAmplitude;
        duration = newDuration > 0.05 ? newDuration : 0.05;
        smoothSeconds = smoothSec > 0.0 ? smoothSec : 0.0;
        elapsed = 0.0;
        active = std::fabs(amplitude) > 1e-6 || std::fabs(prevValue) > 1e-6;
    }

    void Advance(double dt) {
        if (!active || !(dt > 0.0)) return;
        elapsed += dt;
        const double env = (elapsed < duration) ? RecoilPullbackCurve(elapsed / duration) : 0.0;
        double value = amplitude * env;
        if (smoothSeconds > 0.0 && elapsed < smoothSeconds) {
            const double w = RecoilPullbackSmoothWeight(elapsed / smoothSeconds);
            value = prevValue + (value - prevValue) * w;
        }
        current = value;
        if (elapsed >= duration && elapsed >= smoothSeconds) {
            current = 0.0;
            prevValue = 0.0;
            active = false;
        }
    }
};

}
