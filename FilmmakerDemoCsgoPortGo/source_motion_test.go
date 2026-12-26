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
	sourceMotionBlend(&player, []sourceMotionSample{a, b}, 0, 6, 128)
	if player.x != 2 || player.yaw != 360 {
		t.Fatalf("expected midpoint on the short turn, got %v, %v", player.x, player.yaw)
	}
	b.position[0] = 1000
	sourceMotionBlend(&player, []sourceMotionSample{a, b}, 0, 6, 128)
	if player.x != 2 {
		t.Fatal("a teleport was interpolated")
	}
}

func TestSourceSimulationTickAcrossTheClockStep(t *testing.T) {
	const entity = 5
	for simulation := 1000; simulation < 1300; simulation++ {
		for _, late := range []int{-8, 0, 9} { // the packet can be just past the next step
			packet := simulation + late
			encoded := simulation - (simulation-entity)/100*100
			if got := sourceSimulationTick(packet, entity, encoded); got != simulation {
				t.Fatalf("packet %d, value %d: got %d, want %d", packet, encoded, got, simulation)
			}
		}
	}
}

// A 128 tick match recorded by GOTV at 16 snapshots a second has 8 ticks between samples.
func TestSourceMotionFillsGOTVGaps(t *testing.T) {
	const gap = 8
	var motion [10][]sourceMotionSample
	for tick := 0; tick <= 320; tick += gap {
		motion[0] = append(motion[0], sourceMotionSample{
			simulationTick: tick, packetTick: tick, round: 1, entity: 2, yaw: float32(tick) / 2, eyeHeight: 64,
			position: [3]float64{float64(tick) * 250 / 128, 0, 0}, velocity: [3]float32{250, 0, 0},
		})
	}
	frames := make([]tickFrame, 150)
	for i := range frames {
		frames[i].roundNum = 1
		frames[i].players[0] = playerSnap{alive: true}
	}
	resampleSourceMotion(frames, motion, 0, 128)
	for i := 1; i < len(frames); i++ {
		before, now := frames[i-1].players[0], frames[i].players[0]
		if step := now.x - before.x; step < 3.90 || step > 3.91 {
			t.Fatalf("tick %d moves %v units, want 3.906", i, step)
		}
		if step := now.yaw - before.yaw; step < 0.99 || step > 1.01 {
			t.Fatalf("tick %d turns %v degrees, want 1", i, step)
		}
	}
}

func TestSourceMotionFindsTakeoffAndLanding(t *testing.T) {
	const rate, takeoff, rise = 128.0, 11, 300.0
	flight := 2 * rise / sourceGravity
	var motion [10][]sourceMotionSample
	for tick := 0; tick <= 160; tick += 8 {
		sample := sourceMotionSample{simulationTick: tick, packetTick: tick, round: 1, entity: 2}
		if at := float64(tick-takeoff) / rate; at > 0 && at < flight {
			sample.airborne = true
			sample.position[2] = rise*at - sourceGravity/2*at*at
			sample.velocity[2] = float32(rise - sourceGravity*at)
		}
		motion[0] = append(motion[0], sample)
	}
	frames := make([]tickFrame, 80)
	for i := range frames {
		frames[i].roundNum = 1
		frames[i].players[0] = playerSnap{alive: true}
	}
	resampleSourceMotion(frames, motion, 0, rate)
	for i, frame := range frames {
		at := float64(i*2-takeoff) / rate
		want := 0.0
		if at > 0 && at < flight {
			want = rise*at - sourceGravity/2*at*at
		}
		player := frame.players[0]
		if diff := player.z - want; diff > 0.01 || diff < -0.01 {
			t.Errorf("tick %d: height %v, want %v", i, player.z, want)
		}
		if player.airborne != (want > 0) {
			t.Errorf("tick %d: airborne %v at height %v", i, player.airborne, want)
		}
	}
}
