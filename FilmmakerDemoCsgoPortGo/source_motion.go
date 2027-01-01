package main

import "math"

// GOTV records a player only every few ticks, and a packet can carry a simulation sample from a
// different tick. Keep that clock, then rebuild the movement for every output tick.
type sourceMotionSample struct {
	simulationTick, packetTick, round, entity int
	position                                  [3]float64
	velocity                                  [3]float32
	pitch, yaw, eyeHeight, duck               float32
	airborne                                  bool
}

// sourceSimulationTick decodes the networked simulation time: ticks since a base that moves on
// every 100 ticks. The packet can be on the other side of that step, so take the nearest time.
func sourceSimulationTick(packetTick, entity, encoded int) int {
	base := (packetTick - entity%32) / 100 * 100
	best := base + encoded
	for _, tick := range []int{best - 100, best + 100} {
		if absInt(tick-packetTick) < absInt(best-packetTick) {
			best = tick
		}
	}
	return best
}

func absInt(value int) int {
	if value < 0 {
		return -value
	}
	return value
}

func addSourceMotion(samples []sourceMotionSample, packetTick, round, entity, encoded int, player playerSnap) []sourceMotionSample {
	tick := sourceSimulationTick(packetTick, entity, encoded)
	if len(samples) != 0 {
		last := samples[len(samples)-1]
		if last.round == round && last.entity == entity && last.simulationTick == tick {
			return samples
		}
	}
	return append(samples, sourceMotionSample{
		simulationTick: tick, packetTick: packetTick, round: round, entity: entity,
		position: [3]float64{player.x, player.y, player.z},
		velocity: [3]float32{player.vx, player.vy, player.vz},
		pitch:    player.pitch, yaw: player.yaw,
		eyeHeight: player.viewHeight, duck: player.duckAmount, airborne: player.airborne,
	})
}

// Both ticks are measured in Source 1 units, with a fixed GOTV clock offset.
// Learn that offset from received samples. An old entity value cannot set the clock.
func sourceMotionOffset(samples []sourceMotionSample) (int, bool) {
	const limit = 32
	var counts [2*limit + 1]int
	for _, sample := range samples {
		diff := sample.simulationTick - sample.packetTick
		if diff >= -limit && diff <= limit {
			counts[diff+limit]++
		}
	}
	best := limit
	for index, count := range counts {
		if count > counts[best] {
			best = index
		}
	}
	return best - limit, counts[best] >= 2
}

const (
	sourceGravity  = 800.0
	sourceMaxGap   = 0.25 // seconds without a sample that are still one movement
	sourceMaxSpeed = 300.0
)

// sourceMotionJoined reports whether a player moved from one sample to the other without a
// teleport, respawn or recording gap between them.
func sourceMotionJoined(a, b sourceMotionSample, rate float64) bool {
	seconds := float64(b.simulationTick-a.simulationTick) / rate
	if a.round != b.round || a.entity != b.entity || seconds <= 0 || seconds > sourceMaxGap {
		return false
	}
	var distance, speed float64
	for axis := range a.position {
		delta := b.position[axis] - a.position[axis]
		distance += delta * delta
	}
	for _, velocity := range [][3]float32{a.velocity, b.velocity} {
		speed = max(speed, math.Sqrt(float64(velocity[0]*velocity[0]+velocity[1]*velocity[1]+velocity[2]*velocity[2])))
	}
	const margin = 40 // units, for steps and pushes
	return math.Sqrt(distance) <= margin+2*max(speed, sourceMaxSpeed)*seconds
}

// hermite runs from a to b with the given changes at both ends, as if each lasted the whole
// segment. Equal changes give an exact straight line.
func hermite(a, b, startChange, endChange, t float64) float64 {
	change := b - a
	return a + t*change + t*(1-t)*((1-t)*(startChange-change)-t*(endChange-change))
}

// smoothChange is the slope at a sample between two segments. It never makes the curve overshoot
// (Fritsch and Butland's monotone rule).
func smoothChange(before, after, timeBefore, timeAfter float64) float64 {
	if before*after <= 0 {
		return 0
	}
	first, second := 2*timeAfter+timeBefore, timeAfter+2*timeBefore
	return (first + second) / (first/before + second/after)
}

