package main

import (
	"bytes"
	"encoding/hex"
	"math"
	"slices"
	"strings"
	"testing"
)

// Two pose recipes of a CS2 match server (patch 14202): a reload while running, and a knife
// swing at the start of a jump.
var recordedRecipes = []struct {
	topology, dynamic string
	pitch, crouch     float64
	category          uint8
}{
	{"d421841312ced0810ac82e284ca76501", "43160000ec09d0dad1bfd616feb5c0f9e15f8b1ea8cd0100fc0f0023bcfafe0f00004000c0ff7f80f0bd7f803d40000800f8ff0f20bdf70fb00708bdf70fb00708ff007b80007b80000000000000000000000000000000000000000000000000", 0, 0, weaponLong},
	{"f4211c8810ced0910ac82e28cc80741d9706", "e52300006dc396251fb62c0bb400281c004081018afb0100fc0f80460020fd0f0062ad1a5000000448fc0700000c00000800000788000c000008000008000000", 6.3, 0, weaponKnife},
}

const recordedClipBits = 11

func TestPoseRecipeMatchesRecordedBytes(t *testing.T) {
	for i, recorded := range recordedRecipes {
		topology, _ := hex.DecodeString(recorded.topology)
		dynamic, _ := hex.DecodeString(recorded.dynamic)
		recipe, tick, err := decodePoseRecipe(topology, dynamic, recordedClipBits)
		if err != nil {
			t.Fatalf("recipe %d: %v", i, err)
		}
		if got := recipe.topology(); !bytes.Equal(got, topology) {
			t.Errorf("recipe %d: topology %x, want %x", i, got, topology)
		}
		// The server leaves old values behind the end of a shorter recipe.
		got := recipe.dynamic(tick, recordedClipBits)
		if !bytes.HasPrefix(dynamic, bytes.TrimRight(got, "\x00")) || len(got)%32 != 0 {
			t.Errorf("recipe %d: values\n%x, want\n%x", i, got, dynamic)
		}
		aim := recipe[len(recipe)-2].aim
		if math.Abs(aim.pitch-recorded.pitch) > 0.1 || aim.crouch != recorded.crouch || aim.weaponCategory != recorded.category {
			t.Errorf("recipe %d: unexpected aim %+v", i, aim)
		}
	}
}

func TestDecodePoseRecipeRejectsDamage(t *testing.T) {
	topology, _ := hex.DecodeString(recordedRecipes[0].topology)
	dynamic, _ := hex.DecodeString(recordedRecipes[0].dynamic)
	if _, _, err := decodePoseRecipe(topology[:6], dynamic, recordedClipBits); err == nil {
		t.Error("a cut topology was accepted")
	}
	if _, _, err := decodePoseRecipe(topology, dynamic[:20], recordedClipBits); err == nil {
		t.Error("cut values were accepted")
	}
}

func TestAnimClipNumbersComeFromTheDonor(t *testing.T) {
	list := []byte("\x01\x00\x00\x00\x05\x00\x00\x00b.vnmclip\x00sub.vnmgraph+x.vnmgraph\x00dir/c.vnmclip\x00UpperBody\x00a.vnmclip\x00")
	names, err := decodeAnimResources(list)
	if err != nil {
		t.Fatal(err)
	}
	clips := newAnimClips(names)
	if clips.bits != 3 {
		t.Errorf("5 entries need 3 bits, got %d", clips.bits)
	}
	// Entries that are not clips keep their number.
	if name := clips.first("missing", "UpperBody", "c"); name != "c" || clips.index["c"] != 2 || clips.index["a"] != 4 {
		t.Errorf("clip lookup gave %q in %v", name, clips.index)
	}
	for _, damaged := range [][]byte{nil, list[:7], list[:len(list)-1], append(slices.Clone(list), 0)} {
		if _, err := decodeAnimResources(damaged); err == nil {
			t.Errorf("a damaged list of %d bytes was accepted", len(damaged))
		}
	}
}

