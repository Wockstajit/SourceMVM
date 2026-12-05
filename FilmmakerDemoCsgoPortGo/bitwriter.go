package main

import (
	"container/heap"
	"encoding/binary"
	"fmt"
	"math"
)

// LSB bit-writer matching Source 2 sendtablescs2/reader.go bit-for-bit.
type bitWriter struct {
	buf      []byte
	bitVal   uint64
	bitCount uint32
}

func (w *bitWriter) writeBits(val uint64, n uint32) {
	if n == 0 {
		return
	}
	if n < 64 {
		val &= (uint64(1) << n) - 1
	}
	w.bitVal |= val << w.bitCount
	w.bitCount += n
	for w.bitCount >= 8 {
		w.buf = append(w.buf, byte(w.bitVal&0xFF))
		w.bitVal >>= 8
		w.bitCount -= 8
	}
}

func (w *bitWriter) writeBool(b bool) {
	if b {
		w.writeBits(1, 1)
	} else {
		w.writeBits(0, 1)
	}
}

func (w *bitWriter) writeByte(b byte) {
	w.writeBits(uint64(b), 8)
}

func (w *bitWriter) writeBytes(p []byte) {
	if w.bitCount == 0 {
		w.buf = append(w.buf, p...)
		return
	}
	for _, b := range p {
		w.writeByte(b)
	}
}

func (w *bitWriter) writeVarUint32(v uint32) {
	for v >= 0x80 {
		w.writeByte(byte(v&0x7F) | 0x80)
		v >>= 7
	}
	w.writeByte(byte(v))
}

func (w *bitWriter) writeVarUint64(v uint64) {
	for v >= 0x80 {
		w.writeByte(byte(v&0x7F) | 0x80)
		v >>= 7
	}
	w.writeByte(byte(v))
}

func (w *bitWriter) writeVarInt32(v int32) {
	// ZigZag encoding matching sendtablescs2/reader.go readVarInt32:
	// x := int32(ux >> 1); if ux&1 != 0 { x = ^x }
	ux := uint32((v << 1) ^ (v >> 31))
	w.writeVarUint32(ux)
}

func (w *bitWriter) writeUBitVar(v uint32) {
	if v < 16 {
		w.writeBits(uint64(v), 6)
	} else if v < 256 {
		w.writeBits(uint64((v&15)|16), 6)
		w.writeBits(uint64(v>>4), 4)
	} else if v < 4096 {
		w.writeBits(uint64((v&15)|32), 6)
		w.writeBits(uint64(v>>4), 8)
	} else {
		w.writeBits(uint64((v&15)|48), 6)
		w.writeBits(uint64(v>>4), 28)
	}
}

func (w *bitWriter) writeUBitVarFP(v uint32) {
	if v < 4 {
		w.writeBool(true)
		w.writeBits(uint64(v), 2)
		return
	}
	w.writeBool(false)
	if v < 16 {
		w.writeBool(true)
		w.writeBits(uint64(v), 4)
		return
	}
	w.writeBool(false)
	if v < 1024 {
		w.writeBool(true)
		w.writeBits(uint64(v), 10)
		return
	}
	w.writeBool(false)
	if v < 131072 {
		w.writeBool(true)
		w.writeBits(uint64(v), 17)
		return
	}
	w.writeBool(false)
	w.writeBits(uint64(v), 31)
}

func (w *bitWriter) writeLeUint32(v uint32) {
	w.writeBits(uint64(v), 32)
}

func (w *bitWriter) writeLeUint64(v uint64) {
	var b [8]byte
	binary.LittleEndian.PutUint64(b[:], v)
	w.writeBytes(b[:])
}

func (w *bitWriter) writeFloat32(v float32) {
	w.writeLeUint32(math.Float32bits(v))
}

func (w *bitWriter) writeString(s string) {
	for i := 0; i < len(s); i++ {
		if s[i] == 0 {
			break
		}
		w.writeByte(s[i])
	}
	w.writeByte(0)
}

