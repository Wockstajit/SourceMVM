package main

import (
	"bufio"
	"encoding/binary"
	"fmt"
	"io"
	"math"
	"os"
	"reflect"
	"strconv"
	"strings"

	"github.com/golang/snappy"
	"google.golang.org/protobuf/encoding/protowire"
	"google.golang.org/protobuf/proto"

	msg "github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs/msg"
)

type fieldSpec struct {
	name       string
	varType    string
	baseType   string
	encoder    string
	bitCount   int32
	flags      int32
	lowValue   float32
	highValue  float32
	subSerName string
	subSerVer  int32
	qFloat     *qFloatSpec
}

type serKey struct {
	name string
	ver  int32
}

type serSpec struct {
	name   string
	ver    int32
	fields []*fieldSpec
	byName map[string]int
}

type resolvedField struct {
	path []int
	spec *fieldSpec
}

type demoFrame struct {
	cmd     int32
	tick    int32
	payload []byte
}

type resolveKey struct {
	className string
	dotPath   string
}

type resolveEntry struct {
	field *resolvedField
	err   error
}

type donorSchema struct {
	signonFrames     []demoFrame
	fileHeader       *msg.CDemoFileHeader
	classIDByName    map[string]int32
	baselineClasses  map[string]int32
	classIDBits      uint32
	maxClasses       int32
	serializers      map[serKey]*serSpec
	latestSer        map[string]*serSpec
	finalBaselines   []*msg.CDemoStringTablesItemsT
	worldSpawnGroup  *msg.CNETMsg_SpawnGroup_Load
	skyboxSpawnGroup *msg.CNETMsg_SpawnGroup_Load
	recoveryWorld    bool
	eventDescs       map[string]*msg.CMsgSource1LegacyGameEventListDescriptorT
	effectNames      map[string]uint32
	animResources    []byte // AnimAssetData entry of the player graph
	stringTableCount int32
	avatarTableID    int32
	avatarTable      *msg.CSVCMsg_CreateStringTable
	startServerTick  uint32
	resolveCache     map[resolveKey]resolveEntry
}

func (ds *donorSchema) compatibleWeaponBaseline(class string, baselines map[int32][]byte) []byte {
	target := ds.latestSer[class]
	if target == nil {
		return nil
	}
	// These classes are native gun baselines. Only reuse one when every
	// serialized field has the same layout, including nested serializers.
	for _, name := range []string{"CWeaponHKP2000", "CWeaponGlock", "CWeaponP250", "CDEagle", "CAK47", "CWeaponM4A1"} {
		exemplar := ds.latestSer[name]
		data := baselines[ds.classIDByName[name]]
		if len(data) != 0 && exemplar != nil && reflect.DeepEqual(target.fields, exemplar.fields) {
			return data
		}
	}
	return nil
}

func (ds *donorSchema) nativeBaselinesByID() map[int32][]byte {
	byID := make(map[int32][]byte, len(ds.finalBaselines))
	for _, entry := range ds.finalBaselines {
		if id, err := strconv.ParseInt(entry.GetStr(), 10, 32); err == nil {
			byID[int32(id)] = entry.GetData()
		}
	}
	return byID
}

func keepSignonBaselines(preferred, signon []*msg.CDemoStringTablesItemsT) []*msg.CDemoStringTablesItemsT {
	present := make(map[string]bool, len(preferred)+len(signon))
	for _, entry := range preferred {
		present[entry.GetStr()] = true
	}
	for _, entry := range signon {
		if !present[entry.GetStr()] {
			preferred = append(preferred, entry)
			present[entry.GetStr()] = true
		}
	}
	return preferred
}

func extractBaseType(varType string) string {
	t := strings.TrimSuffix(strings.TrimSpace(varType), "*")
	if i := strings.IndexByte(t, '<'); i >= 0 {
		t = strings.TrimSpace(t[:i])
	}
	if i := strings.IndexByte(t, '['); i >= 0 {
		t = strings.TrimSpace(t[:i])
	}
	return t
}

func readDemoFrames(path string) ([]byte, error) {
	return os.ReadFile(path)
}

