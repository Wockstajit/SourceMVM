package main

import (
	"bufio"
	"encoding/binary"
	"errors"
	"fmt"
	"io"

	"github.com/golang/snappy"
)

// CS2 demo framing: "PBDEMS2\0", int32 FileInfo offset, int32 SpawnGroups offset, then frames of
// varint(cmd | 64 if snappy) varint(tick) varint(size) payload.

const (
	demStop         = 0
	demFileHeader   = 1
	demFileInfo     = 2
	demSendTables   = 4
	demClassInfo    = 5
	demStringTables = 6
	demPacket       = 7
	demSignonPacket = 8
	demFullPacket   = 13
	demIsCompressed = 64
	demHeaderSize   = 16
	tickNone        = 0xFFFFFFFF
)

// A frame points into the source file; its payload is decompressed only while it is processed.
// Keeping every decompressed payload at once held about twice the demo in memory on top of the
// file itself, and CS2 crashed out of memory beside the helper on 16 GB PCs (crash reports
// 2026-10-27 to 2026-11-01).
type frame struct {
	cmd        uint64 // without the compressed flag
	tick       uint64
	off        int    // offset of the frame in the source file
	raw        []byte // the whole frame, verbatim
	body       []byte // the payload as stored
	compressed bool
}

func (f frame) payload() ([]byte, error) {
	return f.payloadInto(nil)
}

func (f frame) payloadInto(dst []byte) ([]byte, error) {
	if !f.compressed {
		return f.body, nil
	}
	const maxDecodedFrame = 256 << 20
	if dl, err := snappy.DecodedLen(f.body); err != nil || dl < 0 || dl > maxDecodedFrame {
		return nil, fmt.Errorf("frame at %d: invalid snappy length", f.off)
	}
	p, err := snappy.Decode(dst, f.body)
	if err != nil {
		return nil, fmt.Errorf("frame at %d: %v", f.off, err)
	}
	return p, nil
}

func uvarint(b []byte, i int) (uint64, int, error) {
	var r uint64
	var s uint
	for {
		if i >= len(b) {
			return 0, i, fmt.Errorf("varint past end at %d", i)
		}
		c := b[i]
		i++
		r |= uint64(c&0x7f) << s
		s += 7
		if c&0x80 == 0 {
			return r, i, nil
		}
		if s > 63 {
			return 0, i, fmt.Errorf("varint overflow at %d", i)
		}
	}
}

func appendUvarint(dst []byte, v uint64) []byte {
	for v >= 0x80 {
		dst = append(dst, byte(v)|0x80)
		v >>= 7
	}
	return append(dst, byte(v))
}

func readFrames(data []byte) ([]frame, error) {
	if len(data) < demHeaderSize || string(data[:8]) != "PBDEMS2\x00" {
		return nil, fmt.Errorf("not a CS2 demo (PBDEMS2 header missing)")
	}
	var out []frame
	i := demHeaderSize
	for i < len(data) {
		off := i
		cmd, j, err := uvarint(data, i)
		if err != nil {
			return out, err
		}
		tick, j, err := uvarint(data, j)
		if err != nil {
			return out, err
		}
		size, j, err := uvarint(data, j)
		if err != nil {
			return out, err
		}
		end := j + int(size)
		if end > len(data) {
			return out, fmt.Errorf("frame at %d runs past the end of the file", off)
		}
		out = append(out, frame{cmd &^ demIsCompressed, tick, off, data[off:end], data[j:end], cmd&demIsCompressed != 0})
		i = end
		if cmd&^demIsCompressed == demStop {
			break
		}
	}
	return out, nil
}

func encodeFrame(cmd, tick uint64, payload []byte) []byte {
	fr, _ := encodeFrameInto(nil, nil, cmd, tick, payload)
	return fr
}

func encodeFrameInto(encBuf, frameBuf []byte, cmd, tick uint64, payload []byte) ([]byte, []byte) {
	encBuf = snappy.Encode(encBuf, payload)
	frameBuf = appendUvarint(frameBuf[:0], cmd|demIsCompressed)
	frameBuf = appendUvarint(frameBuf, tick)
	frameBuf = appendUvarint(frameBuf, uint64(len(encBuf)))
	frameBuf = append(frameBuf, encBuf...)
	return frameBuf, encBuf
}

type streamFrameReader struct {
	r   *bufio.Reader
	off int
}

func readStreamUvarint(r *bufio.Reader, dst *[]byte) (uint64, error) {
	var v uint64
	var s uint
	for {
		c, err := r.ReadByte()
		if err != nil {
			return 0, err
		}
		*dst = append(*dst, c)
		v |= uint64(c&0x7f) << s
		s += 7
		if c&0x80 == 0 {
			return v, nil
		}
		if s > 63 {
			return 0, fmt.Errorf("varint overflow")
		}
	}
}

// next reads one frame into dst, reusing dst.raw's backing capacity across frames so large demos
// stream with O(1) memory instead of loading the entire input file into RAM.
func (sr *streamFrameReader) next(dst *frame) (bool, error) {
	off := sr.off
	buf := dst.raw[:0]
	cmd, err := readStreamUvarint(sr.r, &buf)
	if err != nil {
		if errors.Is(err, io.EOF) {
			if len(buf) == 0 {
				return false, nil
			}
			return false, fmt.Errorf("varint past end at %d", off)
		}
		return false, ioError{err}
	}
	tick, err := readStreamUvarint(sr.r, &buf)
	if err != nil {
		if errors.Is(err, io.EOF) {
			return false, fmt.Errorf("varint past end at %d", off)
		}
		return false, ioError{err}
	}
	size, err := readStreamUvarint(sr.r, &buf)
	if err != nil {
		if errors.Is(err, io.EOF) {
			return false, fmt.Errorf("varint past end at %d", off)
		}
		return false, ioError{err}
	}
	const maxFramePayload = 256 << 20
	if size > maxFramePayload {
		return false, fmt.Errorf("frame at %d exceeds size limit (%d bytes)", off, size)
	}
	hdrLen := len(buf)
	need := hdrLen + int(size)
	if cap(buf) < need {
		grown := make([]byte, need)
		copy(grown, buf)
		buf = grown
	} else {
		buf = buf[:need]
	}
	if size > 0 {
		if _, err := io.ReadFull(sr.r, buf[hdrLen:]); err != nil {
			if errors.Is(err, io.EOF) || errors.Is(err, io.ErrUnexpectedEOF) {
				return false, fmt.Errorf("frame at %d runs past the end of the file", off)
			}
			return false, ioError{err}
		}
	}
	sr.off = off + need
	*dst = frame{
		cmd:        cmd &^ demIsCompressed,
		tick:       tick,
		off:        off,
		raw:        buf,
		body:       buf[hdrLen:],
		compressed: cmd&demIsCompressed != 0,
	}
	return true, nil
}

// patchHeader moves the two header offsets past the bytes inserted before them.
func patchHeader(header []byte, shift func(old int) int) {
	for _, at := range []int{8, 12} {
		old := int(binary.LittleEndian.Uint32(header[at:]))
		if old > 0 {
			binary.LittleEndian.PutUint32(header[at:], uint32(shift(old)))
		}
	}
}
