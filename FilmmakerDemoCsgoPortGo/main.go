package main

import (
	"bufio"
	"bytes"
	"encoding/binary"
	"flag"
	"fmt"
	"hash/crc32"
	"io"
	"math"
	"os"
	"slices"
	"sort"
	"strconv"
	"strings"
	"time"

	"github.com/golang/snappy"
	"google.golang.org/protobuf/encoding/protowire"
	"google.golang.org/protobuf/proto"

	dem3 "github.com/markus-wa/demoinfocs-golang/v3/pkg/demoinfocs"
	common3 "github.com/markus-wa/demoinfocs-golang/v3/pkg/demoinfocs/common"
	events3 "github.com/markus-wa/demoinfocs-golang/v3/pkg/demoinfocs/events"
	msg3 "github.com/markus-wa/demoinfocs-golang/v3/pkg/demoinfocs/msg"
	st3 "github.com/markus-wa/demoinfocs-golang/v3/pkg/demoinfocs/sendtables"

	dem5 "github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs"
	events5 "github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs/events"
	msg "github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs/msg"
)

const (
	cellSize1024     = 1024.0
	maxCoordInt      = 16384.0
	cs2InvalidHandle = uint32(0xFFFFFF)
)

func makeEHandle(entIdx, serial int32) uint32 {
	return (uint32(serial) << 14) | (uint32(entIdx) & 0x3FFF)
}

// CS2 14175+ encodes CNetworkOriginCellCoordQuantizedVector with 1024-unit cells (0..31)
// ZigZag-encoded (cell << 1), so both CS2 (signed ZigZag * 1024) and demoinfocs v5
// (unsigned * 512) decode the exact same world coordinate!
func worldToCellVec(coord float64) (uint32, float32) {
	shifted := coord + maxCoordInt
	if shifted < 0 {
		shifted = 0
	}
	cell := math.Floor(shifted / cellSize1024)
	if cell < 0 {
		cell = 0
	}
	if cell > 31 {
		cell = 31
	}
	vec := shifted - cell*cellSize1024
	if vec < 0 {
		vec = 0
	}
	if vec > 1023.9375 {
		vec = 1023.9375
	}
	return uint32(cell) << 1, float32(vec)
}

type fieldUpdate struct {
	path []int
	spec *fieldSpec
	val  any
}

func comparePaths(a, b []int) int {
	n := len(a)
	if len(b) < n {
		n = len(b)
	}
	for i := 0; i < n; i++ {
		if a[i] != b[i] {
			if a[i] < b[i] {
				return -1
			}
			return 1
		}
	}
	if len(a) < len(b) {
		return -1
	}
	if len(a) > len(b) {
		return 1
	}
	return 0
}

func writeEntityFields(w *bitWriter, updates []fieldUpdate) error {
	sort.SliceStable(updates, func(i, j int) bool {
		return comparePaths(updates[i].path, updates[j].path) < 0
	})
	// Deduplicate identical paths (keep last)
	dedup := updates[:0]
	for _, u := range updates {
		if len(dedup) > 0 && comparePaths(dedup[len(dedup)-1].path, u.path) == 0 {
			dedup[len(dedup)-1] = u
		} else {
			dedup = append(dedup, u)
		}
	}

	// Source 2 PacketEntities encodes ALL field paths first (ending with FieldPathEncodeFinish),
	// followed by ALL field values in the exact same order.
	cur := make([]int, 1, 8)
	cur[0] = -1
	for _, u := range dedup {
		if err := w.writeFieldPathTransition(&cur, u.path); err != nil {
			return err
		}
	}
	w.writeFPOp(opFieldPathEncodeFinish)
	for _, u := range dedup {
		if err := encodeFieldValue(w, u.spec, u.val); err != nil {
			return err
		}
	}
	return nil
}

type entityOp struct {
	index      int32
	cmd        uint32 // 0=update, 2=create, 3=delete
	classID    int32
	serial     int32
	spawnGroup uint32
	updates    []fieldUpdate
}

func buildPacketEntities(ds *donorSchema, ops []entityOp, maxEntries int32, isDelta bool, deltaFrom int32, serverTick int32, spawnGroupSequence uint32) (*msg.CSVCMsg_PacketEntities, error) {
	sort.SliceStable(ops, func(i, j int) bool { return ops[i].index < ops[j].index })
	// CS2 packet indices are strictly increasing. Inventory and equip transitions
	// can both update a weapon on the same tick, so emit a single combined delta.
	combined := ops[:0]
	for _, op := range ops {
		if len(combined) == 0 || combined[len(combined)-1].index != op.index {
			combined = append(combined, op)
			continue
		}
		prior := &combined[len(combined)-1]
		if op.cmd == 0 && prior.cmd != 3 {
			prior.updates = append(prior.updates, op.updates...)
		} else if op.cmd != 0 {
			*prior = op
		}
	}
	ops = combined
	var w bitWriter
	var serEnts []byte
	prevIdx := int32(-1)
	for _, op := range ops {
		delta := uint32(op.index - prevIdx - 1)
		w.writeUBitVar(delta)
		prevIdx = op.index
		w.writeBits(uint64(op.cmd), 2)
		switch op.cmd {
		case 2: // Create
			w.writeBits(uint64(op.classID), ds.classIDBits)
			w.writeBits(uint64(op.serial), 17)
			w.writeVarUint32(op.spawnGroup)
			b0 := w.bitLen()
			if err := writeEntityFields(&w, op.updates); err != nil {
				return nil, fmt.Errorf("create ent %d: %w", op.index, err)
			}
			serEnts = protowire.AppendVarint(serEnts, uint64(w.bitLen()-b0))
		case 0: // Update
			b0 := w.bitLen()
			if err := writeEntityFields(&w, op.updates); err != nil {
				return nil, fmt.Errorf("update ent %d: %w", op.index, err)
			}
			serEnts = protowire.AppendVarint(serEnts, uint64(w.bitLen()-b0))
		case 3: // Delete (no field data -> no entry in SerializedEntities)
		}
	}
	updCount := int32(len(ops))
	baseline := int32(0)
	updBase := false
	sgHandle := uint32(1)
	lastCmd := uint32(0)
	srvTickU32 := uint32(serverTick)
	zeroI32 := int32(0)
	zeroU32 := uint32(0)
	pe := &msg.CSVCMsg_PacketEntities{
		MaxEntries:                    &maxEntries,
		UpdatedEntries:                &updCount,
		LegacyIsDelta:                 &isDelta,
		UpdateBaseline:                &updBase,
		Baseline:                      &baseline,
		EntityData:                    w.bytes(),
		ActiveSpawngroupHandle:        &sgHandle,
		MaxSpawngroupCreationsequence: &spawnGroupSequence,
		LastCmdNumberExecuted:         &lastCmd,
		ServerTick:                    &srvTickU32,
		SerializedEntities:            serEnts,
		NonTransmittedEntities: &msg.CSVCMsg_PacketEntitiesNonTransmittedEntitiesT{
			HeaderCount: &zeroI32,
			Data:        []byte{},
		},
		CqStarvedCommandTicks:   &zeroU32,
		CqDiscardedCommandTicks: &zeroU32,
	}
	if isDelta {
		pe.DeltaFrom = &deltaFrom
	}
	return pe, nil
}

// ---- Captured CS:GO match data ----

type playerMeta struct {
	slot      int // 0..9
	steamID   uint64
	name      string
	team      int // 2=T, 3=CT
	avatarRGB []byte
}

type playerSnap struct {
	valid      bool
	alive      bool
	team       int
	x, y, z    float64
	pitch, yaw float32
	bodyYaw    float32 // where the feet point; the source demo records only the view
	turnRate   float32 // of the body on the spot, in degrees per second
	vx, vy, vz float32
	landIn     float32 // seconds until an airborne player lands, or -1
	health     int
	armor      int
	helmet     bool
	defuser    bool
	defusing   bool
	duckAmount float32
	viewHeight float32
	flashTime  float32
	flashAlpha float32
	ducked     bool
	ducking    bool
	scoped     bool
	walking    bool
	shotsFired int32
	recoilKick recoilSnap
	cameraZoom cameraZoom
	airborne   bool
	flags      uint32
	weaponSnap
	inventory []weaponSnap
	kills     int
	deaths    int
	assists   int
	score     int
	mvps      int
	money     int
}

type weaponSnap struct {
	weaponClass  string
	weaponDef    int
	weaponClip   int
	weaponIndex  int32
	weaponSerial int32
	weaponRecoil float32
	weaponItem   weaponItem
	grenade      grenadeState
}

type projSnap struct {
	id         int
	className  string
	owner      int
	x, y, z    float64
	vx, vy, vz float32
	incendiary bool
	fire       []firePatch
}

type droppedWeapon struct {
	index, serial    int32
	class            string
	definition, clip int
	item             weaponItem
	origin           [3]float64
	angles           [3]float32
}

func (weapon droppedWeapon) equal(other droppedWeapon) bool {
	return weapon.index == other.index && weapon.serial == other.serial && weapon.class == other.class &&
		weapon.definition == other.definition && weapon.clip == other.clip && weapon.item.equal(other.item) &&
		weapon.origin == other.origin && weapon.angles == other.angles
}

type capturedEvent struct {
	name string
	keys map[string]any
}

type fireBulletEvent struct {
	slot         int
	sourcePlayer uint32
	x, y, z      float32
	pitch        float32
	yaw          float32
	weaponID     uint32
	weaponIndex  int32
	weaponSerial int32
	clip         uint32
	recoil       float32
	mode         uint32
	seed         uint32
	inaccuracy   float32
	spread       float32
	recorded     bool
	silenced     bool
	scoped       bool
	airborne     bool
	impact       *[3]float32
}

func (shot fireBulletEvent) attackType() uint32 {
	// Suppressed and burst fire also use the alternate weapon mode, but
	// only the R8's alternate shot uses the secondary-attack animation.
	const revolverDefinition = 64
	if shot.weaponID == revolverDefinition && shot.mode != 0 {
		return 1
	}
	return 0
}

type weaponItem struct {
	weaponItemIdentity
	attributes []weaponAttribute
}

type weaponItemIdentity struct {
	ownerLow, ownerHigh        uint32
	account, itemLow, itemHigh uint32
	quality                    int32
	name                       string
	paintKit, seed, statTrak   int32
	wear                       float32
}

type weaponAttribute struct {
	definition               uint32
	raw, initial, refundable uint32
	setBonus                 bool
}

func (item weaponItem) equal(other weaponItem) bool {
	return item.weaponItemIdentity == other.weaponItemIdentity && slices.Equal(item.attributes, other.attributes)
}

func (item weaponItem) recordedPaintKit() int32 {
	for _, attribute := range item.attributes {
		if attribute.definition == 6 {
			return int32(math.Float32frombits(attribute.raw))
		}
	}
	return item.paintKit
}

type cameraZoom struct {
	fov, start       uint32
	changeTime, rate float32
}

type grenadeState struct {
	held, pin, redraw   bool
	throwTime, strength float32
}

func readGrenadeState(entity st3.Entity) grenadeState {
	held, _ := entity.PropertyValue("m_bIsHeldByPlayer")
	pin, _ := entity.PropertyValue("m_bPinPulled")
	redraw, _ := entity.PropertyValue("m_bRedraw")
	throwTime, _ := entity.PropertyValue("m_fThrowTime")
	strength, _ := entity.PropertyValue("m_flThrowStrength")
	return grenadeState{held.IntVal != 0, pin.IntVal != 0, redraw.IntVal != 0, throwTime.FloatVal, strength.FloatVal}
}

func (g grenadeState) animation() uint32 {
	const (
		grenadePinPull = 200
		grenadeThrow   = 202
	)
	if g.throwTime > 0 || g.redraw {
		return grenadeThrow
	}
	if g.pin {
		return grenadePinPull
	}
	return 0
}

func readCameraZoom(entity st3.Entity) cameraZoom {
	fov, _ := entity.PropertyValue("m_iFOV")
	start, hasStart := entity.PropertyValue("m_iFOVStart")
	changed, _ := entity.PropertyValue("m_flFOVTime")
	rate, _ := entity.PropertyValue("localdata.m_Local.m_flFOVRate")
	if !hasStart || start.IntVal == 0 {
		start.IntVal = 90
	}
	return cameraZoom{uint32(fov.IntVal), uint32(start.IntVal), changed.FloatVal, rate.FloatVal}
}

type weaponEntityKey struct {
	id, serial int
}

func readWeaponItem(entity st3.Entity, cache map[weaponEntityKey]weaponItem) weaponItem {
	key := weaponEntityKey{id: entity.ID(), serial: entity.SerialNum()}
	if cache != nil {
		if cached, ok := cache[key]; ok {
			return cached
		}
	}
	read := func(path string) st3.PropertyValue {
		value, _ := entity.PropertyValue(path)
		return value
	}
	const item = "m_AttributeManager.m_Item."
	statTrak, hasStatTrak := entity.PropertyValue("m_nFallbackStatTrak")
	if !hasStatTrak {
		statTrak.IntVal = -1
	}
	result := weaponItem{weaponItemIdentity: weaponItemIdentity{
		ownerLow:  uint32(read("m_OriginalOwnerXuidLow").IntVal),
		ownerHigh: uint32(read("m_OriginalOwnerXuidHigh").IntVal),
		account:   uint32(read(item + "m_iAccountID").IntVal),
		itemLow:   uint32(read(item + "m_iItemIDLow").IntVal),
		itemHigh:  uint32(read(item + "m_iItemIDHigh").IntVal),
		quality:   int32(read(item + "m_iEntityQuality").IntVal),
		name:      read(item + "m_szCustomName").StringVal,
		paintKit:  int32(read("m_nFallbackPaintKit").IntVal),
		seed:      int32(read("m_nFallbackSeed").IntVal),
		statTrak:  int32(statTrak.IntVal),
		wear:      read("m_flFallbackWear").FloatVal,
	}}
	// Demo attributes are authoritative. Older recordings can carry additional
	// paint, sticker, or wear attributes in either of the other replicated lists.
	seen := make(map[uint32]bool)
	for _, list := range [...]string{
		item + "m_NetworkedDynamicAttributesForDemos.m_Attributes.",
		item + "m_NetworkedDynamicAttributes.m_Attributes.",
		item + "m_AttributeList.m_Attributes.",
	} {
		count := read(list + "lengthproxy.lengthprop32").IntVal
		for i := 0; i < min(count, 32); i++ {
			prefix := fmt.Sprintf("%s%03d.", list, i)
			definition := read(prefix + "m_iAttributeDefinitionIndex").IntVal
			if definition <= 0 || seen[uint32(definition)] {
				continue
			}
			current, recorded := entity.PropertyValue(prefix + "m_iRawValue32")
			if !recorded {
				continue
			}
			initial, hasInitial := entity.PropertyValue(prefix + "m_iRawInitialValue32")
			if !hasInitial {
				initial = current
			}
			seen[uint32(definition)] = true
			result.attributes = append(result.attributes, weaponAttribute{
				definition: uint32(definition),
				raw:        uint32(current.IntVal),
				initial:    uint32(initial.IntVal),
				refundable: uint32(read(prefix + "m_nRefundableCurrency").IntVal),
				setBonus:   read(prefix+"m_bSetBonus").IntVal != 0,
			})
		}
	}
	if cache != nil {
		cache[key] = result
	}
	return result
}

func readWeaponSnap(weapon *common3.Equipment, team common3.Team, classes map[string]int32, itemCache map[weaponEntityKey]weaponItem) weaponSnap {
	if weapon == nil || weapon.Entity == nil {
		return weaponSnap{}
	}
	class, definition := recordedWeaponDefinition(weapon, team, classes)
	entity := weapon.Entity
	result := weaponSnap{
		weaponClass: class, weaponDef: definition, weaponClip: max(weapon.AmmoInMagazine(), 0),
		// Keep slots below 401 reserved for players, map entities and projectiles.
		weaponIndex: 401 + int32(entity.ID()), weaponSerial: 1 + int32(entity.SerialNum()),
		weaponItem: readWeaponItem(entity, itemCache),
	}
	if weapon.Class() == common3.EqClassGrenade {
		result.grenade = readGrenadeState(entity)
	}
	result.weaponRecoil = readWeaponRecoil(entity)
	return result
}

func readWeaponRecoil(entity st3.Entity) float32 {
	if recoil, ok := entity.PropertyValue("m_flRecoilIndex"); ok {
		return recoil.FloatVal
	}
	recoil, _ := entity.PropertyValue("m_iRecoilIndex")
	return float32(recoil.IntVal)
}

type deathSnap struct {
	origin   [3]float32
	force    [3]float32
	velocity [3]float32
	weapon   string
	headshot bool
}

type tickFrame struct {
	srcTick        int
	roundNum       int
	tScore         int
	ctScore        int
	roundTime      int32
	freeze         bool
	bombPlanted    bool
	players        [10]playerSnap
	projectiles    []projSnap
	detonations    []grenadeDetonation
	smokeExpired   []int
	droppedWeapons []droppedWeapon
	events         []capturedEvent
	bullets        []fireBulletEvent
	knifeAttacks   []knifeAttack
	actions        []playerAction
	blood          []impactEffect
	deaths         map[int]deathSnap
}

func murmurHash2(s string, seed uint32) uint32 {
	const m uint32 = 0x5bd1e995
	const r uint32 = 24
	data := []byte(s)
	h := seed ^ uint32(len(data))
	i := 0
	for len(data)-i >= 4 {
		k := uint32(data[i]) | uint32(data[i+1])<<8 | uint32(data[i+2])<<16 | uint32(data[i+3])<<24
		k *= m
		k ^= k >> r
		k *= m
		h *= m
		h ^= k
		i += 4
	}
	switch len(data) - i {
	case 3:
		h ^= uint32(data[i+2]) << 16
		fallthrough
	case 2:
		h ^= uint32(data[i+1]) << 8
		fallthrough
	case 1:
		h ^= uint32(data[i])
		h *= m
	}
	h ^= h >> 13
	h *= m
	h ^= h >> 15
	return h
}

func weaponSubclassID(defIdx int) uint32 {
	if defIdx <= 0 {
		defIdx = 42 // CT knife fallback
	}
	return murmurHash2(fmt.Sprintf("%d", defIdx), 0x31415926)
}