func readDemoFileHeader(path string) (*msg.CDemoFileHeader, error) {
	f, err := os.Open(path)
	if err != nil {
		return nil, err
	}
	defer f.Close()

	var header [16]byte
	if _, err := io.ReadFull(f, header[:]); err != nil || string(header[:8]) != "PBDEMS2\x00" {
		return nil, fmt.Errorf("demo is not a PBDEMS2 demo")
	}

	br := bufio.NewReaderSize(f, 64*1024)
	for {
		cmdRaw, err := binary.ReadUvarint(br)
		if err != nil {
			break
		}
		if _, err := binary.ReadUvarint(br); err != nil {
			break
		}
		sz, err := binary.ReadUvarint(br)
		if err != nil || sz > 128<<20 {
			break
		}
		cmd := int32(cmdRaw &^ 0x40)
		comp := (cmdRaw & 0x40) != 0
		if cmd == int32(msg.EDemoCommands_DEM_FileHeader) {
			raw := make([]byte, sz)
			if _, err := io.ReadFull(br, raw); err != nil {
				return nil, err
			}
			if comp {
				raw, err = snappy.Decode(nil, raw)
				if err != nil {
					return nil, fmt.Errorf("snappy decode DEM_FileHeader: %w", err)
				}
			}
			var fh msg.CDemoFileHeader
			if err := proto.Unmarshal(raw, &fh); err != nil {
				return nil, err
			}
			return &fh, nil
		}
		if cmd == int32(msg.EDemoCommands_DEM_SyncTick) {
			break
		}
		if _, err := br.Discard(int(sz)); err != nil {
			break
		}
	}
	return nil, fmt.Errorf("demo missing DEM_FileHeader")
}