// testClips has every clip a pose can ask for, without an installed game.
func testClips() *animClips {
	paths := []string{}
	add := func(names ...string) {
		for _, name := range names {
			paths = append(paths, "clips/"+name+".vnmclip")
		}
	}
	add(movementClips()...)
	for _, weapon := range []string{"ak", "usp", "default_t", "default_ct", "grenade", "c4"} {
		add("idle_"+weapon, "idle_crouch_"+weapon, "draw_"+weapon, "draw_crouch_"+weapon, "reload_"+weapon, "reload_crouch_"+weapon, "shoot_"+weapon)
	}
	add("pullpin_grenade", "pullpin_crouch_grenade", "throw_overhand_grenade", "crouch_throw_far_grenade",
		"throw_underhand_grenade", "crouch_throw_near_grenade", "frontswing_knife", "frontswing_crouching_knife",
		"frontstab_knife", "frontstab_crouching_knife", "defuse_enter_pistol", "defuse_crouch_enter_pistol",
		"defuse_loop_pistol", "defuse_crouch_loop_pistol")
	return newAnimClips(slices.Compact(slices.Sorted(slices.Values(paths))))
}

type poseTester struct {
	t     *testing.T
	pose  playerPose
	names map[int]string
}

func newPoseTester(t *testing.T) *poseTester {
	clips := testClips()
	names := make(map[int]string)
	for name, index := range clips.index {
		names[index] = name
	}
	return &poseTester{t: t, pose: playerPose{clips: clips}, names: names}
}

// run steps the pose and returns the clips of the last recipe, after checking its shape.
func (p *poseTester) run(ticks int, in poseInput) (string, poseRecipe) {
	p.t.Helper()
	var recipe poseRecipe
	for i := 0; i < ticks; i++ {
		recipe = p.pose.step(in)
		in.reload, in.shot, in.plantStart, in.plantEnd, in.knifeAttack = false, false, false, false, 0
	}
	count := len(recipe)
	if count < 3 || recipe[count-1].kind != poseSnap || recipe[count-2].kind != poseAim {
		p.t.Fatalf("a recipe has to end with aim and hand tasks: %+v", recipe)
	}
	used := make([]bool, count)
	var clips []string
	for i, task := range recipe {
		for j := 0; j < task.kind.inputs(); j++ {
			if task.input[j] >= i {
				p.t.Fatalf("task %d reads task %d", i, task.input[j])
			}
			used[task.input[j]] = true
		}
		if task.kind == poseSample {
			clips = append(clips, p.names[task.clip])
		}
	}
	if slices.Contains(used[:count-1], false) {
		p.t.Fatalf("a task has no effect: %+v", recipe)
	}
	return strings.Join(clips, " "), recipe
}

func testInput(definition int) poseInput {
	weapon := weaponSnap{weaponDef: definition}
	return poseInput{weapon: poseOfWeapon(weapon, 2), weaponKey: uint64(definition), landIn: -1}
}

func expectClips(t *testing.T, what, clips string, want ...string) {
	t.Helper()
	have := strings.Fields(clips)
	for _, name := range want {
		if wanted, absent := strings.CutPrefix(name, "!"); slices.Contains(have, wanted) == absent {
			t.Errorf("%s: expected %q in %q", what, name, clips)
		}
	}
}

func TestPoseFollowsMovement(t *testing.T) {
	const ak = 7
	p := newPoseTester(t)
	in := testInput(ak)
	clips, _ := p.run(1, in)
	expectClips(t, "standing", clips, "idle_rifle", "idle_ak")

	in.forward = runClipSpeed
	clips, _ = p.run(30, in)
	expectClips(t, "running", clips, "run_n_rifle", "idle_ak", "!idle_rifle", "!breathing")

	in.forward, in.side = 0, runClipSpeed
	clips, _ = p.run(1, in)
	expectClips(t, "running to the left", clips, "run_w_rifle", "!run_e_rifle")

	in.side = -crouchClipSpeed
	in.duck, in.pitch, in.aimYaw = 1, 40, -20
	clips, recipe := p.run(1, in)
	expectClips(t, "crouching to the right", clips, "crouch_e_rifle", "idle_crouch_ak", "!run_e_rifle")
	aim := recipe[len(recipe)-2].aim
	if aim.crouch != 1 || aim.pitch != 40 || aim.yaw != -20 || aim.weaponCategory != weaponLong {
		t.Errorf("the aim does not match the player: %+v", aim)
	}

	in = testInput(ak)
	in.airborne, in.riseSpeed, in.landIn = true, 290, 0.6
	clips, _ = p.run(10, in)
	expectClips(t, "jumping", clips, "jump_stand_rifle", "jump_additive_start_rifle")
	in.riseSpeed, in.landIn = -250, 0.1
	clips, _ = p.run(30, in)
	expectClips(t, "falling", clips, "inair_stand_rifle", "!jump_stand_rifle")
	in = testInput(ak)
	clips, _ = p.run(15, in)
	expectClips(t, "landed", clips, "idle_rifle", "jump_additive_land_rifle", "!inair_stand_rifle")
	clips, _ = p.run(60, in)
	expectClips(t, "after the landing", clips, "idle_rifle", "!jump_additive_land_rifle", "breathing")
}

