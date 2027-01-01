package main

import (
	"math"
	"testing"
)

// Values of an AK-47 spray in a 2016 GOTV demo.
func TestRecoilStartsOncePerShot(t *testing.T) {
	spray := []recoilSnap{
		{},
		{aimVel: [3]float32{-19.969, -10.312, 0}, view: [3]float32{-1.094, -0.562, 0}}, // shot
		{aim: [3]float32{-0.125, -0.062, 0}, aimVel: [3]float32{-19.281, -9.969, 0}, view: [3]float32{-0.938, -0.469, 0}},
		{aim: [3]float32{-0.156, -0.062, 0}, aimVel: [3]float32{-18.625, -9.625, 0}, view: [3]float32{-0.812, -0.406, 0}},
		{aim: [3]float32{-0.094, -0.031, 0}, aimVel: [3]float32{-33.219, 0.062, 0}, view: [3]float32{-1.281, 0.250, 0}}, // shot
		{aim: [3]float32{-0.250, 0, 0}, aimVel: [3]float32{-32.094, 0.062, 0}, view: [3]float32{-1.125, 0.219, 0}},
		{}, // settled
		{},
	}
	want := []bool{true, false, false, true, false, true, false}
	for i := range want {
		aim, view := spray[i+1].kicks(spray[i])
		if aim != want[i] || view != want[i] {
			t.Errorf("sample %d: aim %v view %v, want %v", i+1, aim, view, want[i])
		}
	}
}

// CS2 stores these angles as three plain floats.
func TestRecoilAngleIsWrittenAsFloats(t *testing.T) {
	var w bitWriter
	spec := &fieldSpec{name: "m_predictableBaseAngleVel", varType: "QAngle", baseType: "QAngle", encoder: "qangle", bitCount: 32}
	if err := encodeFieldValue(&w, spec, [3]float32{-19.969, -10.312, 0}); err != nil {
		t.Fatal(err)
	}
	b := w.bytes()
	if len(b) != 12 {
		t.Fatalf("%d bytes, want 12", len(b))
	}
	got := math.Float32frombits(uint32(b[0]) | uint32(b[1])<<8 | uint32(b[2])<<16 | uint32(b[3])<<24)
	if got != -19.969 {
		t.Fatalf("pitch %v, want -19.969", got)
	}
}
