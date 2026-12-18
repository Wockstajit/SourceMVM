package main

import (
	"fmt"
	"slices"
	"sort"
	"strconv"
	"strings"

	"github.com/golang/snappy"
	"github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs/msg"
	st "github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs/sendtables"
	"github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs/sendtables/sendtablescs2"
	"google.golang.org/protobuf/proto"
)

const (
	svcServerInfo        = 40
	svcCreateStringTable = 44
	svcUpdateStringTable = 45
	svcPacketEntities    = 55
)

// tinyBitReader reads Source 2 packet-embedded netmessage framing (UBitInt + VarInt32 + bytes).
type tinyBitReader struct {
	data   []byte
	bitPos int
}

func (r *tinyBitReader) remBits() int {
	return len(r.data)*8 - r.bitPos
}

func (r *tinyBitReader) readBits(n int) uint32 {
	var out uint32
	for i := 0; i < n; i++ {
		byteIdx := r.bitPos >> 3
		if byteIdx >= len(r.data) {
			return out
		}
		bit := uint32((r.data[byteIdx] >> uint(r.bitPos&7)) & 1)
		out |= bit << uint(i)
		r.bitPos++
	}
	return out
}

func (r *tinyBitReader) readUBitInt() uint32 {
	ret := r.readBits(6)
	switch ret & (16 | 32) {
	case 16:
		ret = (ret & 15) | (r.readBits(4) << 4)
	case 32:
		ret = (ret & 15) | (r.readBits(8) << 4)
	case 48:
		ret = (ret & 15) | (r.readBits(28) << 4)
	}
	return ret
}

func (r *tinyBitReader) readVarUint32() uint32 {
	var v uint32
	for shift := uint(0); shift < 35; shift += 7 {
		b := r.readBits(8)
		v |= (b & 0x7F) << shift
		if b < 0x80 {
			break
		}
	}
	return v
}

func (r *tinyBitReader) readBytes(n int) []byte {
	if n <= 0 {
		return nil
	}
	if r.bitPos&7 == 0 {
		start := r.bitPos >> 3
		end := start + n
		if end > len(r.data) {
			end = len(r.data)
		}
		r.bitPos = end << 3
		return r.data[start:end]
	}
	out := make([]byte, n)
	for i := 0; i < n; i++ {
		out[i] = byte(r.readBits(8))
	}
	return out
}

func decodeFramePayload(data []byte, fr rawFrame, cmd uint64, payloadStart int, scratch *[]byte) ([]byte, error) {
	raw := data[payloadStart:fr.end]
	if cmd&demIsCompressed != 0 {
		dec, err := snappy.Decode(*scratch, raw)
		if err != nil {
			return nil, err
		}
		*scratch = dec
		return dec, nil
	}
	return raw, nil
}

func applyDemoStringTables(stParser *sendtablescs2.Parser, tbls *msg.CDemoStringTables) {
	if tbls == nil {
		return
	}
	for _, tab := range tbls.GetTables() {
		if tab.GetTableName() != "instancebaseline" {
			continue
		}
		for _, item := range tab.GetItems() {
			key := item.GetStr()
			if key == "" || strings.ContainsRune(key, ':') {
				continue
			}
			classID, err := strconv.Atoi(key)
			if err != nil {
				continue
			}
			stParser.SetInstanceBaseline(classID, item.GetData())
		}
	}
}

func isTrackedPropClass(name string) bool {
	switch name {
	case "CBreakable", "CBreakableSurface", "CPhysicsProp", "CPhysicsPropMultiplayer", "CPropDoorRotating":
		return true
	}
	return false
}

