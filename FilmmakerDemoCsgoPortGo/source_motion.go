package main

import "math"

// A Source 1 GOTV packet can carry a pawn simulation sample from a different
// tick. Retain that clock before reducing the packet stream to 64 Hz.
type sourceMotionSample struct {
	simulationTick, packetTick, round, entity int
	position                                  [3]float64
	velocity                                  [3]float32
	pitch, yaw, bodyYaw, eyeHeight, duck      float32
}

func sourceSimulationTick(packetTick, entity, encoded int) int {
	base := (packetTick - entity%32) / 100 * 100
	tick := base + encoded
	for tick < packetTick-127 {
		tick += 256
	}
	for tick > packetTick+127 {
		tick -= 256
	}
	return tick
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
		pitch:    player.pitch, yaw: player.yaw, bodyYaw: player.bodyYaw,
		eyeHeight: player.viewHeight, duck: player.duckAmount,
	})
}

// Both ticks are measured in Source 1 units, with a fixed GOTV clock offset.
// Learn that offset from received samples. An old entity value or a sample
// adjacent to a timestamp-base rollover cannot set the clock.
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

func sourceMotionBlend(player *playerSnap, a, b sourceMotionSample, time float64) {
	dt := b.simulationTick - a.simulationTick
	if !player.alive || a.round != b.round || a.entity != b.entity || dt < 1 || dt > 4 ||
		time < float64(a.simulationTick) || time > float64(b.simulationTick) {
		return
	}
	var distanceSquared float64
	for axis := range a.position {
		delta := b.position[axis] - a.position[axis]
		distanceSquared += delta * delta
	}
	if distanceSquared > 64*64 {
		return
	}
	t := (time - float64(a.simulationTick)) / float64(dt)
	blend := func(x, y float32) float32 { return x + float32(t)*(y-x) }
	angle := func(x, y float32) float32 {
		return x + float32(t*math.Remainder(float64(y-x), 360))
	}
	position := [3]float64{}
	for axis := range position {
		position[axis] = a.position[axis] + t*(b.position[axis]-a.position[axis])
	}
	player.x, player.y, player.z = position[0], position[1], position[2]
	player.vx = blend(a.velocity[0], b.velocity[0])
	player.vy = blend(a.velocity[1], b.velocity[1])
	player.vz = blend(a.velocity[2], b.velocity[2])
	player.pitch, player.yaw = angle(a.pitch, b.pitch), angle(a.yaw, b.yaw)
	player.bodyYaw = angle(a.bodyYaw, b.bodyYaw)
	player.viewHeight = blend(a.eyeHeight, b.eyeHeight)
	player.duckAmount = blend(a.duck, b.duck)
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
			if math.Abs(float64(sample.simulationTick-sample.packetTick-offset)) > 4 ||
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
			a, b := filtered[index], filtered[index+1]
			if frames[tick].roundNum == a.round {
				sourceMotionBlend(&frames[tick].players[slot], a, b, time)
			}
		}
	}
}
