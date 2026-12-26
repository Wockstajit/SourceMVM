package main

import (
	"encoding/binary"
	"testing"

	"github.com/golang/snappy"
)

func TestDecodeFrameBoundsTheStatedSize(t *testing.T) {
	out, err := decodeFrame(nil, snappy.Encode(nil, []byte("frame")))
	if err != nil || string(out) != "frame" {
		t.Fatalf("a normal frame: %q, %v", out, err)
	}
	// Only the length preamble: claims 1 GiB.
	if _, err := decodeFrame(nil, binary.AppendUvarint(nil, 1<<30)); err == nil {
		t.Fatal("a frame claiming 1 GiB was not rejected")
	}
}