func loadDonorSchema(path string) (*donorSchema, error) {
	f, err := os.Open(path)
	if err != nil {
		return nil, err
	}
	defer f.Close()

	var header [16]byte
	if _, err := io.ReadFull(f, header[:]); err != nil || string(header[:8]) != "PBDEMS2\x00" {
		return nil, fmt.Errorf("donor is not a PBDEMS2 demo")
	}
	spawngroupsOffset := binary.LittleEndian.Uint32(header[12:16])

	ds := &donorSchema{
		classIDByName:   make(map[string]int32),
		baselineClasses: make(map[string]int32),
		serializers:     make(map[serKey]*serSpec),
		latestSer:       make(map[string]*serSpec),
		eventDescs:      make(map[string]*msg.CMsgSource1LegacyGameEventListDescriptorT),
		startServerTick: 0,
		resolveCache:    make(map[resolveKey]resolveEntry, 128),
	}

	br := bufio.NewReaderSize(f, 256*1024)
	pastSync := false
	var signonBaselines []*msg.CDemoStringTablesItemsT
	gotFirstPacket := false
	gotFullPacket := false
	var scratch []byte

	for {
		cmdRaw, err := binary.ReadUvarint(br)
		if err != nil {
			break
		}
		tickRaw, err := binary.ReadUvarint(br)
		if err != nil {
			break
		}
		sz, err := binary.ReadUvarint(br)
		if err != nil || sz > 128<<20 {
			break
		}

		cmd := int32(cmdRaw &^ 0x40)
		comp := (cmdRaw & 0x40) != 0
		packetNeeded := cmd == int32(msg.EDemoCommands_DEM_Packet) && (!gotFirstPacket || ds.worldSpawnGroup == nil)
		spawnFooterNeeded := cmd == int32(msg.EDemoCommands_DEM_SpawnGroups) && (ds.worldSpawnGroup == nil || ds.skyboxSpawnGroup == nil)
		needDecode := !pastSync || packetNeeded || spawnFooterNeeded || cmd == int32(msg.EDemoCommands_DEM_FullPacket)
		if !needDecode {
			if _, err := br.Discard(int(sz)); err != nil {
				break
			}
			continue
		}

		var payload []byte
		if comp {
			if cap(scratch) < int(sz) {
				scratch = make([]byte, sz)
			} else {
				scratch = scratch[:sz]
			}
			if _, err := io.ReadFull(br, scratch); err != nil {
				break
			}
			payload, err = snappy.Decode(nil, scratch)
			if err != nil {
				return nil, fmt.Errorf("snappy decode frame cmd=%d: %w", cmd, err)
			}
		} else {
			payload = make([]byte, sz)
			if _, err := io.ReadFull(br, payload); err != nil {
				break
			}
		}

		if !pastSync {
			ds.signonFrames = append(ds.signonFrames, demoFrame{
				cmd:     cmd,
				tick:    int32(tickRaw),
				payload: payload,
			})
			switch cmd {
			case int32(msg.EDemoCommands_DEM_FileHeader):
				var fh msg.CDemoFileHeader
				if err := proto.Unmarshal(payload, &fh); err == nil {
					ds.fileHeader = &fh
				}
			case int32(msg.EDemoCommands_DEM_SendTables):
				var st msg.CDemoSendTables
				if err := proto.Unmarshal(payload, &st); err == nil {
					if err := ds.parseSendTables(st.Data); err != nil {
						return nil, err
					}
				}
			case int32(msg.EDemoCommands_DEM_ClassInfo):
				var ci msg.CDemoClassInfo
				if err := proto.Unmarshal(payload, &ci); err == nil {
					for _, c := range ci.Classes {
						ds.classIDByName[c.GetNetworkName()] = c.GetClassId()
					}
				}
			case int32(msg.EDemoCommands_DEM_SignonPacket):
				var dp msg.CDemoPacket
				if err := proto.Unmarshal(payload, &dp); err == nil {
					ds.scanNetMsgs(dp.GetData(), true)
				}
			case int32(msg.EDemoCommands_DEM_StringTables):
				var tables msg.CDemoStringTables
				if proto.Unmarshal(payload, &tables) == nil {
					ds.readEffectNames(&tables)
					for _, table := range tables.GetTables() {
						switch table.GetTableName() {
						case "instancebaseline":
							signonBaselines = keepSignonBaselines(table.GetItems(), signonBaselines)
						case "AnimAssetData":
							for _, item := range table.GetItems() {
								if item.GetStr() == worldModelGraph {
									ds.animResources = item.GetData()
								}
							}
						}
					}
				}
			case int32(msg.EDemoCommands_DEM_Recovery):
				var recovery msg.CDemoRecovery
				if err := proto.Unmarshal(payload, &recovery); err == nil {
					hadWorld := ds.worldSpawnGroup != nil
					ds.scanNetMsgs(recovery.GetSpawnGroupMessage(), false)
					if !hadWorld && ds.worldSpawnGroup != nil {
						ds.recoveryWorld = true
					}
				}
			case int32(msg.EDemoCommands_DEM_SyncTick):
				pastSync = true
			}
			continue
		}

		if packetNeeded {
			var dp msg.CDemoPacket
			if err := proto.Unmarshal(payload, &dp); err == nil {
				ds.scanNetMsgs(dp.GetData(), !gotFirstPacket)
			}
			gotFirstPacket = true
		} else if spawnFooterNeeded {
			ds.scanSpawnGroupsFooter(payload)
		} else if cmd == int32(msg.EDemoCommands_DEM_FullPacket) {
			var fp msg.CDemoFullPacket
			if err := proto.Unmarshal(payload, &fp); err == nil {
				if fp.StringTable != nil {
					ds.readEffectNames(fp.StringTable)
					for _, t := range fp.StringTable.Tables {
						if t.GetTableName() == "instancebaseline" {
							if len(t.Items) >= len(ds.finalBaselines) {
								ds.finalBaselines = keepSignonBaselines(t.Items, ds.finalBaselines)
							} else {
								ds.finalBaselines = keepSignonBaselines(ds.finalBaselines, t.Items)
							}
						}
					}
				}
				if ds.worldSpawnGroup == nil && fp.Packet != nil {
					ds.scanNetMsgs(fp.Packet.GetData(), false)
				}
				gotFullPacket = true
			}
		}

		if pastSync && gotFirstPacket && gotFullPacket &&
			ds.fileHeader != nil &&
			len(ds.classIDByName) > 0 &&
			len(ds.serializers) > 0 &&
			ds.worldSpawnGroup != nil &&
			len(ds.effectNames) > 0 &&
			len(ds.finalBaselines) >= 40 {
			break
		}
	}

	if (ds.worldSpawnGroup == nil || ds.skyboxSpawnGroup == nil) && spawngroupsOffset > 16 {
		if _, err := f.Seek(int64(spawngroupsOffset), io.SeekStart); err == nil {
			br.Reset(f)
			if cmdRaw, err := binary.ReadUvarint(br); err == nil {
				if _, err := binary.ReadUvarint(br); err == nil {
					if sz, err := binary.ReadUvarint(br); err == nil && sz <= 128<<20 {
						cmd := int32(cmdRaw &^ 0x40)
						comp := (cmdRaw & 0x40) != 0
						if cmd == int32(msg.EDemoCommands_DEM_SpawnGroups) {
							raw := make([]byte, sz)
							if _, err := io.ReadFull(br, raw); err == nil {
								if comp {
									if dec, err := snappy.Decode(nil, raw); err == nil {
										raw = dec
									} else {
										raw = nil
									}
								}
								if len(raw) > 0 {
									ds.scanSpawnGroupsFooter(raw)
								}
							}
						}
					}
				}
			}
		}
	}

	if ds.maxClasses == 0 {
		ds.maxClasses = int32(len(ds.classIDByName))
	}
	ds.classIDBits = uint32(math.Log2(float64(ds.maxClasses))) + 1
	// A later snapshot can be larger while omitting classes that the converted
	// match creates immediately, including the player pawn and controller.
	ds.finalBaselines = keepSignonBaselines(ds.finalBaselines, signonBaselines)
	// Record ONLY classes that actually have an instancebaseline entry so CS2 never hits
	// "FATAL ERROR: GetClassBaseline: FindStringIndex(...) failed."
	nameByID := make(map[int32]string, len(ds.classIDByName))
	for name, cid := range ds.classIDByName {
		nameByID[cid] = name
	}
	for _, it := range ds.finalBaselines {
		var cid int32
		if _, err := fmt.Sscanf(it.GetStr(), "%d", &cid); err == nil {
			if name := nameByID[cid]; name != "" {
				ds.baselineClasses[name] = cid
			}
		}
	}
	if ds.worldSpawnGroup == nil {
		return nil, fmt.Errorf("donor demo missing world CNETMsg_SpawnGroup_Load")
	}
	return ds, nil
}

