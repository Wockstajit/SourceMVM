package main

import "encoding/binary"

// Source 2 netmessage bitstream primitives.
//
// Inside a CDemoPacket the net messages are packed into an UNALIGNED bit stream, LSB-first
// within each byte:
//
//	msgType = ReadUBitVar()      // 6 bits, with 3 possible extensions
//	size    = ReadVarUInt32()    // 8-bit groups, high bit = continue
//	payload = ReadBytes(size)    // NOT byte-aligned
//
// We only ever need to FIND message boundaries, never to re-encode one: kept messages are
// copied out as verbatim bit spans (see copyBits). That is deliberate -- re-encoding a ubitvar
// or varint into a different-but-equivalent form would silently rewrite bytes we were asked to
// leave alone, and a mistake there corrupts a multi-hundred-megabyte demo in a way that is very
// hard to notice. Copying spans means the only bits that change are the ones we drop.

type bitReader struct {
	buf []byte
	pos int // absolute bit position
}

func newBitReader(b []byte) *bitReader { return &bitReader{buf: b} }

func (r *bitReader) bitsLeft() int { return len(r.buf)*8 - r.pos }

// readBits reads n bits (n <= 32) LSB-first.
func (r *bitReader) readBits(n int) (uint32, bool) {
	if n < 0 || n > 32 || r.bitsLeft() < n {
		return 0, false
	}
	if n == 0 {
		return 0, true
	}
	byteIdx := r.pos >> 3
	bitOff := uint(r.pos & 7)
	r.pos += n

	// Fast path: 8 bytes available from byteIdx covers up to 57 bits from any bitOff (n <= 32).
	if byteIdx+8 <= len(r.buf) {
		v := binary.LittleEndian.Uint64(r.buf[byteIdx:]) >> bitOff
		if n == 32 {
			return uint32(v), true
		}
		return uint32(v & ((uint64(1) << uint(n)) - 1)), true
	}

	var acc uint64
	avail := len(r.buf) - byteIdx
	for i := 0; i < avail; i++ {
		acc |= uint64(r.buf[byteIdx+i]) << uint(i*8)
	}
	acc >>= bitOff
	if n == 32 {
		return uint32(acc), true
	}
	return uint32(acc & ((uint64(1) << uint(n)) - 1)), true
}

// readUBitVar mirrors Source 2's ReadUBitVar / gobitread's ReadUBitInt.
func (r *bitReader) readUBitVar() (uint32, bool) {
	v, ok := r.readBits(6)
	if !ok {
		return 0, false
	}
	switch v & 0x30 {
	case 0x10:
		ext, ok := r.readBits(4)
		if !ok {
			return 0, false
		}
		v = (v & 0x0F) | (ext << 4)
	case 0x20:
		ext, ok := r.readBits(8)
		if !ok {
			return 0, false
		}
		v = (v & 0x0F) | (ext << 4)
	case 0x30:
		ext, ok := r.readBits(28)
		if !ok {
			return 0, false
		}
		v = (v & 0x0F) | (ext << 4)
	}
	return v, true
}

// readVarUInt32 reads a protobuf-style varint out of the BIT stream (8 bits per group).
func (r *bitReader) readVarUInt32() (uint32, bool) {
	var res uint32
	for i := uint(0); i < 5; i++ {
		b, ok := r.readBits(8)
		if !ok {
			return 0, false
		}
		res |= (b & 0x7F) << (7 * i)
		if b&0x80 == 0 {
			return res, true
		}
	}
	return res, true
}

// skipBits advances without decoding.
func (r *bitReader) skipBits(n int) bool {
	if n < 0 || r.bitsLeft() < n {
		return false
	}
	r.pos += n
	return true
}

// readBytesAt returns n bytes starting at an arbitrary bit offset (read-only view when aligned).
func readBytesAt(buf []byte, bitPos, n int) ([]byte, bool) {
	if n < 0 || bitPos < 0 || len(buf)*8-bitPos < n*8 {
		return nil, false
	}
	if n == 0 {
		return nil, true
	}
	byteIdx := bitPos >> 3
	bitOff := uint(bitPos & 7)
	if bitOff == 0 {
		return buf[byteIdx : byteIdx+n], true
	}
	out := make([]byte, n)
	inv := 8 - bitOff
	for i := 0; i < n; i++ {
		out[i] = (buf[byteIdx+i] >> bitOff) | (buf[byteIdx+i+1] << inv)
	}
	return out, true
}

