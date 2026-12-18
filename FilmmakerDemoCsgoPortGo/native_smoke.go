package main

import (
	"bufio"
	"fmt"
	"os"
	"strings"

	dem5 "github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs"
	events5 "github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs/events"
	"github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs/msg"
	st5 "github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs/sendtables"
)

const maxSmokeVoxelCapacity = 1 << 16

type nativeSmokeFrame struct {
	elapsed uint32
	update  int32
	voxels  []byte
}

type nativeSmoke struct {
	origin   [3]float32
	seed     int32
	capacity int
	frames   []nativeSmokeFrame
}

func smokeField(entity st5.Entity, name string) any {
	if field, ok := entity.PropertyValue(name); ok {
		return field.Any
	}
	return nil
}

// These are the server's compressed voxel frames from a native recording
// of the target map. A material or a smoke from a different position would
// not preserve how the cloud fills the surrounding collision geometry.
func loadNativeSmoke(path, mapName, addon string) ([]nativeSmoke, error) {
	fileHeader, err := readDemoFileHeader(path)
	if err != nil {
		return nil, fmt.Errorf("read native smoke capture: %w", err)
	}
	if !strings.EqualFold(fileHeader.GetMapName(), mapName) {
		return nil, fmt.Errorf("native smoke capture is for %q, expected %q", fileHeader.GetMapName(), mapName)
	}
	if captureAddon := fileHeader.GetAddons(); captureAddon != "" && captureAddon != addon {
		return nil, fmt.Errorf("native smoke capture is for Workshop addon %q, expected %q", captureAddon, addon)
	}
	file, err := os.Open(path)
	if err != nil {
		return nil, err
	}
	defer file.Close()
	parser := dem5.NewParser(bufio.NewReaderSize(file, 256*1024))
	defer parser.Close()

	type grenadeKey struct{ index, start int }
	trackIds := make(map[grenadeKey]int)
	var tracks []nativeSmoke
	var tick uint32
	parser.RegisterNetMessageHandler(func(message *msg.CNETMsg_Tick) { tick = message.GetTick() })
	parser.RegisterEventHandler(func(events5.FrameDone) {
		for _, entity := range parser.GameState().Entities() {
			if entity.ServerClass().Name() != "CSmokeGrenadeProjectile" || smokeField(entity, "m_bDidSmokeEffect") != true {
				continue
			}
			begin := uint32(toUint64(smokeField(entity, "m_nSmokeEffectTickBegin")))
			update := int32(toUint64(smokeField(entity, "m_nVoxelUpdate")))
			size := int(toUint64(smokeField(entity, "m_nVoxelFrameDataSize")))
			if begin == 0 || tick < begin || update < 1 || size < 1 || size > maxSmokeVoxelCapacity {
				continue
			}
			key := grenadeKey{entity.ID(), int(begin)}
			id, exists := trackIds[key]
			if !exists {
				origin, ok := smokeOrigin(entity)
				team := toUint64(smokeField(entity, "m_iTeamNum"))
				if update != 1 || !ok || (team != 2 && team != 3) {
					continue
				}
				capacity := 0
				for _, field := range entity.Properties() {
					if strings.HasPrefix(field.Name(), "m_VoxelFrameData.") {
						capacity++
					}
				}
				if capacity < size || capacity > maxSmokeVoxelCapacity {
					continue
				}
				id = len(tracks)
				trackIds[key] = id
				tracks = append(tracks, nativeSmoke{
					origin:   origin,
					seed:     int32(toUint64(smokeField(entity, "m_nRandomSeed"))),
					capacity: capacity,
				})
			}
			track := &tracks[id]
			if size > track.capacity {
				continue
			}
			if len(track.frames) > 0 && update <= track.frames[len(track.frames)-1].update {
				continue
			}
			voxels := make([]byte, size)
			for i := range voxels {
				voxels[i] = byte(toUint64(smokeField(entity, fmt.Sprintf("m_VoxelFrameData.%04d", i))))
			}
			track.frames = append(track.frames, nativeSmokeFrame{tick - begin, update, voxels})
		}
	})
	if err := parser.ParseToEnd(); err != nil {
		return nil, fmt.Errorf("read native smoke frames: %w", err)
	}
	if len(tracks) == 0 {
		return nil, fmt.Errorf("native capture has no complete player-owned smoke starts")
	}
	return tracks, nil
}

func smokeOrigin(entity st5.Entity) ([3]float32, bool) {
	switch value := smokeField(entity, "m_vSmokeDetonationPos").(type) {
	case [3]float32:
		return value, true
	case []float32:
		if len(value) == 3 {
			return [3]float32(value), true
		}
	}
	return [3]float32{}, false
}

func findNativeSmoke(tracks []nativeSmoke, origin [3]float32) *nativeSmoke {
	// The native projectile may settle a few units higher or lower on the
	// remake's floor. Match the horizontal location and keep the captured
	// detonation height so the voxels stay aligned with their own collision.
	var bestDistance float32
	var closest *nativeSmoke
	for i := range tracks {
		point := tracks[i].origin
		dx, dy, dz := point[0]-origin[0], point[1]-origin[1], point[2]-origin[2]
		horizontal := dx*dx + dy*dy
		if horizontal >= 1 || dz < -4 || dz > 4 {
			continue
		}
		distance := horizontal + dz*dz
		if closest == nil || distance < bestDistance {
			bestDistance = distance
			closest = &tracks[i]
		}
	}
	return closest
}

func appendSmokeVoxels(updates []fieldUpdate, field *resolvedField, capacity int, current, previous []byte) []fieldUpdate {
	if previous == nil {
		updates = append(updates, fieldUpdate{path: field.path, spec: field.spec, val: uint32(capacity)})
	}
	byteSpec := &fieldSpec{baseType: "uint8", encoder: field.spec.encoder}
	for i := 0; i < max(len(current), len(previous)); i++ {
		var next, prior byte
		if i < len(current) {
			next = current[i]
		}
		if i < len(previous) {
			prior = previous[i]
		}
		if previous == nil || next != prior {
			path := append(append([]int{}, field.path...), i)
			updates = append(updates, fieldUpdate{path: path, spec: byteSpec, val: uint32(next)})
		}
	}
	return updates
}
