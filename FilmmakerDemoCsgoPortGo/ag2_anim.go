package main

import "math"

// Turns the recorded state of a CS:GO player into the pose recipes that a CS2 server would send
// for the same movement. Rates and timings come from recorded CS2 matches at 64 ticks a second.

const (
	poseStep    = 1.0 / 64 // seconds in one output tick
	fastBlend   = 40.0 / 255
	normalBlend = 20.0 / 255

	runClipSpeed    = 225.0
	walkClipSpeed   = 136.0
	crouchClipSpeed = 96.0
	standingSpeed   = 5.0
	turnClipTime    = 0.6 // seconds; the 45, 90 and 180 degree clips all turn once in this time
)

type playerActionKind uint8

const (
	actionReload playerActionKind = iota + 1
	actionPlantStart
	actionPlantStop
)

type playerAction struct {
	slot int
	kind playerActionKind
}

// bodyTurn moves the body yaw the way CS2 does: a standing player keeps the feet in place until
// the view is far enough to the side, then steps around. A moving player faces the view.
type bodyTurn struct {
	yaw, ramp        float64
	turning, started bool
}

// step returns the new body yaw and, for turns on the spot, their speed in degrees per second.
func (b *bodyTurn) step(eyeYaw, speed float64, airborne bool) (yaw, rate float64) {
	const startAngle, stopAngle, maxAngle = 35, 7, 55
	if !b.started {
		*b = bodyTurn{yaw: eyeYaw, started: true}
	}
	offset := math.Remainder(eyeYaw-b.yaw, 360)
	onSpot := !airborne && speed <= 20
	follow := 0.085
	if onSpot {
		if math.Abs(offset) > startAngle {
			b.turning = true
		} else if math.Abs(offset) < stopAngle {
			b.turning = false
		}
		goal := 0.0
		if b.turning {
			goal = 1
		}
		b.ramp = approach(b.ramp, goal, 0.2)
		follow = 0.095 * b.ramp
	} else {
		b.turning, b.ramp = false, 0
	}
	move := offset * follow
	if rest := offset - move; math.Abs(rest) > maxAngle {
		move = offset - math.Copysign(maxAngle, rest)
	}
	b.yaw = math.Remainder(b.yaw+move, 360)
	if onSpot {
		rate = move / poseStep
	}
	return b.yaw, rate
}

func approach(value, goal, step float64) float64 {
	if value < goal {
		return min(goal, value+step)
	}
	return max(goal, value-step)
}

// preparePoses fills in what a pose needs from the ticks around it: the body yaw, the time to
// the next landing, and reloads that the demo did not record as events.
func preparePoses(frames []tickFrame) {
	recordedReload := false
	for i := range frames {
		for _, action := range frames[i].actions {
			recordedReload = recordedReload || action.kind == actionReload
		}
	}
	for slot := 0; slot < len(tickFrame{}.players); slot++ {
		var body bodyTurn
		for i := range frames {
			ps := &frames[i].players[slot]
			if !ps.valid || !ps.alive {
				body = bodyTurn{}
				continue
			}
			yaw, rate := body.step(float64(ps.yaw), math.Hypot(float64(ps.vx), float64(ps.vy)), ps.airborne)
			ps.bodyYaw, ps.turnRate = float32(yaw), float32(rate)
		}
		landing := -1
		for i := len(frames) - 1; i >= 0; i-- {
			ps := &frames[i].players[slot]
			ps.landIn = -1
			switch {
			case !ps.valid || !ps.alive:
				landing = -1
			case !ps.airborne:
				landing = i
			case landing >= 0:
				ps.landIn = float32(landing-i) * poseStep
			}
		}
		if !recordedReload {
			inferReloads(frames, slot)
		}
	}
}

