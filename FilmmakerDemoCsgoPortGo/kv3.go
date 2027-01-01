package main

import (
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"
	"math"
)

// A reader for the binary KV3 (version 5) data block of the installed game's animation graphs.
// Values decode to map[string]any, []any, string, []byte, bool, int64, uint64, float64 and nil.

var errKV3 = errors.New("damaged KV3 data")

const kv3Trailer = 0xffeedd00

// The buffers hold values of one width each, so every read is aligned.
type kv3Buffers struct {
	b1, b2, b4, b8 []byte
}

type kv3Reader struct {
	main, aux          kv3Buffers
	types, lengths     []byte
	strings            []string
	blobs, blobLengths []byte
}

func takeBytes(from *[]byte, count int) []byte {
	if count < 0 || count > len(*from) {
		panic(errKV3)
	}
	out := (*from)[:count]
	*from = (*from)[count:]
	return out
}

func takeU32(from *[]byte) uint32 { return binary.LittleEndian.Uint32(takeBytes(from, 4)) }

func takeCount(from *[]byte) int { return int(int32(takeU32(from))) }

// decodeLZ4Block appends one raw LZ4 block to out. Matches may reach into bytes already in out.
func decodeLZ4Block(out, src []byte) (_ []byte, err error) {
	defer func() {
		if r := recover(); r != nil {
			err = errKV3
		}
	}()
	length := func(value int) int {
		if value != 15 {
			return value
		}
		for {
			next := int(takeBytes(&src, 1)[0])
			value += next
			if next != 255 {
				return value
			}
		}
	}
	for len(src) != 0 {
		token := takeBytes(&src, 1)[0]
		out = append(out, takeBytes(&src, length(int(token>>4)))...)
		if len(src) == 0 {
			break
		}
		distance := int(binary.LittleEndian.Uint16(takeBytes(&src, 2)))
		count := length(int(token&15)) + 4
		start := len(out) - distance
		if distance == 0 || start < 0 {
			return nil, errKV3
		}
		for i := 0; i < count; i++ {
			out = append(out, out[start+i])
		}
	}
	return out, nil
}

func splitKV3Buffers(data *[]byte, start, count1, count2, count4, count8 int) kv3Buffers {
	at := start
	take := func(count, width int) []byte {
		if count == 0 {
			return nil
		}
		pad := (width - at%width) % width
		takeBytes(data, pad)
		at += pad + count*width
		return takeBytes(data, count*width)
	}
	return kv3Buffers{b1: take(count1, 1), b2: take(count2, 2), b4: take(count4, 4), b8: take(count8, 8)}
}

func decodeKV3(data []byte) (value any, err error) {
	defer func() {
		if r := recover(); r != nil {
			value, err = nil, fmt.Errorf("%w: %v", errKV3, r)
		}
	}()
	if takeU32(&data) != 0x4b563305 {
		return nil, fmt.Errorf("unsupported KV3 version")
	}
	takeBytes(&data, 16) // format
	compression := takeU32(&data)
	if compression > 1 {
		return nil, fmt.Errorf("unsupported KV3 compression %d", compression)
	}
	frame := takeBytes(&data, 4)
	frameSize := int(binary.LittleEndian.Uint16(frame[2:]))
	first1, first4, first8 := takeCount(&data), takeCount(&data), takeCount(&data)
	typeCount := takeCount(&data)
	takeBytes(&data, 4+8) // object and array counts, total sizes
	blobCount, blobSize := takeCount(&data), takeCount(&data)
	first2 := takeCount(&data)
	takeBytes(&data, 4)
	raw1, packed1, raw2, packed2 := takeCount(&data), takeCount(&data), takeCount(&data), takeCount(&data)
	second1, second2, second4, second8 := takeCount(&data), takeCount(&data), takeCount(&data), takeCount(&data)
	takeBytes(&data, 4)
	objects := takeCount(&data)
	takeBytes(&data, 8)

	section := func(raw, packed int) []byte {
		if compression == 0 {
			return takeBytes(&data, raw)
		}
		if raw < 0 || raw > 256<<20 {
			panic(errKV3)
		}
		out, err := decodeLZ4Block(make([]byte, 0, raw), takeBytes(&data, packed))
		if err != nil || len(out) != raw {
			panic(errKV3)
		}
		return out
	}
	one := section(raw1, packed1)
	two := section(raw2, packed2)

	var r kv3Reader
	r.aux = splitKV3Buffers(&one, 0, first1, first2, first4, first8)
	for count := takeCount(&r.aux.b4); count > 0; count-- {
		end := bytes.IndexByte(r.aux.b1, 0)
		r.strings = append(r.strings, string(takeBytes(&r.aux.b1, end)))
		takeBytes(&r.aux.b1, 1)
	}
	r.lengths = takeBytes(&two, objects*4)
	r.main = splitKV3Buffers(&two, objects*4, second1, second2, second4, second8)
	r.types = takeBytes(&two, typeCount)
	if blobCount > 0 {
		r.blobLengths = takeBytes(&two, blobCount*4)
	}
	if takeU32(&two) != kv3Trailer {
		return nil, errKV3
	}
	if blobCount > 0 {
		if compression == 0 {
			r.blobs = takeBytes(&data, blobSize)
		} else {
			for lengths := r.blobLengths; len(lengths) != 0; {
				end := len(r.blobs) + takeCount(&lengths)
				for len(r.blobs) < end {
					packed := int(binary.LittleEndian.Uint16(takeBytes(&two, 2)))
					before := len(r.blobs)
					r.blobs, err = decodeLZ4Block(r.blobs, takeBytes(&data, packed))
					if err != nil || len(r.blobs) == before || len(r.blobs) > before+frameSize {
						return nil, errKV3
					}
				}
			}
		}
	}
	return r.value(r.nodeType()), nil
}

