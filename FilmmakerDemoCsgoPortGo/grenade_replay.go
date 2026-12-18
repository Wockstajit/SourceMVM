package main

import (
	"fmt"
	"slices"
	"sort"

	st3 "github.com/markus-wa/demoinfocs-golang/v3/pkg/demoinfocs/sendtables"
	"github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs/msg"
	"google.golang.org/protobuf/proto"
)

const (
	heExplosionParticle    = "particles/explosions_fx/explosion_basic.vpcf"
	flashExplosionParticle = "particles/explosions_fx/explosion_flashbang.vpcf"
)

type grenadeDetonation struct {
	id, owner int
	class     string
	position  [3]float32
}

type firePatch struct {
	position [3]float32
	burning  bool
}

func readInferno(id int, entity st3.Entity, owner int) projSnap {
	pos := entity.Position()
	count, _ := entity.PropertyValue("m_fireCount")
	fires := make([]firePatch, max(0, min(count.IntVal, 64)))
	for i := range fires {
		index := fmt.Sprintf(".%03d", i)
		x, _ := entity.PropertyValue("m_fireXDelta" + index)
		y, _ := entity.PropertyValue("m_fireYDelta" + index)
		z, _ := entity.PropertyValue("m_fireZDelta" + index)
		burning, _ := entity.PropertyValue("m_bFireIsBurning" + index)
		fires[i] = firePatch{
			position: [3]float32{float32(pos.X) + float32(x.IntVal), float32(pos.Y) + float32(y.IntVal), float32(pos.Z) + float32(z.IntVal)},
			burning:  burning.IntVal != 0,
		}
	}
	return projSnap{id: id, className: "CInferno", owner: owner, x: pos.X, y: pos.Y, z: pos.Z, fire: fires}
}

type grenadeEntity struct {
	snapshot      projSnap
	index, serial int32
	until         uint32
	smoke         *nativeSmoke
	smokeStart    uint32
	smokeFrame    int
}

type grenadeReplay struct {
	active       map[int]grenadeEntity
	nextSerial   int32
	round        int
	nativeSmokes []nativeSmoke
}