// inferReloads puts a reload before each refill of the same magazine.
func inferReloads(frames []tickFrame, slot int) {
	const reloadTicks = 140
	held, reload := 0, -reloadTicks
	for i := 1; i < len(frames); i++ {
		before, ps := frames[i-1].players[slot], frames[i].players[slot]
		if !ps.alive || !before.alive || ps.weaponIndex != before.weaponIndex || ps.weaponSerial != before.weaponSerial {
			held = i
			continue
		}
		category := poseOfWeapon(ps.weaponSnap, ps.team).category
		if ps.weaponClip <= before.weaponClip || (category != weaponPistol && category != weaponLong) || i-reload < reloadTicks {
			continue
		}
		reload = max(held, i-reloadTicks)
		frames[reload].actions = append(frames[reload].actions, playerAction{slot: slot, kind: actionReload})
		reload = i
	}
}

type poseInput struct {
	forward, side        float64 // speed relative to the body; side is positive to the left
	riseSpeed            float64
	aimYaw, pitch        float64
	turnRate, duck       float64
	airborne             bool
	landIn               float64 // seconds; negative when the landing is not recorded
	weapon               weaponPose
	weaponKey            uint64
	counterTerrorist     bool
	reload, shot         bool
	plantStart, plantEnd bool
	defusing             bool
	pinPulled, thrown    bool
	underhand            bool
	knifeAttack          knifeAnimation
}

func poseInputOf(frame *tickFrame, slot int) poseInput {
	ps := &frame.players[slot]
	sin, cos := math.Sincos(float64(ps.bodyYaw) * math.Pi / 180)
	vx, vy := float64(ps.vx), float64(ps.vy)
	in := poseInput{
		forward: vx*cos + vy*sin, side: vy*cos - vx*sin, riseSpeed: float64(ps.vz),
		aimYaw: math.Remainder(float64(ps.yaw-ps.bodyYaw), 360), pitch: float64(ps.pitch),
		turnRate: float64(ps.turnRate), duck: max(0, min(1, float64(ps.duckAmount))),
		airborne: ps.airborne, landIn: float64(ps.landIn),
		weapon: poseOfWeapon(ps.weaponSnap, ps.team), weaponKey: uint64(uint32(ps.weaponIndex))<<32 | uint64(uint32(ps.weaponSerial)),
		counterTerrorist: ps.team == 3, defusing: ps.defusing,
	}
	if in.weapon.category == weaponGrenade {
		in.pinPulled = ps.grenade.pin
		in.thrown = ps.grenade.throwTime > 0 || ps.grenade.redraw
		in.underhand = ps.grenade.strength < 0.5
	}
	for _, action := range frame.actions {
		if action.slot == slot {
			in.reload = in.reload || action.kind == actionReload
			in.plantStart = in.plantStart || action.kind == actionPlantStart
			in.plantEnd = in.plantEnd || action.kind == actionPlantStop
		}
	}
	for _, bullet := range frame.bullets {
		in.shot = in.shot || bullet.slot == slot
	}
	for _, attack := range frame.knifeAttacks {
		if attack.slot == slot {
			in.knifeAttack = attack.animation
		}
	}
	return in
}

type upperActionKind uint8

const (
	upperNone upperActionKind = iota
	upperDraw
	upperReload
	upperPin
	upperThrow
	upperKnife
	upperDefuse
	upperDefuseLoop
)

// upperAction is a clip played over the upper body.
type upperAction struct {
	kind          upperActionKind
	stand, crouch string
	elapsed       float64
	length        float64
	category      uint8
}

func (a upperAction) progress() float64 { return min(1, a.elapsed/a.length) }

// playerPose keeps the animation state of one living player.
type playerPose struct {
	clips   *animClips
	started bool

	weapon, oldWeapon weaponPose
	weaponKey         uint64
	weaponBlend       float64 // share of the current weapon in the hold
	moves, oldMoves   string
	movesBlend        float64

	cycle, turnCycle, breathCycle float64
	breath                        float64

	turn float64 // smoothed turn rate on the spot

	flying, jumped, landed bool
	air, airTime           float64
	leapTime, leapWeight   float64 // the lean of a takeoff
	landTime, landWeight   float64 // and of the landing

	action, oldAction upperAction
	actionBlend       float64
	actionWeight      float64
	shotClip          string
	shotTime          float64
	leftShot          bool
	plantTime         float64
	plantWeight       float64
	planting          bool
	lastSwing         float64
	drop              float64
}

type poseBuilder struct {
	recipe poseRecipe
	clips  *animClips
}