func TestPoseWeaponActions(t *testing.T) {
	const usp, ak, smoke, knife = 61, 7, 45, 42
	p := newPoseTester(t)
	in := testInput(usp)
	p.run(5, in)
	in.reload = true
	clips, _ := p.run(20, in)
	expectClips(t, "reload", clips, "reload_usp", "idle_pistol")

	in = testInput(ak)
	clips, recipe := p.run(5, in)
	expectClips(t, "weapon change", clips, "draw_ak", "reload_usp", "idle_pistol")
	if aim := recipe[len(recipe)-2].aim; aim.handIK != 0 || aim.weaponCategory != weaponLong {
		t.Errorf("the hands are not on the drawn weapon yet: %+v", aim)
	}
	clips, recipe = p.run(80, in)
	expectClips(t, "after the draw", clips, "idle_ak", "idle_rifle", "!draw_ak", "!idle_pistol")
	if aim := recipe[len(recipe)-2].aim; aim.handIK != 1 || recipe[len(recipe)-1].snap != 1 {
		t.Errorf("both hands have to hold the rifle: %+v", aim)
	}

	in = testInput(smoke)
	p.run(80, in)
	in.pinPulled = true
	clips, _ = p.run(90, in)
	expectClips(t, "pin held", clips, "pullpin_grenade")
	in.pinPulled, in.thrown = false, true
	clips, _ = p.run(10, in)
	expectClips(t, "throw", clips, "throw_overhand_grenade", "!pullpin_grenade")

	in = testInput(knife)
	p.run(80, in)
	in.knifeAttack = knifeSecondaryMiss
	clips, _ = p.run(3, in)
	expectClips(t, "stab", clips, "frontstab_knife")

	in = testInput(usp)
	p.run(80, in)
	in.defusing = true
	clips, _ = p.run(100, in)
	expectClips(t, "defuse", clips, "defuse_loop_pistol", "!defuse_enter_pistol")
	clips, _ = p.run(60, testInput(usp))
	expectClips(t, "defuse ended", clips, "!defuse_loop_pistol", "idle_usp")
}

func TestMoveWeightsReachEveryClip(t *testing.T) {
	for _, speed := range []float64{0, 40, walkClipSpeed, 180, runClipSpeed, 320} {
		for angle := 0.0; angle < 360; angle += 7.5 {
			sin, cos := math.Sincos(angle * math.Pi / 180)
			total := 0.0
			for _, clip := range groundWeights("rifle", false, speed*cos, speed*sin) {
				if clip.weight < -1e-9 {
					t.Fatalf("speed %v angle %v: negative weight for %s", speed, angle, clip.name)
				}
				total += clip.weight
			}
			if math.Abs(total-1) > 1e-9 {
				t.Fatalf("speed %v angle %v: weights add up to %v", speed, angle, total)
			}
		}
	}
	diagonal := groundWeights("rifle", false, runClipSpeed*math.Sqrt2/2, runClipSpeed*math.Sqrt2/2)
	best := slices.MaxFunc(diagonal, func(a, b clipWeight) int { return int(math.Copysign(1, a.weight-b.weight)) })
	if best.name != "run_nw_rifle" || best.weight < 0.99 {
		t.Errorf("a diagonal run gives %+v", diagonal)
	}
}