func knifeModel(definition int) string {
	var name string
	switch definition {
	case 42:
		name = "default_ct"
	case 59:
		name = "default_t"
	case 500:
		name = "bayonet"
	case 505:
		name = "flip"
	case 506:
		name = "gut"
	case 507:
		name = "karambit"
	case 508:
		name = "m9"
	case 509:
		name = "tactical"
	case 512:
		name = "falchion"
	case 514:
		name = "bowie"
	case 515:
		name = "butterfly"
	case 516:
		name = "push"
	default:
		return ""
	}
	return "weapons/models/knife/knife_" + name + "/weapon_knife_" + name + ".vmdl"
}

func weaponModel(class string, definition int) string {
	switch class {
	case "CKnife":
		return knifeModel(definition)
	case "CWeaponFiveSeven":
		if definition == 3 {
			return "weapons/models/fiveseven/weapon_pist_fiveseven.vmdl"
		}
	case "CWeaponHKP2000", "CWeaponUSPSilencer":
		switch definition {
		case 32:
			return "weapons/models/hkp2000/weapon_pist_hkp2000.vmdl"
		case 61:
			return "weapons/models/usp_silencer/weapon_pist_usp_silencer.vmdl"
		}
	}
	return ""
}

func recordedWeaponDefinition(weapon *common3.Equipment, team common3.Team, classes map[string]int32) (string, int) {
	class, definition := csgoEquipToCs2Class(weapon.Type, classes)
	if weapon.Type == common3.EqKnife && team == common3.TeamTerrorists {
		definition = 59
	}
	if weapon.Entity != nil {
		if item := sourceItemDefinition(weapon.Entity); weaponModel(class, item) != "" {
			definition = item
		}
	}
	return class, definition
}

func sourceItemDefinition(entity st3.Entity) int {
	item, found := entity.PropertyValue("m_AttributeManager.m_Item.m_iItemDefinitionIndex")
	if !found {
		item, _ = entity.PropertyValue("m_iItemDefinitionIndex")
	}
	return item.IntVal
}

func csgoEquipToCs2Class(t common3.EquipmentType, available map[string]int32) (string, int) {
	pick := func(primary string, primaryDef int, fallback string, fallbackDef int) (string, int) {
		if _, ok := available[primary]; ok {
			return primary, primaryDef
		}
		if fallback != "" {
			if _, ok := available[fallback]; ok {
				return fallback, fallbackDef
			}
		}
		return "CKnife", 42
	}
	switch t {
	case common3.EqAWP:
		return pick("CWeaponAWP", 9, "CAK47", 7)
	case common3.EqAK47:
		return pick("CAK47", 7, "", 0)
	case common3.EqM4A4:
		return pick("CWeaponM4A1", 16, "CAK47", 7)
	case common3.EqM4A1:
		return pick("CWeaponM4A1Silencer", 60, "CWeaponM4A1", 16)
	case common3.EqDeagle:
		return pick("CDEagle", 1, "CWeaponP250", 36)
	case common3.EqRevolver:
		return pick("CWeaponRevolver", 64, "CDEagle", 1)
	case common3.EqUSP:
		return pick("CWeaponUSPSilencer", 61, "CWeaponHKP2000", 32)
	case common3.EqP2000:
		return pick("CWeaponHKP2000", 32, "CWeaponP250", 36)
	case common3.EqGlock:
		return pick("CWeaponGlock", 4, "CWeaponP250", 36)
	case common3.EqP250:
		return pick("CWeaponP250", 36, "", 0)
	case common3.EqFiveSeven:
		return pick("CWeaponFiveSeven", 3, "CWeaponP250", 36)
	case common3.EqTec9:
		return pick("CWeaponTec9", 30, "CWeaponP250", 36)
	case common3.EqCZ:
		return pick("CWeaponCZ75a", 63, "CWeaponP250", 36)
	case common3.EqDualBerettas:
		return pick("CWeaponElite", 2, "CWeaponP250", 36)
	case common3.EqFamas:
		return pick("CWeaponFamas", 10, "CWeaponM4A1", 16)
	case common3.EqGalil:
		return pick("CWeaponGalilAR", 13, "CAK47", 7)
	case common3.EqAUG:
		return pick("CWeaponAug", 8, "CWeaponM4A1", 16)
	case common3.EqSG553:
		return pick("CWeaponSG556", 39, "CAK47", 7)
	case common3.EqScout:
		return pick("CWeaponSSG08", 40, "CWeaponAWP", 9)
	case common3.EqScar20:
		return pick("CWeaponSCAR20", 38, "CWeaponAWP", 9)
	case common3.EqG3SG1:
		return pick("CWeaponG3SG1", 11, "CWeaponAWP", 9)
	case common3.EqMP9:
		return pick("CWeaponMP9", 34, "CWeaponMAC10", 17)
	case common3.EqMac10:
		return pick("CWeaponMAC10", 17, "CWeaponMP9", 34)
	case common3.EqUMP:
		return pick("CWeaponUMP45", 24, "CWeaponMP9", 34)
	case common3.EqMP7:
		return pick("CWeaponMP7", 33, "CWeaponMP9", 34)
	case common3.EqMP5:
		return pick("CWeaponMP5SD", 23, "CWeaponMP7", 33)
	case common3.EqP90:
		return pick("CWeaponP90", 19, "CWeaponMP9", 34)
	case common3.EqBizon:
		return pick("CWeaponBizon", 26, "CWeaponMP9", 34)
	case common3.EqMag7:
		return pick("CWeaponMag7", 27, "CWeaponNOVA", 35)
	case common3.EqNova:
		return pick("CWeaponNOVA", 35, "", 0)
	case common3.EqSawedOff:
		return pick("CWeaponSawedoff", 29, "CWeaponNOVA", 35)
	case common3.EqXM1014:
		return pick("CWeaponXM1014", 25, "CWeaponNOVA", 35)
	case common3.EqM249:
		return pick("CWeaponM249", 14, "CAK47", 7)
	case common3.EqNegev:
		return pick("CWeaponNegev", 28, "CAK47", 7)
	case common3.EqZeus:
		return pick("CWeaponTaser", 31, "CKnife", 42)
	case common3.EqBomb:
		return pick("CC4", 49, "CKnife", 42)
	case common3.EqSmoke:
		return pick("CSmokeGrenade", 45, "CKnife", 42)
	case common3.EqFlash:
		return pick("CFlashbang", 43, "CKnife", 42)
	case common3.EqHE:
		return pick("CHEGrenade", 44, "CKnife", 42)
	case common3.EqMolotov:
		return pick("CMolotovGrenade", 46, "CKnife", 42)
	case common3.EqIncendiary:
		return pick("CIncendiaryGrenade", 48, "CMolotovGrenade", 46)
	case common3.EqDecoy:
		return pick("CDecoyGrenade", 47, "CKnife", 42)
	default:
		return pick("CKnife", 42, "", 0)
	}
}

func csgoEquipEventName(t common3.EquipmentType) string {
	switch t {
	case common3.EqAWP:
		return "awp"
	case common3.EqAK47:
		return "ak47"
	case common3.EqM4A4:
		return "m4a1"
	case common3.EqM4A1:
		return "m4a1_silencer"
	case common3.EqDeagle:
		return "deagle"
	case common3.EqUSP:
		return "usp_silencer"
	case common3.EqP2000:
		return "hkp2000"
	case common3.EqGlock:
		return "glock"
	case common3.EqP250:
		return "p250"
	case common3.EqFiveSeven:
		return "fiveseven"
	case common3.EqTec9:
		return "tec9"
	case common3.EqCZ:
		return "cz75a"
	case common3.EqFamas:
		return "famas"
	case common3.EqGalil:
		return "galilar"
	case common3.EqScout:
		return "ssg08"
	case common3.EqMP9:
		return "mp9"
	case common3.EqMac10:
		return "mac10"
	case common3.EqUMP:
		return "ump45"
	case common3.EqHE:
		return "hegrenade"
	case common3.EqMolotov:
		return "inferno"
	case common3.EqIncendiary:
		return "inferno"
	case common3.EqKnife:
		return "knife"
	default:
		return strings.ToLower(strings.ReplaceAll(t.String(), "-", ""))
	}
}

