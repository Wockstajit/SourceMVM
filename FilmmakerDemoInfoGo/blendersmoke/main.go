// Extracts smoke journal changes in a range of an offline CS2 demo.
package main

import (
	"bytes"
	"encoding/json"
	"fmt"
	"io"
	"math"
	"os"
	"runtime/debug"
	"slices"
	"sort"
	"strconv"

	dem "github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs"
	"github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs/events"
	st "github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs/sendtables"
)

const (
	demIsCompressed = 0x40
	demFileHeader   = 1
	demSendTables   = 4
	demClassInfo    = 5
	demStringTables = 6
	demPacket       = 7
	demSignonPacket = 8
	demFullPacket   = 13
	demSpawnGroups  = 16
)

type rawFrame struct {
	start   int64
	end     int64
	baseCmd uint64
	tick    int32
}

func readBytesVarint(data []byte, pos int) (uint64, int, bool) {
	var v uint64
	for shift := uint(0); shift < 64; shift += 7 {
		if pos >= len(data) {
			return 0, pos, false
		}
		b := data[pos]
		pos++
		v |= uint64(b&0x7F) << shift
		if b < 0x80 {
			return v, pos, true
		}
	}
	return 0, pos, false
}

// sliceDemoForRange scans only the 3-varint container framing in memory (zero Snappy
// decompression) and builds a compact stream containing the setup/signon packets,
// string table snapshots, the last DEM_FullPacket at or before startTick, and all
// packets from that keyframe through endTick.
func sliceDemoForRange(data []byte, startTick, endTick int) io.Reader {
	if len(data) < 16 || string(data[:8]) != "PBDEMS2\x00" {
		return nil
	}

	pos := 16
	frames := make([]rawFrame, 0, len(data)/2048)
	lastFullIdx := -1
	setupEndIdx := 0

	for pos < len(data) {
		frameStart := pos
		cmd, p1, ok := readBytesVarint(data, pos)
		if !ok {
			break
		}
		tickU, p2, ok := readBytesVarint(data, p1)
		if !ok {
			break
		}
		size, p3, ok := readBytesVarint(data, p2)
		if !ok {
			break
		}
		nextPos := p3 + int(size)
		if nextPos < p3 || nextPos > len(data) {
			break
		}
		baseCmd := cmd &^ demIsCompressed
		tick := int32(tickU)
		idx := len(frames)
		frames = append(frames, rawFrame{start: int64(frameStart), end: int64(nextPos), baseCmd: baseCmd, tick: tick})
		if tick <= 0 && setupEndIdx == idx {
			setupEndIdx = idx + 1
		}
		if baseCmd == demFullPacket && tick > 0 && int(tick) <= startTick {
			lastFullIdx = idx
		}
		if lastFullIdx >= 0 && tick > int32(endTick+64) && baseCmd == demPacket {
			break
		}
		pos = nextPos
	}

	// Only slice when we can skip a meaningful prefix (at least 1000 frames).
	if lastFullIdx < 1000 || lastFullIdx <= setupEndIdx {
		return nil
	}

	// Estimate output size: setup + string tables + contiguous tail from lastFullIdx.
	runStart := int(frames[lastFullIdx].start)
	runEnd := int(frames[len(frames)-1].end)
	out := make([]byte, 0, int(frames[setupEndIdx].start)+(runEnd-runStart)+65536)
	var synthHead [16]byte
	copy(synthHead[:8], data[:8])
	out = append(out, synthHead[:]...)

	// Copy only schema/signon setup frames before lastFullIdx, skipping any early
	// DEM_Packet/DEM_FullPacket so sendtablescs2 treats lastFullIdx as the first
	// full snapshot (p.entityFullPackets == 0) instead of discarding it.
	for i := 0; i < lastFullIdx; i++ {
		fr := frames[i]
		if fr.baseCmd == demFileHeader || fr.baseCmd == demSendTables || fr.baseCmd == demClassInfo ||
			fr.baseCmd == demSignonPacket || fr.baseCmd == demSpawnGroups || fr.baseCmd == demStringTables {
			out = append(out, data[fr.start:fr.end]...)
		}
	}
	// Copy contiguous run from the last DEM_FullPacket through endTick + margin.
	out = append(out, data[runStart:runEnd]...)
	return bytes.NewReader(out)
}

type cloud struct {
	ID     string      `json:"id"`
	Center [3]float32  `json:"center"`
	Color  *[3]float32 `json:"color,omitempty"`
	Raw    []byte      `json:"raw"`
	update int32
}

