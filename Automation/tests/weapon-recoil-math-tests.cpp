#include "../../AfxHookSource2/Filmmaker/Movie/WeaponRecoilMath.h"
#include <cmath>
#include <cstdio>
#include <iostream>
#include <stdexcept>
using namespace Filmmaker;
void Check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }

int main() { try {
    for (auto style : {RecoilStyle::Mw2019, RecoilStyle::Mw2022}) {
        const auto& channel = RecoilStyleProfileFor(style).channel[0];
        for (double snap : {0.25, 1.0, 4.0}) for (double recovery : {0.25, 0.65, 1.0, 4.0}) {
            double offset = channel.instant * 1.5, velocity = channel.kick * 1.5;
            for (int i = 0; i < 120000; ++i) {
                if (i > 0 && i < 1000 && i % 100 == 0) {
                    const double room = std::fmax(0.15, 1.0 - std::fabs(offset) / (channel.cap * 1.5));
                    offset += channel.instant * room * 1.5;
                    velocity += channel.kick * room * 1.5;
                }
                RecoilSpringStep(offset, velocity, channel, snap, recovery, 0.001);
                Check(std::isfinite(offset) && std::isfinite(velocity),
                    "punch spring must stay finite over a sustained burst");
            }
            if (offset != 0.0 || velocity != 0.0)
                std::cerr << "snap=" << snap << " recovery=" << recovery
                    << " offset=" << offset << " velocity=" << velocity << '\n';
            Check(offset == 0.0 && velocity == 0.0, "punch must settle at rest");
        }

        // Rotation amplitudes kept from the roll/yaw retune: barrel twist must dominate climb.
        const RecoilStyleProfile& profile = RecoilStyleProfileFor(style);
        Check(profile.channel[5].instant > profile.channel[3].instant * 2.0,
            "barrel roll must dominate the muzzle climb");
        Check(profile.channel[4].instant > profile.channel[3].instant * 0.5,
            "the lateral swing must not be a rounding error");

        double angle = 0.01, velocity = -100.0;
        RecoilSpringStep(angle, velocity, channel, 1, 1, 0.001);
        Check(angle < 0, "rotation must retain its existing overshoot");

        // Vector-magnitude spring keeps pitch/yaw/roll in lockstep and settles to exact zero.
        double ro[3] = { profile.channel[3].instant, profile.channel[4].instant, profile.channel[5].instant };
        double rv[3] = { profile.channel[3].kick, profile.channel[4].kick, profile.channel[5].kick };
        for (int i = 0; i < 6000; ++i) {
            RecoilSpringStepVec3(ro, rv, &profile.channel[3], 1.0, 1.0, 0.001);
            Check(std::isfinite(ro[0]) && std::isfinite(ro[1]) && std::isfinite(ro[2]),
                "vector spring must stay finite");
        }
        Check(ro[0] == 0.0 && ro[1] == 0.0 && ro[2] == 0.0, "vector spring must settle at rest");

        // Camera follower smooths out frame-0 step inputs without teleporting.
        double camOff = 0.0, camVel = 0.0;
        RecoilImplicitFollowStep(camOff, camVel, 5.0, 450.0, 42.0, 0.001);
        Check(camOff > 0.0 && camOff < 0.05, "camera follower must not teleport on frame 0");
        for (int i = 0; i < 1000; ++i) RecoilImplicitFollowStep(camOff, camVel, 0.0, 450.0, 42.0, 0.001);
        Check(camOff == 0.0 && camVel == 0.0, "camera follower settles cleanly to rest");
    }

    // Grounded style (style3): implicit linear damped spring, cubic pullback curve, burst tightening.
    {
        const RecoilStyleProfile& grounded = RecoilStyleProfileFor(RecoilStyle::Grounded);
        Check(!grounded.rollRandomSign, "grounded style couples barrel roll instead of coin-flipping");
        Check(grounded.channel[5].instant == 0.0 && grounded.channel[3].instant == 0.0,
            "grounded rotations use pure velocity impulses with zero frame-0 teleport");

        // Implicit spring stays finite and settles cleanly across the full snap/recovery range.
        for (double snap : {0.25, 1.0, 4.0}) for (double recovery : {0.25, 1.0, 4.0}) {
            double offset = 0.0, velocity = grounded.channel[3].kick * 1.5;
            double peak = 0.0;
            for (int i = 0; i < 4000; ++i) {
                RecoilImplicitSpringStep(offset, velocity,
                    grounded.channel[3].kQuad, grounded.channel[3].damp, snap, recovery, 0.005);
                Check(std::isfinite(offset) && std::isfinite(velocity),
                    "implicit spring must stay finite across all snap/recovery settings");
                if (offset > peak) peak = offset;
            }
            Check(peak > 0.2, "velocity impulse must produce a visible kick");
            Check(offset == 0.0 && velocity == 0.0, "implicit spring must settle to exact rest");
        }

        // Cubic pullback curve starts at 0, peaks cleanly in the first 10% of duration, returns to 0.
        Check(RecoilPullbackCurve(0.0) == 0.0, "pullback starts at zero (no frame-0 teleport)");
        Check(RecoilPullbackCurve(0.05) > 0.7, "pullback peaks strongly early in the shot");
        Check(RecoilPullbackCurve(1.0) == 0.0, "pullback ends at zero");

        // Smooth pullback blends out of previous value on rapid refire without teleporting.
        RecoilPullbackState pb;
        pb.OnShot(1.35, 0.65, 0.02);
        pb.Advance(0.05);
        const double mid = pb.current;
        Check(mid > 0.8, "first shot reaches pullback peak");
        pb.OnShot(1.10, 0.65, 0.02);
        pb.Advance(0.001);
        Check(std::fabs(pb.current - mid) < 0.25, "refire smoothly eases from the previous pullback");
        for (int i = 0; i < 200; ++i) pb.Advance(0.005);
        Check(!pb.active && pb.current == 0.0, "pullback settles to rest");

        // Burst tightening reduces magnitude over rapid shots and drains back after release.
        RecoilShotHeatState heat;
        const double firstMag = heat.MagnitudeScale();
        for (int i = 0; i < 6; ++i) { heat.OnShot(); heat.Advance(0.09); }
        Check(heat.MagnitudeScale() < firstMag * 0.75, "sustained burst tightens shot magnitude");
        Check(heat.DurationScale() > 0.95, "sustained burst stretches pullback duration");
        for (int i = 0; i < 100; ++i) heat.Advance(0.01);
        Check(heat.heat == 0.0 && heat.MagnitudeScale() == 1.0, "burst heat drains back after release");
    }

    std::cout << "Recoil punch trajectories passed\n";
    return 0;
} catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; } }