func parseCsgoDemo(inPath string, ds *donorSchema, roundStart, roundEnd int) ([]playerMeta, []tickFrame, error) {
	f, err := os.Open(inPath)
	if err != nil {
		return nil, nil, err
	}
	defer f.Close()

	sourceTables := readSourceTables(io.NewSectionReader(f, 0, math.MaxInt64))
	config := dem3.DefaultParserConfig
	config.AdditionalNetMessageCreators = map[int]dem3.NetMessageCreator{
		int(msg3.NET_Messages_net_PlayerAvatarData): func() proto.Message { return &msg3.CNETMsg_PlayerAvatarData{} },
		int(msg3.SVC_Messages_svc_TempEntities):     func() proto.Message { return &msg3.CSVCMsg_TempEntities{} },
	}
	p := dem3.NewParserWithConfig(bufio.NewReaderSize(f, 256*1024), config)
	defer p.Close()
	weaponItemCache := make(map[weaponEntityKey]weaponItem, 128)
	avatars := make(map[uint32][]byte)
	p.RegisterNetMessageHandler(func(avatar *msg3.CNETMsg_PlayerAvatarData) {
		rgb := avatar.GetRgb()
		if avatar.GetAccountid() != 0 && len(rgb) == legacyAvatarSize*legacyAvatarSize*3 {
			avatars[avatar.GetAccountid()] = rgb
		}
	})

	hdr, err := p.ParseHeader()
	if err != nil {
		return nil, nil, err
	}
	tickRate := hdr.FrameRate()
	if tickRate <= 0 {
		tickRate = 128
	}
	fmt.Printf("CS:GO source: map=%q rate=%.1fHz ticks=%d\n", hdr.MapName, tickRate, hdr.PlaybackTicks)

	slotBySteam := map[uint64]int{}
	var metas []playerMeta
	getSlot := func(pl *common3.Player) int {
		if pl == nil || pl.SteamID64 == 0 {
			return -1
		}
		if s, ok := slotBySteam[pl.SteamID64]; ok {
			// Update latest team/name
			if pl.Team == common3.TeamTerrorists || pl.Team == common3.TeamCounterTerrorists {
				metas[s].team = int(pl.Team)
			}
			if pl.Name != "" {
				metas[s].name = pl.Name
			}
			return s
		}
		if len(metas) >= 10 {
			return -1
		}
		s := len(metas)
		slotBySteam[pl.SteamID64] = s
		metas = append(metas, playerMeta{
			slot:    s,
			steamID: pl.SteamID64,
			name:    pl.Name,
			team:    int(pl.Team),
		})
		return s
	}

	curRound := 0
	inWindow := func() bool {
		if roundStart <= 0 && roundEnd <= 0 {
			return curRound >= 1
		}
		if roundStart > 0 && curRound < roundStart {
			return false
		}
		if roundEnd > 0 && curRound > roundEnd {
			return false
		}
		return true
	}

	var pendingEvents []capturedEvent
	var pendingBullets []fireBulletEvent
	var pendingKnifeAttacks []knifeAttack
	var pendingKnifeHits [10]bool
	var pendingActions []playerAction
	addAction := func(player *common3.Player, kind playerActionKind) {
		if inWindow() {
			if slot := getSlot(player); slot >= 0 {
				pendingActions = append(pendingActions, playerAction{slot: slot, kind: kind})
			}
		}
	}
	var pendingSourceShots []sourceShot
	var pendingBlood []impactEffect
	var shotSchema sourceShotSchema
	var effectSchema sourceEffectSchema
	var effectNames map[uint32]string
	p.RegisterNetMessageHandler(func(table *msg3.CSVCMsg_CreateStringTable) {
		if table.GetName() == "EffectDispatch" {
			effectNames = sourceStringTable(table)
		}
	})
	p.RegisterEventHandler(func(events3.DataTablesParsed) {
		shotSchema = resolveSourceShotSchema(sourceTables["DT_TEFireBullets"], p.ServerClasses())
		effectSchema = resolveSourceEffects(sourceTables, p.ServerClasses())
	})
	var pendingDetonations []grenadeDetonation
	var pendingSmokeExpired []int
	var pendingDeaths map[int]deathSnap
	storeDeath := func(slot int, death deathSnap) {
		if pendingDeaths == nil {
			pendingDeaths = make(map[int]deathSnap)
		}
		pendingDeaths[slot] = death
	}
	bombPlanted := false
	inFreeze := false
	roundTime := int32(115)

	p.RegisterEventHandler(func(e events3.RoundStart) {
		gs := p.GameState()
		curRound = gs.TotalRoundsPlayed() + 1
		bombPlanted = false
		inFreeze = true
		if duration, err := gs.Rules().RoundTime(); err == nil && duration > 0 {
			roundTime = int32(duration / time.Second)
		}
		if inWindow() {
			pendingEvents = append(pendingEvents, capturedEvent{
				name: "round_start",
				keys: map[string]any{"timelimit": roundTime, "fraglimit": int32(0), "objective": "BOMB TARGET"},
			})
		}
	})
	p.RegisterEventHandler(func(e events3.RoundFreezetimeEnd) {
		inFreeze = false
		if inWindow() {
			pendingEvents = append(pendingEvents, capturedEvent{name: "round_freeze_end", keys: map[string]any{}})
		}
	})
	p.RegisterEventHandler(func(e events3.RoundEnd) {
		if inWindow() {
			pendingEvents = append(pendingEvents, capturedEvent{
				name: "round_end",
				keys: map[string]any{"winner": int32(e.Winner), "reason": int32(e.Reason), "message": e.Message},
			})
		}
	})
	p.RegisterEventHandler(func(e events3.WeaponReload) { addAction(e.Player, actionReload) })
	p.RegisterEventHandler(func(e events3.BombPlantBegin) { addAction(e.Player, actionPlantStart) })
	p.RegisterEventHandler(func(e events3.BombPlantAborted) { addAction(e.Player, actionPlantStop) })
	p.RegisterEventHandler(func(e events3.BombPlanted) {
		bombPlanted = true
		addAction(e.Player, actionPlantStop)
		if inWindow() {
			s := getSlot(e.Player)
			pendingEvents = append(pendingEvents, capturedEvent{
				name: "bomb_planted",
				keys: map[string]any{"userid": int32(s), "site": int32(e.Site)},
			})
		}
	})
	p.RegisterEventHandler(func(e events3.BombDefuseStart) {
		if inWindow() {
			if slot := getSlot(e.Player); slot >= 0 {
				pendingEvents = append(pendingEvents, capturedEvent{
					name: "bomb_begindefuse",
					keys: map[string]any{"userid": int32(slot), "haskit": e.HasKit},
				})
			}
		}
	})
	p.RegisterEventHandler(func(e events3.BombDefuseAborted) {
		if inWindow() {
			if slot := getSlot(e.Player); slot >= 0 {
				pendingEvents = append(pendingEvents, capturedEvent{
					name: "bomb_abortdefuse",
					keys: map[string]any{"userid": int32(slot)},
				})
			}
		}
	})
	p.RegisterEventHandler(func(e events3.BombDefused) {
		bombPlanted = false
		if inWindow() {
			s := getSlot(e.Player)
			pendingEvents = append(pendingEvents, capturedEvent{
				name: "bomb_defused",
				keys: map[string]any{"userid": int32(s), "site": int32(e.Site)},
			})
		}
	})
	p.RegisterEventHandler(func(e events3.BombExplode) {
		bombPlanted = false
		if inWindow() {
			pendingEvents = append(pendingEvents, capturedEvent{
				name: "bomb_exploded",
				keys: map[string]any{"userid": int32(getSlot(e.Player)), "site": int32(e.Site)},
			})
		}
	})
	p.RegisterEventHandler(func(e events3.WeaponFire) {
		if !inWindow() || e.Shooter == nil {
			return
		}
		s := getSlot(e.Shooter)
		if s < 0 {
			return
		}
		wname := ""
		var wdef uint32
		var mode uint32
		var silenced bool
		if e.Weapon != nil {
			wname = "weapon_" + csgoEquipEventName(e.Weapon.Type)
			_, wd := recordedWeaponDefinition(e.Weapon, e.Shooter.Team, ds.baselineClasses)
			wdef = uint32(wd)
			if entity := e.Weapon.Entity; entity != nil {
				weaponMode, _ := entity.PropertyValue("m_weaponMode")
				silencer, _ := entity.PropertyValue("m_bSilencerOn")
				mode = uint32(weaponMode.IntVal)
				silenced = silencer.IntVal != 0
			}
		}
		pendingEvents = append(pendingEvents, capturedEvent{
			name: "weapon_fire",
			keys: map[string]any{"userid": int32(s), "weapon": wname, "silenced": silenced},
		})
		if e.Weapon != nil && e.Weapon.Type == common3.EqKnife && e.Weapon.Entity != nil {
			entity := e.Weapon.Entity
			pendingKnifeAttacks = append(pendingKnifeAttacks, knifeAttack{
				slot: s, weaponIndex: 401 + int32(entity.ID()), weaponSerial: 1 + int32(entity.SerialNum()),
				animation: knifeMissAnimation(mode == 1),
			})
			return
		}
		if e.Shooter.Entity == nil || e.Weapon == nil || e.Weapon.Entity == nil || e.Weapon.Class() < common3.EqClassPistols ||
			e.Weapon.Class() > common3.EqClassRifle {
			return
		}
		pos := e.Shooter.PositionEyes()
		pitch := e.Shooter.ViewDirectionY()
		yaw := e.Shooter.ViewDirectionX()
		if pitch > 180 {
			pitch -= 360
		}
		if punch, ok := e.Shooter.Entity.PropertyValue("localdata.m_Local.m_aimPunchAngle"); ok {
			// Older GOTV streams can omit both the shot temp entity and impacts.
			// Use the recorded recoil angle when only player state is available.
			scale, err := strconv.ParseFloat(p.GameState().Rules().ConVars()["weapon_recoil_scale"], 32)
			if err != nil {
				scale = 2
			}
			pitch += float32(scale * punch.VectorVal.X)
			yaw += float32(scale * punch.VectorVal.Y)
		}
		pendingBullets = append(pendingBullets, fireBulletEvent{
			slot:         s,
			sourcePlayer: uint32(e.Shooter.Entity.ID() - 1),
			x:            float32(pos.X),
			y:            float32(pos.Y),
			z:            float32(pos.Z),
			pitch:        pitch,
			yaw:          yaw,
			weaponID:     wdef,
			weaponIndex:  401 + int32(e.Weapon.Entity.ID()),
			weaponSerial: 1 + int32(e.Weapon.Entity.SerialNum()),
			clip:         uint32(max(0, e.Weapon.AmmoInMagazine())),
			recoil:       readWeaponRecoil(e.Weapon.Entity),
			mode:         mode,
			silenced:     silenced,
			scoped:       e.Shooter.IsScoped(),
			airborne:     e.Shooter.IsAirborne(),
		})
	})
	p.RegisterNetMessageHandler(func(packet *msg3.CSVCMsg_TempEntities) {
		if inWindow() {
			pendingSourceShots = append(pendingSourceShots, shotSchema.read(packet)...)
			for _, effect := range effectSchema.read(packet) {
				if strings.EqualFold(effectNames[effect.name], "csblood") && !effect.relative {
					pendingBlood = append(pendingBlood, effect)
				}
			}
		}
	})
	p.RegisterEventHandler(func(e events3.GenericGameEvent) {
		if e.Name != "bullet_impact" || !inWindow() {
			return
		}
		shooter := p.GameState().Participants().ByUserID()[int(e.Data["userid"].GetValShort())]
		if shooter == nil {
			return
		}
		slot := getSlot(shooter)
		for i := len(pendingBullets) - 1; i >= 0; i-- {
			if pendingBullets[i].slot == slot && pendingBullets[i].impact == nil {
				pendingBullets[i].impact = &[3]float32{
					e.Data["x"].GetValFloat(), e.Data["y"].GetValFloat(), e.Data["z"].GetValFloat(),
				}
				break
			}
		}
	})
	p.RegisterEventHandler(func(e events3.PlayerHurt) {
		if !inWindow() {
			return
		}
		vs := getSlot(e.Player)
		as := getSlot(e.Attacker)
		if vs < 0 {
			return
		}
		wn := ""
		if e.Weapon != nil {
			wn = csgoEquipEventName(e.Weapon.Type)
			if as >= 0 && e.Weapon.Type == common3.EqKnife {
				pendingKnifeHits[as] = true
			}
		}
		pendingEvents = append(pendingEvents, capturedEvent{
			name: "player_hurt",
			keys: map[string]any{
				"userid":     int32(vs),
				"attacker":   int32(as),
				"health":     int32(e.Health),
				"armor":      int32(e.Armor),
				"weapon":     wn,
				"dmg_health": int32(e.HealthDamage),
				"dmg_armor":  int32(e.ArmorDamage),
				"hitgroup":   int32(e.HitGroup),
			},
		})
	})
	p.RegisterEventHandler(func(e events3.Kill) {
		if !inWindow() {
			return
		}
		vs := getSlot(e.Victim)
		ks := getSlot(e.Killer)
		as := getSlot(e.Assister)
		if vs < 0 {
			return
		}
		wn := "world"
		if e.Weapon != nil {
			wn = csgoEquipEventName(e.Weapon.Type)
		}
		noscope := e.NoScope
		death, hasRagdoll := pendingDeaths[vs]
		if !hasRagdoll {
			pos := e.Victim.Position()
			death.origin = [3]float32{float32(pos.X), float32(pos.Y), float32(pos.Z)}
			velocity := e.Victim.Velocity()
			death.velocity = [3]float32{float32(velocity.X), float32(velocity.Y), float32(velocity.Z)}
			if e.Victim.Entity != nil {
				if force, ok := e.Victim.Entity.PropertyValue("m_vecForce"); ok {
					death.force = [3]float32{float32(force.VectorVal.X), float32(force.VectorVal.Y), float32(force.VectorVal.Z)}
				}
			}
		}
		death.weapon = wn
		death.headshot = e.IsHeadshot
		storeDeath(vs, death)
		inair := false
		if e.Killer != nil {
			inair = e.Killer.IsAirborne()
			if e.Weapon != nil && (e.Weapon.Type == common3.EqAWP || e.Weapon.Type == common3.EqScout) && !e.Killer.IsScoped() {
				noscope = true
			}
		}
		pendingEvents = append(pendingEvents, capturedEvent{
			name: "player_death",
			keys: map[string]any{
				"userid":        int32(vs),
				"attacker":      int32(ks),
				"assister":      int32(as),
				"weapon":        wn,
				"headshot":      e.IsHeadshot,
				"penetrated":    int32(e.PenetratedObjects),
				"noscope":       noscope,
				"thrusmoke":     e.ThroughSmoke,
				"attackerblind": e.AttackerBlind,
				"attackerinair": inair,
			},
		})
	})
	p.RegisterEventHandler(func(events3.DataTablesParsed) {
		class := p.ServerClasses().FindByName("CCSRagdoll")
		if class == nil {
			return
		}
		class.OnEntityCreated(func(entity st3.Entity) {
			entity.OnCreateFinished(func() {
				if !inWindow() {
					return
				}
				player, hasPlayer := entity.PropertyValue("m_hPlayer")
				origin, hasOrigin := entity.PropertyValue("m_vecRagdollOrigin")
				force, hasForce := entity.PropertyValue("m_vecForce")
				if !hasPlayer || !hasOrigin || !hasForce {
					return
				}
				slot := getSlot(p.GameState().Participants().FindByHandle(player.IntVal))
				if slot < 0 {
					return
				}
				death := pendingDeaths[slot]
				death.origin = [3]float32{float32(origin.VectorVal.X), float32(origin.VectorVal.Y), float32(origin.VectorVal.Z)}
				death.force = [3]float32{float32(force.VectorVal.X), float32(force.VectorVal.Y), float32(force.VectorVal.Z)}
				if velocity, ok := entity.PropertyValue("m_vecRagdollVelocity"); ok {
					death.velocity = [3]float32{float32(velocity.VectorVal.X), float32(velocity.VectorVal.Y), float32(velocity.VectorVal.Z)}
				}
				storeDeath(slot, death)
			})
		})
	})
	captureDetonation := func(e events3.GrenadeEvent, event, class string) {
		if !inWindow() {
			return
		}
		s := getSlot(e.Thrower)
		pos := [3]float32{float32(e.Position.X), float32(e.Position.Y), float32(e.Position.Z)}
		pendingDetonations = append(pendingDetonations, grenadeDetonation{e.GrenadeEntityID, s, class, pos})
		pendingEvents = append(pendingEvents, capturedEvent{
			name: event,
			keys: map[string]any{"userid": int32(s), "x": pos[0], "y": pos[1], "z": pos[2]},
		})
	}
	p.RegisterEventHandler(func(e events3.SmokeStart) {
		captureDetonation(e.GrenadeEvent, "smokegrenade_detonate", "CSmokeGrenadeProjectile")
	})
	p.RegisterEventHandler(func(e events3.SmokeExpired) {
		if inWindow() {
			pendingSmokeExpired = append(pendingSmokeExpired, e.GrenadeEntityID)
		}
	})
	p.RegisterEventHandler(func(e events3.FlashExplode) {
		captureDetonation(e.GrenadeEvent, "flashbang_detonate", "CFlashbangProjectile")
	})
	p.RegisterEventHandler(func(e events3.HeExplode) {
		captureDetonation(e.GrenadeEvent, "hegrenade_detonate", "CHEGrenadeProjectile")
	})

	var frames []tickFrame
	var sourceMotion [10][]sourceMotionSample
	var sourceKnifeModels [10]sourceKnifeViewModel
	firstSourceTick := 0
	p.RegisterEventHandler(func(e events3.FrameDone) {
		gs := p.GameState()
		// Register players even before window so slots stay consistent
		for _, pl := range gs.Participants().Playing() {
			if pl.Team == common3.TeamTerrorists || pl.Team == common3.TeamCounterTerrorists {
				getSlot(pl)
			}
		}
		if !inWindow() {
			return
		}
		sourceTick := gs.IngameTick()
		if len(frames) == 0 {
			firstSourceTick = sourceTick
			if rate := p.TickRate(); rate > 0 {
				tickRate = rate
			}
		}
		targetTick := max(0, int(math.Floor(float64(sourceTick-firstSourceTick)*64/tickRate)))
		matchSourceShots(pendingBullets, pendingSourceShots)
		pendingSourceShots = pendingSourceShots[:0]
		for i, attack := range pendingKnifeAttacks {
			if pendingKnifeHits[attack.slot] {
				pendingKnifeAttacks[i].animation = knifeHitAnimation(attack.animation == knifeSecondaryMiss)
			}
		}
		pendingKnifeHits = [10]bool{}
		tf := tickFrame{
			srcTick:      sourceTick,
			roundNum:     curRound,
			tScore:       gs.TeamTerrorists().Score(),
			ctScore:      gs.TeamCounterTerrorists().Score(),
			roundTime:    roundTime,
			freeze:       inFreeze,
			bombPlanted:  bombPlanted,
			events:       pendingEvents,
			bullets:      pendingBullets,
			knifeAttacks: pendingKnifeAttacks,
			actions:      pendingActions,
			detonations:  pendingDetonations,
			smokeExpired: pendingSmokeExpired,
			deaths:       pendingDeaths,
		}
		pendingEvents = nil
		pendingBullets = nil
		pendingKnifeAttacks = nil
		pendingActions = nil
		pendingDetonations = nil
		pendingSmokeExpired = nil
		pendingDeaths = nil

		for _, effect := range pendingBlood {
			for _, player := range gs.Participants().Playing() {
				if player.Entity == nil || uint32(player.Entity.ID()) != effect.entity {
					continue
				}
				if slot := getSlot(player); slot >= 0 {
					effect.entity = makeEHandle(int32(101+slot), int32(100+slot))
					tf.blood = append(tf.blood, effect)
				}
				break
			}
		}
		pendingBlood = nil

		for _, pl := range gs.Participants().Playing() {
			s := getSlot(pl)
			if s < 0 || s >= 10 || pl.Entity == nil {
				continue
			}
			pos := pl.Position()
			vel := pl.Velocity()
			pitch := pl.ViewDirectionY()
			if pitch > 180 {
				pitch -= 360
			}
			yaw := pl.ViewDirectionX()
			var flags uint32 = 65664
			if !pl.IsAirborne() {
				flags |= 1 // FL_ONGROUND
			}
			if pl.IsDucking() {
				flags |= 2 // FL_DUCKING
			}
			active := pl.ActiveWeapon()
			if active != nil && active.Entity != nil {
				if owner, ok := active.Entity.PropertyValue("m_hOwnerEntity"); ok && gs.Participants().FindByHandle(owner.IntVal) != pl {
					active = nil
				}
			}
			weapon := readWeaponSnap(active, pl.Team, ds.baselineClasses, weaponItemCache)
			var knifeModel sourceKnifeViewModel
			if active != nil && active.Entity != nil && active.Type == common3.EqKnife && pl.IsAlive() {
				definition := sourceItemDefinition(active.Entity)
				if definition == 0 {
					definition = weapon.weaponDef
				}
				knifeModel = readSourceKnifeViewModel(gs.Entities(), pl.Entity, active.Entity, definition)
				if animation := knifeModel.attackSince(sourceKnifeModels[s]); animation != 0 {
					tf.knifeAttacks = mergeKnifeAttack(tf.knifeAttacks, knifeAttack{s, weapon.weaponIndex, weapon.weaponSerial, animation})
				}
			}
			sourceKnifeModels[s] = knifeModel
			var inventory []weaponSnap
			if pl.IsAlive() {
				for _, held := range pl.Inventory {
					if held == nil || held.Entity == nil || 401+int32(held.Entity.ID()) == weapon.weaponIndex || gs.Entities()[held.Entity.ID()] != held.Entity {
						continue
					}
					owner, ok := held.Entity.PropertyValue("m_hOwnerEntity")
					if ok && gs.Participants().FindByHandle(owner.IntVal) == pl {
						inventory = append(inventory, readWeaponSnap(held, pl.Team, ds.baselineClasses, weaponItemCache))
					}
				}
				sort.Slice(inventory, func(i, j int) bool { return inventory[i].weaponIndex < inventory[j].weaponIndex })
			}
			viewHeight := float32(pl.PositionEyes().Z - pos.Z)
			flashTime, _ := pl.Entity.PropertyValue("m_flFlashDuration")
			flashAlpha, _ := pl.Entity.PropertyValue("m_flFlashMaxAlpha")
			shotsFired, found := pl.Entity.PropertyValue("cslocaldata.m_iShotsFired")
			if !found {
				shotsFired, _ = pl.Entity.PropertyValue("m_iShotsFired")
			}
			duck := max(float32(0), min(float32(1), (64-viewHeight)/18))
			if amount, ok := pl.Entity.PropertyValue("m_flDuckAmount"); ok {
				duck = amount.FloatVal
			}
			tf.players[s] = playerSnap{
				valid:      true,
				alive:      pl.IsAlive(),
				team:       int(pl.Team),
				x:          pos.X,
				y:          pos.Y,
				z:          pos.Z,
				pitch:      pitch,
				yaw:        yaw,
				vx:         float32(vel.X),
				vy:         float32(vel.Y),
				vz:         float32(vel.Z),
				health:     pl.Health(),
				armor:      pl.Armor(),
				helmet:     pl.HasHelmet(),
				defuser:    pl.HasDefuseKit(),
				defusing:   pl.IsDefusing,
				duckAmount: duck,
				viewHeight: viewHeight,
				flashTime:  flashTime.FloatVal,
				flashAlpha: flashAlpha.FloatVal,
				ducked:     pl.IsDucking(),
				ducking:    pl.IsDuckingInProgress(),
				scoped:     pl.IsScoped(),
				walking:    pl.IsWalking(),
				shotsFired: int32(shotsFired.IntVal),
				recoilKick: readRecoil(pl.Entity),
				cameraZoom: readCameraZoom(pl.Entity),
				airborne:   pl.IsAirborne(),
				flags:      flags,
				weaponSnap: weapon,
				inventory:  inventory,
				kills:      pl.Kills(),
				deaths:     pl.Deaths(),
				assists:    pl.Assists(),
				score:      pl.Score(),
				mvps:       pl.MVPs(),
				money:      pl.Money(),
			}
			if tf.players[s].alive {
				if simulation, ok := pl.Entity.PropertyValue("m_flSimulationTime"); ok {
					sourceMotion[s] = addSourceMotion(sourceMotion[s], sourceTick, curRound, pl.Entity.ID(), simulation.IntVal, tf.players[s])
				}
			}
		}

		for _, weapon := range gs.Weapons() {
			if weapon == nil || weapon.Entity == nil ||
				weapon.Class() < common3.EqClassPistols || weapon.Class() > common3.EqClassRifle {
				continue
			}
			entity := weapon.Entity
			if gs.Entities()[entity.ID()] != entity {
				continue
			}
			owner, ownerOK := entity.PropertyValue("m_hOwnerEntity")
			if !ownerOK || owner.IntVal != 0x1fffff {
				continue
			}
			class, definition := recordedWeaponDefinition(weapon, common3.TeamUnassigned, ds.baselineClasses)
			if _, ok := ds.baselineClasses[class]; !ok {
				continue
			}
			pos := entity.Position()
			angles, _ := entity.PropertyValue("m_angRotation")
			tf.droppedWeapons = append(tf.droppedWeapons, droppedWeapon{
				index: 401 + int32(entity.ID()), serial: 1 + int32(entity.SerialNum()),
				class: class, definition: definition, clip: weapon.AmmoInMagazine(), item: readWeaponItem(entity, weaponItemCache),
				origin: [3]float64{pos.X, pos.Y, pos.Z},
				angles: [3]float32{float32(angles.VectorVal.X), float32(angles.VectorVal.Y), float32(angles.VectorVal.Z)},
			})
		}
		sort.Slice(tf.droppedWeapons, func(i, j int) bool { return tf.droppedWeapons[i].index < tf.droppedWeapons[j].index })

		// Active grenade projectiles
		for _, gp := range gs.GrenadeProjectiles() {
			if gp == nil || gp.WeaponInstance == nil {
				continue
			}
			pos := gp.Position()
			vel := gp.Velocity()
			cls := ""
			switch gp.WeaponInstance.Type {
			case common3.EqSmoke:
				cls = "CSmokeGrenadeProjectile"
			case common3.EqFlash:
				cls = "CFlashbangProjectile"
			case common3.EqHE:
				cls = "CHEGrenadeProjectile"
			case common3.EqMolotov, common3.EqIncendiary:
				cls = "CMolotovProjectile"
			case common3.EqDecoy:
				cls = "CDecoyProjectile"
			}
			if cls != "" {
				if _, ok := ds.baselineClasses[cls]; ok {
					tf.projectiles = append(tf.projectiles, projSnap{
						id:         gp.Entity.ID(),
						className:  cls,
						owner:      getSlot(gp.Thrower),
						incendiary: gp.WeaponInstance.Type == common3.EqIncendiary,
						x:          pos.X, y: pos.Y, z: pos.Z,
						vx: float32(vel.X), vy: float32(vel.Y), vz: float32(vel.Z),
					})
				}
			}
		}
		for id, inferno := range gs.Infernos() {
			if inferno != nil && inferno.Entity != nil {
				tf.projectiles = append(tf.projectiles, readInferno(id, inferno.Entity, getSlot(inferno.Thrower())))
			}
		}

		// Sort projectiles deterministically by entity ID
		sort.Slice(tf.projectiles, func(i, j int) bool { return tf.projectiles[i].id < tf.projectiles[j].id })
		if targetTick < len(frames) {
			// Two 128 Hz source updates may share a 64 Hz output tick. Keep the
			// newest entity state and all events in their recorded order.
			last := &frames[len(frames)-1]
			tf.events = append(last.events, tf.events...)
			tf.bullets = append(last.bullets, tf.bullets...)
			tf.knifeAttacks = append(last.knifeAttacks, tf.knifeAttacks...)
			tf.actions = append(last.actions, tf.actions...)
			tf.blood = append(last.blood, tf.blood...)
			tf.detonations = append(last.detonations, tf.detonations...)
			tf.smokeExpired = append(last.smokeExpired, tf.smokeExpired...)
			if last.deaths != nil {
				for slot, death := range tf.deaths {
					last.deaths[slot] = death
				}
				tf.deaths = last.deaths
			}
			*last = tf
			return
		}
		for len(frames) < targetTick {
			// An absent source snapshot leaves the most recently recorded state in force.
			last := frames[len(frames)-1]
			last.events, last.bullets, last.deaths = nil, nil, nil
			last.knifeAttacks = nil
			last.actions = nil
			last.blood = nil
			last.detonations = nil
			last.smokeExpired = nil
			frames = append(frames, last)
		}
		frames = append(frames, tf)
	})

	for {
		ok, err := p.ParseNextFrame()
		if err != nil {
			// Allow graceful stop if we already captured the requested round window
			if len(frames) == 0 {
				return nil, nil, err
			}
			fmt.Printf("ParseNextFrame note (captured %d frames): %v\n", len(frames), err)
			break
		}
		if !ok {
			break
		}
		if roundEnd > 0 && curRound > roundEnd {
			break
		}
	}
	for i := range metas {
		metas[i].avatarRGB = avatars[uint32(metas[i].steamID)]
	}
	resampleSourceMotion(frames, sourceMotion, firstSourceTick, tickRate)
	preparePoses(frames)
	return metas, frames, nil
}

