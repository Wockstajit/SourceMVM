package main

import (
	"math"
	"testing"

	msg3 "github.com/markus-wa/demoinfocs-golang/v3/pkg/demoinfocs/msg"
	"google.golang.org/protobuf/proto"
)

func TestSourceShotPreservesTrajectory(t *testing.T) {
	schema := sourceShotSchema{
		classID:   5,
		classBits: 4,
		fields: []*msg3.CSVCMsg_SendTableSendpropT{
			{VarName: proto.String("m_iPlayer"), NumBits: proto.Int32(6)},
			{VarName: proto.String("m_iSeed"), NumBits: proto.Int32(8)},
			{VarName: proto.String("m_vecAngles[0]"), Flags: proto.Int32(4)},
			{VarName: proto.String("m_fSpread"), NumBits: proto.Int32(8), HighValue: proto.Float32(0.1)},
		},
	}
	var bits bitWriter
	bits.writeBool(false) // no delay
	bits.writeBool(true)  // class follows
	bits.writeBits(6, 4)
	bits.writeBool(true)  // compact field indices
	bits.writeBits(15, 4) // four consecutive fields
	bits.writeBits(0, 2)  // full end marker follows
	bits.writeBits(127, 7)
	bits.writeBits(127, 7)
	bits.writeBits(12, 6)
	bits.writeBits(211, 8)
	bits.writeBits(uint64(math.Float32bits(-1.25)), 32)
	bits.writeBits(51, 8)

	shots := schema.read(&msg3.CSVCMsg_TempEntities{NumEntries: proto.Int32(1), EntityData: bits.bytes()})
	if len(shots) != 1 {
		t.Fatalf("decoded %d shots, want 1", len(shots))
	}
	bullets := []fireBulletEvent{{sourcePlayer: 6, pitch: 3}, {sourcePlayer: 12, pitch: 3}}
	matchSourceShots(bullets, shots)
	if bullets[0].recorded || bullets[0].pitch != 3 {
		t.Fatal("recording from a different player changed the first bullet")
	}
	got := bullets[1]
	if !got.recorded || got.seed != 211 || got.pitch != -1.25 || math.Abs(float64(got.spread)-0.02) > 1e-6 {
		t.Fatalf("lost the source trajectory: %+v", got)
	}
}
