package main

import (
	"bytes"
	"slices"
)

// The networked fields that carry a player's pose recipe and the weapon it is posed with.
type ag2Fields struct {
	poseVersion    *resolvedField
	poseActiveSlot *resolvedField
	graphIter      *resolvedField
	ctxIter        *resolvedField
	poseSlots      *resolvedField
	poseDynamic    *resolvedField
	topoIndex      int
	topoSpec       *fieldSpec

	secondarySkeletons *resolvedField
	secondarySlots     *resolvedField
}

func resolveAG2Fields(ds *donorSchema) ag2Fields {
	field := func(name string) *resolvedField {
		resolved, _ := ds.resolve("CCSPlayerPawn", "CBodyComponent."+name)
		return resolved
	}
	out := ag2Fields{
		poseVersion:        field("m_nSerializePoseRecipeVersionAG2"),
		poseActiveSlot:     field("m_nSerializePoseRecipeAG2ActiveSlot"),
		graphIter:          field("m_nServerGraphInstanceIteration"),
		ctxIter:            field("m_nServerSerializationContextIteration"),
		poseSlots:          field("m_SerializePoseRecipeAG2Slots"),
		poseDynamic:        field("m_SerializePoseRecipeAG2Dynamic"),
		secondarySkeletons: field("m_vecSecondarySkeletons"),
		secondarySlots:     field("m_vecSecondarySkeletonSlotIDs"),
	}
	if out.poseSlots != nil && out.poseSlots.spec.subSerName != "" {
		slotSer := ds.serializers[serKey{name: out.poseSlots.spec.subSerName, ver: out.poseSlots.spec.subSerVer}]
		if slotSer == nil {
			slotSer = ds.latestSer[out.poseSlots.spec.subSerName]
		}
		if slotSer != nil {
			if idx, ok := slotSer.byName["m_topology"]; ok {
				out.topoIndex = idx
				out.topoSpec = slotSer.fields[idx]
			}
		}
	}
	return out
}

// writable reports whether the donor has every field that a pose needs.
func (f ag2Fields) writable() bool {
	return f.poseVersion != nil && f.poseActiveSlot != nil && f.graphIter != nil && f.ctxIter != nil &&
		f.poseSlots != nil && f.poseDynamic != nil && f.topoSpec != nil
}

func appendField(updates *[]fieldUpdate, field *resolvedField, value any) {
	if field != nil {
		*updates = append(*updates, fieldUpdate{path: field.path, spec: field.spec, val: value})
	}
}

func appendElement(updates *[]fieldUpdate, field *resolvedField, index int, spec *fieldSpec, value any) {
	*updates = append(*updates, fieldUpdate{path: append(slices.Clone(field.path), index), spec: spec, val: value})
}

// How the engine poses an entity (AnimationAlgorithm_t).
const (
	algorithmSequence        = 1 // a loose or holstered weapon
	algorithmGraph           = 2 // a player
	algorithmFollowsSkeleton = 3 // the weapon in a player's hands, posed with the player
)

// appendAlgorithm writes the enum in the donor's encoding: a raw byte in current demos, and a
// signed varint in demos from before patch 14201.
func appendAlgorithm(updates *[]fieldUpdate, field *resolvedField, algorithm uint32) {
	if field != nil && field.spec.encoder != "fixed8" {
		algorithm <<= 1
	}
	appendField(updates, field, algorithm)
}

// poseSlots holds the recipe shapes a player's client knows. The active slot is never rewritten.
type poseSlots struct {
	shapes [][]byte
	used   []int
	clock  int
	active int
}

const maxPoseSlots = 32

