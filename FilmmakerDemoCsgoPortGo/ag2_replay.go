package main

import (
	"bufio"
	"crypto/sha256"
	"encoding/binary"
	"encoding/gob"
	"fmt"
	"math"
	"os"
	"path/filepath"

	dem5 "github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs"
	common5 "github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs/common"
	events5 "github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs/events"
)

type ag2ClipKey struct {
	wepCat    string // "rifle", "pistol", "knife", "grenade"
	moveState string // "idle", "walk", "run_fwd", "run_side", "run_back", "crouch_idle", "crouch_move", "air"
}

type ag2Frame struct {
	slotIdx uint32
	dyn     []byte
}

type ag2MotionBank struct {
	graphDefAG2    uint64
	primaryGraphID uint64
	slots          [][]byte
	slotByTopo     map[string]uint32
	clips          map[ag2ClipKey][]ag2Frame
}

type ag2PlayerState struct {
	lastKey  ag2ClipKey
	phase    int
	lastSlot uint32
	ctxIter  int32
	lastDyn  []byte
	hasInit  bool
}

type ag2Fields struct {
	poseVersion    *resolvedField
	poseActiveSlot *resolvedField
	graphIter      *resolvedField
	ctxIter        *resolvedField
	poseSlots      *resolvedField
	poseDynamic    *resolvedField
	topoIndex      int
	topoSpec       *fieldSpec
}

func resolveAG2Fields(ds *donorSchema) ag2Fields {
	out := ag2Fields{
		poseVersion:    optResFrom(ds, "CCSPlayerPawn", "CBodyComponent.m_nSerializePoseRecipeVersionAG2"),
		poseActiveSlot: optResFrom(ds, "CCSPlayerPawn", "CBodyComponent.m_nSerializePoseRecipeAG2ActiveSlot"),
		graphIter:      optResFrom(ds, "CCSPlayerPawn", "CBodyComponent.m_nServerGraphInstanceIteration"),
		ctxIter:        optResFrom(ds, "CCSPlayerPawn", "CBodyComponent.m_nServerSerializationContextIteration"),
		poseSlots:      optResFrom(ds, "CCSPlayerPawn", "CBodyComponent.m_SerializePoseRecipeAG2Slots"),
		poseDynamic:    optResFrom(ds, "CCSPlayerPawn", "CBodyComponent.m_SerializePoseRecipeAG2Dynamic"),
	}
	if out.poseSlots != nil && out.poseSlots.spec.subSerName != "" {
		slotSer := ds.serializers[serKey{name: out.poseSlots.spec.subSerName, ver: out.poseSlots.spec.subSerVer}]
		if slotSer == nil {
			slotSer = ds.latestSer[out.poseSlots.spec.subSerName]
		}
		if slotSer != nil {
			if idx, ok := slotSer.byName["m_topology"]; ok {
				out.topoIndex = idx
				out.topoSpec = slotSer.fields[idx]
			}
		}
	}
	return out
}

func optResFrom(ds *donorSchema, cls, path string) *resolvedField {
	rf, _ := ds.resolve(cls, path)
	return rf
}

func equipTypeToCat5(t common5.EquipmentType) string {
	switch t {
	case common5.EqKnife, common5.EqZeus, common5.EqBomb:
		return "knife"
	case common5.EqDeagle, common5.EqUSP, common5.EqP2000, common5.EqGlock,
		common5.EqP250, common5.EqFiveSeven, common5.EqTec9, common5.EqCZ,
		common5.EqDualBerettas, common5.EqRevolver:
		return "pistol"
	case common5.EqSmoke, common5.EqFlash, common5.EqHE, common5.EqMolotov,
		common5.EqIncendiary, common5.EqDecoy:
		return "grenade"
	default:
		return "rifle"
	}
}

func weaponClassToCat(cls string) string {
	switch cls {
	case "CKnife", "CWeaponTaser", "CC4":
		return "knife"
	case "CDEagle", "CWeaponUSPSilencer", "CWeaponHKP2000", "CWeaponGlock",
		"CWeaponP250", "CWeaponFiveSeven", "CWeaponTec9", "CWeaponCZ75a", "CWeaponElite":
		return "pistol"
	case "CSmokeGrenade", "CFlashbang", "CHEGrenade", "CMolotovGrenade",
		"CIncendiaryGrenade", "CDecoyGrenade":
		return "grenade"
	default:
		return "rifle"
	}
}

