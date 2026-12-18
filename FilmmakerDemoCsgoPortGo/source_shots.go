package main

import (
	"bufio"
	"encoding/binary"
	"io"
	"math"
	"math/bits"
	"slices"

	msg3 "github.com/markus-wa/demoinfocs-golang/v3/pkg/demoinfocs/msg"
	st3 "github.com/markus-wa/demoinfocs-golang/v3/pkg/demoinfocs/sendtables"
	"google.golang.org/protobuf/encoding/protowire"
	"google.golang.org/protobuf/proto"
)

type sourceShot struct {
	player, definition uint32
	origin             [3]float32
	pitch, yaw         float32
	seed, mode         uint32
	inaccuracy, spread float32
}

func matchSourceShots(bullets []fireBulletEvent, shots []sourceShot) {
	// The temp entity and game event can arrive in either order in a packet.
	// Pair them on the source tick before 128 Hz snapshots are combined.
	for i := range bullets {
		bullet := &bullets[i]
		for j, shot := range shots {
			if shot.player != bullet.sourcePlayer || (shot.definition != 0 && shot.definition != bullet.weaponID) {
				continue
			}
			bullet.x, bullet.y, bullet.z = shot.origin[0], shot.origin[1], shot.origin[2]
			bullet.pitch, bullet.yaw = shot.pitch, shot.yaw
			bullet.mode, bullet.seed = shot.mode, shot.seed
			bullet.inaccuracy, bullet.spread = shot.inaccuracy, shot.spread
			bullet.recorded = true
			shots = slices.Delete(shots, j, j+1)
			break
		}
	}
}

type sourceShotSchema struct {
	classID, classBits int
	fields             []*msg3.CSVCMsg_SendTableSendpropT
}

// Temp entities need field encodings from DEM_DataTables as well as the
// flattened property names exposed by the parser.
func readSourceTables(r io.ReadSeeker) map[string]*msg3.CSVCMsg_SendTable {
	const demoHeaderSize = 1072
	if _, err := r.Seek(demoHeaderSize, io.SeekStart); err != nil {
		return nil
	}
	br := bufio.NewReaderSize(r, 256*1024)
	for {
		var cmd [6]byte // command, tick, player slot
		if _, err := io.ReadFull(br, cmd[:]); err != nil {
			return nil
		}
		var prefix int
		switch cmd[0] {
		case 1, 2: // signon and packet carry command info and sequence numbers
			prefix = 160
		case 3: // synctick
			continue
		case 4, 6, 9: // console command, data tables or string tables
		case 5: // user command includes a sequence number
			prefix = 4
		default:
			return nil
		}
		if prefix > 0 {
			if _, err := br.Discard(prefix); err != nil {
				return nil
			}
		}
		var sizeBuf [4]byte
		if _, err := io.ReadFull(br, sizeBuf[:]); err != nil {
			return nil
		}
		size := binary.LittleEndian.Uint32(sizeBuf[:])
		if cmd[0] != 6 {
			if _, err := io.CopyN(io.Discard, br, int64(size)); err != nil {
				return nil
			}
			continue
		}
		if size > 16<<20 {
			return nil
		}
		data := make([]byte, size)
		if _, err := io.ReadFull(br, data); err != nil {
			return nil
		}
		tables := make(map[string]*msg3.CSVCMsg_SendTable)
		for len(data) > 0 {
			message, n := protowire.ConsumeVarint(data)
			if n < 0 || message != uint64(msg3.SVC_Messages_svc_SendTable) {
				return nil
			}
			payload, length := protowire.ConsumeBytes(data[n:])
			if length < 0 {
				return nil
			}
			data = data[n+length:]
			table := new(msg3.CSVCMsg_SendTable)
			if proto.Unmarshal(payload, table) != nil || table.GetIsEnd() {
				break
			}
			tables[table.GetNetTableName()] = table
		}
		return tables
	}
}

func resolveSourceShotSchema(table *msg3.CSVCMsg_SendTable, classes st3.ServerClasses) sourceShotSchema {
	class := classes.FindByName("CTEFireBullets")
	if class == nil || table == nil {
		return sourceShotSchema{}
	}
	properties := make(map[string]*msg3.CSVCMsg_SendTableSendpropT, len(table.GetProps()))
	for _, field := range table.GetProps() {
		properties[field.GetVarName()] = field
	}
	schema := sourceShotSchema{classID: class.ID(), classBits: bits.Len(uint(len(classes)))}
	for _, name := range class.PropertyEntries() {
		field := properties[name]
		if field == nil {
			return sourceShotSchema{}
		}
		schema.fields = append(schema.fields, field)
	}
	return schema
}