// pick returns the slot for a shape and whether the shape still has to be sent.
func (s *poseSlots) pick(shape []byte) (slot int, fresh bool) {
	s.clock++
	slot = slices.IndexFunc(s.shapes, func(known []byte) bool { return bytes.Equal(known, shape) })
	if fresh = slot < 0; fresh {
		if len(s.shapes) < maxPoseSlots {
			slot = len(s.shapes)
			s.shapes, s.used = append(s.shapes, nil), append(s.used, 0)
		} else {
			for i := range s.used {
				if i != s.active && (slot < 0 || s.used[i] < s.used[slot]) {
					slot = i
				}
			}
		}
		s.shapes[slot] = shape
	}
	s.used[slot], s.active = s.clock, slot
	return slot, fresh
}

// playerPoseWriter turns the recipes of one player into entity updates.
type playerPoseWriter struct {
	pose    playerPose
	slots   poseSlots
	sent    bool
	dynamic []byte
	context int32
	weapon  uint32 // the weapon of the current context
	joined  uint32 // the weapon that shares the player's skeleton
}

// write adds the pose for this tick. The first call for an entity writes every field.
func (w *playerPoseWriter) write(updates *[]fieldUpdate, f ag2Fields, in poseInput, weapon, tick uint32) {
	recipe := w.pose.step(in)
	first := !w.sent
	if first {
		w.sent, w.context, w.weapon = true, 1, weapon
		appendField(updates, f.poseVersion, int32(poseRecipeVersion))
		appendField(updates, f.graphIter, int32(1))
		appendField(updates, f.ctxIter, w.context)
	} else if weapon != w.weapon {
		// The server starts a new serialization context for each weapon, and for nothing else.
		w.weapon = weapon
		w.context++
		appendField(updates, f.ctxIter, w.context)
	}
	before, count := w.slots.active, len(w.slots.shapes)
	slot, fresh := w.slots.pick(recipe.topology())
	if len(w.slots.shapes) != count {
		appendField(updates, f.poseSlots, uint32(len(w.slots.shapes)))
	}
	if fresh {
		path := append(slices.Clone(f.poseSlots.path), slot, f.topoIndex)
		*updates = append(*updates, fieldUpdate{path: path, spec: f.topoSpec, val: w.slots.shapes[slot]})
	}
	if first || slot != before {
		appendField(updates, f.poseActiveSlot, uint32(slot))
	}
	dynamic := recipe.dynamic(tick, w.pose.clips.bits)
	appendAG2DynBytes(updates, f.poseDynamic, dynamic, w.dynamic)
	w.dynamic = dynamic
}

// rest forgets the movement of a dead player, so that the next life starts from a clean pose.
func (w *playerPoseWriter) rest() { w.pose.started = false }

// writeActiveWeapon joins the weapon in the hands to the player's skeleton. Without it the
// weapon and the hands are not posed together.
func (w *playerPoseWriter) writeActiveWeapon(updates *[]fieldUpdate, f ag2Fields, weapon uint32, first bool) {
	if f.secondarySkeletons == nil || (!first && weapon == w.joined) {
		return
	}
	has, count := weapon != cs2InvalidHandle, uint32(0)
	if has {
		count = 1
	}
	if first || has != (w.joined != cs2InvalidHandle) {
		appendField(updates, f.secondarySkeletons, count)
		appendField(updates, f.secondarySlots, count)
		if has && f.secondarySlots != nil {
			appendElement(updates, f.secondarySlots, 0, &fieldSpec{baseType: "CGlobalSymbol"}, "active_weapon")
		}
	}
	if has {
		appendElement(updates, f.secondarySkeletons, 0, &fieldSpec{baseType: "CHandle"}, weapon)
	}
	w.joined = weapon
}

func appendAG2DynBytes(updates *[]fieldUpdate, field *resolvedField, current, previous []byte) {
	if field == nil || len(current) == 0 {
		return
	}
	lengthChanged := len(current) != len(previous)
	if lengthChanged {
		appendField(updates, field, uint32(len(current)))
	}
	byteSpec := &fieldSpec{baseType: "uint8", encoder: field.spec.encoder}
	for i, b := range current {
		if lengthChanged || b != previous[i] {
			appendElement(updates, field, i, byteSpec, uint32(b))
		}
	}
}