func (w *bitWriter) writeAngle(deg float32, bits uint32) {
	// readAngle: float32(readBits(n)) * 360.0 / float32(1<<n)
	norm := math.Mod(float64(deg), 360.0)
	if norm < 0 {
		norm += 360.0
	}
	scale := float64(uint64(1) << bits)
	q := uint64(math.Round(norm/360.0*scale)) & ((uint64(1) << bits) - 1)
	w.writeBits(q, bits)
}

func (w *bitWriter) writeQAnglePrecise(pitch, yaw, roll float32) {
	// qanglePreciseDecoder: hasX, hasY, hasZ, then readAngle(20) - 180.0
	hasX := pitch != 0
	hasY := yaw != 0
	hasZ := roll != 0
	w.writeBool(hasX)
	w.writeBool(hasY)
	w.writeBool(hasZ)
	if hasX {
		w.writeAngle(pitch+180.0, 20)
	}
	if hasY {
		w.writeAngle(yaw+180.0, 20)
	}
	if hasZ {
		w.writeAngle(roll+180.0, 20)
	}
}

func (w *bitWriter) writeCoord(v float32) {
	if v == 0 {
		w.writeBits(0, 2)
		return
	}
	neg := v < 0
	av := math.Abs(float64(v))
	intPart := uint32(math.Floor(av))
	fracPart := uint32(math.Round((av - float64(intPart)) * 32.0))
	if fracPart >= 32 {
		intPart++
		fracPart = 0
	}
	if intPart > 16384 {
		intPart = 16384
	}
	hasInt := intPart > 0
	hasFrac := fracPart > 0
	if !hasInt && !hasFrac {
		w.writeBits(0, 2)
		return
	}
	w.writeBool(hasInt)
	w.writeBool(hasFrac)
	w.writeBool(neg)
	if hasInt {
		w.writeBits(uint64(intPart-1), 14)
	}
	if hasFrac {
		w.writeBits(uint64(fracPart), 5)
	}
}

func (w *bitWriter) bitLen() int {
	return len(w.buf)*8 + int(w.bitCount)
}

func (w *bitWriter) bytes() []byte {
	if w.bitCount > 0 {
		out := make([]byte, len(w.buf)+1)
		copy(out, w.buf)
		out[len(w.buf)] = byte(w.bitVal & 0xFF)
		return out
	}
	return w.buf
}

// Quantized float encoder matching sendtablescs2/quantizedfloat.go bit-for-bit.
const (
	qffRoundDown      uint32 = 1 << 0
	qffRoundUp        uint32 = 1 << 1
	qffEncodeZero     uint32 = 1 << 2
	qffEncodeIntegers uint32 = 1 << 3
)

type qFloatSpec struct {
	low, high  float32
	highLowMul float32
	decMul     float32
	offset     float32
	bitcount   uint32
	flags      uint32
	noScale    bool
}

var qFloatMults = []float32{0.9999, 0.99, 0.9, 0.8, 0.7}