type poseNode func() int

func (b *poseBuilder) clip(name string, time float64) poseNode {
	return func() int {
		return b.recipe.add(poseTask{kind: poseSample, clip: b.clips.index[name], time: time, mask: maskNone})
	}
}

// blend builds only the inputs that are visible.
func (b *poseBuilder) blend(first, second poseNode, weight float64) poseNode {
	switch quantize(weight, 8) {
	case 0:
		return first
	case 255:
		return second
	}
	return func() int {
		inputs := [2]int{first(), second()}
		return b.recipe.add(poseTask{kind: poseBlend, input: inputs, weight: weight, mask: maskNone})
	}
}

func (b *poseBuilder) layer(kind poseTaskKind, base, top poseNode, weight float64, mask int) poseNode {
	if quantize(weight, 8) == 0 {
		return base
	}
	return func() int {
		inputs := [2]int{base(), top()}
		return b.recipe.add(poseTask{kind: kind, input: inputs, weight: weight, mask: mask})
	}
}

type clipWeight struct {
	name   string
	weight float64
}

// moveWeights places a velocity between the recorded clips: the pose at rest, and one or two
// rings of clips for the evenly spaced directions, from the slowest to the fastest ring.
// Names start at forward and go to the left.
func moveWeights(forward, side float64, rest string, rings []float64, names [][]string) []clipWeight {
	count := len(names[0])
	sector := 2 * math.Pi / float64(count)
	angle := math.Mod(math.Atan2(side, forward)+2*math.Pi, 2*math.Pi)
	first := int(angle/sector) % count
	second := (first + 1) % count
	speed := math.Hypot(forward, side)
	at := angle - float64(first)*sector
	// Position in the sector as shares of its two edge directions, in units of speed.
	a := speed * math.Sin(sector-at) / math.Sin(sector)
	b := speed * math.Sin(at) / math.Sin(sector)
	top := rings[len(rings)-1]
	if sum := a + b; sum > top {
		a, b = a*top/sum, b*top/sum
	}
	sum := a + b
	if inner := rings[0]; sum <= inner || len(rings) == 1 {
		return []clipWeight{{rest, 1 - sum/inner}, {names[0][first], a / inner}, {names[0][second], b / inner}}
	}
	inner, outer := rings[0], rings[1]
	// Split the band between the rings along the diagonal that starts at a straight direction.
	straight, other, across := first, second, b
	if first%2 != 0 {
		straight, other, across = second, first, a
	}
	fast := (sum - inner) / (outer - inner)
	if turned := across / outer; turned <= fast {
		return []clipWeight{{names[0][straight], 1 - fast}, {names[1][straight], fast - turned}, {names[1][other], turned}}
	}
	turned := (across - fast*outer) / inner
	return []clipWeight{{names[0][straight], 1 - fast - turned}, {names[0][other], turned}, {names[1][other], fast}}
}

var (
	eightWays = []string{"n", "nw", "w", "sw", "s", "se", "e", "ne"}
	fourWays  = []string{"n", "w", "s", "e"}
)

func wayNames(prefix string, ways []string, set string) []string {
	out := make([]string, len(ways))
	for i, way := range ways {
		out[i] = prefix + way + "_" + set
	}
	return out
}

func groundWeights(set string, crouched bool, forward, side float64) []clipWeight {
	if crouched {
		return moveWeights(forward, side, "idle_crouch_"+set, []float64{crouchClipSpeed},
			[][]string{wayNames("crouch_", eightWays, set)})
	}
	return moveWeights(forward, side, "idle_"+set, []float64{walkClipSpeed, runClipSpeed},
		[][]string{wayNames("walk_", eightWays, set), wayNames("run_", eightWays, set)})
}

func airWeights(phase, set string, crouched bool, forward, side float64) []clipWeight {
	speed := runClipSpeed
	if crouched {
		phase, speed = phase+"crouch_", crouchClipSpeed
	}
	return moveWeights(forward, side, phase+"stand_"+set, []float64{speed}, [][]string{wayNames(phase, fourWays, set)})
}