func classifyMoveState(vx, vy, yawDeg, duckAmount float64, onGround bool) string {
	if !onGround {
		return "air"
	}
	spd := math.Hypot(vx, vy)
	if duckAmount > 0.35 {
		if spd < 20 {
			return "crouch_idle"
		}
		return "crouch_move"
	}
	if spd < 20 {
		return "idle"
	}
	if spd < 145 {
		return "walk"
	}
	moveAngle := math.Atan2(vy, vx) * 180.0 / math.Pi
	rel := math.Remainder(moveAngle-yawDeg, 360.0)
	absRel := math.Abs(rel)
	if absRel <= 55 {
		return "run_fwd"
	}
	if absRel >= 125 {
		return "run_back"
	}
	return "run_side"
}

func extractAG2BankWithFallback(primaryDonor, cs2Dir string) *ag2MotionBank {
	if bank := extractDonorAG2Bank(primaryDonor); len(bank.slots) > 0 && len(bank.clips) > 0 {
		return bank
	}
	for _, cand := range donorCandidatePaths(cs2Dir) {
		if cand == primaryDonor {
			continue
		}
		if bank := extractDonorAG2Bank(cand); len(bank.slots) > 0 && len(bank.clips) > 0 {
			return bank
		}
	}
	return &ag2MotionBank{
		graphDefAG2:    9785864542908430973,
		primaryGraphID: 9785864542908430973,
		slotByTopo:     make(map[string]uint32),
		clips:          make(map[ag2ClipKey][]ag2Frame),
	}
}

const ag2CacheVersion = 1

type ag2CacheFrame struct {
	SlotIdx uint32
	Dyn     []byte
}

type ag2CacheClip struct {
	WepCat    string
	MoveState string
	Frames    []ag2CacheFrame
}

type ag2CacheData struct {
	Version        int
	GraphDefAG2    uint64
	PrimaryGraphID uint64
	Slots          [][]byte
	Clips          []ag2CacheClip
}

var ag2TopoKeys [64]string

func init() {
	for i := range ag2TopoKeys {
		ag2TopoKeys[i] = fmt.Sprintf("CBodyComponent.m_SerializePoseRecipeAG2Slots.%04d.m_topology", i)
	}
}

func ag2CacheDir() string {
	return filepath.Join(os.TempDir(), "source_mvm_csgoport_cache")
}

func ag2CacheFilePath(donorPath string) string {
	st, err := os.Stat(donorPath)
	if err != nil {
		return ""
	}
	absPath, err := filepath.Abs(donorPath)
	if err != nil {
		absPath = donorPath
	}
	key := fmt.Sprintf("ag2_v%d|%s|%d|%d", ag2CacheVersion, absPath, st.Size(), st.ModTime().UnixNano())
	sum := sha256.Sum256([]byte(key))
	return filepath.Join(ag2CacheDir(), fmt.Sprintf("ag2_%x.gob", sum[:12]))
}

func loadAG2Cache(cachePath string) *ag2MotionBank {
	if cachePath == "" {
		return nil
	}
	f, err := os.Open(cachePath)
	if err != nil {
		return nil
	}
	defer f.Close()
	var data ag2CacheData
	if err := gob.NewDecoder(bufio.NewReaderSize(f, 64*1024)).Decode(&data); err != nil {
		return nil
	}
	if data.Version != ag2CacheVersion || len(data.Slots) == 0 || len(data.Clips) == 0 {
		return nil
	}
	bank := &ag2MotionBank{
		graphDefAG2:    data.GraphDefAG2,
		primaryGraphID: data.PrimaryGraphID,
		slots:          data.Slots,
		slotByTopo:     make(map[string]uint32, len(data.Slots)),
		clips:          make(map[ag2ClipKey][]ag2Frame, len(data.Clips)),
	}
	for i, topo := range data.Slots {
		bank.slotByTopo[string(topo)] = uint32(i)
	}
	for _, clip := range data.Clips {
		frames := make([]ag2Frame, len(clip.Frames))
		for i, fr := range clip.Frames {
			frames[i] = ag2Frame{slotIdx: fr.SlotIdx, dyn: fr.Dyn}
		}
		bank.clips[ag2ClipKey{wepCat: clip.WepCat, moveState: clip.MoveState}] = frames
	}
	return bank
}

