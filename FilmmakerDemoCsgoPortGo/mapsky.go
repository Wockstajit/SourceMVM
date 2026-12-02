package main

import (
	"encoding/binary"
	"fmt"
	"math/bits"
	"path"
	"slices"
	"strings"
)

type mapSky struct {
	World         string
	Surface       *skySurface
	SkyboxSurface *skySurface
	Camera        *skyCamera
}

type skySurface struct {
	Material   string
	Brightness float32
	Tint       [3]uint8
	Origin     [3]float32
}

type skyCamera struct {
	Origin     [3]float32
	Scale      int32
	FogEnabled bool
	FogColor   [3]uint8
	FogEnd     float32
	FogDensity float32
}

func resourceID(name string) uint64 {
	const multiplier = uint32(0x5bd1e995)
	data := []byte(strings.ToLower(name))
	first, second := uint32(0xedabcdef)^uint32(len(data)), uint32(0)
	mix := func(word uint32) uint32 {
		word *= multiplier
		return (word ^ (word >> 24)) * multiplier
	}
	for len(data) >= 8 {
		first = first*multiplier ^ mix(binary.LittleEndian.Uint32(data))
		second = second*multiplier ^ mix(binary.LittleEndian.Uint32(data[4:]))
		data = data[8:]
	}
	if len(data) >= 4 {
		first = first*multiplier ^ mix(binary.LittleEndian.Uint32(data))
		data = data[4:]
	}
	if len(data) > 0 {
		for i, b := range data {
			second ^= uint32(b) << (8 * i)
		}
		second *= multiplier
	}
	first = (first ^ (second >> 18)) * multiplier
	second = (second ^ (first >> 22)) * multiplier
	first = (first ^ (second >> 17)) * multiplier
	second = (second ^ (first >> 19)) * multiplier
	return uint64(first)<<32 | uint64(second)
}

func rgba(color [3]uint8) uint32 {
	return uint32(color[0]) | uint32(color[1])<<8 | uint32(color[2])<<16 | 0xff000000
}

func resourceManifest(resources []string) ([]byte, error) {
	if len(resources) == 0 {
		return nil, nil
	}
	type entry struct {
		directory, extension int
		name                 string
	}
	var directories, extensions []string
	entries := make([]entry, 0, len(resources))
	for _, resource := range resources {
		directory, file := path.Split(resource)
		extension := path.Ext(file)
		if directory == "" || (extension != ".vmat" && extension != ".vmdl" && extension != ".vpcf") {
			return nil, fmt.Errorf("invalid map resource %q", resource)
		}
		directory = strings.TrimSuffix(directory, "/")
		directoryIndex := slices.Index(directories, directory)
		if directoryIndex < 0 {
			directoryIndex = len(directories)
			directories = append(directories, directory)
		}
		extensionIndex := slices.Index(extensions, extension[1:])
		if extensionIndex < 0 {
			extensionIndex = len(extensions)
			extensions = append(extensions, extension[1:])
		}
		entries = append(entries, entry{directoryIndex, extensionIndex, "/" + strings.TrimSuffix(file, extension)})
	}
	var payload bitWriter
	payload.writeBits(uint64(len(extensions)), 16)
	payload.writeBits(uint64(len(directories)), 16)
	payload.writeBits(uint64(len(entries)), 16)
	for _, extension := range extensions {
		payload.writeString(extension)
	}
	for _, directory := range directories {
		payload.writeString(directory)
	}
	directoryBits := uint32(max(1, bits.Len(uint(len(directories)-1))))
	extensionBits := uint32(max(1, bits.Len(uint(len(extensions)-1))))
	for _, entry := range entries {
		payload.writeBits(uint64(entry.directory), directoryBits)
		payload.writeString(entry.name)
		payload.writeBits(uint64(entry.extension), extensionBits)
	}

	var manifest bitWriter
	manifest.writeBool(false) // uncompressed
	manifest.writeBits(uint64(len(payload.bytes())), 24)
	manifest.writeBytes(payload.bytes())
	return manifest.bytes(), nil
}

func (sky mapSky) entityOps(ds *donorSchema, worldGroupID uint32) ([]entityOp, error) {
	var ops []entityOp
	add := func(class string, index int32, spawnGroup uint32, fields map[string]any) error {
		id, ok := ds.baselineClasses[class]
		if !ok {
			return fmt.Errorf("donor is missing the %s baseline for the target sky", class)
		}
		var updates []fieldUpdate
		for name, value := range fields {
			field, err := ds.resolve(class, name)
			if err != nil {
				return err
			}
			updates = append(updates, fieldUpdate{path: field.path, spec: field.spec, val: value})
		}
		ops = append(ops, entityOp{index: index, cmd: 2, classID: id, serial: index, spawnGroup: spawnGroup, updates: updates})
		return nil
	}
	addSurface := func(surface *skySurface, index int32, spawnGroup uint32) error {
		if surface == nil {
			return nil
		}
		cx, x := worldToCellVec(float64(surface.Origin[0]))
		cy, y := worldToCellVec(float64(surface.Origin[1]))
		cz, z := worldToCellVec(float64(surface.Origin[2]))
		return add("CEnvSky", index, spawnGroup, map[string]any{
			"CBodyComponent.m_cellX": cx, "CBodyComponent.m_vecX": x,
			"CBodyComponent.m_cellY": cy, "CBodyComponent.m_vecY": y,
			"CBodyComponent.m_cellZ": cz, "CBodyComponent.m_vecZ": z,
			"m_hSkyMaterial":      resourceID(surface.Material),
			"m_vTintColor":        rgba(surface.Tint),
			"m_flBrightnessScale": surface.Brightness,
			"m_bStartDisabled":    false,
			"m_bEnabled":          true,
		})
	}
	if err := addSurface(sky.Surface, 71, 1); err != nil {
		return nil, err
	}
	if err := addSurface(sky.SkyboxSurface, 73, 2); err != nil {
		return nil, err
	}
	if camera := sky.Camera; camera != nil {
		cx, x := worldToCellVec(float64(camera.Origin[0]))
		cy, y := worldToCellVec(float64(camera.Origin[1]))
		cz, z := worldToCellVec(float64(camera.Origin[2]))
		if err := add("CSkyCamera", 72, 2, map[string]any{
			"CBodyComponent.m_cellX": cx, "CBodyComponent.m_vecX": x,
			"CBodyComponent.m_cellY": cy, "CBodyComponent.m_vecY": y,
			"CBodyComponent.m_cellZ": cz, "CBodyComponent.m_vecZ": z,
			"origin":          camera.Origin,
			"scale":           camera.Scale,
			"m_nWorldGroupID": worldGroupID,
			"enable":          camera.FogEnabled,
			"colorPrimary":    rgba(camera.FogColor),
			"end":             camera.FogEnd,
			"maxdensity":      camera.FogDensity,
			"HDRColorScale":   float32(1),
			"locallightscale": float32(1),
		}); err != nil {
			return nil, err
		}
	}
	return ops, nil
}
