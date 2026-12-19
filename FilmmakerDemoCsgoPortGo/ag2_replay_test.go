package main

import (
	"bytes"
	"encoding/binary"
	"testing"
)

func TestAG2PoseSpawnAndDeltaEncoding(t *testing.T) {
	bank := &ag2MotionBank{
		graphDefAG2:    9785864542908430973,
		primaryGraphID: 9785864542908430973,
		slots:          [][]byte{{1, 2, 3, 4}, {5, 6, 7}},
		clips: map[ag2ClipKey][]ag2Frame{
			{wepCat: "rifle", moveState: "idle"}: {
				{slotIdx: 0, dyn: []byte{0, 0, 0, 0, 0xaa, 0xbb}},
				{slotIdx: 1, dyn: []byte{0, 0, 0, 0, 0xaa, 0xcc}},
			},
		},
	}
	f := ag2Fields{
		poseVersion:    &resolvedField{path: []int{9, 1}, spec: &fieldSpec{baseType: "int32"}},
		poseActiveSlot: &resolvedField{path: []int{9, 2}, spec: &fieldSpec{baseType: "uint32"}},
		graphIter:      &resolvedField{path: []int{9, 3}, spec: &fieldSpec{baseType: "int32"}},
		ctxIter:        &resolvedField{path: []int{9, 4}, spec: &fieldSpec{baseType: "int32"}},
		poseSlots:      &resolvedField{path: []int{9, 32}, spec: &fieldSpec{baseType: "CUtlVectorEmbeddedNetworkVar"}},
		poseDynamic:    &resolvedField{path: []int{9, 33}, spec: &fieldSpec{baseType: "CNetworkUtlVectorBase"}},
		topoIndex:      0,
		topoSpec:       &fieldSpec{baseType: "CUtlBinaryBlock"},
	}
	var st ag2PlayerState
	ps := playerSnap{alive: true, weaponSnap: weaponSnap{weaponClass: "CAK47"}}

	var spawn []fieldUpdate
	appendAG2PoseSpawn(&spawn, f, bank, &st, ps, 500)
	if len(spawn) == 0 || st.lastSlot != 0 || st.ctxIter != 1 {
		t.Fatalf("unexpected spawn state: len=%d slot=%d ctx=%d", len(spawn), st.lastSlot, st.ctxIter)
	}
	if binary.LittleEndian.Uint32(st.lastDyn[:4]) != 500 {
		t.Fatalf("dyn tick = %d, want 500", binary.LittleEndian.Uint32(st.lastDyn[:4]))
	}
	var w bitWriter
	if err := writeEntityFields(&w, spawn); err != nil {
		t.Fatalf("writeEntityFields spawn: %v", err)
	}

	var delta []fieldUpdate
	appendAG2PoseDelta(&delta, f, bank, &st, ps, 501)
	if st.lastSlot != 1 || st.ctxIter != 2 {
		t.Fatalf("expected slot=1 ctx=2 after transition, got slot=%d ctx=%d", st.lastSlot, st.ctxIter)
	}
	if !bytes.Equal(st.lastDyn[4:], []byte{0xaa, 0xcc}) {
		t.Fatalf("unexpected delta dyn tail: %x", st.lastDyn[4:])
	}
	var w2 bitWriter
	if err := writeEntityFields(&w2, delta); err != nil {
		t.Fatalf("writeEntityFields delta: %v", err)
	}
}

func TestClassifyMoveState(t *testing.T) {
	if s := classifyMoveState(0, 0, 0, 0, false); s != "air" {
		t.Fatalf("airborne = %q, want air", s)
	}
	if s := classifyMoveState(0, 0, 0, 1.0, true); s != "crouch_idle" {
		t.Fatalf("crouch = %q, want crouch_idle", s)
	}
	if s := classifyMoveState(200, 0, 0, 0, true); s != "run_fwd" {
		t.Fatalf("run_fwd = %q, want run_fwd", s)
	}
	if s := classifyMoveState(-200, 0, 0, 0, true); s != "run_back" {
		t.Fatalf("run_back = %q, want run_back", s)
	}
	if s := classifyMoveState(0, 200, 0, 0, true); s != "run_side" {
		t.Fatalf("run_side = %q, want run_side", s)
	}
}

func TestEncodeFieldValueBinaryBlockAndProcessedCmdField(t *testing.T) {
	var w bitWriter
	spec := &fieldSpec{name: "m_topology", baseType: "CUtlBinaryBlock"}
	if err := encodeFieldValue(&w, spec, []byte{0xde, 0xad, 0xbe, 0xef}); err != nil {
		t.Fatalf("encodeFieldValue(CUtlBinaryBlock): %v", err)
	}
	if len(w.bytes()) < 4 {
		t.Fatalf("encoded binary block too short: %d", len(w.bytes()))
	}
}