// movementClips lists every clip that a pose uses without a fallback.
func movementClips() []string {
	names := []string{"breathing", "planting", "planting_crouch"}
	for _, set := range []string{"knife", "pistol", "rifle"} {
		names = append(names, "idle_"+set, "idle_crouch_"+set)
		for _, prefix := range []string{"walk_", "run_", "crouch_"} {
			names = append(names, wayNames(prefix, eightWays, set)...)
		}
		for _, prefix := range []string{"jump_", "jump_crouch_", "inair_", "inair_crouch_"} {
			names = append(names, wayNames(prefix, append([]string{"stand"}, fourWays...), set)...)
		}
		for _, rate := range []float64{-200, -100, 100, 200} { // 120 and 60 degrees in one clip
			for _, crouched := range []bool{false, true} {
				for _, clip := range turnWeights(rate, set, crouched) {
					names = append(names, clip.name)
				}
			}
		}
		for _, phase := range []string{"start", "land"} {
			stand, crouch := jumpLayerClips(phase, set)
			names = append(names, stand, crouch)
		}
	}
	return names
}

func jumpLayerClips(phase, set string) (stand, crouch string) {
	if set != "knife" {
		phase += "_" + set
	}
	return "jump_additive_" + phase, "jump_additive_crouch_" + phase
}

// mix blends a weighted list of clips, leaving out the ones the game would round to nothing.
func (b *poseBuilder) mix(clips []clipWeight, node func(name string) poseNode) poseNode {
	var out poseNode
	total := 0.0
	for _, clip := range clips {
		if quantize(clip.weight, 8) == 0 {
			continue
		}
		total += clip.weight
		if out == nil {
			out = node(clip.name)
		} else {
			out = b.blend(out, node(clip.name), clip.weight/total)
		}
	}
	return out
}

// turnWeights picks the step clips for a turn on the spot.
func turnWeights(rate float64, set string, crouched bool) []clipWeight {
	side, stance, rest := "left", "", "idle_"
	if rate < 0 {
		side = "right"
	}
	if crouched {
		stance, rest = "crouch_", "idle_crouch_"
	}
	name := func(angle string) string { return "turn_" + side + "_loop_" + angle + "_" + stance + set }
	angle := math.Abs(rate) * turnClipTime
	switch {
	case angle < 45:
		return []clipWeight{{rest + set, 1 - angle/45}, {name("45"), angle / 45}}
	case angle < 90:
		return []clipWeight{{name("45"), 2 - angle/45}, {name("90"), angle/45 - 1}}
	}
	share := min(1, angle/90-1)
	return []clipWeight{{name("90"), 1 - share}, {name("180"), share}}
}

func (p *playerPose) movement(b *poseBuilder, in poseInput, set string) poseNode {
	stance := func(crouched bool) poseNode {
		rest := "idle_" + set
		if crouched {
			rest = "idle_crouch_" + set
		}
		ground := b.mix(groundWeights(set, crouched, in.forward, in.side), func(name string) poseNode {
			if name == rest && p.turn != 0 {
				return b.mix(turnWeights(p.turn, set, crouched), func(name string) poseNode {
					if name == rest {
						return b.clip(name, 0)
					}
					return b.clip(name, p.turnCycle)
				})
			}
			if name == rest {
				return b.clip(name, 0)
			}
			return b.clip(name, p.cycle)
		})
		if p.air == 0 {
			return ground
		}
		const jumpTime, fallTime, change = 0.4, 1.0 / 3, 0.1
		falling := 0.0
		if in.airborne && in.landIn >= 0 {
			falling = 1 - min(1, in.landIn/fallTime)
		} else if !in.airborne {
			falling = 1
		}
		at := func(time float64) func(string) poseNode {
			return func(name string) poseNode { return b.clip(name, time) }
		}
		air := b.mix(airWeights("inair_", set, crouched, in.forward, in.side), at(falling))
		if p.jumped {
			rising := b.mix(airWeights("jump_", set, crouched, in.forward, in.side), at(min(1, p.airTime/jumpTime)))
			air = b.blend(rising, air, (p.airTime-jumpTime)/change)
		}
		return b.blend(ground, air, p.air)
	}
	return b.blend(stance(false), stance(true), in.duck)
}