func (ds *donorSchema) readEffectNames(tables *msg.CDemoStringTables) {
	for _, table := range tables.GetTables() {
		if table.GetTableName() != "EffectDispatch" {
			continue
		}
		ds.effectNames = make(map[string]uint32, len(table.GetItems()))
		for i, item := range table.GetItems() {
			ds.effectNames[strings.ToLower(item.GetStr())] = uint32(i)
		}
	}
}

func (ds *donorSchema) parseSendTables(raw []byte) error {
	sz, n := protowire.ConsumeVarint(raw)
	if n < 0 || n+int(sz) > len(raw) {
		return fmt.Errorf("invalid sendtables varint")
	}
	var fs msg.CSVCMsg_FlattenedSerializer
	if err := proto.Unmarshal(raw[n:n+int(sz)], &fs); err != nil {
		return err
	}
	sym := fs.Symbols
	for _, s := range fs.Serializers {
		sname := sym[s.GetSerializerNameSym()]
		sver := s.GetSerializerVersion()
		ss := &serSpec{
			name:   sname,
			ver:    sver,
			fields: make([]*fieldSpec, len(s.FieldsIndex)),
			byName: make(map[string]int, len(s.FieldsIndex)),
		}
		for i, fi := range s.FieldsIndex {
			f := fs.Fields[fi]
			fn := sym[f.GetVarNameSym()]
			ft := sym[f.GetVarTypeSym()]
			enc := ""
			if f.VarEncoderSym != nil {
				enc = sym[f.GetVarEncoderSym()]
			}
			sub := ""
			if f.FieldSerializerNameSym != nil {
				sub = sym[f.GetFieldSerializerNameSym()]
			}
			spec := &fieldSpec{
				name:       fn,
				varType:    ft,
				baseType:   extractBaseType(ft),
				encoder:    enc,
				bitCount:   f.GetBitCount(),
				flags:      f.GetEncodeFlags(),
				lowValue:   f.GetLowValue(),
				highValue:  f.GetHighValue(),
				subSerName: sub,
				subSerVer:  f.GetFieldSerializerVersion(),
			}
			if fn == "m_flSimulationTime" || fn == "m_flAnimTime" {
				spec.encoder = "simtime"
			}
			if (spec.baseType == "CNetworkedQuantizedFloat" || spec.baseType == "float32") &&
				spec.encoder == "" && spec.bitCount > 0 && spec.bitCount < 32 {
				spec.qFloat = newQFloatSpec(spec.bitCount, spec.flags, spec.lowValue, spec.highValue)
			}
			ss.fields[i] = spec
			// Keep first occurrence if duplicate name (e.g. m_vecX appears twice on CCSPlayerPawn)
			if _, exists := ss.byName[fn]; !exists {
				ss.byName[fn] = i
			}
		}
		ds.serializers[serKey{name: sname, ver: sver}] = ss
		ds.latestSer[sname] = ss
	}
	return nil
}