func (r *kv3Reader) nodeType() byte {
	kind := takeBytes(&r.types, 1)[0]
	if kind&0x80 != 0 {
		takeBytes(&r.types, 1) // resource and similar flags do not change the value
	}
	if kind&0x40 != 0 {
		takeBytes(&r.types, 1)
	}
	return kind & 0x3f
}

func (r *kv3Reader) text(id int) string {
	if id < 0 || id >= len(r.strings) {
		return ""
	}
	return r.strings[id]
}

func (r *kv3Reader) value(kind byte) any {
	list := func(count int, sub func() byte) []any {
		if count < 0 {
			panic(errKV3)
		}
		out := make([]any, 0, min(count, 1<<16))
		for ; count > 0; count-- {
			out = append(out, r.value(sub()))
		}
		return out
	}
	same := func() func() byte {
		kind := r.nodeType()
		return func() byte { return kind }
	}
	buf := &r.main
	switch kind {
	case 1:
		return nil
	case 2:
		return takeBytes(&buf.b1, 1)[0] == 1
	case 3:
		return int64(binary.LittleEndian.Uint64(takeBytes(&buf.b8, 8)))
	case 4:
		return binary.LittleEndian.Uint64(takeBytes(&buf.b8, 8))
	case 5:
		return math.Float64frombits(binary.LittleEndian.Uint64(takeBytes(&buf.b8, 8)))
	case 6:
		return r.text(takeCount(&buf.b4))
	case 7:
		return takeBytes(&r.blobs, takeCount(&r.blobLengths))
	case 8:
		return list(takeCount(&buf.b4), r.nodeType)
	case 9:
		count := takeCount(&r.lengths)
		out := make(map[string]any, min(max(count, 0), 1<<16))
		for ; count > 0; count-- {
			kind := r.nodeType()
			name := r.text(takeCount(&buf.b4))
			out[name] = r.value(kind)
		}
		return out
	case 10:
		count := takeCount(&buf.b4)
		return list(count, same())
	case 11:
		return int64(int32(takeU32(&buf.b4)))
	case 12:
		return uint64(takeU32(&buf.b4))
	case 13, 14:
		return kind == 13
	case 15, 16:
		return int64(kind - 15)
	case 17, 18:
		return float64(kind - 17)
	case 19:
		return float64(math.Float32frombits(takeU32(&buf.b4)))
	case 20:
		return int64(int16(binary.LittleEndian.Uint16(takeBytes(&buf.b2, 2))))
	case 21:
		return uint64(binary.LittleEndian.Uint16(takeBytes(&buf.b2, 2)))
	case 22:
		return int64(int8(takeBytes(&buf.b1, 1)[0]))
	case 23:
		return uint64(takeBytes(&buf.b1, 1)[0])
	case 24:
		count := int(takeBytes(&buf.b1, 1)[0])
		return list(count, same())
	case 25:
		count := int(takeBytes(&buf.b1, 1)[0])
		sub := same()
		r.main, r.aux = r.aux, r.main
		out := list(count, sub)
		r.main, r.aux = r.aux, r.main
		return out
	case 26, 27:
		return uint64(kind - 26)
	}
	panic(fmt.Errorf("unknown KV3 type %d", kind))
}

// resourceData returns the data block of a compiled Source 2 resource.
func resourceData(raw []byte) (data []byte, err error) {
	defer func() {
		if r := recover(); r != nil {
			data, err = nil, fmt.Errorf("damaged resource: %v", r)
		}
	}()
	block := 8 + int(binary.LittleEndian.Uint32(raw[8:]))
	for count := int(binary.LittleEndian.Uint32(raw[12:])); count > 0; count-- {
		if string(raw[block:block+4]) == "DATA" {
			start := block + 4 + int(binary.LittleEndian.Uint32(raw[block+4:]))
			return raw[start : start+int(binary.LittleEndian.Uint32(raw[block+8:]))], nil
		}
		block += 12
	}
	return nil, fmt.Errorf("the resource has no data block")
}
