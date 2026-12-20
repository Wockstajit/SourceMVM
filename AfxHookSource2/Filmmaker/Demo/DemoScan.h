#pragma once

// What the demo scans know about the demo that is playing: its rounds and every kill, from the first
// frame, whether or not the UI is open.
//
// - Rounds: FilmmakerDemoInfo -paths (cached as roundpaths.fmbin in the demo's project folder, the
//   file the round heat map reads). Until it is ready, and when it fails, rounds are collected from
//   round_start / round_end as the demo plays.
// - Kills: the scoreboard parse (FilmmakerDemoInfo, cached as the demo's .fmjson): every death with
//   its killer, weapon and headshot. Until it is ready, kills are collected from player_death as the
//   demo plays.
//
// Readers: the timeline (Ui/Host/ModelDemo.cpp) and the render range's Round mode
// (Render/RenderCommand.cpp). Both scans run on workers the first time a demo plays.
//
// Main thread only.

#include <cstdint>
#include <string>
#include <vector>

namespace Filmmaker {

struct DemoRound {
	int number = 0;    // the match round, 1-based (warmup left out)
	int startTick = 0;
	int endTick = 0;   // the last tick of the round (inclusive)
};

struct DemoKill {
	int tick = 0;
	std::string killer;   // "" for the world or a suicide
	std::string victim;
	std::string weapon;   // as the scan or the event names it ("AK-47", "ak47")
	bool headshot = false;
	uint32_t killerAccount = 0; // 0 when unknown (collected kills carry no account ids)
	uint32_t victimAccount = 0;
};

// Once a frame (Filmmaker::RunMainThreadFrame): follows the playing demo, starts its scans and takes
// finished ones. Forgets everything when no demo plays.
void DemoScan_Frame();

// From the game event hooks, during demo playback (used until the scans are ready).
void DemoScan_OnRoundStart(int tick);
void DemoScan_OnRoundEnd(int tick);
void DemoScan_OnKill(const DemoKill& kill);

// Changes whenever the rounds or the kills do.
unsigned DemoScan_Revision();

// The rounds by start tick: the scan's once it is ready, the collected ones until then.
const std::vector<DemoRound>& DemoScan_Rounds();

// The round the tick falls in; between two rounds, the one that ended last. False when no round
// started at or before the tick.
bool DemoScan_RoundAt(int tick, DemoRound& out);

// Every kill by tick: the whole demo once the scan is ready, the ones played so far until then.
const std::vector<DemoKill>& DemoScan_Kills();

// True once the kills cover the whole demo (the scan is in).
bool DemoScan_KillsComplete();

} // namespace Filmmaker
