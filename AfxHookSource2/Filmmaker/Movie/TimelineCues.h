#pragma once

// TimelineCues: named marks on the timeline ruler, one list per demo.
//
// A cue marks a moment worth coming back to (a flick, a call, the beat a cut should land on). The
// native timeline's "+ Cue" adds one at the playhead, a right click on its flag removes it, and a
// click on the ruler next to a flag scrubs to it. Cues change nothing in playback or rendering.
//
// Persisted per demo as the "cues" section of source_mvm/demos/cs2/<demo>/project.mvm, owned by
// this module. The playing demo's list is read on first use and saved on every edit.
//
// Main/UI thread only.

#include <string>
#include <vector>

namespace advancedfx { class ICommandArgs; }

namespace Filmmaker {

struct TimelineCue {
	int tick = 0;
	std::string name;   // empty: an unnamed flag
};

// The playing demo's cues, sorted by tick. Empty with no demo.
const std::vector<TimelineCue>& TimelineCues_Get();

// mirv_filmmaker cue add <tick> [name...] | remove <tick> | rename <tick> [name...] | clear | list
void TimelineCues_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd);

} // namespace Filmmaker