// stanceClip blends the standing and crouched version of a clip.
func (b *poseBuilder) stanceClip(stand, crouch string, elapsed, duck float64, loop bool) poseNode {
	node := func(name string) poseNode {
		time := elapsed / b.clips.duration(name)
		if loop {
			time = math.Mod(time, 1)
		}
		return b.clip(name, min(1, time))
	}
	return b.blend(node(stand), node(crouch), duck)
}

func (p *playerPose) setAction(kind upperActionKind, category uint8, stand, crouch []string) {
	action := upperAction{kind: kind, stand: p.clips.first(stand...), category: category}
	if action.stand == "" {
		return
	}
	if action.crouch = p.clips.first(crouch...); action.crouch == "" {
		action.crouch = action.stand
	}
	action.length = p.clips.duration(action.stand)
	if p.action.kind != upperNone {
		p.oldAction, p.actionBlend = p.action, 0
	} else {
		p.oldAction, p.actionBlend = upperAction{}, 1
	}
	p.action = action
}

func (p *playerPose) startDraw(weapon weaponPose) {
	name := weapon.clip
	crouch := []string{"draw_crouch_" + name, "draw__crouch_" + name}
	if name == "usp" {
		crouch = append(crouch, "draw_crouch_pistol")
	}
	p.setAction(upperDraw, weapon.category, []string{"draw_" + name}, crouch)
}

func (p *playerPose) updateAction(in poseInput) {
	name := p.weapon.clip
	knife := func(clip string) (stand, crouch []string) {
		if name == "talon" {
			stand, crouch = append(stand, clip+"_talon"), append(crouch, clip+"_crouching_talon")
		}
		return append(stand, clip+"_knife"), append(crouch, clip+"_crouching_knife")
	}
	defusing := p.action.kind == upperDefuse || p.action.kind == upperDefuseLoop
	switch {
	case in.weaponKey != p.weaponKey:
		p.oldWeapon, p.weapon, p.weaponKey, p.weaponBlend = p.weapon, in.weapon, in.weaponKey, 0
		p.shotClip = ""
		p.startDraw(p.weapon)
	case in.defusing && !defusing:
		p.setAction(upperDefuse, p.weapon.category, []string{"defuse_enter_" + p.moves}, []string{"defuse_crouch_enter_" + p.moves})
	case in.defusing && p.action.kind == upperDefuse && p.action.elapsed >= p.action.length:
		p.setAction(upperDefuseLoop, p.weapon.category, []string{"defuse_loop_" + p.moves}, []string{"defuse_crouch_loop_" + p.moves})
	case in.reload:
		p.setAction(upperReload, p.weapon.category, []string{"reload_" + name}, []string{"reload_crouch_" + name, "reload__crouch_" + name})
	case in.thrown && p.action.kind != upperThrow:
		if in.underhand {
			p.setAction(upperThrow, weaponGrenade, []string{"throw_underhand_grenade"}, []string{"crouch_throw_near_grenade"})
		} else {
			p.setAction(upperThrow, weaponGrenade, []string{"throw_overhand_grenade"}, []string{"crouch_throw_far_grenade"})
		}
	case in.pinPulled && p.action.kind != upperPin && !in.thrown:
		p.setAction(upperPin, weaponGrenade, []string{"pullpin_" + name}, []string{"pullpin_crouch_" + name})
	case p.action.kind == upperThrow && !in.thrown && !in.pinPulled:
		p.startDraw(p.weapon) // the next grenade of the same kind
	case in.knifeAttack != 0 && p.weapon.category == weaponKnife:
		clip := "frontswing"
		switch in.knifeAttack {
		case knifeSecondaryHit, knifeSecondaryMiss:
			clip = "frontstab"
		case knifePrimaryStab:
			clip = "backstab"
		case knifeSecondaryStab:
			clip = "backstab_overhead"
		default:
			const comboTime = 0.6
			if p.lastSwing < comboTime {
				clip, p.lastSwing = "frontswing_b", comboTime
			} else {
				p.lastSwing = 0
			}
		}
		stand, crouch := knife(clip)
		p.setAction(upperKnife, weaponKnife, stand, crouch)
	default:
		p.action.elapsed += poseStep
	}
	p.oldAction.elapsed += poseStep
	p.lastSwing += poseStep
	if p.actionBlend = approach(p.actionBlend, 1, fastBlend); p.actionBlend == 1 {
		p.oldAction = upperAction{}
	}

	const fadeOut = 0.12
	goal := 1.0
	switch p.action.kind {
	case upperNone:
		goal = 0
	case upperPin, upperThrow: // held until the grenade or the weapon changes
		if p.action.kind == upperPin && !in.pinPulled && !in.thrown {
			goal = 0
		}
	case upperDefuse, upperDefuseLoop:
		if !in.defusing {
			goal = 0
		}
	default:
		if left := p.action.length - p.action.elapsed; left < fadeOut {
			p.actionWeight = min(p.actionWeight, max(0, left/fadeOut))
			goal = p.actionWeight
		}
	}
	step := fastBlend
	if goal == 0 {
		step = normalBlend
	}
	if p.actionWeight = approach(p.actionWeight, goal, step); p.actionWeight == 0 {
		p.action, p.oldAction = upperAction{}, upperAction{}
	}
}