func saveAG2Cache(cachePath string, bank *ag2MotionBank) {
	if cachePath == "" || bank == nil || len(bank.slots) == 0 || len(bank.clips) == 0 {
		return
	}
	dir := filepath.Dir(cachePath)
	if err := os.MkdirAll(dir, 0755); err != nil {
		return
	}
	data := ag2CacheData{
		Version:        ag2CacheVersion,
		GraphDefAG2:    bank.graphDefAG2,
		PrimaryGraphID: bank.primaryGraphID,
		Slots:          bank.slots,
		Clips:          make([]ag2CacheClip, 0, len(bank.clips)),
	}
	for k, frames := range bank.clips {
		cf := make([]ag2CacheFrame, len(frames))
		for i, fr := range frames {
			cf[i] = ag2CacheFrame{SlotIdx: fr.slotIdx, Dyn: fr.dyn}
		}
		data.Clips = append(data.Clips, ag2CacheClip{
			WepCat:    k.wepCat,
			MoveState: k.moveState,
			Frames:    cf,
		})
	}
	tmp, err := os.CreateTemp(dir, "ag2_*.tmp")
	if err != nil {
		return
	}
	tmpName := tmp.Name()
	bw := bufio.NewWriterSize(tmp, 64*1024)
	encErr := gob.NewEncoder(bw).Encode(&data)
	flushErr := bw.Flush()
	closeErr := tmp.Close()
	if encErr != nil || flushErr != nil || closeErr != nil {
		_ = os.Remove(tmpName)
		return
	}
	if err := os.Rename(tmpName, cachePath); err != nil {
		_ = os.Remove(cachePath)
		if err := os.Rename(tmpName, cachePath); err != nil {
			_ = os.Remove(tmpName)
		}
	}
}