func (ds *donorSchema) resolve(className string, dotPath string) (*resolvedField, error) {
	key := resolveKey{className: className, dotPath: dotPath}
	if ds.resolveCache != nil {
		if entry, ok := ds.resolveCache[key]; ok {
			return entry.field, entry.err
		}
	} else {
		ds.resolveCache = make(map[resolveKey]resolveEntry, 128)
	}
	store := func(rf *resolvedField, err error) (*resolvedField, error) {
		ds.resolveCache[key] = resolveEntry{field: rf, err: err}
		return rf, err
	}
	parts := strings.Split(dotPath, ".")
	ser := ds.latestSer[className]
	if ser == nil {
		return store(nil, fmt.Errorf("unknown serializer %q", className))
	}
	path := make([]int, 0, len(parts))
	var leaf *fieldSpec
	for i, part := range parts {
		idx, ok := ser.byName[part]
		if !ok {
			return store(nil, fmt.Errorf("field %q not found in serializer %q (full=%q)", part, ser.name, dotPath))
		}
		path = append(path, idx)
		leaf = ser.fields[idx]
		if i < len(parts)-1 {
			if leaf.subSerName == "" {
				return store(nil, fmt.Errorf("field %q in %q has no sub-serializer", part, ser.name))
			}
			ser = ds.serializers[serKey{name: leaf.subSerName, ver: leaf.subSerVer}]
			if ser == nil {
				ser = ds.latestSer[leaf.subSerName]
			}
			if ser == nil {
				return store(nil, fmt.Errorf("missing sub-serializer %q v%d", leaf.subSerName, leaf.subSerVer))
			}
		}
	}
	return store(&resolvedField{path: path, spec: leaf}, nil)
}

// Resolve all occurrences of a field name (e.g. m_vecX appears twice on CCSPlayerPawn).
func (ds *donorSchema) resolveAllTopLevel(className string, fieldName string) []*resolvedField {
	ser := ds.latestSer[className]
	if ser == nil {
		return nil
	}
	var out []*resolvedField
	for i, f := range ser.fields {
		if f.name == fieldName {
			out = append(out, &resolvedField{path: []int{i}, spec: f})
		}
	}
	return out
}

func (ds *donorSchema) scanSpawnGroupsFooter(payload []byte) {
	// The footer contains one field 3 per saved net packet. CDemoPacket's
	// singular Data field would discard every packet except the last.
	for len(payload) > 0 && (ds.worldSpawnGroup == nil || ds.skyboxSpawnGroup == nil) {
		number, kind, n := protowire.ConsumeTag(payload)
		if n < 0 {
			return
		}
		payload = payload[n:]
		if number == 3 && kind == protowire.BytesType {
			packet, size := protowire.ConsumeBytes(payload)
			if size < 0 {
				return
			}
			ds.scanNetMsgs(packet, false)
			payload = payload[size:]
			continue
		}
		size := protowire.ConsumeFieldValue(number, kind, payload)
		if size < 0 {
			return
		}
		payload = payload[size:]
	}
}

