package main

import "testing"

func TestSourceMotionSamplesOnSimulationClock(t *testing.T) {
	var motion [10][]sourceMotionSample
	// The third snapshot arrives a tick late. A last-packet-wins export
	// would make the pawn move unevenly despite the constant recorded speed.
	for _, sample := range []struct{ packet, encoded int }{{321, 28}, {323, 30}, {325, 31}, {326, 33}, {327, 34}} {
		motion[0] = addSourceMotion(motion[0], sample.packet, 1, 2, sample.encoded,
			playerSnap{alive: true, x: float64(sample.encoded - 28), vx: 128})
	}
	frames := make([]tickFrame, 4)
	for i := range frames {
		frames[i].roundNum = 1
		frames[i].players[0] = playerSnap{alive: true, x: -1}
	}
	resampleSourceMotion(frames, motion, 321, 128)
	for i, frame := range frames {
		if p := frame.players[0]; p.x != float64(i*2) || p.vx != 128 {
			t.Fatalf("frame %d: want position %d and recorded velocity 128, got %v and %v", i, i*2, p.x, p.vx)
		}
	}
}

func TestSourceMotionPreservesTeleportAndWrapsYaw(t *testing.T) {
	player := playerSnap{alive: true}
	a := sourceMotionSample{simulationTick: 5, yaw: 359}
	b := sourceMotionSample{simulationTick: 7, yaw: 1, position: [3]float64{4, 0, 0}}
	sourceMotionBlend(&player, a, b, 6)
	if player.x != 2 || player.yaw != 360 {
		t.Fatalf("expected midpoint on the short turn, got %v, %v", player.x, player.yaw)
	}
	b.position[0] = 1000
	sourceMotionBlend(&player, a, b, 6)
	if player.x != 2 {
		t.Fatal("a teleport was interpolated")
	}
}
