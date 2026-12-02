package main

import (
	"bytes"
	"os"
	"path/filepath"
	"testing"

	msg "github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs/msg"
	"google.golang.org/protobuf/proto"
)

func TestLoadDonorSchemaWithRecoveryWorld(t *testing.T) {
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
}
