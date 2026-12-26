package main

import (
	"encoding/binary"
	"fmt"
	"math"
	"math/bits"
)

// A CS2 pose recipe is a small program: sample these clips, blend them in this order, then aim.
// Its shape (the topology) and its values (the dynamic data) are networked separately.
type poseTaskKind uint8

const (
	poseSample   poseTaskKind = 1  // read one clip at a point in time
	poseSnap     poseTaskKind = 5  // put the free hand on the weapon; always the last task
	poseBlend    poseTaskKind = 7  // interpolate from the first to the second pose
	poseAdditive poseTaskKind = 8  // add the second pose, or lay it over masked bones
	poseOverlay  poseTaskKind = 10 // lay the second pose over the first in model space
	poseAim      poseTaskKind = 14 // turn the upper body to the view direction
)

func (k poseTaskKind) inputs() int {
	switch k {
	case poseSnap, poseAim:
		return 1
	case poseBlend, poseAdditive, poseOverlay:
		return 2
	}
	return 0
}

// Bone masks of the player skeleton, by their order in worldmodel.vnmskel.
const (
	maskNone         = -1
	maskUpperBody    = 0
	maskBreathing    = 3
	maskEliteRight   = 4
	maskDefuse       = 5
	maskDefuseThrown = 6 // the variant for grenades in hand
)

type poseAimValues struct {
	yaw, pitch               float64 // degrees, relative to the body
	handIK, action, crouch   float64 // 0..1
	weaponDrop               float64 // -1..1
	weaponCategory, weaponID uint8
}

type poseTask struct {
	kind   poseTaskKind
	input  [2]int
	clip   int
	time   float64 // 0..1 through the clip
	weight float64
	mask   int
	aim    poseAimValues
	snap   uint8
}

type poseRecipe []poseTask

func (r *poseRecipe) add(task poseTask) int {
	*r = append(*r, task)
	return len(*r) - 1
}

type poseBits struct {
	data []byte
	pos  int
}

func (b *poseBits) write(value uint32, size int) {
	for i := 0; i < size; i++ {
		if b.pos/8 == len(b.data) {
			b.data = append(b.data, 0)
		}
		b.data[b.pos/8] |= byte(value>>i&1) << (b.pos & 7)
		b.pos++
	}
}

func (b *poseBits) read(size int) (value uint32) {
	for i := 0; i < size; i++ {
		if b.pos/8 < len(b.data) {
			value |= uint32(b.data[b.pos/8]>>(b.pos&7)&1) << i
		}
		b.pos++
	}
	return value
}

func quantize(value float64, size int) uint32 {
	top := float64(uint32(1)<<size - 1)
	return uint32(math.Round(max(0, min(1, value)) * top))
}

func dequantize(value uint32, size int) float64 { return float64(value) / float64(uint32(1)<<size-1) }

func (r poseRecipe) topology() []byte {
	var b poseBits
	width := bits.Len(uint(len(r)))
	b.write(uint32(width), 4)
	b.write(uint32(len(r)), width)
	for _, task := range r {
		b.write(uint32(task.kind), 5)
		for i := 0; i < task.kind.inputs(); i++ {
			b.write(uint32(task.input[i]), width)
		}
	}
	return b.data
}

// The recipe version of the current game. Its high half selects the aim layout written below.
const poseRecipeVersion = 3 | 1<<16

// dynamic returns the values, starting with the server tick, which must grow for the client to
// accept them.
func (r poseRecipe) dynamic(tick uint32, clipBits int) []byte {
	b := poseBits{data: make([]byte, 0, 96)}
	b.write(tick, 32)
	for _, task := range r {
		switch task.kind {
		case poseSample:
			b.write(uint32(task.clip), clipBits)
			b.write(quantize(task.time, 16), 16)
		case poseBlend, poseAdditive, poseOverlay:
			b.write(quantize(task.weight, 8), 8)
			if task.mask == maskNone {
				b.write(0, 1)
				break
			}
			b.write(1, 1)
			b.write(1, 5) // one mask operation: load a bone mask
			b.write(0, 3)
			b.write(uint32(task.mask), 4)
		case poseAim:
			aim := task.aim
			b.write(quantize((aim.yaw+90)/180, 16), 16)
			b.write(quantize((aim.pitch+90)/180, 16), 16)
			b.write(quantize(aim.handIK, 8), 8)
			b.write(quantize(aim.action, 8), 8)
			b.write(quantize(aim.crouch, 8), 8)
			b.write(quantize((aim.weaponDrop+1)/2, 8), 8)
			b.write(uint32(aim.weaponCategory), 3)
			b.write(uint32(aim.weaponID), 5)
			// The weapon blend: its table, weight, previous weapon, cached pose and state.
			table := uint32(0)
			if aim.weaponCategory == weaponLong {
				table = 255
			}
			b.write(table, 8)
			b.write(0, 8)
			b.write(uint32(aim.weaponCategory), 3)
			b.write(uint32(aim.weaponID), 5)
			b.write(0, 6)
			b.write(0, 1)
		case poseSnap:
			b.write(uint32(task.snap), 2)
		}
	}
	const block = 32
	return append(b.data, make([]byte, (block-len(b.data)%block)%block)...)
}

func decodePoseRecipe(topology, dynamic []byte, clipBits int) (recipe poseRecipe, tick uint32, err error) {
	if len(topology) == 0 || len(dynamic) < 4 {
		return nil, 0, fmt.Errorf("empty pose recipe")
	}
	shape, values := poseBits{data: topology}, poseBits{data: dynamic}
	width := int(shape.read(4))
	count := int(shape.read(width))
	tick = values.read(32)
	for i := 0; i < count; i++ {
		task := poseTask{kind: poseTaskKind(shape.read(5)), mask: maskNone}
		for j := 0; j < task.kind.inputs(); j++ {
			if task.input[j] = int(shape.read(width)); task.input[j] >= i {
				return nil, 0, fmt.Errorf("pose task %d reads a later task", i)
			}
		}
		switch task.kind {
		case poseSample:
			task.clip, task.time = int(values.read(clipBits)), dequantize(values.read(16), 16)
		case poseBlend, poseAdditive, poseOverlay:
			task.weight = dequantize(values.read(8), 8)
			if values.read(1) != 0 {
				if values.read(5) != 1 || values.read(3) != 0 {
					return nil, 0, fmt.Errorf("pose task %d uses a computed mask", i)
				}
				task.mask = int(values.read(4))
			}
		case poseAim:
			task.aim = poseAimValues{
				yaw: dequantize(values.read(16), 16)*180 - 90, pitch: dequantize(values.read(16), 16)*180 - 90,
				handIK: dequantize(values.read(8), 8), action: dequantize(values.read(8), 8), crouch: dequantize(values.read(8), 8),
				weaponDrop: dequantize(values.read(8), 8)*2 - 1, weaponCategory: uint8(values.read(3)), weaponID: uint8(values.read(5)),
			}
			values.read(31)
		case poseSnap:
			task.snap = uint8(values.read(2))
		default:
			return nil, 0, fmt.Errorf("unknown pose task %d", task.kind)
		}
		recipe = append(recipe, task)
	}
	if shape.pos > len(topology)*8 || values.pos > len(dynamic)*8 {
		return nil, 0, fmt.Errorf("the pose recipe is cut short")
	}
	return recipe, tick, nil
}

func poseTick(dynamic []byte) uint32 { return binary.LittleEndian.Uint32(dynamic) }
