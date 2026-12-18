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

const bloodGridCellSize = 128.0

var bloodDecalGroupHash = murmurHash2("blood", 0x31415926)

type bloodGrid struct {
	minX, minY float64
	cellSize   float64
	nx, ny     int
	cellStart  []int32
	cellTris   []int32
}

type bloodCollision struct {
	vertices []r3.Vector
	indices  []uint32
	offset   r3.Vector
	sin, cos float64
	grid     bloodGrid
}

func buildBloodGrid(vertices []r3.Vector, indices []uint32) bloodGrid {
	if len(vertices) == 0 || len(indices) < 3 {
		return bloodGrid{}
	}
	minX, maxX := vertices[0].X, vertices[0].X
	minY, maxY := vertices[0].Y, vertices[0].Y
	for _, v := range vertices[1:] {
		if v.X < minX {
			minX = v.X
		}
		if v.X > maxX {
			maxX = v.X
		}
		if v.Y < minY {
			minY = v.Y
		}
		if v.Y > maxY {
			maxY = v.Y
		}
	}
	cellSize := bloodGridCellSize
	nx := max(1, int(math.Floor((maxX-minX)/cellSize))+1)
	ny := max(1, int(math.Floor((maxY-minY)/cellSize))+1)
	for nx*ny > 262144 {
		cellSize *= 2
		nx = max(1, int(math.Floor((maxX-minX)/cellSize))+1)
		ny = max(1, int(math.Floor((maxY-minY)/cellSize))+1)
	}
	cellRange := func(i int) (int, int, int, int) {
		a := vertices[indices[i]]
		b := vertices[indices[i+1]]
		c := vertices[indices[i+2]]
		loX := min(a.X, min(b.X, c.X))
		hiX := max(a.X, max(b.X, c.X))
		loY := min(a.Y, min(b.Y, c.Y))
		hiY := max(a.Y, max(b.Y, c.Y))
		cx0 := max(0, min(nx-1, int(math.Floor((loX-minX)/cellSize))))
		cx1 := max(0, min(nx-1, int(math.Floor((hiX-minX)/cellSize))))
		cy0 := max(0, min(ny-1, int(math.Floor((loY-minY)/cellSize))))
		cy1 := max(0, min(ny-1, int(math.Floor((hiY-minY)/cellSize))))
		return cx0, cx1, cy0, cy1
	}

	numCells := nx * ny
	counts := make([]int32, numCells)
	for i := 0; i < len(indices); i += 3 {
		cx0, cx1, cy0, cy1 := cellRange(i)
		for cy := cy0; cy <= cy1; cy++ {
			row := cy * nx
			for cx := cx0; cx <= cx1; cx++ {
				counts[row+cx]++
			}
		}
	}

	cellStart := make([]int32, numCells+1)
	for c := 0; c < numCells; c++ {
		cellStart[c+1] = cellStart[c] + counts[c]
	}
	cellTris := make([]int32, cellStart[numCells])
	writePos := make([]int32, numCells)
	copy(writePos, cellStart[:numCells])

	for i := 0; i < len(indices); i += 3 {
		cx0, cx1, cy0, cy1 := cellRange(i)
		tri := int32(i)
		for cy := cy0; cy <= cy1; cy++ {
			row := cy * nx
			for cx := cx0; cx <= cx1; cx++ {
				cell := row + cx
				cellTris[writePos[cell]] = tri
				writePos[cell]++
			}
		}
	}

	return bloodGrid{
		minX:      minX,
		minY:      minY,
		cellSize:  cellSize,
		nx:        nx,
		ny:        ny,
		cellStart: cellStart,
		cellTris:  cellTris,
	}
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
	mesh.grid = buildBloodGrid(mesh.vertices, mesh.indices)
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
	bestIdx := -1
	var hitNormal r3.Vector
	testTri := func(i int) {
		a := mesh.vertices[mesh.indices[i]]
		u := mesh.vertices[mesh.indices[i+1]].Sub(a)
		v := mesh.vertices[mesh.indices[i+2]].Sub(a)
		p := direction.Cross(v)
		determinant := u.Dot(p)
		if math.Abs(determinant) < 1e-7 {
			return
		}
		t := origin.Sub(a)
		b := t.Dot(p) / determinant
		if b < 0 || b > 1 {
			return
		}
		q := t.Cross(u)
		c := direction.Dot(q) / determinant
		distance := v.Dot(q) / determinant
		if c < 0 || b+c > 1 || distance <= 0.01 || distance > nearest || (distance == nearest && (bestIdx < 0 || i >= bestIdx)) {
			return
		}
		nearest, bestIdx, hitNormal = distance, i, u.Cross(v).Normalize()
	}

	if g := &mesh.grid; g.nx > 0 {
		end := origin.Add(direction.Mul(256.0))
		rMinX, rMaxX := min(origin.X, end.X), max(origin.X, end.X)
		rMinY, rMaxY := min(origin.Y, end.Y), max(origin.Y, end.Y)
		rx0 := int(math.Floor((rMinX - g.minX) / g.cellSize))
		rx1 := int(math.Floor((rMaxX - g.minX) / g.cellSize))
		ry0 := int(math.Floor((rMinY - g.minY) / g.cellSize))
		ry1 := int(math.Floor((rMaxY - g.minY) / g.cellSize))
		if rx1 < 0 || rx0 >= g.nx || ry1 < 0 || ry0 >= g.ny {
			return nil
		}
		if rx0 < 0 {
			rx0 = 0
		}
		if rx1 >= g.nx {
			rx1 = g.nx - 1
		}
		if ry0 < 0 {
			ry0 = 0
		}
		if ry1 >= g.ny {
			ry1 = g.ny - 1
		}
		for cy := ry0; cy <= ry1; cy++ {
			row := cy * g.nx
			for cx := rx0; cx <= rx1; cx++ {
				cell := row + cx
				for k := g.cellStart[cell]; k < g.cellStart[cell+1]; k++ {
					testTri(int(g.cellTris[k]))
				}
			}
		}
	} else {
		for i := 0; i < len(mesh.indices); i += 3 {
			testTri(i)
		}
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
		DecalGroupName: proto.Uint32(bloodDecalGroupHash),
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