func buildUserInfo(metas []playerMeta) []*msg.CDemoStringTablesItemsT {
	items := make([]*msg.CDemoStringTablesItemsT, 0, len(metas)+1)
	for _, player := range metas {
		raw, _ := proto.Marshal(&msg.CMsgPlayerInfo{
			Name:       proto.String(player.name),
			Xuid:       proto.Uint64(player.steamID),
			Userid:     proto.Int32(int32(player.slot)),
			Steamid:    proto.Uint64(player.steamID),
			Fakeplayer: proto.Bool(false),
			Ishltv:     proto.Bool(false),
		})
		items = append(items, &msg.CDemoStringTablesItemsT{
			Str:  proto.String(strconv.Itoa(player.slot)),
			Data: raw,
		})
	}
	// Slot 10 matches the local spectator in ServerInfo and PacketEntities.
	raw, _ := proto.Marshal(&msg.CMsgPlayerInfo{
		Name:       proto.String("SourceTV"),
		Xuid:       proto.Uint64(0),
		Userid:     proto.Int32(10),
		Steamid:    proto.Uint64(0),
		Fakeplayer: proto.Bool(false),
		Ishltv:     proto.Bool(true),
	})
	return append(items, &msg.CDemoStringTablesItemsT{Str: proto.String("10"), Data: raw})
}

func writeStringTable(table *msg.CSVCMsg_CreateStringTable, items []*msg.CDemoStringTablesItemsT) {
	var data bitWriter
	previous := -1
	for index, item := range items {
		if table.GetName() == "userinfo" {
			index, _ = strconv.Atoi(item.GetStr())
		}
		data.writeBool(index == previous+1)
		if index != previous+1 {
			data.writeVarUint32(uint32(index - 1))
		}
		data.writeBool(true)  // key follows
		data.writeBool(false) // full key, without history
		data.writeString(item.GetStr())
		previous = index
		data.writeBool(len(item.Data) != 0)
		if len(item.Data) == 0 {
			continue
		}
		if table.GetFlags()&1 != 0 {
			data.writeBool(false) // value is uncompressed
		}
		if table.GetUsingVarintBitcounts() {
			data.writeUBitVar(uint32(len(item.Data)))
		} else {
			data.writeBits(uint64(len(item.Data)), 17)
		}
		data.writeBytes(item.Data)
	}
	table.NumEntries = proto.Int32(int32(len(items)))
	table.UserDataFixedSize = proto.Bool(false)
	table.DataCompressed = proto.Bool(false)
	table.StringData = data.bytes()
}

const reliableAvatars = "sv_reliableavatardata"

func enableReliableAvatars(packet *netPacketBuilder) {
	_ = packet.addMsg(6, &msg.CNETMsg_SetConVar{Convars: &msg.CMsg_CVars{
		Cvars: []*msg.CMsg_CVars_CVar{{Name: proto.String(reliableAvatars), Value: proto.String("true")}},
	}})
}

func rewriteSessionMap(data []byte, sourceMap, targetMap string) []byte {
	if len(data) < 8 || string(data[:4]) != "VBKV" || sourceMap == "" || sourceMap == targetMap ||
		binary.LittleEndian.Uint32(data[4:8]) != crc32.ChecksumIEEE(data[8:]) {
		return data
	}
	// Binary KeyValues type 1, a NUL-terminated key, and its NUL-terminated map name.
	payload := data[8:]
	for _, key := range []string{"levelname", "map"} {
		prefix := "\x01" + key + "\x00"
		payload = bytes.ReplaceAll(payload, []byte(prefix+sourceMap+"\x00"), []byte(prefix+targetMap+"\x00"))
	}
	rewritten := append(bytes.Clone(data[:8]), payload...)
	binary.LittleEndian.PutUint32(rewritten[4:8], crc32.ChecksumIEEE(payload))
	return rewritten
}

func rewriteNetMsgs(pktData []byte, targetMap, addonID string, hasAvatars bool) []byte {
	bitPos := 0
	totalBits := len(pktData) * 8
	readBits := func(n int) uint32 {
		var out uint32
		for i := 0; i < n; i++ {
			bi := bitPos >> 3
			bit := uint(bitPos & 7)
			if bi < len(pktData) && (pktData[bi]&(1<<bit)) != 0 {
				out |= 1 << uint(i)
			}
			bitPos++
		}
		return out
	}
	readUBV := func() uint32 {
		ret := readBits(6)
		switch ret & 0x30 {
		case 16:
			ret = (ret & 15) | (readBits(4) << 4)
		case 32:
			ret = (ret & 15) | (readBits(8) << 4)
		case 48:
			ret = (ret & 15) | (readBits(28) << 4)
		}
		return ret
	}
	readVU32 := func() uint32 {
		var x, s uint32
		for {
			b := readBits(8)
			x |= (b & 0x7F) << s
			s += 7
			if (b&0x80) == 0 || s == 35 {
				break
			}
		}
		return x
	}
	var out netPacketBuilder
	for totalBits-bitPos >= 8 {
		t := readUBV()
		sz := int(readVU32())
		if bitPos+sz*8 > totalBits {
			break
		}
		mb := make([]byte, sz)
		for j := 0; j < sz; j++ {
			mb[j] = byte(readBits(8))
		}
		switch t {
		case 6: // CNETMsg_SetConVar
			if hasAvatars {
				var cvars msg.CNETMsg_SetConVar
				if proto.Unmarshal(mb, &cvars) == nil {
					for _, variable := range cvars.GetConvars().GetCvars() {
						if variable.GetName() == reliableAvatars {
							variable.Value = proto.String("true")
							mb, _ = proto.Marshal(&cvars)
							break
						}
					}
				}
			}
		case 7: // CNETMsg_SignonState
			var signon msg.CNETMsg_SignonState
			if proto.Unmarshal(mb, &signon) == nil && signon.GetMapName() != "" {
				signon.MapName = proto.String(targetMap)
				signon.Addons = proto.String(addonID)
				mb, _ = proto.Marshal(&signon)
			}
		case 40: // CSVCMsg_ServerInfo
			var si msg.CSVCMsg_ServerInfo
			if proto.Unmarshal(mb, &si) == nil {
				sourceMap := si.GetMapName()
				si.MapName = proto.String(targetMap)
				si.AddonName = proto.String(addonID)
				si.PlayerSlot = proto.Int32(10) // Ent 11 (slot 10) is our local SourceTV spectator controller
				if si.GameSessionConfig != nil {
					si.GameSessionConfig.Data = rewriteSessionMap(si.GameSessionConfig.GetData(), sourceMap, targetMap)
					si.GameSessionConfig.S1Mapname = proto.String(targetMap)
				}
				mb, _ = proto.Marshal(&si)
			}
		case 44: // CSVCMsg_CreateStringTable
			var cst msg.CSVCMsg_CreateStringTable
			if proto.Unmarshal(mb, &cst) == nil {
				switch cst.GetName() {
				case "userinfo":
					// Demo string-table snapshots supply the replacement player records.
					cst.NumEntries = proto.Int32(0)
					cst.StringData = nil
					cst.DataCompressed = proto.Bool(false)
					mb, _ = proto.Marshal(&cst)
				case "ServerAvatarOverrides":
					if hasAvatars {
						enableReliableAvatars(&out)
					}
					writeStringTable(&cst, nil)
					mb, _ = proto.Marshal(&cst)
				}
			}
		case 51: // CSVCMsg_ClearAllStringTables
			var cst msg.CSVCMsg_ClearAllStringTables
			if proto.Unmarshal(mb, &cst) == nil {
				cst.Mapname = proto.String(targetMap)
				mb, _ = proto.Marshal(&cst)
			}
		}
		out.addRaw(t, mb)
	}
	return out.bytes()
}

func buildGameEventMsg(ds *donorSchema, ev capturedEvent) *msg.CMsgSource1LegacyGameEvent {
	desc := ds.eventDescs[ev.name]
	if desc == nil {
		return nil
	}
	ge := &msg.CMsgSource1LegacyGameEvent{
		EventName: proto.String(ev.name),
		Eventid:   proto.Int32(desc.GetEventid()),
		Keys:      make([]*msg.CMsgSource1LegacyGameEventKeyT, len(desc.Keys)),
	}
	for i, kd := range desc.Keys {
		kt := kd.GetType()
		k := &msg.CMsgSource1LegacyGameEventKeyT{Type: proto.Int32(kt)}
		if v, ok := ev.keys[kd.GetName()]; ok {
			switch kt {
			case 1: // string
				s, _ := v.(string)
				k.ValString = proto.String(s)
			case 2: // float
				fv := toFloat32(v)
				k.ValFloat = proto.Float32(fv)
			case 3: // long
				iv := int32(toInt64(v))
				k.ValLong = proto.Int32(iv)
			case 4, 9: // short or Source 2 player_controller slot
				iv := int32(toInt64(v))
				k.ValShort = proto.Int32(iv)
			case 8: // Source 2 entity handle (pawn handle)
				iv := int32(toInt64(v))
				k.ValLong = proto.Int32(iv)
			case 5: // byte
				iv := int32(toInt64(v))
				k.ValByte = proto.Int32(iv)
			case 6: // bool
				b, _ := v.(bool)
				k.ValBool = proto.Bool(b)
			case 7: // uint64
				uv := toUint64(v)
				k.ValUint64 = proto.Uint64(uv)
			}
		} else {
			// Fill typed zero value so CS2 never sees a missing key
			switch kt {
			case 1:
				k.ValString = proto.String("")
			case 2:
				k.ValFloat = proto.Float32(0)
			case 3:
				k.ValLong = proto.Int32(0)
			case 4, 9:
				k.ValShort = proto.Int32(0)
			case 8:
				k.ValLong = proto.Int32(0)
			case 5:
				k.ValByte = proto.Int32(0)
			case 6:
				k.ValBool = proto.Bool(false)
			case 7:
				k.ValUint64 = proto.Uint64(0)
			}
		}
		ge.Keys[i] = k
	}
	return ge
}

type demoStreamWriter struct {
	bw     *bufio.Writer
	n      int64
	err    error
	encBuf []byte
}

func (d *demoStreamWriter) Write(p []byte) (int, error) {
	if d.err != nil {
		return 0, d.err
	}
	n, err := d.bw.Write(p)
	d.n += int64(n)
	if err != nil {
		d.err = err
	}
	return n, err
}

func (d *demoStreamWriter) Len() int {
	return int(d.n)
}

func appendDemoFrame(w io.Writer, cmd int32, tick int32, payload []byte, compress bool) {
	c := uint64(uint32(cmd))
	out := payload
	if compress && len(payload) > 64 {
		var enc []byte
		if sw, ok := w.(*demoStreamWriter); ok {
			sw.encBuf = snappy.Encode(sw.encBuf, payload)
			enc = sw.encBuf
		} else {
			enc = snappy.Encode(nil, payload)
		}
		if len(enc) < len(payload) {
			c |= 0x40
			out = enc
		}
	}
	var hdrBuf [32]byte
	tmp := hdrBuf[:0]
	tmp = protowire.AppendVarint(tmp, c)
	tmp = protowire.AppendVarint(tmp, uint64(uint32(tick)))
	tmp = protowire.AppendVarint(tmp, uint64(len(out)))
	_, _ = w.Write(tmp)
	_, _ = w.Write(out)
}