type sourceShotBits struct {
	data []byte
	pos  int
	bad  bool
}

func (r *sourceShotBits) read(size int) uint32 {
	if size < 0 || size > 32 || r.pos+size > len(r.data)*8 {
		r.bad = true
		return 0
	}
	var value uint32
	for shift := 0; shift < size; {
		offset := r.pos & 7
		take := min(8-offset, size-shift)
		mask := uint32(1<<take) - 1
		value |= ((uint32(r.data[r.pos/8]) >> offset) & mask) << shift
		shift += take
		r.pos += take
	}
	return value
}

func (r *sourceShotBits) nextField(deltaFlags bool) int {
	if deltaFlags && r.read(1) != 0 {
		return 0
	}
	if deltaFlags && r.read(1) != 0 {
		return int(r.read(3))
	}
	value := r.read(7)
	switch value & 96 {
	case 32:
		value = (value & 31) | (r.read(2) << 5)
	case 64:
		value = (value & 31) | (r.read(4) << 5)
	case 96:
		value = (value & 31) | (r.read(7) << 5)
	}
	return int(value)
}

func (r *sourceShotBits) readFloat(field *msg3.CSVCMsg_SendTableSendpropT) float32 {
	const (
		coord   = 1 << 1
		noScale = 1 << 2
	)
	switch {
	case field.GetFlags()&coord != 0:
		whole, fraction := r.read(1) != 0, r.read(1) != 0
		if !whole && !fraction {
			return 0
		}
		negative := r.read(1) != 0
		var value float32
		if whole {
			value = float32(r.read(14) + 1)
		}
		if fraction {
			value += float32(r.read(5)) / 32
		}
		if negative {
			return -value
		}
		return value
	case field.GetFlags()&noScale != 0:
		return math.Float32frombits(r.read(32))
	default:
		size := int(field.GetNumBits())
		if size < 1 || size > 32 {
			r.bad = true
			return 0
		}
		fraction := float32(r.read(size)) / float32((uint64(1)<<size)-1)
		return field.GetLowValue() + fraction*(field.GetHighValue()-field.GetLowValue())
	}
}

func (schema sourceShotSchema) read(msg *msg3.CSVCMsg_TempEntities) []sourceShot {
	if len(schema.fields) == 0 || msg.GetNumEntries() < 0 {
		return nil
	}
	r := sourceShotBits{data: msg.GetEntityData()}
	count := max(1, int(msg.GetNumEntries())) // reliable temp entities use count zero
	var shots []sourceShot
	var shot sourceShot
	class := -1
	for i := 0; i < count && !r.bad; i++ {
		if r.read(1) != 0 {
			r.read(8) // event delay
		}
		if r.read(1) != 0 {
			class = int(r.read(schema.classBits)) - 1
			shot = sourceShot{}
		}
		// A different temp class uses a different field layout.
		if class != schema.classID {
			break
		}
		var fields []int
		index := -1
		deltaFlags := r.read(1) != 0
		for !r.bad {
			offset := r.nextField(deltaFlags)
			if offset == 0xfff {
				break
			}
			index += offset + 1
			if index >= len(schema.fields) {
				r.bad = true
				break
			}
			fields = append(fields, index)
		}
		for _, index := range fields {
			field := schema.fields[index]
			switch field.GetVarName() {
			case "m_vecOrigin":
				for axis := range shot.origin {
					shot.origin[axis] = r.readFloat(field)
				}
			case "m_vecAngles[0]":
				shot.pitch = r.readFloat(field)
			case "m_vecAngles[1]":
				shot.yaw = r.readFloat(field)
			case "m_fInaccuracy":
				shot.inaccuracy = r.readFloat(field)
			case "m_fSpread":
				shot.spread = r.readFloat(field)
			case "m_iPlayer":
				shot.player = r.read(int(field.GetNumBits()))
			case "m_iSeed":
				shot.seed = r.read(int(field.GetNumBits()))
			case "m_iMode":
				shot.mode = r.read(int(field.GetNumBits()))
			case "m_nItemDefIndex":
				shot.definition = r.read(int(field.GetNumBits()))
			default:
				if field.GetType() != 0 { // fixed-width integer
					r.bad = true
					break
				}
				r.read(int(field.GetNumBits()))
			}
		}
		if !r.bad {
			shots = append(shots, shot)
		}
	}
	return shots
}
