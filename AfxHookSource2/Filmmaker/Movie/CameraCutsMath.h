#pragma once

// CAMERA CUTS: which camera track is live at a demo tick (CameraTracks.h). Engine-free; tested by
// Automation/tests/camera-cuts-math-tests.cpp.
//
// A cut is "from this tick on, show this camera". Cuts are kept sorted by tick, one per tick, and a cut
// that switches to the camera already live is dropped, so the list is always the edit as it plays:
// cut i runs from cuts[i].tick up to (not including) cuts[i + 1].tick, and the last one runs to the end
// of its camera's keys. Before the first cut there is no program.

#include <algorithm>
#include <cmath>
#include <vector>

namespace Filmmaker {

struct CameraCut {
	int tick = 0;
	int track = 0;
};

// The camera live at `tick` (fractional ticks switch at the cut's own tick), or -1 before the first cut.
inline int CameraCutTrackAt(const std::vector<CameraCut>& cuts, double tick) {
	int track = -1;
	for (const CameraCut& c : cuts) {
		if (tick + 1e-9 < (double)c.tick) break;
		track = c.track;
	}
	return track;
}

// Index of the cut live at `tick`, or -1 before the first one.
inline int CameraCutIndexAt(const std::vector<CameraCut>& cuts, double tick) {
	int index = -1;
	for (size_t i = 0; i < cuts.size(); ++i) {
		if (tick + 1e-9 < (double)cuts[i].tick) break;
		index = (int)i;
	}
	return index;
}

// Sort, keep one cut per tick (the last one written wins) and drop cuts to the camera already live.
inline void CameraCutsNormalize(std::vector<CameraCut>& cuts) {
	std::stable_sort(cuts.begin(), cuts.end(), [](const CameraCut& a, const CameraCut& b) { return a.tick < b.tick; });
	std::vector<CameraCut> out;
	for (const CameraCut& c : cuts) {
		if (!out.empty() && out.back().tick == c.tick) out.back() = c;
		else out.push_back(c);
	}
	std::vector<CameraCut> merged;
	for (const CameraCut& c : out) {
		if (!merged.empty() && merged.back().track == c.track) continue;
		merged.push_back(c);
	}
	cuts.swap(merged);
}

// Adds a cut (or retargets the one on that tick) and returns the list normalized.
inline void CameraCutsSet(std::vector<CameraCut>& cuts, int tick, int track) {
	cuts.push_back({ tick, track });
	CameraCutsNormalize(cuts);
}

// A camera track was deleted: its cuts go, and the cuts to later tracks follow their new index.
inline void CameraCutsRemoveTrack(std::vector<CameraCut>& cuts, int track) {
	std::vector<CameraCut> out;
	for (CameraCut c : cuts) {
		if (c.track == track) continue;
		if (c.track > track) --c.track;
		out.push_back(c);
	}
	cuts.swap(out);
	CameraCutsNormalize(cuts);
}

// The ticks the program covers: from the first cut to the last key of the camera the last cut shows
// (at least the last cut's own tick). `lastKeyOfTrack[t]` is track t's last key tick.
inline bool CameraCutsRange(const std::vector<CameraCut>& cuts, const std::vector<int>& lastKeyOfTrack,
	int& first, int& last) {
	if (cuts.empty()) return false;
	const CameraCut& end = cuts.back();
	if (end.track < 0 || end.track >= (int)lastKeyOfTrack.size()) return false;
	first = cuts.front().tick;
	last = std::max(end.tick, lastKeyOfTrack[end.track]);
	return last >= first;
}

} // namespace Filmmaker
