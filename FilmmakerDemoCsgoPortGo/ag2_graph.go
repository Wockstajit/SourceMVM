package main

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"math/bits"
	"path"
	"path/filepath"
	"strings"
)

// The animation graph that poses every third-person player.
const worldModelGraph = "animation/graphs/worldmodel/worldmodel.vnmgraph"

// A pose recipe names a clip by its position in the resource list of the player graph. Every CS2
// build has its own list, and a demo carries the one of the build that recorded it. The client
// plays a demo with that list, so a converted demo has to use the numbers, and the number width,
// of its donor. Clips that the installed game no longer has are left out.
type animClips struct {
	index     map[string]int // clip name without folder and extension
	files     map[string]string
	bits      int // width of a clip number in a recipe
	vpk       *gameVPK
	durations map[string]float64
}

func loadAnimClips(cs2Dir string, donorList []byte) (*animClips, error) {
	if len(donorList) == 0 {
		return nil, fmt.Errorf("the template demo has no animation list")
	}
	paths, err := decodeAnimResources(donorList)
	if err != nil {
		return nil, err
	}
	vpk, err := openGameVPK(filepath.Join(cs2Dir, "game", "csgo"), func(dir, ext string) bool {
		return ext == "vnmclip_c" && strings.HasPrefix(dir, "animation/anims/world/")
	})
	if err != nil {
		return nil, err
	}
	clips := newAnimClips(paths)
	clips.vpk = vpk
	for name, file := range clips.files {
		if _, ok := vpk.entries[file+"_c"]; !ok {
			delete(clips.index, name)
			delete(clips.files, name)
		}
	}
	for _, name := range movementClips() {
		if clips.first(name) == "" {
			return nil, fmt.Errorf("the installed CS2 has no player animation %q", name)
		}
	}
	return clips, nil
}

func newAnimClips(paths []string) *animClips {
	clips := &animClips{
		index: make(map[string]int, len(paths)), files: make(map[string]string, len(paths)),
		bits: bits.Len(uint(len(paths))), durations: make(map[string]float64),
	}
	for i, file := range paths {
		if name, ok := strings.CutSuffix(path.Base(file), ".vnmclip"); ok {
			clips.index[name], clips.files[name] = i, file
		}
	}
	return clips
}

func (v *gameVPK) readKV3(path string) (map[string]any, error) {
	raw, err := v.read(path)
	if err != nil {
		return nil, err
	}
	data, err := resourceData(raw)
	if err != nil {
		return nil, fmt.Errorf("%s: %w", path, err)
	}
	value, err := decodeKV3(data)
	if err != nil {
		return nil, fmt.Errorf("%s: %w", path, err)
	}
	object, ok := value.(map[string]any)
	if !ok {
		return nil, fmt.Errorf("%s has no properties", path)
	}
	return object, nil
}

// first returns the first of the names that a pose can use, or an empty string.
func (c *animClips) first(names ...string) string {
	for _, name := range names {
		if _, ok := c.index[name]; ok {
			return name
		}
	}
	return ""
}

// duration is the clip length in seconds.
func (c *animClips) duration(name string) float64 {
	if value, ok := c.durations[name]; ok {
		return value
	}
	value := 1.0
	if c.vpk != nil {
		if clip, err := c.vpk.readKV3(c.files[name] + "_c"); err == nil {
			if length, ok := clip["m_flDuration"].(float64); ok && length > 0 {
				value = length
			} else if length, ok := clip["m_flDuration"].(int64); ok && length > 0 {
				value = float64(length)
			}
		}
	}
	c.durations[name] = value
	return value
}

// decodeAnimResources reads the entry of a graph in the AnimAssetData string table: a version, a
// count, and that many names in the order of their numbers.
func decodeAnimResources(data []byte) ([]string, error) {
	damaged := fmt.Errorf("the template demo has a damaged animation list")
	if len(data) < 8 || binary.LittleEndian.Uint32(data) != 1 {
		return nil, damaged
	}
	count := binary.LittleEndian.Uint32(data[4:])
	data = data[8:]
	if count == 0 || uint64(count) > uint64(len(data)) {
		return nil, damaged
	}
	names := make([]string, count)
	for i := range names {
		name, rest, ok := bytes.Cut(data, []byte{0})
		if !ok {
			return nil, damaged
		}
		names[i], data = string(name), rest
	}
	if len(data) != 0 {
		return nil, damaged
	}
	return names, nil
}