func TestBodyTurnKeepsFeetUntilTheViewIsFar(t *testing.T) {
	var body bodyTurn
	body.step(0, 0, false)
	for i := 0; i < 64; i++ {
		if yaw, rate := body.step(30, 0, false); yaw != 0 || rate != 0 {
			t.Fatalf("a small look moved the feet: %v, %v", yaw, rate)
		}
	}
	var yaw float64
	for i := 0; i < 64; i++ {
		yaw, _ = body.step(90, 0, false)
		if math.Abs(90-yaw) > 55.001 {
			t.Fatalf("the body is %v degrees behind the view", 90-yaw)
		}
	}
	if math.Abs(90-yaw) > 10 {
		t.Errorf("the feet stopped at %v", yaw)
	}
	for i := 0; i < 64; i++ {
		yaw, _ = body.step(-170, 220, false)
	}
	if math.Abs(math.Remainder(yaw+170, 360)) > 1 {
		t.Errorf("a runner has to face the view, got %v", yaw)
	}
}

func testAG2Fields() ag2Fields {
	field := func(index int, baseType string) *resolvedField {
		return &resolvedField{path: []int{9, index}, spec: &fieldSpec{baseType: baseType}}
	}
	return ag2Fields{
		poseVersion: field(1, "int32"), poseActiveSlot: field(2, "uint32"), graphIter: field(3, "int32"), ctxIter: field(4, "int32"),
		poseSlots: field(32, "CUtlVectorEmbeddedNetworkVar"), poseDynamic: field(33, "CNetworkUtlVectorBase"),
		topoSpec:           &fieldSpec{baseType: "CUtlBinaryBlock"},
		secondarySkeletons: field(34, "CNetworkUtlVectorBase"), secondarySlots: field(35, "CNetworkUtlVectorBase"),
	}
}

func updateAt(updates []fieldUpdate, path ...int) any {
	for _, update := range updates {
		if slices.Equal(update.path, path) {
			return update.val
		}
	}
	return nil
}

func TestPoseUpdatesIterationAndSlots(t *testing.T) {
	const ak, usp = 7, 61
	f := testAG2Fields()
	writer := playerPoseWriter{pose: playerPose{clips: testClips()}}
	tick := uint32(500)
	step := func(in poseInput, weapon uint32) []fieldUpdate {
		var updates []fieldUpdate
		before := writer.slots.active
		known := len(writer.slots.shapes)
		writer.write(&updates, f, in, weapon, tick)
		if got := poseTick(writer.dynamic); got != tick {
			t.Fatalf("the values carry tick %d, want %d", got, tick)
		}
		if known > 0 && updateAt(updates, 9, 32, before, 0) != nil {
			t.Fatal("the shape of the active slot was rewritten")
		}
		var w bitWriter
		slices.SortFunc(updates, func(a, b fieldUpdate) int { return slices.Compare(a.path, b.path) })
		if err := writeEntityFields(&w, updates); err != nil {
			t.Fatal(err)
		}
		tick++
		return updates
	}
	first := step(testInput(ak), 11)
	if updateAt(first, 9, 1) != int32(poseRecipeVersion) || updateAt(first, 9, 3) != int32(1) || updateAt(first, 9, 4) != int32(1) ||
		updateAt(first, 9, 2) != uint32(0) || updateAt(first, 9, 32, 0, 0) == nil {
		t.Fatalf("incomplete first pose: %+v", first)
	}
	// Running changes the shape, but only a weapon change starts a new context.
	in := testInput(ak)
	in.forward = 180
	for i := 0; i < 40; i++ {
		if updates := step(in, 11); updateAt(updates, 9, 4) != nil {
			t.Fatal("movement changed the serialization context")
		}
	}
	if len(writer.slots.shapes) < 2 {
		t.Fatal("a new shape needs a new slot")
	}
	if updates := step(testInput(usp), 12); updateAt(updates, 9, 4) != int32(2) {
		t.Fatal("a weapon change has to start a new context")
	}
	writer.rest() // death and respawn
	if updates := step(testInput(usp), 12); updateAt(updates, 9, 4) != nil || updateAt(updates, 9, 1) != nil {
		t.Fatal("a respawn with the same weapon has to keep the context")
	}
}