// How strongly the aim task gives the arms to a draw or reload, at even steps through the clip.
var (
	drawArms = map[uint8][]uint8{
		weaponKnife:   {60, 132, 159, 173, 174, 177, 174, 169, 163, 159, 163, 164, 159, 161, 159, 151, 138, 120, 94, 23, 0},
		weaponPistol:  {3, 20, 95, 122, 163, 204, 235, 244, 243, 237, 229, 220, 210, 199, 185, 167, 142, 111, 77, 24, 0},
		weaponLong:    {3, 100, 131, 153, 194, 226, 245, 253, 254, 249, 237, 205, 163, 130, 92, 71, 32, 23, 19, 1, 0},
		weaponGrenade: {3, 19, 114, 144, 179, 210, 237, 249, 252, 243, 215, 169, 118, 69, 32, 8, 0, 0},
		weaponC4:      {3, 20, 90, 126, 164, 210, 240, 253, 255, 255, 255, 253, 242, 216, 176, 113, 58, 24, 5, 0, 0},
	}
	reloadArms = map[uint8][]uint8{
		weaponPistol: {12, 107, 217, 253, 255, 255, 255, 255, 255, 255, 255, 255, 255, 254, 243, 228, 194, 141, 110, 17, 0},
		weaponLong:   {24, 142, 236, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 239, 188, 54, 0},
	}
)

func curveAt(curve []uint8, progress float64) float64 {
	if len(curve) == 0 {
		return 0
	}
	at := max(0, min(1, progress)) * float64(len(curve)-1)
	i := min(int(at), len(curve)-2)
	low, high := float64(curve[i]), float64(curve[i+1])
	return (low + (high-low)*(at-float64(i))) / 255
}

// arms returns the hand and arm settings of an action; rest applies without one.
func (a upperAction) arms(weapon weaponPose) (handIK, action float64, snap uint8) {
	const handsOn = 0.3 // a drawn weapon reaches the hands
	switch a.kind {
	case upperDraw:
		if a.progress() < handsOn {
			return 0, curveAt(drawArms[a.category], a.progress()), 0
		}
		return 1, curveAt(drawArms[a.category], a.progress()), weapon.snap
	case upperReload:
		return 1, curveAt(reloadArms[a.category], a.progress()), weapon.snap
	case upperThrow:
		if a.progress() > 0.45 {
			return 0, 0, weapon.snap
		}
	}
	return 1, 0, weapon.snap
}

func shotClips(weapon weaponPose, left bool) []string {
	switch weapon.clip {
	case "elite":
		if left {
			return []string{"shoot_left1_elite"}
		}
		return []string{"shoot_right1_elite"}
	case "cz75a":
		return []string{"shoot_cz75", "shoot_cz75a"}
	}
	return []string{"shoot_" + weapon.clip}
}

