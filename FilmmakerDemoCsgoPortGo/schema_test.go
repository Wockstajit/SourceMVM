package main

import (
	"bytes"
	"math"
	"os"
	"path/filepath"
	"testing"

	msg "github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs/msg"
	"google.golang.org/protobuf/proto"
)

func TestLoadDonorSchemaKeepsRecoveryWorldAndSignonBaselines(t *testing.T) {
	var demo bytes.Buffer
	demo.WriteString("PBDEMS2\x00")
	demo.Write(make([]byte, 8))
	frame := func(cmd msg.EDemoCommands, tick int32, message proto.Message) {
		raw, err := proto.Marshal(message)
		if err != nil {
			t.Fatal(err)
		}
		appendDemoFrame(&demo, int32(cmd), tick, raw, true)
	}
	frame(msg.EDemoCommands_DEM_FileHeader, -1, &msg.CDemoFileHeader{DemoFileStamp: proto.String("PBDEMS2"), MapName: proto.String("de_dust2"), ServerStartTick: proto.Int32(11638)})
	baselines := func(entries ...*msg.CDemoStringTablesItemsT) *msg.CDemoStringTables {
		return &msg.CDemoStringTables{Tables: []*msg.CDemoStringTablesTableT{{
			TableName: proto.String("instancebaseline"), Items: entries,
		}}}
	}
	frame(msg.EDemoCommands_DEM_StringTables, -1, baselines(
		&msg.CDemoStringTablesItemsT{Str: proto.String("45"), Data: []byte{1}},
		&msg.CDemoStringTablesItemsT{Str: proto.String("79"), Data: []byte{2}},
	))
	var recovery netPacketBuilder
	if err := recovery.addMsg(8, &msg.CNETMsg_SpawnGroup_Load{
		Worldname:        proto.String("de_dust2"),
		Entityfiltername: proto.String("mapload"),
		Spawngrouphandle: proto.Uint32(1),
		Flags:            proto.Uint32(152),
		Creationsequence: proto.Uint32(1),
	}); err != nil {
		t.Fatal(err)
	}
	frame(msg.EDemoCommands_DEM_Recovery, -1, &msg.CDemoRecovery{SpawnGroupMessage: recovery.bytes()})
	frame(msg.EDemoCommands_DEM_SyncTick, -1, nil)
	for tick, serverTick := range []uint32{11638, 11639, 11640} {
		var packet netPacketBuilder
		if err := packet.addMsg(4, &msg.CNETMsg_Tick{Tick: proto.Uint32(serverTick)}); err != nil {
			t.Fatal(err)
		}
		frame(msg.EDemoCommands_DEM_Packet, int32(tick+1), &msg.CDemoPacket{Data: packet.bytes()})
	}
	frame(msg.EDemoCommands_DEM_FullPacket, 4, &msg.CDemoFullPacket{StringTable: baselines(
		&msg.CDemoStringTablesItemsT{Str: proto.String("79"), Data: []byte{3}},
		&msg.CDemoStringTablesItemsT{Str: proto.String("141"), Data: []byte{4}},
		&msg.CDemoStringTablesItemsT{Str: proto.String("186"), Data: []byte{5}},
	)})
	path := filepath.Join(t.TempDir(), "donor.dem")
	if err := os.WriteFile(path, demo.Bytes(), 0600); err != nil {
		t.Fatal(err)
	}
	ds, err := loadDonorSchema(path)
	if err != nil {
		t.Fatal(err)
	}
	if ds.worldSpawnGroup.GetWorldname() != "de_dust2" || ds.worldSpawnGroup.GetFlags() != 152 {
		t.Fatalf("world group = %v, want recorded root from recovery", ds.worldSpawnGroup)
	}
	if ds.startServerTick != 11638 {
		t.Fatalf("first server tick = %d, want 11638", ds.startServerTick)
	}
	byID := ds.nativeBaselinesByID()
	if len(ds.finalBaselines) != 4 || !bytes.Equal(byID[45], []byte{1}) || !bytes.Equal(byID[79], []byte{3}) {
		t.Fatalf("baselines = %v, want the signon-only pawn and the later value for shared classes", ds.finalBaselines)
	}
}

func TestWeaponAppearanceResolvesPrefabModel(t *testing.T) {
	const schema = `"items_game" {
		"prefabs" {
			"weapon_fiveseven_prefab" {
				"model_world" "weapons/models/fiveseven/weapon_pist_fiveseven.vmdl"
			}
		}
		"items" {
			"3" { "prefab" "weapon_fiveseven_prefab" }
		}
		"paint_kits" {
			"585" { "use_legacy_model" "1" }
			"415" { "name" "modern_finish" }
		}
	}`
	appearance, err := parseWeaponAppearance([]byte(schema))
	if err != nil {
		t.Fatal(err)
	}
	if appearance.models[3] != "weapons/models/fiveseven/weapon_pist_fiveseven.vmdl" {
		t.Fatalf("wrong model for definition 3: %q", appearance.models[3])
	}
}

func TestFiveSevenHasModelWithoutTargetEconSchema(t *testing.T) {
	const nativeModel = "weapons/models/fiveseven/weapon_pist_fiveseven.vmdl"
	if got := weaponModel("CWeaponFiveSeven", 3); got != nativeModel {
		t.Fatalf("Five-SeveN model = %q, want %q for donors without its instance baseline", got, nativeModel)
	}
}

func TestRecordedWeaponMeshSelectsLegacyGeometry(t *testing.T) {
	for _, def := range []int{3, 7, 32, 60, 61} {
		if got := recordedWeaponMesh(def, weaponItem{}); got != 2 {
			t.Errorf("definition %d uses mesh %d, want legacy mesh", def, got)
		}
	}
	for _, def := range []int{31, 42, 45, 508} {
		if got := recordedWeaponMesh(def, weaponItem{}); got != ^uint64(0) {
			t.Errorf("single-body definition %d uses mesh %d", def, got)
		}
	}
}

func TestRecordedAWPUsesStockMaterialOnlyWithoutPaint(t *testing.T) {
	if got := recordedWeaponMesh(9, weaponItem{}); got != 1 {
		t.Fatalf("stock AWP mask = %d, want the factory mesh", got)
	}
	painted := weaponItem{attributes: []weaponAttribute{{definition: 6, raw: math.Float32bits(389)}}}
	if got := recordedWeaponMesh(9, painted); got != 2 {
		t.Fatalf("painted AWP mask = %d, want the legacy mesh", got)
	}
}

func TestPacketEntitiesCombinesPickupAndEquipUpdates(t *testing.T) {
	donor := &donorSchema{classIDBits: 8}
	field := &fieldSpec{name: "m_hOwnerEntity", baseType: "uint32"}
	first := entityOp{index: 549, cmd: 2, classID: 150, serial: 91, updates: []fieldUpdate{
		{path: []int{2}, spec: field, val: uint32(1)},
	}}
	second := entityOp{index: 549, cmd: 0, updates: []fieldUpdate{
		{path: []int{2}, spec: field, val: uint32(2)},
	}}
	actual, err := buildPacketEntities(donor, []entityOp{first, second}, 4096, true, 50, 51, 1)
	if err != nil {
		t.Fatal(err)
	}
	first.updates = second.updates
	expected, err := buildPacketEntities(donor, []entityOp{first}, 4096, true, 50, 51, 1)
	if err != nil {
		t.Fatal(err)
	}
	if !proto.Equal(actual, expected) {
		t.Fatal("pickup and equip must produce one entity operation with the final owner")
	}
}