func newQFloatSpec(bitCount, flags int32, lowValue, highValue float32) *qFloatSpec {
	q := &qFloatSpec{}
	if bitCount <= 0 || bitCount >= 32 {
		q.noScale = true
		q.bitcount = 32
		return q
	}
	q.bitcount = uint32(bitCount)
	q.low = lowValue
	q.high = highValue
	if q.high == 0 && q.low == 0 {
		q.high = 1.0
	}
	q.flags = uint32(flags)

	// validateFlags (exact mirror of sendtablescs2)
	if q.flags != 0 {
		if (q.low == 0 && (q.flags&qffRoundDown) != 0) || (q.high == 0 && (q.flags&qffRoundUp) != 0) {
			q.flags &^= qffEncodeZero
		}
		if q.low == 0 && (q.flags&qffEncodeZero) != 0 {
			q.flags |= qffRoundDown
			q.flags &^= qffEncodeZero
		}
		if q.high == 0 && (q.flags&qffEncodeZero) != 0 {
			q.flags |= qffRoundUp
			q.flags &^= qffEncodeZero
		}
		if q.low > 0 || q.high < 0 {
			q.flags &^= qffEncodeZero
		}
		if (q.flags & qffEncodeIntegers) != 0 {
			q.flags &^= (qffRoundUp | qffRoundDown | qffEncodeZero)
		}
	}

	steps := uint32(1) << q.bitcount
	if (q.flags & qffRoundDown) != 0 {
		r := q.high - q.low
		q.offset = r / float32(steps)
		q.high -= q.offset
	} else if (q.flags & qffRoundUp) != 0 {
		r := q.high - q.low
		q.offset = r / float32(steps)
		q.low += q.offset
	}
	if (q.flags & qffEncodeIntegers) != 0 {
		delta := q.high - q.low
		if delta < 1 {
			delta = 1
		}
		deltaLog2 := math.Ceil(math.Log2(float64(delta)))
		range2 := uint32(1) << uint(deltaLog2)
		bc := q.bitcount
		for (uint32(1) << bc) <= range2 {
			bc++
		}
		if bc > q.bitcount {
			q.bitcount = bc
			steps = uint32(1) << q.bitcount
		}
		q.offset = float32(range2) / float32(steps)
		q.high = q.low + float32(range2) - q.offset
	}

	// assignMultipliers
	rng := q.high - q.low
	var hi uint32 = (1 << q.bitcount) - 1
	if q.bitcount == 32 {
		hi = 0xFFFFFFFE
	}
	var hm float32
	if math.Abs(float64(rng)) <= 0 {
		hm = float32(hi)
	} else {
		hm = float32(hi) / rng
	}
	if hm*rng > float32(hi) || float64(hm*rng) > float64(hi) {
		for _, m := range qFloatMults {
			hm = float32(hi) / rng * m
			if !(hm*rng > float32(hi) || float64(hm*rng) > float64(hi)) {
				break
			}
		}
	}
	q.highLowMul = hm
	q.decMul = 1.0 / float32(steps-1)

	quant := func(val float32) float32 {
		i := uint32((val - q.low) * q.highLowMul)
		return q.low + float32((q.high-q.low)*float32(float32(i)*q.decMul))
	}
	if (q.flags&qffRoundDown) != 0 && quant(q.low) == q.low {
		q.flags &^= qffRoundDown
	}
	if (q.flags&qffRoundUp) != 0 && quant(q.high) == q.high {
		q.flags &^= qffRoundUp
	}
	if (q.flags&qffEncodeZero) != 0 && quant(0) == 0 {
		q.flags &^= qffEncodeZero
	}
	return q
}

func (q *qFloatSpec) encode(w *bitWriter, val float32) {
	if q.noScale {
		w.writeFloat32(val)
		return
	}
	if val < q.low {
		val = q.low
	} else if val > q.high {
		val = q.high
	}
	if (q.flags & qffRoundDown) != 0 {
		if val <= q.low {
			w.writeBool(true)
			return
		}
		w.writeBool(false)
	}
	if (q.flags & qffRoundUp) != 0 {
		if val >= q.high {
			w.writeBool(true)
			return
		}
		w.writeBool(false)
	}
	if (q.flags & qffEncodeZero) != 0 {
		if val == 0 {
			w.writeBool(true)
			return
		}
		w.writeBool(false)
	}
	maxStep := uint32((1 << q.bitcount) - 1)
	step := uint32(math.Round(float64((val - q.low) / ((q.high - q.low) * q.decMul))))
	if step > maxStep {
		step = maxStep
	}
	w.writeBits(uint64(step), q.bitcount)
}

// ---- Source 2 FieldPath Huffman encoder (exact mirror of sendtablescs2/huffman.go) ----

var fpWeights = []int{
	36271, 10334, 1375, 646, 4128, // 0..4: PlusOne, PlusTwo, PlusThree, PlusFour, PlusN
	35, 3, 521, 2942, 560, 471, 10530, 251, // 5..12: PushOne*
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, // 13..25: PushTwo/Three/N
	310, // 26: PushNAndNonTopological
	2, 0, 1837, 149, 300, 634, 0, 0, 1, // 27..35: Pop*
	76, 271, 99, // 36..38: NonTopo*
	25474, // 39: FieldPathEncodeFinish
}