func (ds *donorSchema) scanNetMsgs(pktData []byte, collectSignon bool) {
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
	for totalBits-bitPos >= 8 {
		t := readUBV()
		sz := int(readVU32())
		if bitPos+sz*8 > totalBits {
			break
		}
		if !collectSignon && t != 8 {
			bitPos += sz * 8
			continue
		}
		mb := make([]byte, sz)
		for j := 0; j < sz; j++ {
			mb[j] = byte(readBits(8))
		}
		switch t {
		case 44: // CSVCMsg_CreateStringTable
			var table msg.CSVCMsg_CreateStringTable
			if proto.Unmarshal(mb, &table) == nil {
				if table.GetName() == "ServerAvatarOverrides" {
					ds.avatarTableID = ds.stringTableCount
					ds.avatarTable = &table
				}
				ds.stringTableCount++
			}
		case 51: // CSVCMsg_ClearAllStringTables
			ds.stringTableCount = 0
			ds.avatarTable = nil
		case 40: // CSVCMsg_ServerInfo
			var si msg.CSVCMsg_ServerInfo
			if proto.Unmarshal(mb, &si) == nil {
				ds.maxClasses = si.GetMaxClasses()
			}
		case 205: // CMsgSource1LegacyGameEventList
			var gl msg.CMsgSource1LegacyGameEventList
			if proto.Unmarshal(mb, &gl) == nil {
				for _, d := range gl.Descriptors {
					ds.eventDescs[d.GetName()] = d
				}
			}
		case 8: // CNETMsg_SpawnGroup_Load
			var sg msg.CNETMsg_SpawnGroup_Load
			if proto.Unmarshal(mb, &sg) == nil {
				if ds.worldSpawnGroup == nil && sg.GetSpawngrouphandle() == 1 && sg.GetSpawngroupownerhandle() == 0 && sg.GetSpawngroupparenthandle() == 0 && sg.GetWorldname() != "" {
					ds.worldSpawnGroup = &sg
				}
				if ds.skyboxSpawnGroup == nil && sg.GetSpawngroupparenthandle() == 1 && strings.HasPrefix(sg.GetWorldgroupname(), "skyboxWorldGroup") {
					ds.skyboxSpawnGroup = &sg
				}
			}
		case 4: // CNETMsg_Tick
			var tk msg.CNETMsg_Tick
			if proto.Unmarshal(mb, &tk) == nil && tk.GetTick() > ds.startServerTick {
				ds.startServerTick = tk.GetTick()
			}
		}
	}
}

