#pragma once

// The camera path the Path section edits: keys, the whole-path curve and speed, the cameras (tracks)
// and the cuts between them. Filled by the host from CamMarkers, CameraPath and CameraTracks
// (Host/ModelPath.cpp), the same reads the Panorama editor's state JSON made.
//
// Engine-free.

#include <cstdint>
#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {

struct CameraPathModel {
	enum class Ease : uint8_t { None = 0, In = 1, Out = 2, InOut = 3 };
	enum class Speed : uint8_t { Manual = 0, PerSegment = 1, Constant = 2 };

	struct Key {
		int tick = 0;
		float fov = 90.0f;
		float roll = 0.0f;
		Ease ease = Ease::None;
		float speedMul = 1.0f;    // Per-Segment multiplier of the segment this key starts
	};
	std::vector<Key> keys;        // in path order
	int selected = -1;            // index into keys, -1 none

	bool smooth = true;           // the whole path's curve: Smooth, or Linear
	Speed speed = Speed::Manual;
	float constSpeed = 1.0f;      // Constant mode's multiplier
	bool freeze = false;          // timing: Freeze holds the tick, Live plays the demo along
	bool playing = false;         // the path is playing (J)
	bool live = false;            // ... and driving the view
	bool pauseAfterCapture = false;
	bool interpDegraded = false;  // Smooth picked with <3 keys (straight chord, timing eased only)
	bool canPlay = false;         // CameraPath::CanPlayPath() (2+ keys or playable cut program)
	bool repositioning = false;   // CameraPath::GetMode() == Mode::Reposition
	bool hasUndoInfo = false;     // true when host fills canUndo/canRedo from CameraPath stamps
	bool canUndo = false;         // CameraPath::CurveUndoStamp() != 0
	bool canRedo = false;         // CameraPath::CurveRedoStamp() != 0

	// Cameras (Cam A, Cam B, ...) and the cuts between them.
	struct Track { std::string name; int keys = 0; int firstTick = 0; int lastTick = 0; };
	struct Cut { int tick = 0; int track = 0; };
	std::vector<Track> tracks;
	int activeTrack = 0;          // the camera being edited
	std::vector<Cut> cuts;
	bool followCuts = false;      // playback and Camera Path renders switch cameras at the cuts
	bool program = false;         // the cut edit is playable: every camera cut to has two keys
	int programFirst = 0, programLast = 0;

	// The last dolly zoom result (DollyZoom::Build): seq changes when a new one arrives.
	struct Dolly {
		unsigned seq = 0;
		int count = 0;            // keys created; 0 failed
		int firstTick = 0, lastTick = 0;
		bool fallback = false;    // used a point 300 units ahead
		std::string reason;       // DollyZoomMath's failure reason, or "shortened" when travel was cut
	} dolly;

	const Key* Selected() const { return (selected >= 0 && selected < (int)keys.size()) ? &keys[(size_t)selected] : nullptr; }
};

} // namespace Ui
} // namespace Filmmaker