func extractDonorAG2Bank(donorPath string) *ag2MotionBank {
	bank := &ag2MotionBank{
		graphDefAG2:    9785864542908430973,
		primaryGraphID: 9785864542908430973,
		slotByTopo:     make(map[string]uint32),
		clips:          make(map[ag2ClipKey][]ag2Frame),
	}
	if donorPath == "" {
		return bank
	}
	cachePath := ag2CacheFilePath(donorPath)
	if cached := loadAG2Cache(cachePath); cached != nil {
		return cached
	}

	f, err := os.Open(donorPath)
	if err != nil {
		return bank
	}
	defer f.Close()

	defer func() {
		_ = recover()
	}()

	cfg := dem5.DefaultParserConfig
	cfg.DisableMimicSource1Events = true
	cfg.IgnoreErrBombsiteIndexNotFound = true
	p := dem5.NewParserWithConfig(bufio.NewReaderSize(f, 256*1024), cfg)
	defer p.Close()

	type activeRec struct {
		key    ag2ClipKey
		frames []ag2Frame
	}
	recByEnt := map[int]*activeRec{}
	prevPos := map[int][2]float64{}
	const maxFramesPerClip = 40
	const maxScanTicks = 22000

	commitRec := func(r *activeRec) {
		if r == nil || len(r.frames) == 0 {
			return
		}
		cur := bank.clips[r.key]
		if len(r.frames) > len(cur) {
			bank.clips[r.key] = append([]ag2Frame(nil), r.frames...)
		}
	}

	addSlot := func(topo []byte) uint32 {
		k := string(topo)
		if idx, ok := bank.slotByTopo[k]; ok {
			return idx
		}
		idx := uint32(len(bank.slots))
		cp := make([]byte, len(topo))
		copy(cp, topo)
		bank.slots = append(bank.slots, cp)
		bank.slotByTopo[k] = idx
		return idx
	}

	ticks := 0
	done := false
	p.RegisterEventHandler(func(e events5.FrameDone) {
		if done {
			return
		}
		ticks++
		if ticks > maxScanTicks {
			done = true
			return
		}
		gs := p.GameState()
		for _, pl := range gs.Participants().Playing() {
			if pl == nil || !pl.IsAlive() {
				continue
			}
			ent := pl.PlayerPawnEntity()
			if ent == nil {
				continue
			}
			if gp := ent.Property("CBodyComponent.m_hGraphDefinitionAG2"); gp != nil {
				if gh := gp.Value().UInt64(); gh != 0 {
					bank.graphDefAG2 = gh
				}
			}
			if pg := ent.Property("CBodyComponent.m_primaryGraphId"); pg != nil {
				if pgh := pg.Value().UInt64(); pgh != 0 {
					bank.primaryGraphID = pgh
				}
			}

			pos := pl.Position()
			pp, hasPrev := prevPos[ent.ID()]
			prevPos[ent.ID()] = [2]float64{pos.X, pos.Y}
			if !hasPrev {
				continue
			}

			flags := uint64(1)
			if fp := ent.Property("m_fFlags"); fp != nil {
				flags = fp.Value().UInt64()
			}
			duckAmt := 0.0
			if dp := ent.Property("m_pMovementServices.m_flDuckAmount"); dp != nil {
				duckAmt = float64(dp.Value().Float())
			}
			vx := (pos.X - pp[0]) * 64.0
			vy := (pos.Y - pp[1]) * 64.0
			ms := classifyMoveState(vx, vy, float64(pl.ViewDirectionX()), duckAmt, (flags&1) != 0)
			wc := "rifle"
			if aw := pl.ActiveWeapon(); aw != nil {
				wc = equipTypeToCat5(aw.Type)
			}
			key := ag2ClipKey{wepCat: wc, moveState: ms}

			if len(bank.clips[key]) >= maxFramesPerClip {
				if r := recByEnt[ent.ID()]; r != nil {
					commitRec(r)
					delete(recByEnt, ent.ID())
				}
				continue
			}

			slotPr := ent.Property("CBodyComponent.m_nSerializePoseRecipeAG2ActiveSlot")
			dynPr := ent.Property("CBodyComponent.m_SerializePoseRecipeAG2Dynamic")
			if slotPr == nil || dynPr == nil {
				continue
			}
			donorSlot := slotPr.Value().UInt64()
			var topoKey string
			if donorSlot < uint64(len(ag2TopoKeys)) {
				topoKey = ag2TopoKeys[donorSlot]
			} else {
				topoKey = fmt.Sprintf("CBodyComponent.m_SerializePoseRecipeAG2Slots.%04d.m_topology", donorSlot)
			}
			topoPr := ent.Property(topoKey)
			if topoPr == nil {
				continue
			}
			topo, _ := topoPr.Value().Any.([]byte)
			dynSlice, _ := dynPr.Value().Any.([]any)
			if len(topo) == 0 || len(dynSlice) < 4 {
				continue
			}

			r := recByEnt[ent.ID()]
			if r == nil || r.key != key {
				commitRec(r)
				r = &activeRec{key: key}
				recByEnt[ent.ID()] = r
			}
			if _, exists := bank.slotByTopo[string(topo)]; !exists && len(bank.slots) >= 60 {
				continue
			}
			dyn := make([]byte, len(dynSlice))
			for i, b := range dynSlice {
				dyn[i] = byte(toUint64(b))
			}
			sIdx := addSlot(topo)
			r.frames = append(r.frames, ag2Frame{slotIdx: sIdx, dyn: dyn})
			if len(r.frames) >= maxFramesPerClip {
				commitRec(r)
				delete(recByEnt, ent.ID())
			}
		}

		if ticks >= 6000 && len(bank.clips) >= 16 {
			done = true
		}
	})

	for !done {
		ok, err := p.ParseNextFrame()
		if !ok || err != nil {
			break
		}
	}
	for _, r := range recByEnt {
		commitRec(r)
	}
	saveAG2Cache(cachePath, bank)
	return bank
}

func (b *ag2MotionBank) lookupClip(wepCat, moveState string) []ag2Frame {
	if b == nil || len(b.clips) == 0 {
		return nil
	}
	if c := b.clips[ag2ClipKey{wepCat, moveState}]; len(c) > 0 {
		return c
	}
	moveFallbacks := map[string][]string{
		"run_back":    {"run_fwd", "run_side", "walk", "idle"},
		"run_side":    {"run_fwd", "walk", "idle"},
		"run_fwd":     {"walk", "run_side", "idle"},
		"walk":        {"run_fwd", "idle"},
		"crouch_move": {"crouch_idle", "walk", "idle"},
		"crouch_idle": {"crouch_move", "idle"},
		"air":         {"run_fwd", "idle"},
		"idle":        {"walk", "run_fwd"},
	}
	for _, mf := range moveFallbacks[moveState] {
		if c := b.clips[ag2ClipKey{wepCat, mf}]; len(c) > 0 {
			return c
		}
	}
	for _, wc := range []string{"rifle", "pistol", "knife", "grenade"} {
		if c := b.clips[ag2ClipKey{wc, moveState}]; len(c) > 0 {
			return c
		}
	}
	for _, c := range b.clips {
		if len(c) > 0 {
			return c
		}
	}
	return nil
}

