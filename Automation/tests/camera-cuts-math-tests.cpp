// Behavior tests for Movie/CameraCutsMath.h: which camera track is live at a tick, and how the cut list
// stays the edit as it plays.
#include "../../AfxHookSource2/Filmmaker/Movie/CameraCutsMath.h"

#include <iostream>
#include <vector>

using namespace Filmmaker;

namespace {

int g_failed = 0;

#define CHECK(cond) do { if (!(cond)) { std::cerr << "FAILED line " << __LINE__ << ": " #cond "\n"; ++g_failed; } } while (0)

void LiveCameraSwitchesAtTheCutTick() {
	std::vector<CameraCut> cuts = { { 100, 0 }, { 300, 1 }, { 500, 0 } };
	CHECK(CameraCutTrackAt(cuts, 99.9) == -1);  // before the first cut nothing is live
	CHECK(CameraCutTrackAt(cuts, 100.0) == 0);
	CHECK(CameraCutTrackAt(cuts, 299.5) == 0);  // a fractional tick stays on the outgoing camera
	CHECK(CameraCutTrackAt(cuts, 300.0) == 1);
	CHECK(CameraCutTrackAt(cuts, 499.99) == 1);
	CHECK(CameraCutTrackAt(cuts, 9000.0) == 0); // the last cut runs to the end
	CHECK(CameraCutIndexAt(cuts, 50.0) == -1);
	CHECK(CameraCutIndexAt(cuts, 350.0) == 1);
}

void SettingACutKeepsTheListPlayable() {
	std::vector<CameraCut> cuts;
	CameraCutsSet(cuts, 300, 1);
	CameraCutsSet(cuts, 100, 0);
	CHECK(cuts.size() == 2 && cuts[0].tick == 100 && cuts[1].tick == 300); // sorted by tick

	CameraCutsSet(cuts, 300, 2); // the same tick again: the new camera replaces the old one
	CHECK(cuts.size() == 2 && cuts[1].track == 2);

	CameraCutsSet(cuts, 200, 0); // a cut to the camera already live changes nothing
	CHECK(cuts.size() == 2);

	CameraCutsSet(cuts, 300, 0); // retargeting a cut to the live camera removes it
	CHECK(cuts.size() == 1 && cuts[0].tick == 100 && cuts[0].track == 0);
}

void RemovingACameraDropsItsCutsAndRenumbers() {
	std::vector<CameraCut> cuts = { { 0, 0 }, { 100, 1 }, { 200, 2 }, { 300, 0 } };
	CameraCutsRemoveTrack(cuts, 1);
	// Cam B is gone; Cam C is now track 1, and A -> C -> A stays.
	CHECK(cuts.size() == 3);
	CHECK(cuts[0].track == 0 && cuts[1].tick == 200 && cuts[1].track == 1 && cuts[2].track == 0);

	std::vector<CameraCut> merge = { { 0, 0 }, { 100, 1 }, { 200, 0 } };
	CameraCutsRemoveTrack(merge, 1);
	CHECK(merge.size() == 1 && merge[0].tick == 0); // A -> (B) -> A collapses to one cut
}

void ProgramRunsFromTheFirstCutToTheLastCamerasEnd() {
	std::vector<CameraCut> cuts = { { 100, 0 }, { 300, 1 } };
	int first = 0, last = 0;
	CHECK(CameraCutsRange(cuts, { 900, 700 }, first, last));
	CHECK(first == 100 && last == 700); // ends with Cam B's last key, not Cam A's

	CHECK(CameraCutsRange(cuts, { 900, 250 }, first, last));
	CHECK(last == 300); // a cut past that camera's keys still plays to the cut

	CHECK(!CameraCutsRange({}, { 900 }, first, last));
	CHECK(!CameraCutsRange({ { 0, 3 } }, { 900 }, first, last)); // a cut to a camera that is gone
}

} // namespace

int main() {
	LiveCameraSwitchesAtTheCutTick();
	SettingACutKeepsTheListPlayable();
	RemovingACameraDropsItsCutsAndRenumbers();
	ProgramRunsFromTheFirstCutToTheLastCamerasEnd();
	if (g_failed) { std::cerr << g_failed << " check(s) failed\n"; return 1; }
	std::cout << "CameraCutsMathTests: all passed\n";
	return 0;
}