func main() {
	inPath := flag.String("in", "", "Input CS:GO .dem (HL2DEMO)")
	donorPath := flag.String("donor", "", "Donor CS2 .dem (PBDEMS2); auto-discovered if omitted")
	cs2Dir := flag.String("cs2-dir", "", "CS2 install root for auto donor discovery")
	outPath := flag.String("out", "", "Output CS2 .dem (PBDEMS2)")
	probeOut := flag.String("probe-paths", "", "Fast probe mode: write CS:GO walk paths & metadata JSON and exit")
	targetMap := flag.String("map", "de_cache_d", "Target CS2 map name")
	addonID := flag.String("addon", "", "Optional CS2 Workshop addon ID")
	smokeCapture := flag.String("native-smoke-demo", "", "Native CS2 capture of smoke detonations on the target map")
	skyConfig := flag.String("map-sky", "", "JSON metadata for the target map's authored sky")
	scenePath := flag.String("map-scene-file", "", "JSON file describing the target map's authored environment")
	collisionPath := flag.String("map-collision", "", "Target map's MVMOCC01 physics mesh for wall blood decals")
	offX := flag.Float64("ox", 0, "Alignment X offset")
	offY := flag.Float64("oy", 0, "Alignment Y offset")
	offZ := flag.Float64("oz", 0, "Alignment Z offset")
	offYaw := flag.Float64("oyaw", 0, "Alignment Yaw offset (degrees)")
	roundStart := flag.Int("round-start", 0, "Optional start round (1-based; 0=all)")
	roundEnd := flag.Int("round-end", 0, "Optional end round (1-based; 0=all)")
	verify := flag.Bool("verify", false, "Verify generated demo with demoinfocs v5")
	jsonOut := flag.Bool("json", false, "Emit single-line JSON result on stdout")
	flag.Parse()

	var cleanupPart func()
	fail := func(msg string) {
		if cleanupPart != nil {
			cleanupPart()
		}
		if *jsonOut {
			emitJsonResult(false, *outPath, msg, 0, 0)
		} else {
			fmt.Fprintln(os.Stderr, msg)
		}
		os.Exit(1)
	}
	defer func() {
		if r := recover(); r != nil {
			fail(fmt.Sprintf("internal error: %v", r))
		}
	}()

	if *probeOut != "" {
		if *inPath == "" {
			fail("usage: FilmmakerDemoCsgoPort -in <csgo.dem> -probe-paths <out.json>")
		}
		probe, err := probeCsgoPaths(*inPath, *probeOut)
		if err != nil {
			fail(fmt.Sprintf("probe failed: %v", err))
		}
		if *jsonOut {
			emitJsonResult(true, *probeOut, "", probe.Ticks, float64(probe.DurationSeconds))
		}
		return
	}

	if *inPath == "" || *outPath == "" {
		fail("usage: FilmmakerDemoCsgoPort -in <csgo.dem> -out <out.dem> [-donor <cs2.dem>] [-cs2-dir <dir>] [-map <name>] [-addon <id>]")
	}
	var ds *donorSchema
	var err error
	if *donorPath == "" {
		*donorPath, ds = findDonorDemo(*cs2Dir)
		if *donorPath == "" {
			fail("No CS2 donor demo found — place any CS2 .dem in csgo/replays or your demo folders.")
		}
	}
	if err := assertBitWriterSelfCheck(); err != nil {
		fail(err.Error())
	}

	if !*jsonOut {
		fmt.Println("1. Loading CS2 donor schema...")
	}
	if ds == nil {
		ds, err = loadDonorSchema(*donorPath)
		if err != nil {
			fail(fmt.Sprintf("donor schema: %v", err))
		}
	}
	var appearance weaponAppearance
	if *cs2Dir != "" {
		appearance, err = loadWeaponAppearance(*cs2Dir)
		if err != nil && !*jsonOut {
			fmt.Printf("   Could not read target weapon appearance: %v\n", err)
		}
	}
	modelPath := func(class string, definition int) string {
		if model := appearance.models[definition]; model != "" {
			return model
		}
		return weaponModel(class, definition)
	}
	// The donor need not have used every weapon. A network class can still be
	// instantiated with its own native model and a compatible native baseline.
	syntheticWeaponBaselines := make(map[string]bool)
	nativeBaselines := ds.nativeBaselinesByID()
	var emptyBaseline bitWriter
	if err := writeEntityFields(&emptyBaseline, nil); err != nil {
		fail(err.Error())
	}
	for equipment := common3.EqP2000; equipment <= common3.EqHE; equipment++ {
		class, definition := csgoEquipToCs2Class(equipment, ds.classIDByName)
		if _, present := ds.baselineClasses[class]; present || ds.latestSer[class] == nil || modelPath(class, definition) == "" {
			continue
		}
		classID, present := ds.classIDByName[class]
		if !present {
			continue
		}
		ds.baselineClasses[class] = classID
		base := ds.compatibleWeaponBaseline(class, nativeBaselines)
		if base == nil {
			base = emptyBaseline.bytes()
		}
		ds.finalBaselines = append(ds.finalBaselines, &msg.CDemoStringTablesItemsT{
			Str: proto.String(strconv.Itoa(int(classID))), Data: base,
		})
		syntheticWeaponBaselines[class] = true
	}
	var sky mapSky
	if *scenePath != "" {
		data, err := os.ReadFile(*scenePath)
		if err != nil {
			fail(fmt.Sprintf("target map metadata: %v", err))
		}
		*skyConfig = string(data)
	}
	if *skyConfig != "" {
		sky, err = decodeMapSky([]byte(*skyConfig))
		if err != nil {
			fail(fmt.Sprintf("target sky: %v", err))
		}
	}
	if sky.World != "" && ds.skyboxSpawnGroup == nil {
		fail("donor demo is missing a recorded 3D skybox spawn group")
	}
	var mapClasses []string
	if sky.Surface != nil || sky.SkyboxSurface != nil {
		mapClasses = append(mapClasses, "CEnvSky")
	}
	if sky.Camera != nil {
		mapClasses = append(mapClasses, "CSkyCamera")
	}
	if len(sky.Brushes) > 0 {
		mapClasses = append(mapClasses, "CFuncBrush")
	}
	for _, class := range mapClasses {
		if _, present := ds.baselineClasses[class]; !present {
			id, found := ds.classIDByName[class]
			if !found {
				fail(fmt.Sprintf("donor has no native %s map class", class))
			}
			ds.baselineClasses[class] = id
			ds.finalBaselines = append(ds.finalBaselines, &msg.CDemoStringTablesItemsT{
				Str: proto.String(strconv.Itoa(int(id))), Data: emptyBaseline.bytes(),
			})
		}
	}
	for _, class := range []string{
		"CWorld", "CCSPlayerController", "CCSPlayerPawn", "CCSObserverPawn",
		"CCSTeam", "CCSGameRulesProxy", "CCSPlayerResource",
		"CSmokeGrenadeProjectile", "CFlashbangProjectile", "CHEGrenadeProjectile",
		"CMolotovProjectile", "CDecoyProjectile", "CInferno",
	} {
		if _, present := ds.baselineClasses[class]; !present {
			if id, found := ds.classIDByName[class]; found {
				ds.baselineClasses[class] = id
				ds.finalBaselines = append(ds.finalBaselines, &msg.CDemoStringTablesItemsT{
					Str: proto.String(strconv.Itoa(int(id))), Data: emptyBaseline.bytes(),
				})
			}
		}
	}
	skyEntities, err := sky.entityOps(ds, ds.skyboxSpawnGroup.GetWorldgroupid())
	if err != nil {
		fail(fmt.Sprintf("target sky entities: %v", err))
	}
	if !*jsonOut {
		fmt.Printf("   Donor loaded: %d classes (classBits=%d), %d final baselines, %d game events, startTick=%d\n",
			len(ds.classIDByName), ds.classIDBits, len(ds.finalBaselines), len(ds.eventDescs), ds.startServerTick)
		fmt.Println("2. Parsing CS:GO demo...")
	}
	metas, frames, err := parseCsgoDemo(*inPath, ds, *roundStart, *roundEnd)
	if err != nil {
		fail(fmt.Sprintf("parse CS:GO demo: %v", err))
	}
	if len(frames) == 0 {
		fail("CS:GO demo produced 0 playable frames")
	}
	collision, err := loadBloodCollision(*collisionPath, *offX, *offY, *offZ, *offYaw)
	if err != nil {
		fail(fmt.Sprintf("read target map collision: %v", err))
	}
	var nativeSmokes []nativeSmoke
	if *smokeCapture != "" {
		nativeSmokes, err = loadNativeSmoke(*smokeCapture, *targetMap, *addonID)
		if err != nil {
			fail(err.Error())
		}
		for _, name := range []string{"m_VoxelFrameData", "m_nVoxelFrameDataSize", "m_nVoxelUpdate"} {
			if _, err := ds.resolve("CSmokeGrenadeProjectile", name); err != nil {
				fail(fmt.Sprintf("native smoke requires %s: %v", name, err))
			}
		}
		for _, frame := range frames {
			for _, effect := range frame.detonations {
				if effect.class == "CSmokeGrenadeProjectile" && findNativeSmoke(nativeSmokes, effect.position) == nil {
					fail(fmt.Sprintf("native smoke capture is missing the detonation at %.3f %.3f %.3f", effect.position[0], effect.position[1], effect.position[2]))
				}
			}
		}
	}
	if !*jsonOut {
		fmt.Printf("   Captured %d players, %d 64Hz frames (%.1fs)\n", len(metas), len(frames), float64(len(frames))/64.0)
	}

	// Pre-resolve CS2 field paths
	mustRes := func(cls, path string) *resolvedField {
		rf, err := ds.resolve(cls, path)
		if err != nil {
			fail(fmt.Sprintf("resolve field %s.%s: %v", cls, path, err))
		}
		return rf
	}
	optRes := func(cls, path string) *resolvedField {
		rf, _ := ds.resolve(cls, path)
		return rf
	}

	// Controller fields
	ctrlName := mustRes("CCSPlayerController", "m_iszPlayerName")
	ctrlSteam := mustRes("CCSPlayerController", "m_steamID")
	ctrlFlags := mustRes("CCSPlayerController", "m_fFlags")
	ctrlTeam := mustRes("CCSPlayerController", "m_iTeamNum")
	ctrlPendingTeam := optRes("CCSPlayerController", "m_iPendingTeamNum")
	ctrlConn := mustRes("CCSPlayerController", "m_iConnected")
	ctrlBasePawn := optRes("CCSPlayerController", "m_hPawn")
	ctrlPawn := mustRes("CCSPlayerController", "m_hPlayerPawn")
	ctrlObsPawn := optRes("CCSPlayerController", "m_hObserverPawn")
	ctrlIsHLTV := optRes("CCSPlayerController", "m_bIsHLTV")
	ctrlDesiredFOV := optRes("CCSPlayerController", "m_iDesiredFOV")
	ctrlAlive := mustRes("CCSPlayerController", "m_bPawnIsAlive")
	ctrlHealth := mustRes("CCSPlayerController", "m_iPawnHealth")
	ctrlColor := optRes("CCSPlayerController", "m_iCompTeammateColor")
	ctrlScore := optRes("CCSPlayerController", "m_iScore")
	ctrlMVPs := optRes("CCSPlayerController", "m_iMVPs")
	ctrlMoney := optRes("CCSPlayerController", "m_pInGameMoneyServices.m_iAccount")
	ctrlKills := optRes("CCSPlayerController", "m_pActionTrackingServices.m_iKills")
	ctrlDeaths := optRes("CCSPlayerController", "m_pActionTrackingServices.m_iDeaths")
	ctrlAssists := optRes("CCSPlayerController", "m_pActionTrackingServices.m_iAssists")

	// Pawn fields
	pawnCellX := mustRes("CCSPlayerPawn", "CBodyComponent.m_cellX")
	pawnCellY := mustRes("CCSPlayerPawn", "CBodyComponent.m_cellY")
	pawnCellZ := mustRes("CCSPlayerPawn", "CBodyComponent.m_cellZ")
	pawnVecX := mustRes("CCSPlayerPawn", "CBodyComponent.m_vecX")
	pawnVecY := mustRes("CCSPlayerPawn", "CBodyComponent.m_vecY")
	pawnVecZ := mustRes("CCSPlayerPawn", "CBodyComponent.m_vecZ")
	pawnModel := mustRes("CCSPlayerPawn", "CBodyComponent.m_hModel")
	pawnMeshMask := optRes("CCSPlayerPawn", "CBodyComponent.m_MeshGroupMask")
	pawnScale := optRes("CCSPlayerPawn", "CBodyComponent.m_flScale")
	pawnGraphAG2 := optRes("CCSPlayerPawn", "CBodyComponent.m_hGraphDefinitionAG2")
	pawnPrimaryGraph := optRes("CCSPlayerPawn", "CBodyComponent.m_primaryGraphId")
	pawnAnimAlgo := optRes("CCSPlayerPawn", "CBodyComponent.m_nAnimationAlgorithm")
	ag2F := resolveAG2Fields(ds)
	pawnMoveType := optRes("CCSPlayerPawn", "m_MoveType")
	pawnClrRender := optRes("CCSPlayerPawn", "m_clrRender")
	pawnEffects := optRes("CCSPlayerPawn", "m_fEffects")
	pawnRenderMode := optRes("CCSPlayerPawn", "m_nRenderMode")
	pawnAngRot := optRes("CCSPlayerPawn", "CBodyComponent.m_angRotation")
	pawnEye := mustRes("CCSPlayerPawn", "m_angEyeAngles")
	pawnSimulationTime := optRes("CCSPlayerPawn", "m_flSimulationTime")
	pawnHP := mustRes("CCSPlayerPawn", "m_iHealth")
	pawnMaxHP := optRes("CCSPlayerPawn", "m_iMaxHealth")
	pawnArmor := mustRes("CCSPlayerPawn", "m_ArmorValue")
	pawnLife := mustRes("CCSPlayerPawn", "m_lifeState")
	pawnFlags := mustRes("CCSPlayerPawn", "m_fFlags")
	pawnTeam := mustRes("CCSPlayerPawn", "m_iTeamNum")
	pawnCtrl := mustRes("CCSPlayerPawn", "m_hController")
	pawnOrigCtrl := optRes("CCSPlayerPawn", "m_hOriginalController")
	pawnScoped := optRes("CCSPlayerPawn", "m_bIsScoped")
	pawnDefusing := optRes("CCSPlayerPawn", "m_bIsDefusing")
	pawnDefuseKit := optRes("CCSPlayerPawn", "m_pItemServices.m_bHasDefuser")
	pawnWalking := optRes("CCSPlayerPawn", "m_bIsWalking")
	pawnDuck := optRes("CCSPlayerPawn", "m_pMovementServices.m_flDuckAmount")
	pawnDucked := optRes("CCSPlayerPawn", "m_pMovementServices.m_bDucked")
	pawnDucking := optRes("CCSPlayerPawn", "m_pMovementServices.m_bDucking")
	pawnProcessedCmd := optRes("CCSPlayerPawn", "m_pMovementServices.m_bHasEverProcessedCommand")
	pawnActiveWep := mustRes("CCSPlayerPawn", "m_pWeaponServices.m_hActiveWeapon")
	pawnInventory := optRes("CCSPlayerPawn", "m_pWeaponServices.m_hMyWeapons")
	pawnLastWep := optRes("CCSPlayerPawn", "m_pWeaponServices.m_hLastWeapon")
	pawnCamFOV := optRes("CCSPlayerPawn", "m_pCameraServices.m_iFOV")
	pawnCamFOVStart := optRes("CCSPlayerPawn", "m_pCameraServices.m_iFOVStart")
	pawnCamFOVTime := optRes("CCSPlayerPawn", "m_pCameraServices.m_flFOVTime")
	pawnCamFOVRate := optRes("CCSPlayerPawn", "m_pCameraServices.m_flFOVRate")
	pawnFlashDuration := optRes("CCSPlayerPawn", "m_flFlashDuration")
	pawnFlashAlpha := optRes("CCSPlayerPawn", "m_flFlashMaxAlpha")
	pawnFlashStart := optRes("CCSPlayerPawn", "m_flFlashBangTime")
	pawnDeathTime := optRes("CCSPlayerPawn", "m_flDeathTime")
	pawnClientRagdoll := optRes("CCSPlayerPawn", "m_bClientSideRagdoll")
	pawnRagdollClientSide := optRes("CCSPlayerPawn", "m_bRagdollClientSide")
	pawnRagdollEnabled := optRes("CCSPlayerPawn", "m_bRagdollEnabled")
	pawnForce := optRes("CCSPlayerPawn", "m_vecForce")
	pawnForceBone := optRes("CCSPlayerPawn", "m_nForceBone")
	pawnRagdollOrigin := optRes("CCSPlayerPawn", "m_vRagdollServerOrigin")
	pawnRagdollDamageForce := optRes("CCSPlayerPawn", "m_vRagdollDamageForce")
	pawnRagdollDamageBone := optRes("CCSPlayerPawn", "m_nRagdollDamageBone")
	pawnRagdollWeapon := optRes("CCSPlayerPawn", "m_szRagdollDamageWeaponName")
	pawnRagdollHeadshot := optRes("CCSPlayerPawn", "m_bRagdollDamageHeadshot")
	pawnDeathEyeAngles := optRes("CCSPlayerPawn", "m_qDeathEyeAngles")
	// Velocity is the first m_vecX/Y/Z on CCSPlayerPawn (low=-16384..16384);
	// the second m_vecX/Y/Z (low=-64..64) is m_vecViewOffset (eye height: 64 standing, 46 crouched).
	pawnVelX := optRes("CCSPlayerPawn", "m_vecX")
	pawnVelY := optRes("CCSPlayerPawn", "m_vecY")
	pawnVelZ := optRes("CCSPlayerPawn", "m_vecZ")
	pawnShotsFired := optRes("CCSPlayerPawn", "m_iShotsFired")
	pawnPunchTick := optRes("CCSPlayerPawn", "m_pAimPunchServices.m_predictableBaseTick")
	pawnPunchTickPart := optRes("CCSPlayerPawn", "m_pAimPunchServices.m_predictableBaseTickInterpAmount")
	pawnPunch := optRes("CCSPlayerPawn", "m_pAimPunchServices.m_predictableBaseAngle")
	pawnPunchVel := optRes("CCSPlayerPawn", "m_pAimPunchServices.m_predictableBaseAngleVel")
	pawnViewPunch := optRes("CCSPlayerPawn", "m_pCameraServices.m_vecCsViewPunchAngle")
	pawnViewPunchTick := optRes("CCSPlayerPawn", "m_pCameraServices.m_nCsViewPunchAngleTick")
	pawnViewPunchTickPart := optRes("CCSPlayerPawn", "m_pCameraServices.m_flCsViewPunchAngleTickRatio")
	var pawnViewOffZ *resolvedField
	if allZ := ds.resolveAllTopLevel("CCSPlayerPawn", "m_vecZ"); len(allZ) >= 2 {
		pawnViewOffZ = allZ[1]
	}

	// ObserverPawn fields (for local SourceTV spectator POV!)
	obsTeam := optRes("CCSObserverPawn", "m_iTeamNum")
	obsLife := optRes("CCSObserverPawn", "m_lifeState")
	obsCtrl := optRes("CCSObserverPawn", "m_hController")
	obsOrigCtrl := optRes("CCSObserverPawn", "m_hOriginalController")
	obsMode := optRes("CCSObserverPawn", "m_pObserverServices.m_iObserverMode")
	obsTarget := optRes("CCSObserverPawn", "m_pObserverServices.m_hObserverTarget")
	obsCamFOV := optRes("CCSObserverPawn", "m_pCameraServices.m_iFOVStart")

	// Team fields
	teamNum := mustRes("CCSTeam", "m_iTeamNum")
	teamScore := mustRes("CCSTeam", "m_iScore")
	teamName := optRes("CCSTeam", "m_szTeamname")

	// GameRules fields
	grRounds := optRes("CCSGameRulesProxy", "m_pGameRules.m_totalRoundsPlayed")
	grFreeze := optRes("CCSGameRulesProxy", "m_pGameRules.m_bFreezePeriod")
	grWarmup := optRes("CCSGameRulesProxy", "m_pGameRules.m_bWarmupPeriod")
	grStarted := optRes("CCSGameRulesProxy", "m_pGameRules.m_bHasMatchStarted")
	grBomb := optRes("CCSGameRulesProxy", "m_pGameRules.m_bBombPlanted")
	grRoundTime := optRes("CCSGameRulesProxy", "m_pGameRules.m_iRoundTime")
	grRoundStart := optRes("CCSGameRulesProxy", "m_pGameRules.m_fRoundStartTime")

	// Stream output PBDEMS2 directly to a temp file beside *outPath (4 MiB buffered writer),
	// then patch the 8-byte header offsets and atomically rename into place. Avoids buffering the
	// entire multi-hundred-MB converted demo in RAM.
	if !*jsonOut {
		fmt.Println("3. Synthesizing CS2 PBDEMS2 demo...")
	}
	partPath := *outPath + ".part"
	outFile, err := os.Create(partPath)
	if err != nil {
		fail(fmt.Sprintf("create output: %v", err))
	}
	cleanupPart = func() {
		_ = outFile.Close()
		_ = os.Remove(partPath)
	}
	outClosed := false
	defer func() {
		if !outClosed {
			_ = outFile.Close()
			_ = os.Remove(partPath)
		}
	}()
	out := demoStreamWriter{bw: bufio.NewWriterSize(outFile, 4<<20)}
	_, _ = out.Write([]byte("PBDEMS2\x00"))
	_, _ = out.Write(make([]byte, 8)) // fileInfoOffset (4) + spawngroupsOffset (4)

	// Prepare the target world load (inverse Auto Align offset).
	sg := proto.Clone(ds.worldSpawnGroup).(*msg.CNETMsg_SpawnGroup_Load)
	sg.Worldname = proto.String(*targetMap)
	var resources []string
	if sky.Surface != nil {
		resources = append(resources, sky.Surface.Material)
	}
	seenResources := make(map[string]bool)
	addResource := func(resource string) {
		if resource != "" && !seenResources[resource] {
			seenResources[resource] = true
			resources = append(resources, resource)
		}
	}
	for _, brush := range sky.Brushes {
		addResource(brush.Model)
	}
	// Workshop maps do not necessarily preload the same team agents as the donor map.
	// Preload the exact models referenced by the converted pawns.
	legacyPlayerAnimation := ds.fileHeader.GetPatchVersion() == 14140 || ds.fileHeader.GetPatchVersion() == 14141
	var poses [10]playerPoseWriter
	posed := false
	if !legacyPlayerAnimation {
		clips, err := loadAnimClips(*cs2Dir, ds.animResources)
		if posed = err == nil && ag2F.writable(); posed {
			for i := range poses {
				poses[i].pose.clips = clips
			}
		} else {
			if err == nil {
				err = fmt.Errorf("the template demo has no pose fields")
			}
			fmt.Printf("WARNING: players will not be animated: %v\n", err)
		}
	}
	tPlayerModel, ctPlayerModel := "agents/models/tm_phoenix/tm_phoenix.vmdl", "agents/models/ctm_sas/ctm_sas.vmdl"
	if legacyPlayerAnimation {
		tPlayerModel, ctPlayerModel = "characters/models/tm_phoenix/tm_phoenix.vmdl", "characters/models/ctm_sas/ctm_sas.vmdl"
	}
	addResource(tPlayerModel)
	addResource(ctPlayerModel)
	tPlayerModelID, ctPlayerModelID := resourceID(tPlayerModel), resourceID(ctPlayerModel)
	for _, frame := range frames {
		for _, effect := range frame.detonations {
			switch effect.class {
			case "CHEGrenadeProjectile":
				addResource(heExplosionParticle)
			case "CFlashbangProjectile":
				addResource(flashExplosionParticle)
			}
		}
		for _, player := range frame.players {
			addResource(modelPath(player.weaponClass, player.weaponDef))
			for _, held := range player.inventory {
				addResource(modelPath(held.weaponClass, held.weaponDef))
			}
		}
		for _, weapon := range frame.droppedWeapons {
			addResource(modelPath(weapon.class, weapon.definition))
		}
	}
	sg.Spawngroupmanifest, err = resourceManifest(resources)
	if err != nil {
		fail(err.Error())
	}
	sg.Creationsequence = proto.Uint32(1)
	sg.Manifestincomplete = proto.Bool(false)
	if *offX != 0 || *offY != 0 || *offZ != 0 || *offYaw != 0 {
		wy := -*offYaw
		rad := wy * math.Pi / 180.0
		c, s := math.Cos(rad), math.Sin(rad)
		wx := -(c*(*offX) - s*(*offY))
		wyPos := -(s*(*offX) + c*(*offY))
		wz := -*offZ
		sg.WorldOffsetPos = &msg.CMsgVector{X: proto.Float32(float32(wx)), Y: proto.Float32(float32(wyPos)), Z: proto.Float32(float32(wz))}
		sg.WorldOffsetAngle = &msg.CMsgQAngle{X: proto.Float32(0), Y: proto.Float32(float32(wy)), Z: proto.Float32(0)}
	}
	worldGroups := []*msg.CNETMsg_SpawnGroup_Load{sg}
	if sky.World != "" {
		group := proto.Clone(ds.skyboxSpawnGroup).(*msg.CNETMsg_SpawnGroup_Load)
		group.Worldname = proto.String(sky.World)
		group.Spawngroupmanifest = nil
		if sky.SkyboxSurface != nil {
			group.Spawngroupmanifest, err = resourceManifest([]string{sky.SkyboxSurface.Material})
			if err != nil {
				fail(err.Error())
			}
		}
		group.Spawngrouphandle = proto.Uint32(2)
		group.Creationsequence = proto.Uint32(2)
		group.WorldOffsetPos = sg.WorldOffsetPos
		group.WorldOffsetAngle = sg.WorldOffsetAngle
		worldGroups = append(worldGroups, group)
	}
	worldPackets := make([][]byte, 0, len(worldGroups))
	var spawnFooter []byte
	for _, group := range worldGroups {
		var packet netPacketBuilder
		if err := packet.addMsg(8, group); err != nil {
			fail(fmt.Sprintf("encode spawn group: %v", err))
		}
		worldPackets = append(worldPackets, packet.bytes())
		if ds.recoveryWorld {
			spawnFooter = protowire.AppendTag(spawnFooter, 3, protowire.BytesType)
			spawnFooter = protowire.AppendBytes(spawnFooter, packet.bytes())
		}
	}

	// Emit signon frames from donor (with map/addon/baselines/userinfo updated!)
	var builtStringTables *msg.CDemoStringTables
	userInfo := buildUserInfo(metas)
	avatars := buildAvatarTable(metas)
	var avatarUpdate *msg.CSVCMsg_UpdateStringTable
	if len(avatars) != 0 && ds.avatarTable != nil {
		table := proto.Clone(ds.avatarTable).(*msg.CSVCMsg_CreateStringTable)
		writeStringTable(table, avatars)
		avatarUpdate = &msg.CSVCMsg_UpdateStringTable{
			TableId:           proto.Int32(ds.avatarTableID),
			NumChangedEntries: table.NumEntries,
			StringData:        table.StringData,
		}
	}
	wroteRecovery := false
	for _, sf := range ds.signonFrames {
		payload := sf.payload
		switch sf.cmd {
		case int32(msg.EDemoCommands_DEM_Recovery):
			// Recovery records carry the donor map and its child groups.
			// Recreate just the synthetic demo's root in the same startup format.
			if ds.recoveryWorld && !wroteRecovery {
				for i, group := range worldGroups {
					load, _ := proto.Marshal(&msg.CDemoRecovery{SpawnGroupMessage: worldPackets[i]})
					created, _ := proto.Marshal(&msg.CDemoRecovery{InitialSpawnGroup: &msg.CDemoRecovery_DemoInitialSpawnGroupEntry{
						Spawngrouphandle: group.Spawngrouphandle,
						WasCreated:       proto.Bool(true),
					}})
					appendDemoFrame(&out, sf.cmd, sf.tick, load, true)
					appendDemoFrame(&out, sf.cmd, sf.tick, created, true)
				}
				wroteRecovery = true
			}
			continue
		case int32(msg.EDemoCommands_DEM_FileHeader):
			var fh msg.CDemoFileHeader
			_ = proto.Unmarshal(payload, &fh)
			fh.MapName = proto.String(*targetMap)
			fh.Addons = proto.String(*addonID)
			fh.ServerName = proto.String(portServerName)
			fh.ClientName = proto.String("SourceTV Demo")
			payload, _ = proto.Marshal(&fh)
		case int32(msg.EDemoCommands_DEM_SignonPacket):
			var dp msg.CDemoPacket
			if proto.Unmarshal(payload, &dp) == nil {
				dp.Data = rewriteNetMsgs(dp.GetData(), *targetMap, *addonID, len(avatars) != 0)
				payload, _ = proto.Marshal(&dp)
			}
		case int32(msg.EDemoCommands_DEM_StringTables):
			var st msg.CDemoStringTables
			if proto.Unmarshal(payload, &st) == nil {
				for _, t := range st.Tables {
					if t.GetTableName() == "instancebaseline" && len(ds.finalBaselines) > 0 {
						t.Items = ds.finalBaselines
					}
					switch t.GetTableName() {
					case "userinfo":
						t.Items = userInfo
						t.ItemsClientside = nil
					case "ServerAvatarOverrides":
						t.Items = avatars
						t.ItemsClientside = nil
					}
				}
				builtStringTables = &st
				payload, _ = proto.Marshal(&st)
			}
		}
		compress := sf.cmd != int32(msg.EDemoCommands_DEM_FileHeader) && sf.cmd != int32(msg.EDemoCommands_DEM_SyncTick)
		appendDemoFrame(&out, sf.cmd, sf.tick, payload, compress)
	}

	// Track recorded weapon identities across deploys, holsters and pickups.
	type weaponState struct {
		class   string
		serial  int32
		owner   uint32
		active  bool
		clip    int
		recoil  float32
		item    weaponItem
		grenade grenadeState
	}
	weapons := make(map[int32]weaponState)
	var activeWeapons [10]uint32
	var inventories [10][]uint32
	const (
		weaponAnimHolster   = uint32(10)
		weaponAnimDeploy    = uint32(11)
		weaponAnimPrimary   = uint32(100)
		weaponAnimSecondary = uint32(101)
	)
	var prevFrame tickFrame
	grenades := grenadeReplay{active: make(map[int]grenadeEntity), nativeSmokes: nativeSmokes}

	addField := func(list *[]fieldUpdate, rf *resolvedField, v any) {
		if rf != nil {
			*list = append(*list, fieldUpdate{path: rf.path, spec: rf.spec, val: v})
		}
	}

	setWeaponAnimation := func(updates *[]fieldUpdate, class string, state uint32, tick uint32) {
		addField(updates, optRes(class, "m_iWeaponGameplayAnimState"), state)
		addField(updates, optRes(class, "m_flWeaponGameplayAnimStateTimestamp"), float32(tick)/64)
	}

	// FireBullets carries sound and impact data. The weapon's networked
	// animation state and timestamp trigger the native animation for each shot.
	syncWeaponFire := func(ops *[]entityOp, bullets []fireBulletEvent, active map[int32]bool, tick uint32) {
		for _, shot := range bullets {
			weapon, exists := weapons[shot.weaponIndex]
			if !exists || weapon.serial != shot.weaponSerial {
				continue
			}
			var updates []fieldUpdate
			animation := weaponAnimPrimary
			if shot.attackType() == 1 {
				animation = weaponAnimSecondary
			} else {
				addField(&updates, optRes(weapon.class, "m_fLastShotTime"), float32(tick)/64)
			}
			if active[shot.weaponIndex] && weapon.owner == makeEHandle(int32(101+shot.slot), int32(100+shot.slot)) {
				setWeaponAnimation(&updates, weapon.class, animation, tick)
			}
			if len(updates) != 0 {
				*ops = append(*ops, entityOp{index: shot.weaponIndex, cmd: 0, updates: updates})
			}
		}
	}

	syncKnifeAttacks := func(ops *[]entityOp, attacks []knifeAttack, active map[int32]bool, tick uint32) {
		for _, attack := range attacks {
			weapon, exists := weapons[attack.weaponIndex]
			if !exists || weapon.serial != attack.weaponSerial || !active[attack.weaponIndex] ||
				weapon.owner != makeEHandle(int32(101+attack.slot), int32(100+attack.slot)) {
				continue
			}
			var updates []fieldUpdate
			setWeaponAnimation(&updates, weapon.class, uint32(attack.animation), tick)
			if len(updates) != 0 {
				*ops = append(*ops, entityOp{index: attack.weaponIndex, cmd: 0, updates: updates})
			}
		}
	}

	setWeaponBase := func(updates *[]fieldUpdate, class string, definition int, tick uint32) {
		addField(updates, optRes(class, "m_nSubclassID"), weaponSubclassID(definition))
		addField(updates, optRes(class, "CBodyComponent.m_flScale"), float32(1))
		addField(updates, optRes(class, "m_iItemDefinitionIndex"), uint32(definition))
		if class == "CC4" {
			// An empty fallback baseline does not supply the bomb's initial arming state.
			addField(updates, optRes(class, "m_bStartedArming"), false)
		}
		if syntheticWeaponBaselines[class] {
			if legacyPlayerAnimation {
				addField(updates, optRes(class, "CBodyComponent.m_nAnimationAlgorithm"), uint32(6))
			}
			addField(updates, optRes(class, "m_bAnimGraphUpdateEnabled"), true)
			addField(updates, optRes(class, "m_bAnimatedEveryTick"), true)
			addField(updates, optRes(class, "m_flAnimTime"), float32(tick)/64)
			addField(updates, optRes(class, "m_flGravityScale"), float32(1))
			addField(updates, optRes(class, "m_hOwner"), cs2InvalidHandle)
			addField(updates, optRes(class, "m_hEffectEntity"), cs2InvalidHandle)
		}
		if model := modelPath(class, definition); model != "" {
			addField(updates, optRes(class, "CBodyComponent.m_hModel"), resourceID(model))
		}
	}
	setWeaponItem := func(updates *[]fieldUpdate, class string, item weaponItem) {
		addField(updates, optRes(class, "m_bInitialized"), true)
		addField(updates, optRes(class, "m_OriginalOwnerXuidLow"), item.ownerLow)
		addField(updates, optRes(class, "m_OriginalOwnerXuidHigh"), item.ownerHigh)
		addField(updates, optRes(class, "m_iAccountID"), item.account)
		addField(updates, optRes(class, "m_iItemIDLow"), item.itemLow)
		addField(updates, optRes(class, "m_iItemIDHigh"), item.itemHigh)
		addField(updates, optRes(class, "m_iEntityQuality"), item.quality)
		addField(updates, optRes(class, "m_szCustomName"), item.name)
		addField(updates, optRes(class, "m_nFallbackPaintKit"), item.paintKit)
		addField(updates, optRes(class, "m_nFallbackSeed"), item.seed)
		addField(updates, optRes(class, "m_flFallbackWear"), item.wear)
		addField(updates, optRes(class, "m_nFallbackStatTrak"), item.statTrak)

		// The flattened serializer lists the local attributes first and the demo's
		// networked dynamic attributes second. Replace both donor lists at creation.
		lists := ds.resolveAllTopLevel(class, "m_Attributes")
		if len(lists) != 2 {
			return
		}
		list := lists[1]
		attributeSchema := ds.serializers[serKey{name: list.spec.subSerName, ver: list.spec.subSerVer}]
		if attributeSchema == nil {
			return
		}
		definitionIndex, hasDefinition := attributeSchema.byName["m_iAttributeDefinitionIndex"]
		valueIndex, hasValue := attributeSchema.byName["m_iRawValue32"]
		if !hasDefinition || !hasValue {
			return
		}
		addField(updates, lists[0], uint32(0))
		addField(updates, list, uint32(len(item.attributes)))
		for i, attribute := range item.attributes {
			definition := &resolvedField{path: []int{list.path[0], i, definitionIndex}, spec: attributeSchema.fields[definitionIndex]}
			value := &resolvedField{path: []int{list.path[0], i, valueIndex}, spec: attributeSchema.fields[valueIndex]}
			addField(updates, definition, attribute.definition)
			// Integers such as sticker IDs and StatTrak are float-sized raw bits on the wire.
			addField(updates, value, math.Float32frombits(attribute.raw))
			for _, entry := range []struct {
				name  string
				value any
			}{
				{"m_flInitialValue", math.Float32frombits(attribute.initial)},
				{"m_nRefundableCurrency", attribute.refundable},
				{"m_bSetBonus", attribute.setBonus},
			} {
				if index, ok := attributeSchema.byName[entry.name]; ok {
					field := &resolvedField{path: []int{list.path[0], i, index}, spec: attributeSchema.fields[index]}
					addField(updates, field, entry.value)
				}
			}
		}
	}
	setWeaponOwner := func(updates *[]fieldUpdate, class string, pawnHandle uint32, effects uint32) {
		addField(updates, optRes(class, "m_hOwnerEntity"), pawnHandle)
		addField(updates, optRes(class, "CBodyComponent.m_hParent"), pawnHandle)
		addField(updates, optRes(class, "m_fEffects"), effects)
		if pawnHandle != cs2InvalidHandle {
			// A carried weapon has a zero local transform. The flight transform is world-space.
			cell, offset := worldToCellVec(0)
			for _, axis := range []string{"X", "Y", "Z"} {
				addField(updates, optRes(class, "CBodyComponent.m_cell"+axis), cell)
				addField(updates, optRes(class, "CBodyComponent.m_vec"+axis), offset)
			}
			addField(updates, optRes(class, "CBodyComponent.m_angRotation"), [3]float32{})
			addField(updates, optRes(class, "m_MoveType"), uint32(0)) // MOVETYPE_NONE while parented
		} else {
			addField(updates, optRes(class, "m_MoveType"), uint32(5)) // MOVETYPE_VPHYSICS while loose
		}
	}

	// The weapon in a player's hands follows the player's skeleton. Holstered and loose weapons
	// pose themselves, and a loose one is not attached to anybody.
	setWeaponSkeleton := func(updates *[]fieldUpdate, class string, active, loose bool) {
		if legacyPlayerAnimation {
			return
		}
		algorithm, masters, attachment := uint32(algorithmSequence), int32(0), uint32(973653956)
		if active {
			algorithm, masters = algorithmFollowsSkeleton, 1
		}
		if loose {
			attachment = 0
		}
		appendAlgorithm(updates, optRes(class, "CBodyComponent.m_nAnimationAlgorithm"), algorithm)
		addField(updates, optRes(class, "CBodyComponent.m_nSecondarySkeletonMasterCount"), masters)
		addField(updates, optRes(class, "CBodyComponent.m_hierarchyAttachName"), attachment)
	}

	setPawnTeam := func(updates *[]fieldUpdate, team int) {
		model, mask := tPlayerModelID, uint64(1)
		if team == 3 {
			// 5 draws the agent's own hands. 9 hides them for a custom glove, which CS:GO demos do not get.
			model, mask = ctPlayerModelID, 5
		}
		if legacyPlayerAnimation {
			mask = 5
			if team == 3 {
				mask = 13
			}
		}
		addField(updates, pawnTeam, uint32(team))
		addField(updates, pawnModel, model)
		addField(updates, pawnMeshMask, mask)
	}

	setCameraZoom := func(updates *[]fieldUpdate, zoom cameraZoom, tick uint32) {
		addField(updates, pawnCamFOV, zoom.fov)
		addField(updates, pawnCamFOVStart, zoom.start)
		addField(updates, pawnCamFOVTime, float32(tick)/64)
		addField(updates, pawnCamFOVRate, zoom.rate)
	}
	setRecoil := func(updates *[]fieldUpdate, recoil recoilSnap, aim, view bool, tick uint32) {
		if aim {
			addField(updates, pawnPunchTick, int32(tick))
			addField(updates, pawnPunchTickPart, float32(0))
			addField(updates, pawnPunch, recoil.aim)
			addField(updates, pawnPunchVel, recoil.aimVel)
		}
		if view {
			addField(updates, pawnViewPunch, recoil.view)
			addField(updates, pawnViewPunchTick, int32(tick))
			addField(updates, pawnViewPunchTickPart, float32(0))
		}
	}
	setFlash := func(updates *[]fieldUpdate, player playerSnap, tick uint32) {
		addField(updates, pawnFlashDuration, player.flashTime)
		addField(updates, pawnFlashAlpha, player.flashAlpha)
		if player.flashTime > 0 {
			addField(updates, pawnFlashStart, float32(tick)/64)
		}
	}

	applyDeath := func(updates *[]fieldUpdate, player playerSnap, death deathSnap, tick uint32) {
		cx, vx := worldToCellVec(float64(death.origin[0]))
		cy, vy := worldToCellVec(float64(death.origin[1]))
		cz, vz := worldToCellVec(float64(death.origin[2]))
		addField(updates, pawnCellX, cx)
		addField(updates, pawnCellY, cy)
		addField(updates, pawnCellZ, cz)
		addField(updates, pawnVecX, vx)
		addField(updates, pawnVecY, vy)
		addField(updates, pawnVecZ, vz)
		addField(updates, pawnVelX, death.velocity[0])
		addField(updates, pawnVelY, death.velocity[1])
		addField(updates, pawnVelZ, death.velocity[2])
		addField(updates, pawnLife, uint32(1)) // LIFE_DYING signals the native client ragdoll.
		addField(updates, pawnMoveType, uint32(0))
		addField(updates, pawnDeathTime, float32(tick)/64)
		addField(updates, pawnClientRagdoll, true)
		addField(updates, pawnRagdollClientSide, true)
		addField(updates, pawnRagdollEnabled, true)
		addField(updates, pawnForce, death.force)
		addField(updates, pawnRagdollDamageForce, death.force)
		// Source 1's physics bone indices differ. CS2's unbound impulse uses -1.
		addField(updates, pawnForceBone, int32(-1))
		addField(updates, pawnRagdollDamageBone, int32(-1))
		addField(updates, pawnRagdollOrigin, death.origin)
		addField(updates, pawnRagdollWeapon, death.weapon)
		addField(updates, pawnRagdollHeadshot, death.headshot)
		addField(updates, pawnDeathEyeAngles, [3]float32{player.pitch, player.yaw, 0})
	}

	syncWeapon := func(ops *[]entityOp, player weaponSnap, active, deployed bool, pawnHandle, tick uint32) uint32 {
		classID, known := ds.baselineClasses[player.weaponClass]
		if !known || player.weaponIndex == 0 {
			return cs2InvalidHandle
		}
		index := player.weaponIndex
		serial := player.weaponSerial
		handle := makeEHandle(index, serial)
		state := weaponState{class: player.weaponClass, serial: serial, owner: pawnHandle, active: active, clip: player.weaponClip, recoil: player.weaponRecoil, item: player.weaponItem, grenade: player.grenade}
		prior, existed := weapons[index]
		created := !existed || prior.serial != serial || prior.class != state.class
		ownerChanged := created || prior.owner != pawnHandle
		cls := state.class
		var u []fieldUpdate
		if created {
			setWeaponBase(&u, cls, player.weaponDef, tick)
		}
		if ownerChanged {
			setWeaponOwner(&u, cls, pawnHandle, 32) // EF_NODRAW applies to the server weapon entity when carried.
			addField(&u, optRes(cls, "m_flSimulationTime"), float32(tick)/64)
			if syntheticWeaponBaselines[cls] {
				addField(&u, optRes(cls, "m_hPrevOwner"), pawnHandle)
			}
		}
		if ownerChanged || prior.active != active {
			setWeaponSkeleton(&u, cls, active, false)
		}
		if created || !prior.item.equal(state.item) {
			mesh := recordedWeaponMesh(player.weaponDef, state.item)
			if created || mesh != recordedWeaponMesh(player.weaponDef, prior.item) {
				addField(&u, optRes(cls, "CBodyComponent.m_MeshGroupMask"), mesh)
			}
			setWeaponItem(&u, cls, state.item)
		}
		grenadeAnimation := state.grenade.animation()
		if ownerChanged || deployed || (active && prior.grenade.animation() != grenadeAnimation) {
			// An instance baseline can describe a holstered weapon. Native GOTV
			// deploys carry the equipped animation state and its server time.
			if !active {
				grenadeAnimation = weaponAnimHolster
			} else if grenadeAnimation == 0 {
				grenadeAnimation = weaponAnimDeploy
			}
			setWeaponAnimation(&u, cls, grenadeAnimation, tick)
		}
		if active && (ownerChanged || deployed) {
			addField(&u, optRes(cls, "m_iState"), uint32(2)) // WEAPON_IS_ACTIVE
			addField(&u, optRes(cls, "m_nDeployTick"), uint32(tick<<1))
		}
		if created || state.grenade != prior.grenade {
			grenade := state.grenade
			addField(&u, optRes(cls, "m_bIsHeldByPlayer"), grenade.held)
			addField(&u, optRes(cls, "m_bPinPulled"), grenade.pin)
			addField(&u, optRes(cls, "m_bRedraw"), grenade.redraw)
			addField(&u, optRes(cls, "m_bThrowAnimating"), grenade.throwTime > 0 || grenade.redraw)
			addField(&u, optRes(cls, "m_flThrowStrength"), grenade.strength)
			if created || grenade.throwTime != prior.grenade.throwTime {
				var throwTime float32
				if grenade.throwTime > 0 {
					// Native CS2 schedules the spawn 100 ms after releasing the pin.
					throwTime = float32(tick)/64 + 0.1
				}
				addField(&u, optRes(cls, "m_fThrowTime"), throwTime)
			}
		}
		if created || prior.clip != state.clip {
			addField(&u, optRes(cls, "m_iClip1"), int32(state.clip))
		}
		if created || prior.recoil != state.recoil {
			addField(&u, optRes(cls, "m_flRecoilIndex"), state.recoil)
		}
		if created || len(u) != 0 {
			var cmd uint32
			if created {
				cmd = 2
			}
			*ops = append(*ops, entityOp{index: index, cmd: cmd, classID: classID, serial: serial, updates: u})
			weapons[index] = state
		}
		return handle
	}

	syncPlayerWeapons := func(ops *[]entityOp, updates *[]fieldUpdate, slot int, player playerSnap, pawnHandle, tick uint32, first bool) uint32 {
		active := cs2InvalidHandle
		var handles []uint32
		if player.alive {
			deployed := activeWeapons[slot] != makeEHandle(player.weaponIndex, player.weaponSerial)
			active = syncWeapon(ops, player.weaponSnap, true, deployed, pawnHandle, tick)
			if active != cs2InvalidHandle {
				handles = append(handles, active)
			}
			for _, held := range player.inventory {
				if handle := syncWeapon(ops, held, false, false, pawnHandle, tick); handle != cs2InvalidHandle {
					handles = append(handles, handle)
				}
			}
		}
		slices.Sort(handles)
		if pawnInventory != nil && (first || !slices.Equal(inventories[slot], handles)) {
			addField(updates, pawnInventory, uint32(len(handles)))
			for i, handle := range handles {
				field := &resolvedField{path: append(slices.Clone(pawnInventory.path), i), spec: &fieldSpec{baseType: "CHandle"}}
				addField(updates, field, handle)
			}
			inventories[slot] = handles
		}
		return active
	}

	visibleDrops := make(map[int32]droppedWeapon)
	syncDroppedWeapons := func(ops *[]entityOp, drops []droppedWeapon, owned map[int32]bool, tick uint32) {
		const weaponAnimDropped = 50
		next := make(map[int32]droppedWeapon, len(drops))
		for _, drop := range drops {
			if owned[drop.index] {
				continue
			}
			next[drop.index] = drop
			if prior, visible := visibleDrops[drop.index]; visible && prior.equal(drop) {
				continue
			}
			class := drop.class
			prior, exists := weapons[drop.index]
			created := !exists || prior.serial != drop.serial || prior.class != class
			var u []fieldUpdate
			var cmd uint32
			if created {
				cmd = 2
				setWeaponBase(&u, class, drop.definition, tick)
			}
			if created || !prior.item.equal(drop.item) {
				mesh := recordedWeaponMesh(drop.definition, drop.item)
				if created || mesh != recordedWeaponMesh(drop.definition, prior.item) {
					addField(&u, optRes(class, "CBodyComponent.m_MeshGroupMask"), mesh)
				}
				setWeaponItem(&u, class, drop.item)
			}
			if created || prior.clip != drop.clip {
				addField(&u, optRes(class, "m_iClip1"), int32(drop.clip))
			}
			if before, visible := visibleDrops[drop.index]; created || !visible || before.serial != drop.serial {
				setWeaponOwner(&u, class, cs2InvalidHandle, 0)
				setWeaponSkeleton(&u, class, false, true)
				setWeaponAnimation(&u, class, weaponAnimDropped, tick)
			}
			for axis, name := range []string{"X", "Y", "Z"} {
				cell, offset := worldToCellVec(drop.origin[axis])
				addField(&u, optRes(class, "CBodyComponent.m_cell"+name), cell)
				addField(&u, optRes(class, "CBodyComponent.m_vec"+name), offset)
			}
			addField(&u, optRes(class, "CBodyComponent.m_angRotation"), drop.angles)
			addField(&u, optRes(class, "m_flSimulationTime"), float32(tick)/64)
			*ops = append(*ops, entityOp{index: drop.index, cmd: cmd, classID: ds.baselineClasses[class], serial: drop.serial, updates: u})
			weapons[drop.index] = weaponState{class: class, serial: drop.serial, owner: cs2InvalidHandle, clip: drop.clip, item: drop.item}
		}
		for index, drop := range visibleDrops {
			if _, stillVisible := next[index]; stillVisible || owned[index] {
				continue
			}
			var u []fieldUpdate
			addField(&u, optRes(drop.class, "m_fEffects"), uint32(32))
			if len(u) != 0 {
				*ops = append(*ops, entityOp{index: index, cmd: 0, updates: u})
			}
		}
		visibleDrops = next
	}

	serverTick0 := ds.startServerTick
	if serverTick0 == 0 {
		serverTick0 = 1487
	}
	lastEntTick := serverTick0
	for fi, tf := range frames {
		demoTick := int32(fi + 1)
		srvTick := serverTick0 + uint32(fi)
		var pkt netPacketBuilder

		if fi == 0 {
			// Emit server/demo sync header (msg 334) + target map world spawn group
			pkt.addRaw(334, []byte{0x08, 0x00, 0x10, 0x18, 0x18, 0x00, 0x25, 0x00, 0x00, 0x00, 0x00})
			if !ds.recoveryWorld {
				for _, group := range worldGroups {
					if err := pkt.addMsg(8, group); err != nil {
						fail(fmt.Sprintf("encode world group: %v", err))
					}
				}
			}
		}

		// CNETMsg_Tick
		if err := pkt.addMsg(4, &msg.CNETMsg_Tick{
			Tick:                            proto.Uint32(srvTick),
			HostComputationtime:             proto.Uint32(1500),
			HostComputationtimeStdDeviation: proto.Uint32(100),
			HostUnfilteredFrametime:         proto.Uint32(15625),
		}); err != nil {
			fail(fmt.Sprintf("encode tick message: %v", err))
		}
		if fi == 1 && avatarUpdate != nil {
			// Deliver again after the initial entities, when the player avatars are registered.
			enableReliableAvatars(&pkt)
			if err := pkt.addMsg(45, avatarUpdate); err != nil {
				fail(fmt.Sprintf("encode avatar table update: %v", err))
			}
		}

		var ops []entityOp
		activeIndices := make(map[int32]bool, len(metas))
		ownedIndices := make(map[int32]bool, len(metas)*3)
		for _, player := range tf.players {
			if player.valid && player.alive {
				if player.weaponIndex != 0 {
					activeIndices[player.weaponIndex] = true
					ownedIndices[player.weaponIndex] = true
				}
				for _, held := range player.inventory {
					ownedIndices[held.weaponIndex] = true
				}
			}
		}
		syncDroppedWeapons(&ops, tf.droppedWeapons, ownedIndices, srvTick)
		ops = append(ops, grenades.sync(ds, tf, srvTick)...)
		if fi == 0 {
			ops = append(ops, skyEntities...)
			// Ent 0: CWorld
			if cid, ok := ds.classIDByName["CWorld"]; ok {
				ops = append(ops, entityOp{index: 0, cmd: 2, classID: cid, serial: 1})
			}
			// Ent 1..10: CCSPlayerController
			ctrlCID := ds.classIDByName["CCSPlayerController"]
			for _, m := range metas {
				ps := tf.players[m.slot]
				pawnEnt := int32(101 + m.slot)
				pawnHandle := makeEHandle(pawnEnt, int32(100+m.slot))
				var u []fieldUpdate
				addField(&u, ctrlName, m.name)
				addField(&u, ctrlSteam, m.steamID)
				addField(&u, ctrlFlags, uint32(0)) // The donor baseline can carry FL_CONTROLLER_FAKECLIENT.
				team0 := ps.team
				if team0 == 0 {
					team0 = m.team
				}
				addField(&u, ctrlTeam, uint32(team0))
				addField(&u, ctrlPendingTeam, uint32(team0))
				addField(&u, ctrlConn, uint32(0)) // PlayerConnected
				addField(&u, ctrlBasePawn, pawnHandle)
				addField(&u, ctrlPawn, pawnHandle)
				addField(&u, ctrlAlive, ps.alive)
				addField(&u, ctrlHealth, uint32(max(0, ps.health)))
				addField(&u, ctrlColor, int32(m.slot%5))
				addField(&u, ctrlScore, int32(ps.score))
				addField(&u, ctrlMVPs, int32(ps.mvps))
				addField(&u, ctrlMoney, int32(ps.money))
				addField(&u, ctrlKills, int32(ps.kills))
				addField(&u, ctrlDeaths, int32(ps.deaths))
				addField(&u, ctrlAssists, int32(ps.assists))
				ops = append(ops, entityOp{
					index:   int32(m.slot + 1),
					cmd:     2,
					classID: ctrlCID,
					serial:  int32(10 + m.slot),
					updates: u,
				})
			}
			// Ent 11: Local SourceTV spectator CCSPlayerController (slot 10, matches ServerInfo.player_slot=10)
			// + Ent 111: CCSObserverPawn so POV spectating (spec_player / spec_mode 4) works!
			obsPawnEnt := int32(111)
			obsPawnHandle := makeEHandle(obsPawnEnt, 111)
			hltvCtrlHandle := makeEHandle(11, 20)
			firstTargetHandle := makeEHandle(101, 100)
			if len(metas) > 0 {
				for _, m := range metas {
					if tf.players[m.slot].alive {
						firstTargetHandle = makeEHandle(int32(101+m.slot), int32(100+m.slot))
						break
					}
				}
			}
			{
				var hu []fieldUpdate
				addField(&hu, ctrlName, "SourceTV")
				addField(&hu, ctrlTeam, uint32(1)) // Spectator
				addField(&hu, ctrlPendingTeam, uint32(1))
				addField(&hu, ctrlConn, uint32(0)) // PlayerConnected
				addField(&hu, ctrlIsHLTV, true)
				addField(&hu, ctrlDesiredFOV, uint32(90))
				addField(&hu, ctrlBasePawn, obsPawnHandle)
				addField(&hu, ctrlObsPawn, obsPawnHandle)
				addField(&hu, ctrlAlive, false)
				ops = append(ops, entityOp{
					index:   11,
					cmd:     2,
					classID: ctrlCID,
					serial:  20,
					updates: hu,
				})
			}
			if obsCID, ok := ds.baselineClasses["CCSObserverPawn"]; ok {
				var ou []fieldUpdate
				addField(&ou, obsTeam, uint32(1))
				addField(&ou, obsLife, uint32(2))
				addField(&ou, obsCtrl, hltvCtrlHandle)
				addField(&ou, obsOrigCtrl, hltvCtrlHandle)
				addField(&ou, obsMode, uint32(2)) // OBS_MODE_IN_EYE (first-person POV!)
				addField(&ou, obsTarget, firstTargetHandle)
				addField(&ou, obsCamFOV, uint32(90))
				ops = append(ops, entityOp{
					index:   obsPawnEnt,
					cmd:     2,
					classID: obsCID,
					serial:  111,
					updates: ou,
				})
			}
			// Ent 65..68: CCSTeam (slots 1..64 are strictly reserved for CCSPlayerController!)
			teamCID := ds.classIDByName["CCSTeam"]
			teamDefs := []struct {
				idx   int32
				num   uint32
				name  string
				score int32
			}{
				{65, 0, "Unassigned", 0},
				{66, 1, "Spectator", 0},
				{67, 2, "TERRORIST", int32(tf.tScore)},
				{68, 3, "CT", int32(tf.ctScore)},
			}
			for _, td := range teamDefs {
				var u []fieldUpdate
				addField(&u, teamNum, td.num)
				addField(&u, teamScore, td.score)
				addField(&u, teamName, td.name)
				ops = append(ops, entityOp{index: td.idx, cmd: 2, classID: teamCID, serial: 50 + td.idx, updates: u})
			}
			// Ent 69: CCSGameRulesProxy
			if grCID, ok := ds.classIDByName["CCSGameRulesProxy"]; ok {
				var u []fieldUpdate
				addField(&u, grRounds, int32(max(0, tf.roundNum-1)))
				addField(&u, grFreeze, tf.freeze)
				addField(&u, grWarmup, false)
				addField(&u, grStarted, true)
				addField(&u, grBomb, tf.bombPlanted)
				addField(&u, grRoundTime, tf.roundTime)
				addField(&u, grRoundStart, float32(srvTick)/64.0)
				ops = append(ops, entityOp{index: 69, cmd: 2, classID: grCID, serial: 60, updates: u})
			}
			// Ent 70: CCSPlayerResource
			if prCID, ok := ds.classIDByName["CCSPlayerResource"]; ok {
				ops = append(ops, entityOp{index: 70, cmd: 2, classID: prCID, serial: 61})
			}
			// Ent 101..110: CCSPlayerPawn + Ent 201..210: initial active weapons
			pawnCID := ds.classIDByName["CCSPlayerPawn"]
			for _, m := range metas {
				ps := tf.players[m.slot]
				pawnEnt := int32(101 + m.slot)
				pawnHandle := makeEHandle(pawnEnt, int32(100+m.slot))
				ctrlHandle := makeEHandle(int32(m.slot+1), int32(10+m.slot))
				var u []fieldUpdate
				wepHandle := syncPlayerWeapons(&ops, &u, m.slot, ps, pawnHandle, srvTick, true)
				activeWeapons[m.slot] = wepHandle

				cx, vx := worldToCellVec(ps.x)
				cy, vy := worldToCellVec(ps.y)
				cz, vz := worldToCellVec(ps.z)
				team0 := ps.team
				if team0 == 0 {
					team0 = m.team
				}
				life := uint32(0) // LIFE_ALIVE
				if !ps.alive {
					life = 2 // LIFE_DEAD
				}
				addField(&u, pawnCellX, cx)
				addField(&u, pawnCellY, cy)
				addField(&u, pawnCellZ, cz)
				addField(&u, pawnVecX, vx)
				addField(&u, pawnVecY, vy)
				addField(&u, pawnVecZ, vz)
				addField(&u, pawnSimulationTime, float32(srvTick)/64)
				setPawnTeam(&u, team0)
				addField(&u, pawnScale, float32(1.0))
				addField(&u, pawnMoveType, uint32(2)) // MOVETYPE_WALK
				if legacyPlayerAnimation {
					addField(&u, pawnAnimAlgo, uint32(8))
				} else {
					addField(&u, pawnGraphAG2, resourceID(worldModelGraph))
					addField(&u, pawnPrimaryGraph, resourceID(worldModelGraph))
					appendAlgorithm(&u, pawnAnimAlgo, algorithmGraph)
					poses[m.slot].writeActiveWeapon(&u, ag2F, wepHandle, true)
					if posed {
						poses[m.slot].write(&u, ag2F, poseInputOf(&frames[fi], m.slot), wepHandle, srvTick)
					}
				}
				addField(&u, pawnClrRender, uint32(0xFFFFFFFF))
				addField(&u, pawnEffects, uint32(0))
				addField(&u, pawnRenderMode, uint32(0))
				addField(&u, pawnAngRot, [3]float32{0, ps.bodyYaw, 0})
				addField(&u, pawnEye, [3]float32{ps.pitch, ps.yaw, 0})
				addField(&u, pawnHP, int32(max(0, ps.health)))
				setFlash(&u, ps, srvTick)
				addField(&u, pawnMaxHP, int32(100))
				addField(&u, pawnArmor, int32(max(0, ps.armor)))
				addField(&u, pawnLife, life)
				addField(&u, pawnFlags, ps.flags)
				addField(&u, pawnCtrl, ctrlHandle)
				addField(&u, pawnOrigCtrl, ctrlHandle)
				addField(&u, pawnScoped, ps.scoped)
				addField(&u, pawnDefusing, ps.defusing)
				addField(&u, pawnDefuseKit, ps.defuser)
				addField(&u, pawnWalking, ps.walking)
				addField(&u, pawnDuck, ps.duckAmount)
				addField(&u, pawnDucked, ps.ducked)
				addField(&u, pawnDucking, ps.ducking)
				// Client movement services skip AG2 pose/skeleton evaluation until a command has been processed.
				addField(&u, pawnProcessedCmd, true)
				addField(&u, pawnActiveWep, wepHandle)
				addField(&u, pawnLastWep, cs2InvalidHandle)
				setCameraZoom(&u, ps.cameraZoom, srvTick)
				addField(&u, pawnViewOffZ, ps.viewHeight)
				addField(&u, pawnVelX, ps.vx)
				addField(&u, pawnVelY, ps.vy)
				addField(&u, pawnVelZ, ps.vz)
				addField(&u, pawnShotsFired, ps.shotsFired)
				setRecoil(&u, ps.recoilKick, true, true, srvTick)
				ops = append(ops, entityOp{index: pawnEnt, cmd: 2, classID: pawnCID, serial: int32(100 + m.slot), updates: u})

			}

			syncWeaponFire(&ops, tf.bullets, activeIndices, srvTick)
			syncKnifeAttacks(&ops, tf.knifeAttacks, activeIndices, srvTick)
			pe, err := buildPacketEntities(ds, ops, 4096, false, 0, int32(srvTick), uint32(len(worldGroups)))
			if err != nil {
				fail(fmt.Sprintf("build full packet entities: %v", err))
			}
			if err := pkt.addMsg(55, pe); err != nil {
				fail(fmt.Sprintf("encode full packet entities: %v", err))
			}
		} else {
			// Delta updates
			if tf.tScore != prevFrame.tScore {
				var u []fieldUpdate
				addField(&u, teamScore, int32(tf.tScore))
				ops = append(ops, entityOp{index: 67, cmd: 0, updates: u})
			}
			if tf.ctScore != prevFrame.ctScore {
				var u []fieldUpdate
				addField(&u, teamScore, int32(tf.ctScore))
				ops = append(ops, entityOp{index: 68, cmd: 0, updates: u})
			}
			if tf.roundNum != prevFrame.roundNum || tf.freeze != prevFrame.freeze || tf.bombPlanted != prevFrame.bombPlanted {
				var u []fieldUpdate
				addField(&u, grRounds, int32(max(0, tf.roundNum-1)))
				addField(&u, grFreeze, tf.freeze)
				addField(&u, grBomb, tf.bombPlanted)
				if tf.roundNum != prevFrame.roundNum || tf.freeze != prevFrame.freeze {
					addField(&u, grRoundTime, tf.roundTime)
					addField(&u, grRoundStart, float32(srvTick)/64)
				}
				ops = append(ops, entityOp{index: 69, cmd: 0, updates: u})
			}

			for _, m := range metas {
				ps := tf.players[m.slot]
				pp := prevFrame.players[m.slot]
				if !ps.valid {
					continue
				}
				// Controller delta
				var cu []fieldUpdate
				if ps.alive != pp.alive {
					addField(&cu, ctrlAlive, ps.alive)
				}
				if ps.health != pp.health {
					addField(&cu, ctrlHealth, uint32(max(0, ps.health)))
				}
				if ps.team != pp.team {
					addField(&cu, ctrlTeam, uint32(ps.team))
					addField(&cu, ctrlPendingTeam, uint32(ps.team))
				}
				if ps.kills != pp.kills {
					addField(&cu, ctrlKills, int32(ps.kills))
				}
				if ps.deaths != pp.deaths {
					addField(&cu, ctrlDeaths, int32(ps.deaths))
				}
				if ps.assists != pp.assists {
					addField(&cu, ctrlAssists, int32(ps.assists))
				}
				if ps.score != pp.score {
					addField(&cu, ctrlScore, int32(ps.score))
				}
				if ps.money != pp.money {
					addField(&cu, ctrlMoney, int32(ps.money))
				}
				if len(cu) > 0 {
					ops = append(ops, entityOp{index: int32(m.slot + 1), cmd: 0, updates: cu})
				}

				pawnEnt := int32(101 + m.slot)
				pawnHandle := makeEHandle(pawnEnt, int32(100+m.slot))
				var pu []fieldUpdate
				wepHandle := syncPlayerWeapons(&ops, &pu, m.slot, ps, pawnHandle, srvTick, false)
				lastWeapon := activeWeapons[m.slot]
				wepChanged := lastWeapon != wepHandle
				activeWeapons[m.slot] = wepHandle

				// Pawn delta
				if ps.team != pp.team {
					setPawnTeam(&pu, ps.team)
				}
				if ps.alive && (!pp.alive || ps.x != pp.x || ps.y != pp.y || ps.z != pp.z) {
					cx, vx := worldToCellVec(ps.x)
					cy, vy := worldToCellVec(ps.y)
					cz, vz := worldToCellVec(ps.z)
					addField(&pu, pawnCellX, cx)
					addField(&pu, pawnCellY, cy)
					addField(&pu, pawnCellZ, cz)
					addField(&pu, pawnVecX, vx)
					addField(&pu, pawnVecY, vy)
					addField(&pu, pawnVecZ, vz)
				}
				if ps.alive {
					// The client interpolates by this clock, also while a player only turns.
					addField(&pu, pawnSimulationTime, float32(srvTick)/64)
				}
				if ps.pitch != pp.pitch || ps.yaw != pp.yaw {
					addField(&pu, pawnEye, [3]float32{ps.pitch, ps.yaw, 0})
				}
				if ps.bodyYaw != pp.bodyYaw {
					addField(&pu, pawnAngRot, [3]float32{0, ps.bodyYaw, 0})
				}
				if ps.alive && (!pp.alive || ps.vx != pp.vx || ps.vy != pp.vy || ps.vz != pp.vz) {
					addField(&pu, pawnVelX, ps.vx)
					addField(&pu, pawnVelY, ps.vy)
					addField(&pu, pawnVelZ, ps.vz)
				}
				if ps.health != pp.health {
					addField(&pu, pawnHP, int32(max(0, ps.health)))
				}
				if ps.armor != pp.armor {
					addField(&pu, pawnArmor, int32(max(0, ps.armor)))
				}
				if ps.alive != pp.alive {
					if ps.alive {
						addField(&pu, pawnLife, uint32(0))
						addField(&pu, pawnMoveType, uint32(2))
						addField(&pu, pawnClientRagdoll, false)
						addField(&pu, pawnRagdollClientSide, false)
					} else {
						death, ok := tf.deaths[m.slot]
						if !ok {
							death.origin = [3]float32{float32(ps.x), float32(ps.y), float32(ps.z)}
							death.velocity = [3]float32{ps.vx, ps.vy, ps.vz}
						}
						applyDeath(&pu, ps, death, srvTick)
					}
				}
				if ps.flags != pp.flags {
					addField(&pu, pawnFlags, ps.flags)
				}
				if ps.scoped != pp.scoped {
					addField(&pu, pawnScoped, ps.scoped)
				}
				if ps.defusing != pp.defusing {
					addField(&pu, pawnDefusing, ps.defusing)
				}
				if ps.defuser != pp.defuser {
					addField(&pu, pawnDefuseKit, ps.defuser)
				}
				if ps.flashTime != pp.flashTime || ps.flashAlpha != pp.flashAlpha {
					setFlash(&pu, ps, srvTick)
				}
				if ps.cameraZoom != pp.cameraZoom {
					setCameraZoom(&pu, ps.cameraZoom, srvTick)
				}
				if ps.walking != pp.walking {
					addField(&pu, pawnWalking, ps.walking)
				}
				if ps.duckAmount != pp.duckAmount {
					addField(&pu, pawnDuck, ps.duckAmount)
				}
				if ps.ducked != pp.ducked {
					addField(&pu, pawnDucked, ps.ducked)
				}
				if ps.ducking != pp.ducking {
					addField(&pu, pawnDucking, ps.ducking)
				}
				if ps.viewHeight != pp.viewHeight {
					addField(&pu, pawnViewOffZ, ps.viewHeight)
				}
				if ps.shotsFired != pp.shotsFired {
					addField(&pu, pawnShotsFired, ps.shotsFired)
				}
				aimKick, viewKick := ps.recoilKick.kicks(pp.recoilKick)
				setRecoil(&pu, ps.recoilKick, aimKick, viewKick, srvTick)
				if !legacyPlayerAnimation {
					poses[m.slot].writeActiveWeapon(&pu, ag2F, wepHandle, false)
				}
				if posed && ps.alive {
					poses[m.slot].write(&pu, ag2F, poseInputOf(&frames[fi], m.slot), wepHandle, srvTick)
				} else {
					poses[m.slot].rest()
				}
				if wepChanged {
					addField(&pu, pawnActiveWep, wepHandle)
					addField(&pu, pawnLastWep, lastWeapon)
					if lastWeapon != cs2InvalidHandle {
						index := int32(lastWeapon & 0x3fff)
						_, onGround := visibleDrops[index]
						if old, ok := weapons[index]; ok && old.serial == int32(lastWeapon>>14) && !onGround &&
							!activeIndices[index] && old.owner == pawnHandle {
							var holster []fieldUpdate
							setWeaponAnimation(&holster, old.class, weaponAnimHolster, srvTick)
							addField(&holster, optRes(old.class, "m_iIronSightMode"), uint32(0))
							if len(holster) != 0 {
								ops = append(ops, entityOp{index: index, cmd: 0, updates: holster})
							}
						}
					}
				}
				if len(pu) > 0 {
					ops = append(ops, entityOp{index: pawnEnt, cmd: 0, updates: pu})
				}
			}

			syncWeaponFire(&ops, tf.bullets, activeIndices, srvTick)
			syncKnifeAttacks(&ops, tf.knifeAttacks, activeIndices, srvTick)
			if len(ops) > 0 {
				pe, err := buildPacketEntities(ds, ops, 4096, true, int32(lastEntTick), int32(srvTick), uint32(len(worldGroups)))
				if err != nil {
					fail(fmt.Sprintf("build delta packet entities: %v", err))
				}
				if err := pkt.addMsg(55, pe); err != nil {
					fail(fmt.Sprintf("encode delta packet entities: %v", err))
				}
				lastEntTick = srvTick
			}
		}

		var initialState []byte
		if fi == 0 && builtStringTables != nil {
			// The seek snapshot restores entity state. One-shot events belong to
			// the live packet and must not fire a second time at the same tick.
			initialState = pkt.bytes()
		}

		// Game events
		for _, ev := range tf.events {
			if ge := buildGameEventMsg(ds, ev); ge != nil {
				if err := pkt.addMsg(207, ge); err != nil {
					fail(fmt.Sprintf("encode game event: %v", err))
				}
			}
		}
		for _, detonation := range tf.detonations {
			if detonation.class == "CHEGrenadeProjectile" {
				if err := pkt.addMsg(uint32(msg.ETEProtobufIds_TE_ExplosionId), grenadeExplosion(detonation)); err != nil {
					fail(fmt.Sprintf("encode grenade explosion: %v", err))
				}
			}
		}
		// Fire bullets temp entities (sound + tracer + recoil)
		for _, b := range tf.bullets {
			weapon, exists := weapons[b.weaponIndex]
			if !exists || weapon.serial != b.weaponSerial {
				continue
			}
			shooter := tf.players[b.slot]
			pitch, yaw := b.pitch, b.yaw
			if !b.recorded && b.impact != nil {
				dx := float64(b.impact[0] - b.x)
				dy := float64(b.impact[1] - b.y)
				dz := float64(b.impact[2] - b.z)
				if horizontal := math.Hypot(dx, dy); horizontal > 0 {
					pitch = float32(-math.Atan2(dz, horizontal) * 180 / math.Pi)
					yaw = float32(math.Atan2(dy, dx) * 180 / math.Pi)
				}
			}
			sound := int32(2)
			if b.silenced {
				sound = 9
			}
			fb := &msg.CMsgTEFireBullets{
				Origin:              &msg.CMsgVector{X: proto.Float32(b.x), Y: proto.Float32(b.y), Z: proto.Float32(b.z)},
				Angles:              &msg.CMsgQAngle{X: proto.Float32(pitch), Y: proto.Float32(yaw), Z: proto.Float32(0)},
				WeaponId:            proto.Uint32(makeEHandle(b.weaponIndex, b.weaponSerial)),
				Mode:                proto.Uint32(b.mode),
				Seed:                proto.Uint32(b.seed),
				Player:              proto.Uint32(makeEHandle(int32(101+b.slot), int32(100+b.slot))),
				Inaccuracy:          proto.Float32(b.inaccuracy),
				RecoilIndex:         proto.Float32(b.recoil),
				Spread:              proto.Float32(b.spread),
				SoundType:           proto.Int32(sound),
				ItemDefIndex:        proto.Uint32(b.weaponID),
				EntOrigin:           &msg.CMsgVector{X: proto.Float32(float32(shooter.x)), Y: proto.Float32(float32(shooter.y)), Z: proto.Float32(float32(shooter.z))},
				NumBulletsRemaining: proto.Uint32(b.clip),
				AttackType:          proto.Uint32(b.attackType()),
				PlayerInair:         proto.Bool(b.airborne),
				PlayerScoped:        proto.Bool(b.scoped),
				Tick:                proto.Int32(int32(srvTick)),
			}
			if err := pkt.addMsg(uint32(msg.ECsgoGameEvents_GE_FireBulletsId), fb); err != nil {
				fail(fmt.Sprintf("encode fire bullets: %v", err))
			}
		}
		for _, blood := range tf.blood {
			if id, known := ds.effectNames["csblood"]; known {
				if err := pkt.addMsg(uint32(msg.ETEProtobufIds_TE_EffectDispatchId), nativeBlood(blood, id)); err != nil {
					fail(fmt.Sprintf("encode blood effect: %v", err))
				}
			}
			if collision != nil {
				if decal := collision.decal(blood); decal != nil {
					if err := pkt.addMsg(uint32(msg.EBaseGameEvents_GE_PlaceDecalEvent), decal); err != nil {
						fail(fmt.Sprintf("encode blood decal: %v", err))
					}
				}
			}
		}

		dp := &msg.CDemoPacket{Data: pkt.bytes()}
		rawDP, _ := proto.Marshal(dp)
		appendDemoFrame(&out, int32(msg.EDemoCommands_DEM_Packet), demoTick, rawDP, fi > 0)
		if initialState != nil {
			// Emit initial DEM_FullPacket at tick 1 right after the first DEM_Packet (matching CS2 demos).
			fp := &msg.CDemoFullPacket{
				StringTable: builtStringTables,
				Packet:      &msg.CDemoPacket{Data: initialState},
			}
			rawFP, _ := proto.Marshal(fp)
			appendDemoFrame(&out, int32(msg.EDemoCommands_DEM_FullPacket), demoTick, rawFP, true)
		}
		prevFrame = tf
	}

	// DEM_Stop, then DEM_SpawnGroups (15) at spawngroupsOffset, then DEM_FileInfo (2) at fileInfoOffset
	// (matching Valve's PBDEMS2 footer: CDemoPlayer uses spawngroupsOffset as the playback end boundary!)
	lastTick := int32(len(frames))
	stopRaw, _ := proto.Marshal(&msg.CDemoStop{})
	appendDemoFrame(&out, int32(msg.EDemoCommands_DEM_Stop), lastTick, stopRaw, false)

	spawngroupsOffset := out.Len()
	appendDemoFrame(&out, int32(msg.EDemoCommands_DEM_SpawnGroups), lastTick, spawnFooter, true)

	fileInfoOffset := out.Len()
	pbTime := float32(len(frames)) / 64.0
	fiMsg := &msg.CDemoFileInfo{
		PlaybackTime:   proto.Float32(pbTime),
		PlaybackTicks:  proto.Int32(lastTick),
		PlaybackFrames: proto.Int32(lastTick),
	}
	fiRaw, _ := proto.Marshal(fiMsg)
	appendDemoFrame(&out, int32(msg.EDemoCommands_DEM_FileInfo), lastTick, fiRaw, false)

	if out.err != nil {
		fail(fmt.Sprintf("write output: %v", out.err))
	}
	if err := out.bw.Flush(); err != nil {
		fail(fmt.Sprintf("flush output: %v", err))
	}
	var hdrPatch [8]byte
	binary.LittleEndian.PutUint32(hdrPatch[0:4], uint32(fileInfoOffset))
	binary.LittleEndian.PutUint32(hdrPatch[4:8], uint32(spawngroupsOffset))
	if _, err := outFile.WriteAt(hdrPatch[:], 8); err != nil {
		fail(fmt.Sprintf("patch output header: %v", err))
	}
	if err := outFile.Close(); err != nil {
		fail(fmt.Sprintf("close output: %v", err))
	}
	outClosed = true
	cleanupPart = nil
	if err := os.Rename(partPath, *outPath); err != nil {
		_ = os.Remove(partPath)
		fail(fmt.Sprintf("publish output: %v", err))
	}
	if *jsonOut {
		emitJsonResult(true, *outPath, "", len(frames), float64(pbTime))
	} else {
		fmt.Printf("Wrote %s (%.2f MB, %d ticks, %.1fs)\n", *outPath, float64(out.n)/1e6, len(frames), pbTime)
	}

	if *verify {
		fmt.Println("4. Verifying generated CS2 demo with demoinfocs-golang/v5...")
		if err := verifyOutputDemo(*outPath); err != nil {
			fail(fmt.Sprintf("VERIFY FAILED: %v", err))
		}
	}
}