// Encode a single field value according to its FlattenedSerializer metadata.
func encodeFieldValue(w *bitWriter, spec *fieldSpec, val any) error {
	// Special field-name encoder: m_iClip1 writes val+1
	if spec.name == "m_iClip1" {
		v := toInt64(val)
		w.writeVarUint32(uint32(v + 1))
		return nil
	}
	switch spec.baseType {
	case "bool":
		b, _ := val.(bool)
		w.writeBool(b)
	case "int8", "int16", "int32", "HSequence", "CEntityIndex", "NPC_STATE", "StanceType_t":
		w.writeVarInt32(int32(toInt64(val)))
	case "uint8", "uint16", "uint32", "CHandle", "EHandle", "CEntityHandle",
		"CGameSceneNodeHandle", "Color", "CUtlStringToken", "MoveType_t",
		"MoveCollide_t", "RenderMode_t", "RenderFx_t", "SolidType_t",
		"WeaponState_t", "PlayerConnectedState", "item_definition_index_t",
		"CSPlayerState", "CSWeaponMode", "CPlayerSlot":
		if spec.encoder == "fixed8" {
			w.writeBits(toUint64(val), 8)
		} else {
			w.writeVarUint32(uint32(toUint64(val)))
		}
	case "uint64", "CStrongHandle", "ResourceId_t", "itemid_t":
		if spec.encoder == "fixed64" {
			w.writeLeUint64(toUint64(val))
		} else {
			w.writeVarUint64(toUint64(val))
		}
	case "char", "CUtlString", "CUtlSymbolLarge", "CGlobalSymbol":
		s, _ := val.(string)
		w.writeString(s)
	case "CUtlBinaryBlock":
		b, _ := val.([]byte)
		w.writeVarUint32(uint32(len(b)))
		w.writeBytes(b)
	case "float32", "CNetworkedQuantizedFloat":
		fv := toFloat32(val)
		switch spec.encoder {
		case "coord":
			w.writeCoord(fv)
		case "simtime":
			w.writeVarUint32(uint32(math.Round(float64(fv) * 64.0)))
		default:
			if spec.qFloat != nil {
				spec.qFloat.encode(w, fv)
			} else {
				w.writeFloat32(fv)
			}
		}
	case "GameTime_t":
		w.writeFloat32(toFloat32(val))
	case "QAngle":
		a, ok := val.([3]float32)
		if !ok {
			return fmt.Errorf("expected [3]float32 for QAngle %s", spec.name)
		}
		if spec.encoder == "qangle_precise" {
			w.writeQAnglePrecise(a[0], a[1], a[2])
		} else if spec.bitCount == 32 {
			// A full 32 bits is the plain float, not a fraction of a turn.
			w.writeFloat32(a[0])
			w.writeFloat32(a[1])
			w.writeFloat32(a[2])
		} else if spec.bitCount > 0 {
			w.writeAngle(a[0], uint32(spec.bitCount))
			w.writeAngle(a[1], uint32(spec.bitCount))
			w.writeAngle(a[2], uint32(spec.bitCount))
		} else {
			w.writeBool(a[0] != 0)
			w.writeBool(a[1] != 0)
			w.writeBool(a[2] != 0)
			if a[0] != 0 {
				w.writeCoord(a[0])
			}
			if a[1] != 0 {
				w.writeCoord(a[1])
			}
			if a[2] != 0 {
				w.writeCoord(a[2])
			}
		}
	case "Vector", "VectorWS":
		v, ok := val.([3]float32)
		if !ok {
			return fmt.Errorf("expected [3]float32 for Vector %s", spec.name)
		}
		for i := 0; i < 3; i++ {
			if spec.qFloat != nil {
				spec.qFloat.encode(w, v[i])
			} else if spec.encoder == "coord" {
				w.writeCoord(v[i])
			} else {
				w.writeFloat32(v[i])
			}
		}
	default:
		// Default fallback: unsigned varint32 (covers enums like PlayerConnectedState, etc.)
		w.writeVarUint32(uint32(toUint64(val)))
	}
	return nil
}

func toInt64(v any) int64 {
	switch x := v.(type) {
	case int:
		return int64(x)
	case int32:
		return int64(x)
	case int64:
		return x
	case uint32:
		return int64(x)
	case uint64:
		return int64(x)
	case uint8:
		return int64(x)
	case uint16:
		return int64(x)
	}
	return 0
}

func toUint64(v any) uint64 {
	switch x := v.(type) {
	case int:
		return uint64(x)
	case int32:
		return uint64(x)
	case int64:
		return uint64(x)
	case uint32:
		return uint64(x)
	case uint64:
		return x
	case uint8:
		return uint64(x)
	case uint16:
		return uint64(x)
	}
	return 0
}

func toFloat32(v any) float32 {
	switch x := v.(type) {
	case float32:
		return x
	case float64:
		return float32(x)
	case int:
		return float32(x)
	}
	return 0
}

// Helper to build a netmessage stream inside CDemoPacket.Data
type netPacketBuilder struct {
	w bitWriter
}

func (b *netPacketBuilder) addMsg(msgType uint32, m proto.Message) error {
	raw, err := proto.Marshal(m)
	if err != nil {
		return err
	}
	b.w.writeUBitVar(msgType)
	b.w.writeVarUint32(uint32(len(raw)))
	b.w.writeBytes(raw)
	return nil
}

func (b *netPacketBuilder) addRaw(msgType uint32, raw []byte) {
	b.w.writeUBitVar(msgType)
	b.w.writeVarUint32(uint32(len(raw)))
	b.w.writeBytes(raw)
}

func (b *netPacketBuilder) bytes() []byte {
	return b.w.bytes()
}
