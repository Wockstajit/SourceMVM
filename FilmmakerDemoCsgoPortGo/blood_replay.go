package main

import (
	"encoding/binary"
	"fmt"
	"math"
	"os"

	"github.com/golang/geo/r3"
	"github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs/msg"
	"google.golang.org/protobuf/proto"
)

type bloodCollision struct {
	vertices []r3.Vector
	indices  []uint32
	offset   r3.Vector
	sin, cos float64
}

// The importer writes the target map's native physics in the existing
// MVMOCC01 collision format. No display or environment settings are needed.
func loadBloodCollision(path string, x, y, z, yaw float64) (*bloodCollision, error) {
	if path == "" {
		return nil, nil
	}
	data, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	if len(data) < 40 || string(data[:8]) != "MVMOCC01" {
		return nil, fmt.Errorf("invalid map collision header")
	}
	nv := int(binary.LittleEndian.Uint32(data[8:12]))
	ni := int(binary.LittleEndian.Uint32(data[12:16]))
	if nv < 3 || ni < 3 || ni%3 != 0 || 40+12*nv+4*ni != len(data) {
		return nil, fmt.Errorf("invalid map collision counts")
	}
	sin, cos := math.Sincos(yaw * math.Pi / 180)
	mesh := &bloodCollision{
		vertices: make([]r3.Vector, nv), indices: make([]uint32, ni),
		offset: r3.Vector{X: x, Y: y, Z: z}, sin: sin, cos: cos,
	}
	for i := range mesh.vertices {
		p := 40 + i*12
		mesh.vertices[i] = r3.Vector{
			X: float64(math.Float32frombits(binary.LittleEndian.Uint32(data[p:]))),
			Y: float64(math.Float32frombits(binary.LittleEndian.Uint32(data[p+4:]))),
			Z: float64(math.Float32frombits(binary.LittleEndian.Uint32(data[p+8:]))),
		}
	}
	for i := range mesh.indices {
		index := binary.LittleEndian.Uint32(data[40+12*nv+i*4:])
		if int(index) >= nv {
			return nil, fmt.Errorf("map collision index out of bounds")
		}
		mesh.indices[i] = index
	}
	return mesh, nil
}

func bloodVector(p [3]float32) r3.Vector {
	return r3.Vector{X: float64(p[0]), Y: float64(p[1]), Z: float64(p[2])}
}

func bloodWireVector(p r3.Vector) *msg.CMsgVector {
	return &msg.CMsgVector{X: proto.Float32(float32(p.X)), Y: proto.Float32(float32(p.Y)), Z: proto.Float32(float32(p.Z))}
}

func bloodRotate(v r3.Vector, sin, cos float64) r3.Vector {
	return r3.Vector{X: cos*v.X - sin*v.Y, Y: sin*v.X + cos*v.Y, Z: v.Z}
}

func (mesh *bloodCollision) decal(effect impactEffect) *msg.CMsgPlaceDecalEvent {
	// The recorded effect's normal points back toward the shot's origin.
	// Cast in the other direction against the target map in its own coordinates.
	normal := bloodVector(effect.normal)
	if normal.Norm2() < 0.5 {
		return nil
	}
	origin := bloodRotate(bloodVector(effect.origin), mesh.sin, mesh.cos).Add(mesh.offset)
	direction := bloodRotate(normal.Normalize().Mul(-1), mesh.sin, mesh.cos)
	nearest := 256.0
	var hitNormal r3.Vector
	for i := 0; i < len(mesh.indices); i += 3 {
		a := mesh.vertices[mesh.indices[i]]
		u := mesh.vertices[mesh.indices[i+1]].Sub(a)
		v := mesh.vertices[mesh.indices[i+2]].Sub(a)
		p := direction.Cross(v)
		determinant := u.Dot(p)
		if math.Abs(determinant) < 1e-7 {
			continue
		}
		t := origin.Sub(a)
		b := t.Dot(p) / determinant
		if b < 0 || b > 1 {
			continue
		}
		q := t.Cross(u)
		c := direction.Dot(q) / determinant
		distance := v.Dot(q) / determinant
		if c < 0 || b+c > 1 || distance <= 0.01 || distance >= nearest {
			continue
		}
		nearest, hitNormal = distance, u.Cross(v).Normalize()
	}
	if hitNormal.Norm2() == 0 {
		return nil
	}
	if hitNormal.Dot(direction) > 0 {
		hitNormal = hitNormal.Mul(-1)
	}
	pos := origin.Add(direction.Mul(nearest)).Sub(mesh.offset)
	return &msg.CMsgPlaceDecalEvent{
		Position:  bloodWireVector(bloodRotate(pos, -mesh.sin, mesh.cos)),
		Normal:    bloodWireVector(bloodRotate(hitNormal, -mesh.sin, mesh.cos)),
		Boneindex: proto.Int32(-1), Triangleindex: proto.Int32(-1),
		DecalGroupName: proto.Uint32(murmurHash2("blood", 0x31415926)),
		Entityhandle:   proto.Uint32(makeEHandle(0, 1)),
	}
}

func nativeBlood(effect impactEffect, name uint32) *msg.CMsgTEEffectDispatch {
	return &msg.CMsgTEEffectDispatch{Effectdata: &msg.CMsgEffectData{
		Origin: bloodWireVector(bloodVector(effect.origin)),
		Start:  bloodWireVector(bloodVector(effect.start)),
		Normal: bloodWireVector(bloodVector(effect.normal)),
		Entity: proto.Uint32(effect.entity), Scale: proto.Float32(effect.scale),
		Magnitude: proto.Float32(effect.magnitude), Effectname: proto.Uint32(name),
	}}
}