// step advances the state by one tick and returns the pose for it.
func (p *playerPose) step(in poseInput) poseRecipe {
	speed := math.Hypot(in.forward, in.side)
	if !p.started {
		*p = playerPose{
			clips: p.clips, started: true, weapon: in.weapon, weaponKey: in.weaponKey, weaponBlend: 1,
			moves: in.weapon.moves, movesBlend: 1, lastSwing: 1, actionBlend: 1,
		}
	}
	p.updateAction(in)

	// The weapon in the hands changes at once; the legs keep the old weapon's set until the
	// draw is nearly done.
	p.weaponBlend = approach(p.weaponBlend, 1, normalBlend)
	p.movesBlend = approach(p.movesBlend, 1, normalBlend)
	if p.weapon.moves != p.moves && (p.action.kind != upperDraw || p.action.progress() > 0.9) {
		p.oldMoves, p.moves, p.movesBlend = p.moves, p.weapon.moves, normalBlend
	}

	p.updateSteps(in, speed)
	p.updateAir(in)
	p.updatePlant(in, speed)

	if in.shot {
		if p.weapon.clip == "elite" {
			p.leftShot = !p.leftShot
		}
		p.shotClip, p.shotTime = p.clips.first(shotClips(p.weapon, p.leftShot)...), 0
	} else if p.shotTime += poseStep; p.shotClip != "" && p.shotTime >= p.clips.duration(p.shotClip) {
		p.shotClip = ""
	}

	goal := 0.0
	if speed < standingSpeed && !in.airborne && p.action.kind == upperNone && !p.planting {
		goal = 1
	}
	p.breath = approach(p.breath, goal, normalBlend)
	p.breathCycle = math.Mod(p.breathCycle+poseStep/p.clips.duration("breathing"), 1)

	// Running players lower the weapon a little; Counter-Terrorists more than Terrorists.
	drop := 0.0
	if speed > standingSpeed && p.weapon.category != weaponKnife && p.weapon.category != weaponC4 {
		drop = 0.25
		if in.counterTerrorist {
			drop = 0.6
		}
		drop *= min(1, speed/runClipSpeed)
	}
	p.drop += (drop - p.drop) * 0.07
	return p.build(in)
}

func (p *playerPose) updateSteps(in poseInput, speed float64) {
	if speed < standingSpeed {
		p.cycle = 0
	} else {
		length := 0.0
		for i, share := range []float64{1 - in.duck, in.duck} {
			for _, clip := range groundWeights(p.moves, i == 1, in.forward, in.side) {
				duration := 1.0
				if clip.name[:4] != "idle" {
					duration = p.clips.duration(clip.name)
				}
				length += share * clip.weight * duration
			}
		}
		p.cycle = math.Mod(p.cycle+poseStep/length, 1)
	}
	const turnChange = 25 // degrees per second in one tick
	if p.turn = approach(p.turn, in.turnRate, turnChange); p.turn == 0 {
		p.turnCycle = 0
	} else {
		p.turnCycle = math.Mod(p.turnCycle+poseStep/turnClipTime, 1)
	}
}

func (p *playerPose) updateAir(in poseInput) {
	const jumpSpeed, landLength, softLanding = 100, 0.6333, 0.15
	if in.airborne != p.flying {
		p.flying = in.airborne
		if p.flying {
			p.jumped, p.landed, p.airTime = in.riseSpeed > jumpSpeed, false, 0
			if p.jumped {
				p.leapTime = 0
			}
		} else if p.jumped || p.airTime > softLanding {
			p.landed, p.landTime = true, 0
		}
	}
	leap, land := 0.0, 0.0
	if p.flying {
		p.airTime += poseStep
		p.air = approach(p.air, 1, fastBlend)
		if p.jumped {
			leap = 1
		}
	} else {
		p.air = approach(p.air, 0, normalBlend)
		if p.landed = p.landed && p.landTime < landLength; p.landed {
			land = 1
		}
	}
	p.leapTime += poseStep
	p.landTime += poseStep
	p.leapWeight = approach(p.leapWeight, leap, fastBlend)
	p.landWeight = approach(p.landWeight, land, fastBlend)
}

