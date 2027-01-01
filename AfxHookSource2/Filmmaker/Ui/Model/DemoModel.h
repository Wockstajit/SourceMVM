#pragma once

// The demo being played, as every workspace shows it: clock, rounds, events, who is watched.
// Filled by the host from CS2 (Host/ModelDemo.cpp) and by the mockup from its stand-in demo.
//
// Engine-free.

#include <cstdint>
#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {

struct DemoModel {
	bool loaded = false;          // a demo is playing (or paused)
	bool paused = true;
	bool seeking = false;         // true during brief mid-seek debounce blip (demo_gototick)
	std::string map;              // "de_mirage"
	std::string demoName;         // loaded .dem basename without extension ("" if none/unknown)
	int tick = 0;                 // current tick
	int firstTick = 0;            // first and last tick of the demo
	int lastTick = 0;
	double tickRate = 64.0;
	double timescale = 1.0;       // demo_timescale

	struct Round {
		int number = 0;           // 1-based
		int startTick = 0;
		int endTick = 0;
	};
	std::vector<Round> rounds;
	int round = 0;                // the round the playhead is in, 0 before the first

	enum class EventKind : uint8_t { Kill, Headshot, BombPlant, BombDefuse, BombExplode, RoundEnd };
	struct Event {
		int tick = 0;
		EventKind kind = EventKind::Kill;
		std::string killer;       // Kill / Headshot: player names ("" for the world)
		std::string victim;
		std::string weapon;       // Kill / Headshot: the weapon's display name ("AK-47"), may be empty
	};
	std::vector<Event> events;    // by tick; kills cover the whole demo once its scan is in
	bool killsComplete = false;   // false while kills are only the ones played so far

	// The watched player's part in a kill: +1 they got it, -1 they died, 0 neither (or not a kill).
	int WatchedRole(const Event& e) const {
		if (spectated.empty() || (e.kind != EventKind::Kill && e.kind != EventKind::Headshot)) return 0;
		if (e.victim == spectated) return -1;
		if (e.killer == spectated) return 1;
		return 0;
	}

	// Who CS2's demo view follows, and how.
	std::string spectated;        // player name
	enum class View : uint8_t { FirstPerson, ThirdPerson, FreeCam, Path, Follow };
	View view = View::FirstPerson;
	std::vector<std::string> players; // the demo's players, for pickers (watched, transition, customize)
	struct Player {
		std::string name;
		int team = 0;             // 2 = T, 3 = CT
		bool alive = true;
		bool operator==(const Player& o) const { return name == o.name && team == o.team && alive == o.alive; }
	};
	std::vector<Player> playerList; // same roster with team + alive state for color-coded pickers

	bool HasBounds() const { return loaded && lastTick > firstTick && tickRate > 0.0; }
	double Seconds(int t) const { return tickRate > 0.0 ? (double)(t - firstTick) / tickRate : 0.0; }
	double Now() const { return Seconds(tick); }
	double Length() const { return lastTick > firstTick ? Seconds(lastTick) : 0.0; }
	const Round* RoundAt(int t) const {
		for (const Round& r : rounds)
			if (r.endTick > r.startTick && t >= r.startTick && t <= r.endTick) return &r;
		// Fallback for an open/in-progress round before its endTick is known (partial scan).
		for (std::size_t i = 0; i < rounds.size(); ++i) {
			const Round& r = rounds[i];
			if (r.endTick <= r.startTick && t >= r.startTick) {
				if (i + 1 < rounds.size() && t >= rounds[i + 1].startTick) continue;
				return &r;
			}
		}
		return nullptr;
	}
};

} // namespace Ui
} // namespace Filmmaker