func (replay *grenadeReplay) sync(ds *donorSchema, frame tickFrame, tick uint32) []entityOp {
	const firstGrenadeEntity, endGrenadeEntity = 301, 390
	var occupied [endGrenadeEntity - firstGrenadeEntity]bool
	for _, entity := range replay.active {
		occupied[entity.index-firstGrenadeEntity] = true
	}
	snapshots := make(map[int]projSnap, len(frame.projectiles))
	for _, snap := range frame.projectiles {
		snapshots[snap.id] = snap
	}
	effects := make(map[int]grenadeDetonation, len(frame.detonations))
	for _, effect := range frame.detonations {
		snap := snapshots[effect.id]
		snap.id, snap.className, snap.owner = effect.id, effect.class, effect.owner
		snap.x, snap.y, snap.z = float64(effect.position[0]), float64(effect.position[1]), float64(effect.position[2])
		snapshots[effect.id] = snap
		effects[effect.id] = effect
	}
	for _, expired := range frame.smokeExpired {
		delete(snapshots, expired)
	}
	newRound := replay.round != frame.roundNum
	replay.round = frame.roundNum
	var ops []entityOp
	for id, entity := range replay.active {
		if _, present := snapshots[id]; present {
			continue
		}
		if tick < entity.until && !newRound && !slices.Contains(frame.smokeExpired, id) {
			snapshots[id] = entity.snapshot
			continue
		}
		ops = append(ops, entityOp{index: entity.index, cmd: 3})
		delete(replay.active, id)
	}
	ids := make([]int, 0, len(snapshots))
	for id := range snapshots {
		ids = append(ids, id)
	}
	sort.Ints(ids)
	for _, id := range ids {
		snap := snapshots[id]
		class := snap.className
		classID, known := ds.baselineClasses[class]
		if !known {
			continue
		}
		entity, exists := replay.active[id]
		if exists && entity.snapshot.className != class {
			ops = append(ops, entityOp{index: entity.index, cmd: 3})
			exists = false
			delete(replay.active, id)
		}
		var cmd uint32
		if !exists {
			slot := slices.Index(occupied[:], false)
			if slot < 0 {
				continue
			}
			occupied[slot] = true
			replay.nextSerial++
			entity = grenadeEntity{index: int32(firstGrenadeEntity + slot), serial: 500 + replay.nextSerial}
			cmd = 2
		}
		var updates []fieldUpdate
		set := func(name string, value any) {
			if field, err := ds.resolve(class, name); err == nil {
				updates = append(updates, fieldUpdate{path: field.path, spec: field.spec, val: value})
			}
		}
		old := entity.snapshot
		if !exists || snap.x != old.x || snap.y != old.y || snap.z != old.z {
			for axis, name := range []string{"X", "Y", "Z"} {
				cell, offset := worldToCellVec([3]float64{snap.x, snap.y, snap.z}[axis])
				set("CBodyComponent.m_cell"+name, cell)
				set("CBodyComponent.m_vec"+name, offset)
			}
			set("m_flSimulationTime", float32(tick)/64)
		}
		if !exists || snap.owner != old.owner {
			owner := cs2InvalidHandle
			if snap.owner >= 0 {
				owner = makeEHandle(int32(101+snap.owner), int32(100+snap.owner))
				set("m_iTeamNum", uint32(frame.players[snap.owner].team))
			}
			set("m_hOwnerEntity", owner)
			set("m_hThrower", owner)
		}
		effect, detonates := effects[id]
		if !exists && class != "CInferno" {
			set("m_vInitialPosition", [3]float32{float32(snap.x), float32(snap.y), float32(snap.z)})
			set("m_vInitialVelocity", [3]float32{snap.vx, snap.vy, snap.vz})
			if !detonates || class == "CSmokeGrenadeProjectile" {
				set("m_fEffects", uint32(0))
				set("m_nExplodeEffectTickBegin", int32(0))
				set("m_nExplodeEffectIndex", uint64(0))
			}
			set("m_bIsIncGrenade", snap.incendiary)
			if class == "CSmokeGrenadeProjectile" {
				if !detonates {
					set("m_bDidSmokeEffect", false)
					set("m_nSmokeEffectTickBegin", int32(0))
					set("m_nVoxelFrameDataSize", int32(0))
					set("m_nVoxelUpdate", int32(0))
				}
				set("m_nRandomSeed", int32(0))
				color := [3]float32{180, 129, 50}
				if snap.owner >= 0 && frame.players[snap.owner].team == 3 {
					color = [3]float32{75, 127, 155}
				}
				set("m_vSmokeColor", color)
			}
		}
		if detonates {
			if class == "CSmokeGrenadeProjectile" {
				// Older GOTV removes the projectile as soon as it opens; the
				// smoke entity has to survive until the recorded expiry event.
				entity.until = tick + 18*64
				set("m_bDidSmokeEffect", true)
				set("m_nSmokeEffectTickBegin", int32(tick))
				entity.smoke = findNativeSmoke(replay.nativeSmokes, effect.position)
				entity.smokeStart = tick
				position := effect.position
				if entity.smoke != nil {
					position = entity.smoke.origin
					set("m_nRandomSeed", entity.smoke.seed)
				}
				set("m_vSmokeDetonationPos", position)
			} else {
				// Native HE/flash entities stay around briefly after the effect is sent.
				entity.until = tick + 16
				particle := heExplosionParticle
				if class == "CFlashbangProjectile" {
					particle = flashExplosionParticle
				}
				set("m_nExplodeEffectTickBegin", int32(tick))
				set("m_nExplodeEffectIndex", resourceID(particle))
				set("m_vecExplodeEffectOrigin", effect.position)
				set("m_fEffects", uint32(32))
				set("CBodyComponent.m_MeshGroupMask", uint64(0))
			}
		}
		if smoke := entity.smoke; smoke != nil && entity.smokeFrame < len(smoke.frames) {
			frame := smoke.frames[entity.smokeFrame]
			if tick-entity.smokeStart >= frame.elapsed {
				var previous []byte
				if entity.smokeFrame > 0 {
					previous = smoke.frames[entity.smokeFrame-1].voxels
				}
				field, _ := ds.resolve(class, "m_VoxelFrameData")
				updates = appendSmokeVoxels(updates, field, smoke.capacity, frame.voxels, previous)
				set("m_nVoxelFrameDataSize", int32(len(frame.voxels)))
				set("m_nVoxelUpdate", frame.update)
				entity.smokeFrame++
			}
		}
		if class == "CInferno" {
			if !exists {
				set("m_nFireEffectTickBegin", int32(tick))
				set("m_nFireLifetime", float32(7))
			}
			if !exists || !slices.Equal(snap.fire, old.fire) {
				set("m_fireCount", int32(len(snap.fire)))
				for i, patch := range snap.fire {
					if exists && i < len(old.fire) && patch == old.fire[i] {
						continue
					}
					for name, value := range map[string]any{
						"m_firePositions": patch.position, "m_fireParentPositions": patch.position,
						"m_bFireIsBurning": patch.burning, "m_BurnNormal": [3]float32{0, 0, 1},
					} {
						if field, err := ds.resolve(class, name); err == nil {
							path := append(slices.Clone(field.path), i)
							updates = append(updates, fieldUpdate{path: path, spec: field.spec, val: value})
						}
					}
				}
			}
		}
		entity.snapshot = snap
		replay.active[id] = entity
		if cmd == 2 || len(updates) != 0 {
			ops = append(ops, entityOp{index: entity.index, classID: classID, serial: entity.serial, cmd: cmd, updates: updates})
		}
	}
	return ops
}

func grenadeExplosion(effect grenadeDetonation) *msg.CMsgTEExplosion {
	return &msg.CMsgTEExplosion{
		Origin: &msg.CMsgVector{X: proto.Float32(effect.position[0]), Y: proto.Float32(effect.position[1]), Z: proto.Float32(effect.position[2])},
		Flags:  proto.Uint32(0), Normal: &msg.CMsgVector{Z: proto.Float32(1)},
		Radius: proto.Uint32(87), Magnitude: proto.Uint32(25), AffectRagdolls: proto.Bool(true),
		SoundName: proto.String("Grenade.Explode"), ExplosionType: proto.Uint32(1),
	}
}