type bitWriter struct {
	buf []byte
	pos int // absolute bit position
}

func newBitWriterCap(capBytes int) *bitWriter {
	return &bitWriter{buf: make([]byte, 0, capBytes)}
}

func (w *bitWriter) writeBit(bit byte) {
	if w.pos>>3 >= len(w.buf) {
		w.buf = append(w.buf, 0)
	}
	if bit != 0 {
		w.buf[w.pos>>3] |= 1 << uint(w.pos&7)
	}
	w.pos++
}

func (w *bitWriter) writeByte(b byte) {
	bitOff := uint(w.pos & 7)
	if bitOff == 0 {
		w.buf = append(w.buf, b)
		w.pos += 8
		return
	}
	byteIdx := w.pos >> 3
	w.buf[byteIdx] |= b << bitOff
	w.buf = append(w.buf, b>>(8-bitOff))
	w.pos += 8
}

// copyBits copies n bits out of src starting at srcBitPos. This is the only way messages are
// emitted, so kept messages are bit-for-bit identical to the input.
func (w *bitWriter) copyBits(src []byte, srcBitPos, n int) bool {
	if srcBitPos < 0 || n < 0 || len(src)*8-srcBitPos < n {
		return false
	}
	if n == 0 {
		return true
	}

	// Fast path: both source and destination are byte-aligned.
	if (w.pos&7) == 0 && (srcBitPos&7) == 0 {
		fullBytes := n >> 3
		if fullBytes > 0 {
			srcByte := srcBitPos >> 3
			w.buf = append(w.buf, src[srcByte:srcByte+fullBytes]...)
			w.pos += fullBytes * 8
			srcBitPos += fullBytes * 8
			n -= fullBytes * 8
		}
		for i := 0; i < n; i++ {
			p := srcBitPos + i
			w.writeBit((src[p>>3] >> uint(p&7)) & 1)
		}
		return true
	}

	// Align writer to a byte boundary first if we have at least 8 bits left.
	if rem := (8 - (w.pos & 7)) & 7; rem > 0 && n >= rem {
		for i := 0; i < rem; i++ {
			p := srcBitPos + i
			w.writeBit((src[p>>3] >> uint(p&7)) & 1)
		}
		srcBitPos += rem
		n -= rem
	}

	// Writer is now byte-aligned (or n < 8). Copy full bytes from unaligned/aligned src.
	fullBytes := n >> 3
	if fullBytes > 0 {
		srcByte := srcBitPos >> 3
		srcOff := uint(srcBitPos & 7)
		if srcOff == 0 {
			w.buf = append(w.buf, src[srcByte:srcByte+fullBytes]...)
		} else {
			inv := 8 - srcOff
			startLen := len(w.buf)
			if cap(w.buf)-startLen < fullBytes {
				grown := make([]byte, startLen+fullBytes, (startLen+fullBytes)*2)
				copy(grown, w.buf)
				w.buf = grown
			} else {
				w.buf = w.buf[:startLen+fullBytes]
			}
			dst := w.buf[startLen:]
			for i := 0; i < fullBytes; i++ {
				dst[i] = (src[srcByte+i] >> srcOff) | (src[srcByte+i+1] << inv)
			}
		}
		w.pos += fullBytes * 8
		srcBitPos += fullBytes * 8
		n -= fullBytes * 8
	}

	for i := 0; i < n; i++ {
		p := srcBitPos + i
		w.writeBit((src[p>>3] >> uint(p&7)) & 1)
	}
	return true
}

// bytes returns the written stream, zero-padded up to the next byte boundary (which is what the
// engine's own writer does -- trailing pad bits are never decoded as a message because a
// truncated ubitvar simply ends the read loop).
func (w *bitWriter) bytes() []byte {
	if w.buf == nil {
		return []byte{}
	}
	return w.buf
}