// fastScanDirect seeks directly to the last DEM_FullPacket at or before startTick
// and drives sendtablescs2.Parser directly, bypassing demoinfocs GameState bindings
// and all ticks prior to that keyframe.
func fastScanDirect(data []byte, start, end int, tracks map[string]*propTrack) ([]sample, bool, error) {
	if len(data) < 16 || string(data[:8]) != "PBDEMS2\x00" {
		return nil, false, nil
	}

	type indexedFrame struct {
		rawFrame
		cmd          uint64
		payloadStart int
	}

	pos := 16
	frames := make([]indexedFrame, 0, len(data)/2048)
	lastFullIdx := -1
	sendTablesIdx := -1
	classInfoIdx := -1
	var signonIdxs []int
	var stringTableIdxs []int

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
		if tickU == 4294967295 {
			tick = 0
		}
		idx := len(frames)
		frames = append(frames, indexedFrame{
			rawFrame:     rawFrame{start: int64(frameStart), end: int64(nextPos), baseCmd: baseCmd, tick: tick},
			cmd:          cmd,
			payloadStart: p3,
		})
		switch baseCmd {
		case demSendTables:
			if sendTablesIdx < 0 {
				sendTablesIdx = idx
			}
		case demClassInfo:
			if classInfoIdx < 0 {
				classInfoIdx = idx
			}
		case demSignonPacket:
			signonIdxs = append(signonIdxs, idx)
		case demStringTables:
			if int(tick) <= start {
				stringTableIdxs = append(stringTableIdxs, idx)
			}
		case demFullPacket:
			if tick > 0 && int(tick) <= start {
				lastFullIdx = idx
			}
		}
		if lastFullIdx >= 0 && int(tick) >= end+64 && baseCmd == demPacket {
			break
		}
		pos = nextPos
	}

	if sendTablesIdx < 0 || classInfoIdx < 0 || lastFullIdx < 0 {
		return nil, false, nil
	}

	var scratch []byte
	stParser := sendtablescs2.NewParser(nil)

	// 1. Parse SendTables
	{
		fr := frames[sendTablesIdx]
		raw, err := decodeFramePayload(data, fr.rawFrame, fr.cmd, fr.payloadStart, &scratch)
		if err != nil {
			return nil, false, err
		}
		var m msg.CDemoSendTables
		if err := proto.Unmarshal(raw, &m); err != nil {
			return nil, false, err
		}
		if err := stParser.ParsePacket(m.GetData()); err != nil {
			return nil, false, err
		}
	}

	// 2. Parse ClassInfo
	{
		fr := frames[classInfoIdx]
		raw, err := decodeFramePayload(data, fr.rawFrame, fr.cmd, fr.payloadStart, &scratch)
		if err != nil {
			return nil, false, err
		}
		var m msg.CDemoClassInfo
		if err := proto.Unmarshal(raw, &m); err != nil {
			return nil, false, err
		}
		if err := stParser.OnDemoClassInfo(&m); err != nil {
			return nil, false, err
		}
	}

	// 3. Parse ServerInfo from SignonPacket(s)
	gotServerInfo := false
	for _, idx := range signonIdxs {
		fr := frames[idx]
		raw, err := decodeFramePayload(data, fr.rawFrame, fr.cmd, fr.payloadStart, &scratch)
		if err != nil {
			return nil, false, err
		}
		var pkt msg.CDemoPacket
		if err := proto.Unmarshal(raw, &pkt); err != nil {
			return nil, false, err
		}
		br := tinyBitReader{data: pkt.GetData()}
		for br.remBits() > 7 {
			msgType := br.readUBitInt()
			sz := int(br.readVarUint32())
			buf := br.readBytes(sz)
			if msgType == svcServerInfo {
				var si msg.CSVCMsg_ServerInfo
				if err := proto.Unmarshal(buf, &si); err != nil {
					return nil, false, err
				}
				if err := stParser.OnServerInfo(&si); err != nil {
					return nil, false, err
				}
				gotServerInfo = true
			}
		}
	}
	if !gotServerInfo {
		return nil, false, nil
	}

	// 4. Apply any DEM_StringTables before lastFullIdx
	for _, idx := range stringTableIdxs {
		fr := frames[idx]
		raw, err := decodeFramePayload(data, fr.rawFrame, fr.cmd, fr.payloadStart, &scratch)
		if err != nil {
			return nil, false, err
		}
		var stMsg msg.CDemoStringTables
		if err := proto.Unmarshal(raw, &stMsg); err == nil {
			applyDemoStringTables(stParser, &stMsg)
		}
	}

	// Track only the entities we need: smokes, infernos, and breakable props.
	smokes := map[int]st.Entity{}
	infernos := map[int]st.Entity{}
	props := map[int]st.Entity{}
	var pending []string

	stParser.OnEntity(func(ent st.Entity, op st.EntityOp) error {
		sc := ent.ServerClass()
		if sc == nil {
			return nil
		}
		name := sc.Name()
		id := ent.ID()
		if op&st.EntityOpDeleted != 0 {
			delete(smokes, id)
			delete(infernos, id)
			delete(props, id)
			return nil
		}
		switch name {
		case "CSmokeGrenadeProjectile":
			smokes[id] = ent
		case "CInferno":
			infernos[id] = ent
		default:
			if isTrackedPropClass(name) {
				props[id] = ent
			}
		}
		return nil
	})

	result := make([]sample, 0)
	previous := map[string]cloud{}
	var lastFire []flame

	processPacketData := func(pktData []byte) error {
		if len(pktData) == 0 {
			return nil
		}
		br := tinyBitReader{data: pktData}
		for br.remBits() > 7 {
			msgType := br.readUBitInt()
			sz := int(br.readVarUint32())
			buf := br.readBytes(sz)
			if msgType == svcPacketEntities {
				var pe msg.CSVCMsg_PacketEntities
				if err := proto.Unmarshal(buf, &pe); err != nil {
					return err
				}
				if err := stParser.OnPacketEntities(&pe); err != nil {
					return err
				}
			}
		}
		return nil
	}

	// 5. Process from lastFullIdx through endTick.
	for i := lastFullIdx; i < len(frames); i++ {
		fr := frames[i]
		tick := int(fr.tick)
		if tick >= end {
			break
		}
		switch fr.baseCmd {
		case demFullPacket:
			raw, err := decodeFramePayload(data, fr.rawFrame, fr.cmd, fr.payloadStart, &scratch)
			if err != nil {
				return nil, false, err
			}
			var fp msg.CDemoFullPacket
			if err := proto.Unmarshal(raw, &fp); err != nil {
				return nil, false, err
			}
			applyDemoStringTables(stParser, fp.GetStringTable())
			if fp.GetPacket() != nil {
				if err := processPacketData(fp.GetPacket().GetData()); err != nil {
					return nil, false, err
				}
			}
		case demPacket:
			raw, err := decodeFramePayload(data, fr.rawFrame, fr.cmd, fr.payloadStart, &scratch)
			if err != nil {
				return nil, false, err
			}
			var pkt msg.CDemoPacket
			if err := proto.Unmarshal(raw, &pkt); err != nil {
				return nil, false, err
			}
			if err := processPacketData(pkt.GetData()); err != nil {
				return nil, false, err
			}
		case demStringTables:
			raw, err := decodeFramePayload(data, fr.rawFrame, fr.cmd, fr.payloadStart, &scratch)
			if err == nil {
				var stMsg msg.CDemoStringTables
				if proto.Unmarshal(raw, &stMsg) == nil {
					applyDemoStringTables(stParser, &stMsg)
				}
			}
		default:
			continue
		}

		if tick < start {
			continue
		}

		// Record frame state identical to scan().
		for _, id := range pending {
			tr := tracks[id]
			if tr != nil && len(tr.Changes) > 0 {
				final := tr.Changes[len(tr.Changes)-1]
				final.Tick = tick
				final.Hidden = true
				tr.append(final)
			}
		}
		pending = nil

		var fires []flame
		for _, inf := range infernos {
			fires = append(fires, fireCells(inf)...)
		}
		sort.Slice(fires, func(a, b int) bool { return fires[a].ID < fires[b].ID })

		for _, ent := range props {
			before := len(tracks)
			trackProp(ent, tick, tracks)
			if len(tracks) > before {
				id := fmt.Sprintf("%d-%d", ent.ID(), ent.SerialNum())
				ent.OnDestroy(func() { pending = append(pending, id) })
			}
		}

		present := map[string]cloud{}
		foundChange := false
		for _, entity := range smokes {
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
			rawData, err := smokeJournal(entity, size)
			if err != nil {
				return nil, false, fmt.Errorf("tick %d, smoke %s: %w", tick, id, err)
			}
			entry := cloud{ID: id, Center: center, Raw: rawData, update: update}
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
			sort.Slice(clouds, func(a, b int) bool { return clouds[a].ID < clouds[b].ID })
			result = append(result, sample{Tick: tick, Clouds: clouds, Fires: fires})
		}
		lastFire = fires
		previous = present
	}

	return result, true, nil
}
