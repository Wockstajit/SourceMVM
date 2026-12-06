package main

import (
	"bytes"
	"encoding/binary"
	"testing"

	"github.com/golang/snappy"
)

func writeUBitVar(w *bitWriter, v uint32) {
	writeBits := func(val uint32, n int) {
		for i := 0; i < n; i++ {
			w.writeBit(byte((val >> uint(i)) & 1))
		}
	}
	switch {
	case v < 16:
		writeBits(v, 6)
	case v < 256:
		writeBits((v&0x0F)|0x10, 6)
		writeBits(v>>4, 4)
	case v < 4096:
		writeBits((v&0x0F)|0x20, 6)
		writeBits(v>>4, 8)
	default:
		writeBits((v&0x0F)|0x30, 6)
		writeBits(v>>4, 28)
	}
}

func writeVarUInt32(w *bitWriter, v uint32) {
	for {
		b := byte(v & 0x7F)
		v >>= 7
		if v != 0 {
			b |= 0x80
		}
		w.writeByte(b)
		if v == 0 {
			break
		}
	}
}

func appendMsg(w *bitWriter, msgType uint32, payload []byte) {
	writeUBitVar(w, msgType)
	writeVarUInt32(w, uint32(len(payload)))
	for _, b := range payload {
		w.writeByte(b)
	}
}

func makePbBytesField(fieldNum int, payload []byte) []byte {
	var out []byte
	out = appendVarint(out, uint64(fieldNum)<<3|wireBytes)
	out = appendVarint(out, uint64(len(payload)))
	out = append(out, payload...)
	return out
}

func makeDemoFrame(cmd, tick uint64, payload []byte) []byte {
	if cmd&demIsCompressed != 0 {
		payload = snappy.Encode(nil, payload)
	}
	var out []byte
	out = appendUvarint(out, cmd)
	out = appendUvarint(out, tick)
	out = appendUvarint(out, uint64(len(payload)))
	out = append(out, payload...)
	return out
}

func TestStripMessagesAlignedAndUnaligned(t *testing.T) {
	// Well-formed protobuf: field 1 varint = 42.
	validDecal := []byte{0x08, 42}
	// Malformed protobuf: wire type 6 (invalid).
	invalidDecal := []byte{0x0E, 0x01}

	w := newBitWriterCap(64)
	appendMsg(w, 4, []byte{0x08, 0x01})               // kept (6-bit type -> unaligned!)
	appendMsg(w, legacyRemoveAllDecals, validDecal)    // dropped
	appendMsg(w, 55, []byte{0x10, 0x07, 0x18, 0x09})   // kept (10-bit type)
	appendMsg(w, legacyRemoveAllDecals, invalidDecal)  // kept (fail-closed)
	appendMsg(w, 500, []byte{0x08, 0x03})              // kept (14-bit type)

	got, dropped := stripMessages(w.bytes())
	if dropped != 1 {
		t.Fatalf("expected 1 dropped message, got %d", dropped)
	}

	// Build expected bitstream directly without the valid decal message.
	exp := newBitWriterCap(64)
	appendMsg(exp, 4, []byte{0x08, 0x01})
	appendMsg(exp, 55, []byte{0x10, 0x07, 0x18, 0x09})
	appendMsg(exp, legacyRemoveAllDecals, invalidDecal)
	appendMsg(exp, 500, []byte{0x08, 0x03})

	if !bytes.Equal(got, exp.bytes()) {
		t.Fatalf("stripped bitstream mismatch:\ngot: %x\nexp: %x", got, exp.bytes())
	}
}

func TestRepairParallelDeterminismAndHeaderRemap(t *testing.T) {
	validDecal := []byte{0x08, 1}
	cleanStream := newBitWriterCap(32)
	appendMsg(cleanStream, 4, []byte{0x08, 0x02})
	dirtyStream := newBitWriterCap(32)
	appendMsg(dirtyStream, 4, []byte{0x08, 0x02})
	appendMsg(dirtyStream, legacyRemoveAllDecals, validDecal)
	appendMsg(dirtyStream, 7, []byte{0x08, 0x05})

	cleanPacket := makePbBytesField(fieldDemoPacketData, cleanStream.bytes())
	dirtyPacket := makePbBytesField(fieldDemoPacketData, dirtyStream.bytes())
	dirtyFull := makePbBytesField(fieldFullPacketPacket, dirtyPacket)

	var demo []byte
	demo = append(demo, demoMagic...)
	demo = append(demo, make([]byte, 8)...) // fileInfo, spawnGroups placeholders

	// Emit a mix of clean, dirty compressed, and dirty full-packet frames.
	for i := 0; i < 40; i++ {
		if i%7 == 0 {
			demo = append(demo, makeDemoFrame(demPacket|demIsCompressed, uint64(i), dirtyPacket)...)
		} else if i == 25 {
			demo = append(demo, makeDemoFrame(demFullPacket|demIsCompressed, uint64(i), dirtyFull)...)
		} else {
			demo = append(demo, makeDemoFrame(demPacket|demIsCompressed, uint64(i), cleanPacket)...)
		}
	}
	spawnGroupsPos := len(demo)
	demo = append(demo, makeDemoFrame(15, 40, []byte{0x08, 0x01})...)
	fileInfoPos := len(demo)
	demo = append(demo, makeDemoFrame(1, 41, []byte{0x08, 0x02})...)

	binary.LittleEndian.PutUint32(demo[len(demoMagic):], uint32(int32(fileInfoPos)))
	binary.LittleEndian.PutUint32(demo[len(demoMagic)+4:], uint32(int32(spawnGroupsPos)))

	out1, st1, err := repairWithWorkers(demo, false, 1)
	if err != nil {
		t.Fatalf("repair(1) failed: %v", err)
	}
	out4, st4, err := repairWithWorkers(demo, false, 4)
	if err != nil {
		t.Fatalf("repair(4) failed: %v", err)
	}
	if st1 != st4 || st1.messages != 7 || st1.framesTouched != 7 {
		t.Fatalf("unexpected stats: st1=%+v st4=%+v", st1, st4)
	}
	if !bytes.Equal(out1, out4) {
		t.Fatalf("single-threaded and 4-worker outputs differ")
	}

	// Verify remapped header offsets point to the exact same trailing frames.
	newFileInfo := int(int32(binary.LittleEndian.Uint32(out4[len(demoMagic):])))
	newSpawnGroups := int(int32(binary.LittleEndian.Uint32(out4[len(demoMagic)+4:])))
	if cmd, _, err := readUvarint(out4, newSpawnGroups); err != nil || cmd != 15 {
		t.Fatalf("remapped spawnGroups offset %d invalid (cmd=%d err=%v)", newSpawnGroups, cmd, err)
	}
	if cmd, _, err := readUvarint(out4, newFileInfo); err != nil || cmd != 1 {
		t.Fatalf("remapped fileInfo offset %d invalid (cmd=%d err=%v)", newFileInfo, cmd, err)
	}

	// Re-scanning the repaired output must report 0 messages and return nil output.
	outAgain, stAgain, err := repairWithWorkers(out4, false, 4)
	if err != nil || stAgain.messages != 0 || outAgain != nil {
		t.Fatalf("re-scan should be clean, got st=%+v outLen=%d err=%v", stAgain, len(outAgain), err)
	}
}