func (b *ag2MotionBank) nextPose(st *ag2PlayerState, ps playerSnap, srvTick uint32) (uint32, []byte, bool) {
	if b == nil || len(b.slots) == 0 {
		return 0, nil, false
	}
	wc := weaponClassToCat(ps.weaponClass)
	ms := classifyMoveState(float64(ps.vx), float64(ps.vy), float64(ps.yaw), float64(ps.duckAmount), !ps.airborne)
	key := ag2ClipKey{wepCat: wc, moveState: ms}
	clip := b.lookupClip(wc, ms)
	if len(clip) == 0 {
		return 0, nil, false
	}
	if !st.hasInit || st.lastKey != key {
		st.lastKey = key
		st.phase = 0
		st.hasInit = true
	} else {
		st.phase = (st.phase + 1) % len(clip)
	}
	fr := clip[st.phase]
	dyn := make([]byte, len(fr.dyn))
	copy(dyn, fr.dyn)
	if len(dyn) >= 4 {
		binary.LittleEndian.PutUint32(dyn[0:4], srvTick)
	}
	return fr.slotIdx, dyn, true
}

func appendAG2DynBytes(updates *[]fieldUpdate, field *resolvedField, current, previous []byte) {
	if field == nil || len(current) == 0 {
		return
	}
	lengthChanged := previous == nil || len(current) != len(previous)
	if lengthChanged {
		*updates = append(*updates, fieldUpdate{path: field.path, spec: field.spec, val: uint32(len(current))})
	}
	byteSpec := &fieldSpec{baseType: "uint8", encoder: field.spec.encoder}
	for i, b := range current {
		if lengthChanged || b != previous[i] {
			path := append(append([]int{}, field.path...), i)
			*updates = append(*updates, fieldUpdate{path: path, spec: byteSpec, val: uint32(b)})
		}
	}
}

func appendAG2PoseSpawn(updates *[]fieldUpdate, f ag2Fields, bank *ag2MotionBank, st *ag2PlayerState, ps playerSnap, srvTick uint32) {
	if bank == nil || len(bank.slots) == 0 || f.poseSlots == nil || f.topoSpec == nil {
		return
	}
	if f.poseVersion != nil {
		*updates = append(*updates, fieldUpdate{path: f.poseVersion.path, spec: f.poseVersion.spec, val: int32(2)})
	}
	if f.graphIter != nil {
		*updates = append(*updates, fieldUpdate{path: f.graphIter.path, spec: f.graphIter.spec, val: int32(1)})
	}
	*updates = append(*updates, fieldUpdate{path: f.poseSlots.path, spec: f.poseSlots.spec, val: uint32(len(bank.slots))})
	for i, topo := range bank.slots {
		path := append(append([]int{}, f.poseSlots.path...), i, f.topoIndex)
		*updates = append(*updates, fieldUpdate{path: path, spec: f.topoSpec, val: topo})
	}
	slotIdx, dyn, ok := bank.nextPose(st, ps, srvTick)
	if !ok {
		return
	}
	st.lastSlot = slotIdx
	st.ctxIter = 1
	st.lastDyn = dyn
	if f.ctxIter != nil {
		*updates = append(*updates, fieldUpdate{path: f.ctxIter.path, spec: f.ctxIter.spec, val: st.ctxIter})
	}
	if f.poseActiveSlot != nil {
		*updates = append(*updates, fieldUpdate{path: f.poseActiveSlot.path, spec: f.poseActiveSlot.spec, val: uint32(slotIdx)})
	}
	appendAG2DynBytes(updates, f.poseDynamic, dyn, nil)
}

func appendAG2PoseDelta(updates *[]fieldUpdate, f ag2Fields, bank *ag2MotionBank, st *ag2PlayerState, ps playerSnap, srvTick uint32) {
	if bank == nil || len(bank.slots) == 0 || !ps.alive {
		return
	}
	slotIdx, dyn, ok := bank.nextPose(st, ps, srvTick)
	if !ok {
		return
	}
	if slotIdx != st.lastSlot {
		st.lastSlot = slotIdx
		st.ctxIter++
		if f.poseActiveSlot != nil {
			*updates = append(*updates, fieldUpdate{path: f.poseActiveSlot.path, spec: f.poseActiveSlot.spec, val: uint32(slotIdx)})
		}
		if f.ctxIter != nil {
			*updates = append(*updates, fieldUpdate{path: f.ctxIter.path, spec: f.ctxIter.spec, val: st.ctxIter})
		}
	}
	appendAG2DynBytes(updates, f.poseDynamic, dyn, st.lastDyn)
	st.lastDyn = dyn
}