// sourceMotionBlend moves the player to a time between samples[index] and the next one.
func sourceMotionBlend(player *playerSnap, samples []sourceMotionSample, index int, time, rate float64) {
	a, b := samples[index], samples[index+1]
	if !player.alive || !sourceMotionJoined(a, b, rate) ||
		time < float64(a.simulationTick) || time > float64(b.simulationTick) {
		return
	}
	ticks := float64(b.simulationTick - a.simulationTick)
	t := (time - float64(a.simulationTick)) / ticks
	seconds := ticks / rate

	// Slopes at both ends come from the neighboring segments of the same movement.
	curve := func(value func(sourceMotionSample) float64, wraps bool) float64 {
		change := func(from, to sourceMotionSample) float64 {
			if wraps {
				return math.Remainder(value(to)-value(from), 360)
			}
			return value(to) - value(from)
		}
		here := change(a, b)
		start, end := here, here
		if index > 0 && sourceMotionJoined(samples[index-1], a, rate) {
			gap := float64(a.simulationTick - samples[index-1].simulationTick)
			start = ticks * smoothChange(change(samples[index-1], a)/gap, here/ticks, gap, ticks)
		}
		if index+2 < len(samples) && sourceMotionJoined(b, samples[index+2], rate) {
			gap := float64(samples[index+2].simulationTick - b.simulationTick)
			end = ticks * smoothChange(here/ticks, change(b, samples[index+2])/gap, ticks, gap)
		}
		return hermite(value(a), value(a)+here, start, end, t)
	}
	position := [3]float64{}
	for axis := range position {
		from, to := a.position[axis], b.position[axis]
		start, end := float64(a.velocity[axis])*seconds, float64(b.velocity[axis])*seconds
		const agreement = 60 // units per second between the recorded speed and the distance
		if math.Abs((start+end)/2-(to-from)) > agreement*seconds {
			position[axis] = curve(func(s sourceMotionSample) float64 { return s.position[axis] }, false)
			continue
		}
		position[axis] = hermite(from, to, start, end, t)
	}
	blend := func(x, y float32) float32 { return x + float32(t)*(y-x) }
	player.vx = blend(a.velocity[0], b.velocity[0])
	player.vy = blend(a.velocity[1], b.velocity[1])
	player.vz = blend(a.velocity[2], b.velocity[2])
	player.airborne = a.airborne && b.airborne
	if a.airborne || b.airborne {
		if height, speed, airborne, ok := sourceFlight(a, b, t*seconds, seconds); ok {
			position[2], player.vz, player.airborne = height, float32(speed), airborne
		}
	}
	player.x, player.y, player.z = position[0], position[1], position[2]
	player.pitch = float32(curve(func(s sourceMotionSample) float64 { return float64(s.pitch) }, true))
	player.yaw = float32(curve(func(s sourceMotionSample) float64 { return float64(s.yaw) }, true))
	player.viewHeight = float32(curve(func(s sourceMotionSample) float64 { return float64(s.eyeHeight) }, false))
	player.duckAmount = float32(curve(func(s sourceMotionSample) float64 { return float64(s.duck) }, false))
	const onGround = 1
	if player.flags &^= onGround; !player.airborne {
		player.flags |= onGround
	}
}

// sourceFlight finds the height on the ballistic path when a takeoff or landing falls between
// two samples. A smooth curve would round off the moment the feet leave or meet the ground.
func sourceFlight(a, b sourceMotionSample, at, seconds float64) (height, speed float64, airborne, ok bool) {
	const tolerance = 6 // units; crouching in the air moves the origin and is not ballistic
	path := func(s sourceMotionSample, time float64) (float64, float64) {
		rise := float64(s.velocity[2])
		return s.position[2] + rise*time - sourceGravity/2*time*time, rise - sourceGravity*time
	}
	slope := (b.position[2] - a.position[2]) / seconds
	switch {
	case !a.airborne && b.airborne: // takeoff: go back from the second sample to the ground
		rise := float64(b.velocity[2])
		drop := rise*rise - 2*sourceGravity*(a.position[2]-b.position[2])
		if drop > -2*sourceGravity*tolerance {
			drop = max(0, drop) // walking off an edge starts with no upward speed
		} else {
			return 0, 0, false, false
		}
		start := seconds - (math.Sqrt(drop)-rise)/sourceGravity
		if start < 0 || start > seconds {
			return 0, 0, false, false
		}
		if at < start {
			return a.position[2], 0, false, true
		}
		height, speed = path(b, at-seconds)
		return height, speed, true, true
	case a.airborne && !b.airborne: // landing: fall until the ground of the second sample
		rise := float64(a.velocity[2])
		drop := rise*rise + 2*sourceGravity*(a.position[2]-b.position[2])
		if drop < 0 {
			return 0, 0, false, false
		}
		end := (rise + math.Sqrt(drop)) / sourceGravity
		if end > seconds {
			// The recorded landing is a little below the expected path.
			if reached, _ := path(a, seconds); math.Abs(reached-b.position[2]) > tolerance {
				return 0, 0, false, false
			}
			end = seconds
		}
		if at >= end {
			return b.position[2], 0, false, true
		}
		height, speed = path(a, at)
		return height, speed, true, true
	case a.airborne && b.airborne && b.velocity[2] > a.velocity[2]+50: // landed and jumped again
		down, fall := path(a, at)
		up, rise := path(b, at-seconds)
		if down >= up {
			return down, fall, true, true
		}
		return up, rise, true, true
	}
	return a.position[2] + slope*at, slope, a.airborne, false
}

func resampleSourceMotion(frames []tickFrame, motion [10][]sourceMotionSample, firstTick int, rate float64) {
	for slot, samples := range motion {
		offset, ok := sourceMotionOffset(samples)
		if !ok {
			continue
		}
		// Find the neighboring real samples on the original simulation clock.
		// A malformed or stale timestamp must never reorder the source stream.
		filtered := samples[:0]
		for _, sample := range samples {
			if absInt(sample.simulationTick-sample.packetTick-offset) > 4 ||
				(len(filtered) != 0 && sample.simulationTick <= filtered[len(filtered)-1].simulationTick) {
				continue
			}
			filtered = append(filtered, sample)
		}
		if len(filtered) < 2 {
			continue
		}
		index := 0
		for tick := range frames {
			time := float64(firstTick+offset) + float64(tick)*rate/64
			for index+1 < len(filtered)-1 && float64(filtered[index+1].simulationTick) < time {
				index++
			}
			if frames[tick].roundNum == filtered[index].round {
				sourceMotionBlend(&frames[tick].players[slot], filtered, index, time, rate)
			}
		}
	}
}