func verifyOutputDemo(path string) error {
	f, err := os.Open(path)
	if err != nil {
		return err
	}
	defer f.Close()

	p := dem5.NewParser(bufio.NewReaderSize(f, 256*1024))
	defer p.Close()

	kills := 0
	var sampleLines []string
	p.RegisterEventHandler(func(e events5.Kill) {
		kills++
		kn, vn := "world", "?"
		if e.Killer != nil {
			kn = e.Killer.Name
		}
		if e.Victim != nil {
			vn = e.Victim.Name
		}
		wn := "unknown"
		if e.Weapon != nil {
			wn = e.Weapon.String()
		}
		fmt.Printf("  [verify tick %d] KILL: %s -> %s (%s) noscope=%v hs=%v\n",
			p.GameState().IngameTick(), kn, vn, wn, e.NoScope, e.IsHeadshot)
	})

	frames := 0
	p.RegisterEventHandler(func(e events5.FrameDone) {
		frames++
		if frames == 50 {
			for _, pl := range p.GameState().Participants().Playing() {
				pos := pl.Position()
				w := ""
				if aw := pl.ActiveWeapon(); aw != nil {
					w = aw.String()
				}
				sampleLines = append(sampleLines, fmt.Sprintf("  [verify frame 50] %-12s team=%d pos=(%.1f,%.1f,%.1f) yaw=%.1f hp=%d wep=%s",
					pl.Name, pl.Team, pos.X, pos.Y, pos.Z, pl.ViewDirectionX(), pl.Health(), w))
			}
		}
	})

	if err := p.ParseToEnd(); err != nil {
		return err
	}
	for _, l := range sampleLines {
		fmt.Println(l)
	}
	fmt.Printf("VERIFY PASSED! Parsed %d CS2 frames, %d kills, zero errors!\n", frames, kills)
	return nil
}
