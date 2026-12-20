package main

import (
	"bytes"
	"math"
	"testing"
)

func TestReadBytesAt(t *testing.T) {
	src := []byte{0x35, 0xaf, 0xc2, 0x1b, 0xf0}
	original := bytes.Clone(src)
	for pos := 0; pos <= len(src)*8+1; pos++ {
		for size := 0; size <= len(src)+1; size++ {
			got, ok := readBytesAt(src, pos, size)
			if pos+size*8 > len(src)*8 {
				if ok || got != nil {
					t.Fatalf("accepted truncated read at %d of %d bytes", pos, size)
				}
				continue
			}
			reader := bitReader{buf: src, pos: pos}
			want := make([]byte, size)
			for i := range want {
				value, _ := reader.readBits(8)
				want[i] = byte(value)
			}
			if !ok || got == nil || !bytes.Equal(got, want) {
				t.Fatalf("read at %d of %d bytes: got %x, %v; want %x", pos, size, got, ok, want)
			}
			if size > 0 {
				got[0] ^= 0xff
				if !bytes.Equal(src, original) {
					t.Fatalf("read at %d of %d bytes aliases the input", pos, size)
				}
			}
		}
	}
	for _, invalid := range [][2]int{{-1, 0}, {0, -1}, {math.MaxInt, 0}, {0, math.MaxInt}, {1, math.MaxInt}} {
		if got, ok := readBytesAt(src, invalid[0], invalid[1]); ok || got != nil {
			t.Fatalf("accepted invalid offset and size %v", invalid)
		}
	}
}

func BenchmarkReadBytesAt(b *testing.B) {
	const size = 4096
	src := make([]byte, size+1)
	for i := range src {
		src[i] = byte(i)
	}
	for _, tc := range []struct {
		name   string
		offset int
	}{{"aligned", 0}, {"unaligned", 6}} {
		b.Run(tc.name, func(b *testing.B) {
			b.SetBytes(size)
			b.ReportAllocs()
			for b.Loop() {
				readBytesAt(src, tc.offset, size)
			}
		})
	}
}