type flame struct {
	ID       string     `json:"id"`
	Position [3]float32 `json:"position"`
}

// Read the active CS2 world-space cells, preserving a slot across ticks.
// Missing properties on older demos must not prevent smoke extraction.
func fireCells(entity st.Entity) []flame {
	count := intProperty(entity, "m_fireCount")
	if count < 1 || count > 64 {
		return nil
	}
	var cells []flame
	for i := 0; i < int(count); i++ {
		suffix := fmt.Sprintf(".%04d", i)
		value, ok := entity.PropertyValue("m_bFireIsBurning" + suffix)
		if !ok || value.Any != true {
			continue
		}
		if point, valid := smokeVector(entity, "m_firePositions"+suffix); valid {
			cells = append(cells, flame{fmt.Sprintf("%d-%d-%d", entity.ID(), entity.SerialNum(), i), point})
		}
	}
	return cells
}

type sample struct {
	Fires  []flame `json:"fires,omitempty"`
	Tick   int     `json:"tick"`
	Clouds []cloud `json:"clouds"`
}

func intProperty(entity st.Entity, name string) int32 {
	value, _ := entity.PropertyValue(name)
	number, _ := value.Any.(int32)
	return number
}

func smokeVector(entity st.Entity, field string) ([3]float32, bool) {
	value, _ := entity.PropertyValue(field)
	var center [3]float32
	switch vector := value.Any.(type) {
	case [3]float32:
		center = vector
	case []float32:
		if len(vector) != len(center) {
			return center, false
		}
		copy(center[:], vector)
	default:
		return center, false
	}
	for _, axis := range center {
		if math.IsNaN(float64(axis)) || math.IsInf(float64(axis), 0) {
			return center, false
		}
	}
	return center, true
}

func smokeJournal(entity st.Entity, size int) ([]byte, error) {
	const maxJournal = 3072
	if size < 4 || size > maxJournal {
		return nil, fmt.Errorf("unsupported smoke journal size %d", size)
	}
	data := make([]byte, size)
	for index := range data {
		name := fmt.Sprintf("m_VoxelFrameData.%04d", index)
		value, _ := entity.PropertyValue(name)
		number, ok := value.Any.(uint64)
		if !ok || number > 255 {
			return nil, fmt.Errorf("missing or invalid smoke journal byte %d", index)
		}
		data[index] = byte(number)
	}
	return data, nil
}

// Networked breakables can be absent from the renderer's entity list. Their
// original map origin is stable even for unnamed, map-embedded brush models.
type propChange struct {
	Tick     int        `json:"tick"`
	Hidden   bool       `json:"hidden"`
	Position [3]float64 `json:"position"`
}
type propTrack struct {
	Class   string       `json:"class"`
	Changes []propChange `json:"changes"`
}

func (track *propTrack) append(change propChange) {
	if n := len(track.Changes); n > 0 {
		last := track.Changes[n-1]
		if last.Hidden == change.Hidden && last.Position == change.Position {
			return
		}
		if change.Tick == last.Tick {
			track.Changes[n-1] = change
			return
		}
	}
	track.Changes = append(track.Changes, change)
}

func trackProp(entity st.Entity, tick int, tracks map[string]*propTrack) {
	name := entity.ServerClass().Name()
	switch name {
	case "CBreakable", "CBreakableSurface", "CPhysicsProp", "CPhysicsPropMultiplayer", "CPropDoorRotating":
	default:
		return
	}
	id := fmt.Sprintf("%d-%d", entity.ID(), entity.SerialNum())
	track := tracks[id]
	if track == nil {
		track = &propTrack{Class: name}
		tracks[id] = track
	}
	point := entity.Position()
	pos := [3]float64{point.X, point.Y, point.Z}
	for _, v := range pos {
		if math.IsNaN(v) || math.IsInf(v, 0) {
			return
		}
	}
	flags, _ := entity.PropertyValue("m_fEffects")
	hidden := false
	switch bits := flags.Any.(type) {
	case uint64:
		hidden = bits&32 != 0
	case uint32:
		hidden = bits&32 != 0
	case int32:
		hidden = bits&32 != 0
	}
	broken, _ := entity.PropertyValue("m_bIsBroken")
	track.append(propChange{Tick: tick, Hidden: hidden || broken.Any == true, Position: pos})
}