const (
	opPlusOne                         = 0
	opPlusTwo                         = 1
	opPlusThree                       = 2
	opPlusFour                        = 3
	opPlusN                           = 4
	opPushOneLeftDeltaZeroRightZero   = 5
	opPushOneLeftDeltaZeroRightNonZ   = 6
	opPushOneLeftDeltaOneRightZero    = 7
	opPushOneLeftDeltaOneRightNonZ    = 8
	opPushOneLeftDeltaNRightZero      = 9
	opPushOneLeftDeltaNRightNonZ      = 10
	opPushNAndNonTopological          = 26
	opPopOnePlusOne                   = 27
	opPopOnePlusN                     = 28
	opPopAllButOnePlusOne             = 29
	opPopAllButOnePlusN               = 30
	opPopNAndNonTopographical         = 35
	opNonTopoComplex                  = 36
	opFieldPathEncodeFinish           = 39
)

type hCode struct {
	bits uint32 // emitted LSB-first (bit 0 is first bit from root)
	len  uint32
}

var fpCodes [40]hCode

type hNode struct {
	weight int
	value  int
	left   *hNode
	right  *hNode
}
type hHeap []*hNode

func (h hHeap) Len() int { return len(h) }
func (h hHeap) Less(i, j int) bool {
	if h[i].weight == h[j].weight {
		return h[i].value >= h[j].value
	}
	return h[i].weight < h[j].weight
}
func (h hHeap) Swap(i, j int) { h[i], h[j] = h[j], h[i] }
func (h *hHeap) Push(x any)   { *h = append(*h, x.(*hNode)) }
func (h *hHeap) Pop() any {
	old := *h
	n := len(old)
	x := old[n-1]
	*h = old[:n-1]
	return x
}

func init() {
	var th hHeap
	for v, w := range fpWeights {
		if w == 0 {
			w = 1
		}
		th = append(th, &hNode{weight: w, value: v})
	}
	heap.Init(&th)
	n := 40
	for len(th) > 1 {
		a := heap.Pop(&th).(*hNode)
		b := heap.Pop(&th).(*hNode)
		heap.Push(&th, &hNode{weight: a.weight + b.weight, value: n, left: a, right: b})
		n++
	}
	root := heap.Pop(&th).(*hNode)
	// sendtablescs2 reads bit=1 -> right, bit=0 -> left!
	// Verify in field_path.go: let's match exact convention!
	var walk func(nd *hNode, code uint32, depth uint32)
	walk = func(nd *hNode, code uint32, depth uint32) {
		if nd.left == nil && nd.right == nil {
			fpCodes[nd.value] = hCode{bits: code, len: depth}
			return
		}
		walk(nd.left, code, depth+1)
		walk(nd.right, code|(1<<depth), depth+1)
	}
	walk(root, 0, 0)
}

func (w *bitWriter) writeFPOp(op int) {
	c := fpCodes[op]
	w.writeBits(uint64(c.bits), c.len)
}

