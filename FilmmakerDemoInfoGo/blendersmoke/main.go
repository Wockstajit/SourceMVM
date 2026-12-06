// Extracts smoke journal changes in a range of an offline CS2 demo.
package main

import (
	"encoding/json"
	"fmt"
	"io"
	"math"
	"os"
	"sort"
	"strconv"

	dem "github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs"
	"github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs/events"
	st "github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs/sendtables"
)

type cloud struct {
	ID     string     `json:"id"`
	Center [3]float32 `json:"center"`
	Raw    []byte     `json:"raw"`
	update int32
}

type sample struct {
	Tick   int     `json:"tick"`
	Clouds []cloud `json:"clouds"`
}

func intProperty(entity st.Entity, name string) int32 {
	value, _ := entity.PropertyValue(name)
	number, _ := value.Any.(int32)
	return number
}

func smokeCenter(entity st.Entity) ([3]float32, bool) {
	value, _ := entity.PropertyValue("m_vSmokeDetonationPos")
	var center [3]float32
	switch vector := value.Any.(type) {
	case [3]float32:
		center = vector
	case []float32:
		if len(vector) != len(center) {
			return center, false
		}
		copy(center[:], vector)
	default:
		return center, false
	}
	for _, axis := range center {
		if math.IsNaN(float64(axis)) || math.IsInf(float64(axis), 0) {
			return center, false
		}
	}
	return center, true
}

func smokeJournal(entity st.Entity, size int) ([]byte, error) {
	const maxJournal = 3072
	if size < 4 || size > maxJournal {
		return nil, fmt.Errorf("unsupported smoke journal size %d", size)
	}
	data := make([]byte, size)
	for index := range data {
		name := fmt.Sprintf("m_VoxelFrameData.%04d", index)
		value, _ := entity.PropertyValue(name)
		number, ok := value.Any.(uint64)
		if !ok || number > 255 {
			return nil, fmt.Errorf("missing or invalid smoke journal byte %d", index)
		}
		data[index] = byte(number)
	}
	return data, nil
}

func scan(demo io.Reader, start, end int) ([]sample, error) {
	parser := dem.NewParser(demo)
	defer parser.Close()
	result := make([]sample, 0)
	previous := map[string]cloud{}
	var failed error
	parser.RegisterEventHandler(func(_ events.FrameDone) {
		state := parser.GameState()
		tick := state.IngameTick()
		if failed != nil || tick < start || tick >= end {
			return
		}
		present := map[string]cloud{}
		foundChange := false
		for _, entity := range state.Entities() {
			if entity.ServerClass().Name() != "CSmokeGrenadeProjectile" {
				continue
			}
			size := int(intProperty(entity, "m_nVoxelFrameDataSize"))
			if size == 0 {
				continue
			}
			center, ok := smokeCenter(entity)
			if !ok {
				continue
			}
			id := fmt.Sprintf("%d-%d", entity.ID(), entity.SerialNum())
			update := intProperty(entity, "m_nVoxelUpdate")
			if known, ok := previous[id]; ok && known.update == update {
				present[id] = known
				continue
			}
			data, err := smokeJournal(entity, size)
			if err != nil {
				failed = fmt.Errorf("tick %d, smoke %s: %w", tick, id, err)
				return
			}
			present[id] = cloud{ID: id, Center: center, Raw: data, update: update}
			foundChange = true
		}
		if foundChange || len(present) != len(previous) {
			clouds := make([]cloud, 0, len(present))
			for _, entry := range present {
				clouds = append(clouds, entry)
			}
			sort.Slice(clouds, func(i, j int) bool { return clouds[i].ID < clouds[j].ID })
			result = append(result, sample{Tick: tick, Clouds: clouds})
		}
		previous = present
	})
	for parser.GameState().IngameTick() < end && failed == nil {
		more, err := parser.ParseNextFrame()
		if err != nil {
			return nil, err
		}
		if !more {
			break
		}
	}
	return result, failed
}

func run(args []string, output io.Writer) error {
	if len(args) != 3 {
		return fmt.Errorf("usage: BlenderSmokeDemo <demo.dem> <start tick> <exclusive end tick>")
	}
	start, firstErr := strconv.Atoi(args[1])
	end, lastErr := strconv.Atoi(args[2])
	if firstErr != nil || lastErr != nil || start < 0 || end <= start {
		return fmt.Errorf("invalid demo range")
	}
	file, err := os.Open(args[0])
	if err != nil {
		return err
	}
	defer file.Close()
	frames, err := scan(file, start, end)
	if err != nil {
		return err
	}
	return json.NewEncoder(output).Encode(struct {
		Version int      `json:"version"`
		Frames  []sample `json:"frames"`
	}{1, frames})
}

func main() {
	if err := run(os.Args[1:], os.Stdout); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}
