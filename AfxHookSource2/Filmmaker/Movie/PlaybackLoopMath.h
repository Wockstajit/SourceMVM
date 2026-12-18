#pragma once

namespace Filmmaker {

// A paused demo briefly reports playing at the destination of a manual seek.
// Wait for forward progress between two playing observations before wrapping.
class PlaybackLoopMotion {
public:
	bool Advancing(int tick, bool paused) {
		if (paused) {
			*this = {};
			return false;
		}
		if (!m_advancing) {
			m_advancing = m_previousTick >= 0 && tick > m_previousTick;
			m_previousTick = tick;
		}
		return m_advancing;
	}

private:
	int m_previousTick = -1;
	bool m_advancing = false;
};

inline bool PlaybackLoopSeekLanded(int inTick, int outTick, int tick) {
	// During a restore the engine can report a packet before In or the stale tick at Out.
	if (tick < inTick || tick >= outTick) return false;
	// Keep the 64-tick margin before Out on long loops. The first 64 ticks from In
	// also confirm the wrap, including when the entire loop fits inside that margin.
	constexpr int slack = 64;
	return tick - inTick < slack || outTick - tick > slack;
}

} // namespace Filmmaker