func TestPoseSlotsReuseTheOldestShape(t *testing.T) {
	var slots poseSlots
	for i := 0; i < maxPoseSlots; i++ {
		if slot, fresh := slots.pick([]byte{byte(i)}); slot != i || !fresh {
			t.Fatalf("shape %d went to slot %d", i, slot)
		}
	}
	if slot, fresh := slots.pick([]byte{0}); slot != 0 || fresh {
		t.Fatal("a known shape was sent again")
	}
	if slot, fresh := slots.pick([]byte{200}); slot != 1 || !fresh || len(slots.shapes) != maxPoseSlots {
		t.Fatalf("the new shape went to slot %d", slot)
	}
}

func TestActiveWeaponJoinsTheSkeleton(t *testing.T) {
	f := testAG2Fields()
	var writer playerPoseWriter
	step := func(weapon uint32, first bool) (updates []fieldUpdate) {
		writer.writeActiveWeapon(&updates, f, weapon, first)
		return updates
	}
	if first := step(77, true); updateAt(first, 9, 34) != uint32(1) || updateAt(first, 9, 34, 0) != uint32(77) || updateAt(first, 9, 35, 0) != "active_weapon" {
		t.Fatalf("unexpected first weapon: %+v", first)
	}
	if same := step(77, false); len(same) != 0 {
		t.Fatalf("an unchanged weapon was sent again: %+v", same)
	}
	if next := step(78, false); len(next) != 1 || updateAt(next, 9, 34, 0) != uint32(78) {
		t.Fatalf("unexpected weapon change: %+v", next)
	}
	if none := step(cs2InvalidHandle, false); updateAt(none, 9, 34) != uint32(0) || updateAt(none, 9, 35) != uint32(0) {
		t.Fatalf("a dead player keeps the weapon: %+v", none)
	}
}

func TestAnimationAlgorithmEncoding(t *testing.T) {
	for encoder, want := range map[string]uint32{"": 4, "fixed8": 2} {
		var updates []fieldUpdate
		appendAlgorithm(&updates, &resolvedField{path: []int{1}, spec: &fieldSpec{encoder: encoder}}, algorithmGraph)
		if len(updates) != 1 || updates[0].val != want {
			t.Errorf("encoder %q: got %+v, want %d", encoder, updates, want)
		}
	}
	appendAlgorithm(new([]fieldUpdate), nil, algorithmGraph) // a donor without the field
}

func TestReloadIsInferredFromTheMagazine(t *testing.T) {
	frames := make([]tickFrame, 400)
	for i := range frames {
		clip := 5
		if i >= 300 {
			clip = 12
		}
		frames[i].players[3] = playerSnap{valid: true, alive: true, weaponSnap: weaponSnap{weaponDef: 61, weaponIndex: 9, weaponClip: clip}}
	}
	preparePoses(frames)
	var starts []int
	for i, frame := range frames {
		for _, action := range frame.actions {
			if action.slot == 3 && action.kind == actionReload {
				starts = append(starts, i)
			}
		}
	}
	if !slices.Equal(starts, []int{160}) {
		t.Errorf("reload starts at %v, want one before the refill at 300", starts)
	}
}

func TestAG2FieldsNeedACompleteDonor(t *testing.T) {
	if (ag2Fields{}).writable() {
		t.Error("a donor without pose fields cannot carry poses")
	}
	if !testAG2Fields().writable() {
		t.Error("a complete donor was refused")
	}
	if _, err := loadAnimClips(t.TempDir(), nil); err == nil {
		t.Error("a donor without an animation list must be reported")
	}
	if _, err := loadAnimClips(t.TempDir(), []byte("\x01\x00\x00\x00\x01\x00\x00\x00a.vnmclip\x00")); err == nil {
		t.Error("a missing game must be reported")
	}
}

func TestEncodeBinaryBlock(t *testing.T) {
	var w bitWriter
	if err := encodeFieldValue(&w, &fieldSpec{name: "m_topology", baseType: "CUtlBinaryBlock"}, []byte{0xde, 0xad, 0xbe, 0xef}); err != nil {
		t.Fatal(err)
	}
	if !bytes.Contains(w.bytes(), []byte{0xde, 0xad, 0xbe, 0xef}) {
		t.Fatalf("the block is missing from %x", w.bytes())
	}
}