func scan(demo io.Reader, start, end int, tracks map[string]*propTrack) ([]sample, error) {
	parser := dem.NewParser(demo)
	defer parser.Close()
	result := make([]sample, 0)
	previous := map[string]cloud{}
	var pending []string
	var lastFire []flame
	var failed error
	parser.RegisterEventHandler(func(_ events.FrameDone) {
		state := parser.GameState()
		tick := state.IngameTick()
		if failed != nil || tick < start || tick >= end {
			return
		}
		// Destruction callbacks fire between frame snapshots. Apply them
		// on the next recorded demo tick, never merely on a missed sample.
		for _, id := range pending {
			tr := tracks[id]
			if len(tr.Changes) > 0 {
				final := tr.Changes[len(tr.Changes)-1]
				final.Tick = tick
				final.Hidden = true
				tr.append(final)
			}
		}
		pending = nil
		var fires []flame
		for _, group := range state.Infernos() {
			fires = append(fires, fireCells(group.Entity)...)
		}
		sort.Slice(fires, func(i, j int) bool { return fires[i].ID < fires[j].ID })
		present := map[string]cloud{}
		foundChange := false
		for _, entity := range state.Entities() {
			if entity.ServerClass().Name() != "CSmokeGrenadeProjectile" {
				before := len(tracks)
				trackProp(entity, tick, tracks)
				if len(tracks) > before {
					id := fmt.Sprintf("%d-%d", entity.ID(), entity.SerialNum())
					entity.OnDestroy(func() { pending = append(pending, id) })
				}
				continue
			}
			size := int(intProperty(entity, "m_nVoxelFrameDataSize"))
			if size == 0 {
				continue
			}
			center, ok := smokeVector(entity, "m_vSmokeDetonationPos")
			if !ok {
				continue
			}
			id := fmt.Sprintf("%d-%d", entity.ID(), entity.SerialNum())
			update := intProperty(entity, "m_nVoxelUpdate")
			if known, ok := previous[id]; ok && known.update == update {
				present[id] = known
				continue
			}
			data, err := smokeJournal(entity, size)
			if err != nil {
				failed = fmt.Errorf("tick %d, smoke %s: %w", tick, id, err)
				return
			}
			entry := cloud{ID: id, Center: center, Raw: data, update: update}
			if color, valid := smokeVector(entity, "m_vSmokeColor"); valid {
				entry.Color = &color
			}
			present[id] = entry
			foundChange = true
		}
		if foundChange || len(present) != len(previous) || !slices.Equal(fires, lastFire) {
			clouds := make([]cloud, 0, len(present))
			for _, entry := range present {
				clouds = append(clouds, entry)
			}
			sort.Slice(clouds, func(i, j int) bool { return clouds[i].ID < clouds[j].ID })
			result = append(result, sample{Tick: tick, Clouds: clouds, Fires: fires})
		}
		lastFire = fires
		previous = present
	})
	for parser.GameState().IngameTick() < end && failed == nil {
		more, err := parser.ParseNextFrame()
		if err != nil {
			return nil, err
		}
		if !more {
			break
		}
	}
	return result, failed
}

func run(args []string, output io.Writer) error {
	debug.SetGCPercent(400)
	debug.SetMemoryLimit(1 << 30)
	if len(args) != 3 {
		return fmt.Errorf("usage: BlenderSmokeDemo <demo.dem> <start tick> <exclusive end tick>")
	}
	start, firstErr := strconv.Atoi(args[1])
	end, lastErr := strconv.Atoi(args[2])
	if firstErr != nil || lastErr != nil || start < 0 || end <= start {
		return fmt.Errorf("invalid demo range")
	}
	data, err := os.ReadFile(args[0])
	if err != nil {
		return err
	}
	props := map[string]*propTrack{}
	frames, ok, err := fastScanDirect(data, start, end, props)
	if !ok || err != nil {
		// Safe fallback to full sequential parse if no keyframe precedes startTick or direct scan errors.
		props = map[string]*propTrack{}
		frames, err = scan(bytes.NewReader(data), start, end, props)
	}
	if err != nil {
		return err
	}
	return json.NewEncoder(output).Encode(struct {
		Version    int                   `json:"version"`
		Frames     []sample              `json:"frames"`
		Breakables map[string]*propTrack `json:"breakables,omitempty"`
	}{1, frames, props})
}

func main() {
	if err := run(os.Args[1:], os.Stdout); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}