// Encodes transitions from `cur` (starting at [-1]) to `target` (depth >= 1).
// Works for ANY arbitrary sequence of target field paths!
func (w *bitWriter) writeFieldPathTransition(cur *[]int, target []int) error {
	c := *cur
	// Case 1: same depth, only last element increases
	if len(c) == len(target) {
		samePrefix := true
		for i := 0; i < len(c)-1; i++ {
			if c[i] != target[i] {
				samePrefix = false
				break
			}
		}
		if samePrefix {
			d := target[len(target)-1] - c[len(c)-1]
			if d == 1 {
				w.writeFPOp(opPlusOne)
			} else if d == 2 {
				w.writeFPOp(opPlusTwo)
			} else if d == 3 {
				w.writeFPOp(opPlusThree)
			} else if d == 4 {
				w.writeFPOp(opPlusFour)
			} else if d >= 5 {
				w.writeFPOp(opPlusN)
				w.writeUBitVarFP(uint32(d - 5))
			} else {
				// Non-increasing at same depth -> NonTopoComplex
				w.writeFPOp(opNonTopoComplex)
				for i := 0; i < len(c); i++ {
					di := target[i] - c[i]
					if di != 0 {
						w.writeBool(true)
						w.writeVarInt32(int32(di))
					} else {
						w.writeBool(false)
					}
				}
			}
			*cur = append([]int(nil), target...)
			return nil
		}
	}

	// Case 2: Push by 1 (common for entering CBodyComponent / m_pMovementServices / etc.)
	if len(target) == len(c)+1 {
		sameInit := true
		for i := 0; i < len(c)-1; i++ {
			if c[i] != target[i] {
				sameInit = false
				break
			}
		}
		if sameInit {
			dl := target[len(c)-1] - c[len(c)-1]
			r := target[len(target)-1]
			if dl == 0 && r == 0 {
				w.writeFPOp(opPushOneLeftDeltaZeroRightZero)
				*cur = append([]int(nil), target...)
				return nil
			} else if dl == 0 && r > 0 {
				w.writeFPOp(opPushOneLeftDeltaZeroRightNonZ)
				w.writeUBitVarFP(uint32(r))
				*cur = append([]int(nil), target...)
				return nil
			} else if dl == 1 && r == 0 {
				w.writeFPOp(opPushOneLeftDeltaOneRightZero)
				*cur = append([]int(nil), target...)
				return nil
			} else if dl == 1 && r > 0 {
				w.writeFPOp(opPushOneLeftDeltaOneRightNonZ)
				w.writeUBitVarFP(uint32(r))
				*cur = append([]int(nil), target...)
				return nil
			} else if dl >= 0 && r == 0 {
				w.writeFPOp(opPushOneLeftDeltaNRightZero)
				w.writeUBitVarFP(uint32(dl))
				*cur = append([]int(nil), target...)
				return nil
			} else if dl >= 2 && r >= 1 {
				w.writeFPOp(opPushOneLeftDeltaNRightNonZ)
				w.writeUBitVarFP(uint32(dl - 2))
				w.writeUBitVarFP(uint32(r - 1))
				*cur = append([]int(nil), target...)
				return nil
			}
		}
	}

	// Case 3: Pop to depth 1 (len(target)==1, len(c)>1, target[0] > c[0])
	if len(target) == 1 && len(c) > 1 && target[0] > c[0] {
		d := target[0] - c[0]
		if d == 1 {
			w.writeFPOp(opPopAllButOnePlusOne)
		} else {
			w.writeFPOp(opPopAllButOnePlusN)
			w.writeUBitVarFP(uint32(d - 1))
		}
		*cur = append([]int(nil), target...)
		return nil
	}

	// Case 4: General fallback:
	// If target is shorter -> PopNAndNonTopographical (pops len(c)-len(target), then arbitrary varint deltas!)
	if len(target) <= len(c) {
		popN := len(c) - len(target)
		w.writeFPOp(opPopNAndNonTopographical)
		w.writeUBitVarFP(uint32(popN))
		for i := 0; i < len(target); i++ {
			di := target[i] - c[i]
			if di != 0 {
				w.writeBool(true)
				w.writeVarInt32(int32(di))
			} else {
				w.writeBool(false)
			}
		}
		*cur = append([]int(nil), target...)
		return nil
	}

	// If target is deeper -> PushNAndNonTopological (arbitrary varint deltas +1 on existing, then push count new indices)
	// Note: PushNAndNonTopological adds `readVarInt32() + 1`!
	w.writeFPOp(opPushNAndNonTopological)
	for i := 0; i < len(c); i++ {
		di := target[i] - c[i]
		if di != 0 {
			w.writeBool(true)
			w.writeVarInt32(int32(di - 1))
		} else {
			w.writeBool(false)
		}
	}
	pushCount := len(target) - len(c)
	w.writeUBitVar(uint32(pushCount))
	for i := len(c); i < len(target); i++ {
		w.writeUBitVarFP(uint32(target[i]))
	}
	*cur = append([]int(nil), target...)
	return nil
}

func assertBitWriterSelfCheck() error {
	if fpCodes[opFieldPathEncodeFinish].len == 0 {
		return fmt.Errorf("huffman init failed")
	}
	return nil
}
