#include "../../AfxHookSource2/Filmmaker/Movie/PlaybackLoopMath.h"

#include <climits>
#include <iostream>

using Filmmaker::PlaybackLoopSeekLanded;
using Filmmaker::PlaybackLoopMotion;

int main() {
	int failed = 0;
	const auto check = [&](int in, int out, int tick, bool expected) {
		if (PlaybackLoopSeekLanded(in, out, tick) != expected) {
			std::cerr << "loop " << in << ".." << out << " at " << tick
				<< ": expected landed=" << expected << '\n';
			++failed;
		}
	};

	// The first frame after a backward seek can already be several ticks past In.
	// Even the last playable tick of an eight-tick loop must release the debounce.
	for (int tick = 100; tick < 108; ++tick) check(100, 108, tick, true);
	check(100, 108, 108, false);
	check(100, 108, 111, false);
	check(100, 108, 80, false); // still replaying from an earlier packet
	check(0, 8, -1, false); // demo tick unavailable
	check(0, 8, 0, true);

	// Ranges around the old fixed margin must accept an observation past In.
	check(100, 164, 163, true);
	check(100, 165, 101, true);
	check(INT_MAX - 8, INT_MAX, INT_MAX - 1, true);

	// Preserve the stale-Out margin for a longer loop.
	check(100, 420, 355, true);
	check(100, 420, 356, false);
	check(100, 420, 420, false);

	PlaybackLoopMotion motion;
	auto advancing = [&](int tick, bool paused, bool expected) {
		if (motion.Advancing(tick, paused) != expected) {
			std::cerr << "tick " << tick << " paused=" << paused
				<< ": expected advancing=" << expected << '\n';
			++failed;
		}
	};
	advancing(2158, false, false);
	advancing(2159, false, true);
	advancing(2159, true, false);
	advancing(2250, false, false); // manual seek past Out, one frame reads as playing
	advancing(2250, true, false);  // remains parked at the seek destination
	advancing(2250, false, false); // genuine resume from the same tick
	advancing(2250, false, false); // several frames at one tick during slow playback
	advancing(2251, false, true);  // now wrap back to In
	advancing(2112, false, true);  // the loop's own backward seek during playback
	motion = {};                  // new demo or return from a scrub
	advancing(2300, false, false);
	advancing(2112, false, false); // a restore can first move backwards
	advancing(2113, false, true);

	return failed ? 1 : 0;
}