func (p *playerPose) updatePlant(in poseInput, speed float64) {
	if in.plantStart && p.weapon.category == weaponC4 {
		p.planting, p.plantTime = true, 0
	}
	if in.plantEnd || p.weapon.category != weaponC4 || speed > 60 ||
		p.planting && p.plantTime >= p.clips.duration("planting") {
		p.planting = false
	}
	goal := 0.0
	if p.planting {
		goal = 1
	}
	p.plantWeight = approach(p.plantWeight, goal, fastBlend)
	p.plantTime += poseStep
}

func (p *playerPose) build(in poseInput) poseRecipe {
	b := &poseBuilder{clips: p.clips, recipe: make(poseRecipe, 0, 24)}
	pose := p.movement(b, in, p.moves)
	if p.movesBlend < 1 {
		pose = b.blend(p.movement(b, in, p.oldMoves), pose, p.movesBlend)
	}
	hold := func(weapon weaponPose) poseNode {
		stand := p.clips.first("idle_" + weapon.clip)
		if stand == "" {
			stand = "idle_" + weapon.moves
		}
		crouch := p.clips.first("idle_crouch_" + weapon.clip)
		if crouch == "" {
			crouch = stand
		}
		return b.stanceClip(stand, crouch, 0, in.duck, false)
	}
	weapon := hold(p.weapon)
	if p.weaponBlend < 1 {
		weapon = b.blend(hold(p.oldWeapon), weapon, p.weaponBlend)
	}
	pose = b.layer(poseAdditive, pose, weapon, 1, maskUpperBody)
	if p.shotClip != "" {
		mask := maskUpperBody
		if p.weapon.clip == "elite" && !p.leftShot {
			mask = maskEliteRight
		}
		pose = b.layer(poseAdditive, pose, b.stanceClip(p.shotClip, p.shotClip, p.shotTime, 0, false), 1, mask)
	}
	if p.action.kind != upperNone {
		clip := func(action upperAction) poseNode {
			return b.stanceClip(action.stand, action.crouch, action.elapsed, in.duck, action.kind == upperDefuseLoop)
		}
		action := clip(p.action)
		if p.oldAction.kind != upperNone {
			action = b.blend(clip(p.oldAction), action, p.actionBlend)
		}
		mask := maskUpperBody
		if p.action.kind == upperDefuse || p.action.kind == upperDefuseLoop {
			if mask = maskDefuse; p.weapon.category == weaponGrenade {
				mask = maskDefuseThrown
			}
		}
		pose = b.layer(poseOverlay, pose, action, p.actionWeight, mask)
	}
	if p.plantWeight > 0 {
		pose = b.blend(pose, b.stanceClip("planting", "planting_crouch", p.plantTime, in.duck, false), p.plantWeight)
	}
	if p.leapWeight+p.landWeight > 0 {
		pose = p.addJump(b, in, pose)
	}
	pose = b.layer(poseAdditive, pose, b.clip("breathing", p.breathCycle), p.breath, maskBreathing)

	handIK, action, snap := p.action.arms(p.weapon)
	action *= p.actionWeight
	if p.planting {
		handIK, snap = 0, 0
	}
	last := pose()
	last = b.recipe.add(poseTask{kind: poseAim, input: [2]int{last}, mask: maskNone, aim: poseAimValues{
		yaw: in.aimYaw, pitch: in.pitch, handIK: handIK, action: action, crouch: in.duck, weaponDrop: p.drop,
		weaponCategory: p.weapon.category, weaponID: p.weapon.id,
	}})
	b.recipe.add(poseTask{kind: poseSnap, input: [2]int{last}, mask: maskNone, snap: snap})
	return b.recipe
}

func (p *playerPose) addJump(b *poseBuilder, in poseInput, pose poseNode) poseNode {
	leapStand, leapCrouch := jumpLayerClips("start", p.moves)
	landStand, landCrouch := jumpLayerClips("land", p.moves)
	leap := b.stanceClip(leapStand, leapCrouch, p.leapTime, in.duck, false)
	land := b.stanceClip(landStand, landCrouch, p.landTime, in.duck, false)
	weight := p.leapWeight + p.landWeight
	return b.layer(poseAdditive, pose, b.blend(leap, land, p.landWeight/weight), min(1, weight), maskNone)
}
