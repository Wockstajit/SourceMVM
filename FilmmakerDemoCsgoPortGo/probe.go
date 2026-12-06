package main

import (
	"encoding/json"
	"fmt"
	"math"
	"os"
	"path/filepath"
	"sort"
	"strings"

	dem3 "github.com/markus-wa/demoinfocs-golang/v3/pkg/demoinfocs"
	events3 "github.com/markus-wa/demoinfocs-golang/v3/pkg/demoinfocs/events"
)

type probeBounds struct {
	MinX float64 `json:"minX"`
	MaxX float64 `json:"maxX"`
	MinY float64 `json:"minY"`
	MaxY float64 `json:"maxY"`
	MinZ float64 `json:"minZ"`
	MaxZ float64 `json:"maxZ"`
}

type probeOutput struct {
	Map             string       `json:"map"`
	DurationSeconds int          `json:"durationSeconds"`
	Ticks           int          `json:"ticks"`
	TickRate        float64      `json:"tickRate"`
	Rounds          int          `json:"rounds"`
	Bounds          probeBounds  `json:"bounds"`
	Feet            [][3]float32 `json:"feet"`
}

// Fast 1-pass CS:GO demo probe: extracts map name, duration, rounds, world bounds,
// and up to ~30,000 sampled walkable player foot positions for AltEnvironment AutoAlign.
func probeCsgoPaths(inPath, outJsonPath string) error {
	f, err := os.Open(inPath)
	if err != nil {
		return err
	}
	defer f.Close()

	p := dem3.NewParser(f)
	defer p.Close()

	hdr, err := p.ParseHeader()
	if err != nil {
		return err
	}
	rate := hdr.FrameRate()
	if rate <= 0 {
		rate = 64
	}
	dur := int(math.Round(hdr.PlaybackTime.Seconds()))
	if dur <= 0 && hdr.PlaybackTicks > 0 {
		dur = int(math.Round(float64(hdr.PlaybackTicks) / rate))
	}

	rounds := 0
	p.RegisterEventHandler(func(events3.RoundStart) {
		rounds++
	})

	minX, maxX := 1e9, -1e9
	minY, maxY := 1e9, -1e9
	minZ, maxZ := 1e9, -1e9
	var feet [][3]float32
	frameCount := 0
	// Sample every 16th frame (~8Hz on 128-tick, ~4Hz on 64-tick) and cap at 40,000 points.
	const maxFeet = 40000
	p.RegisterEventHandler(func(events3.FrameDone) {
		frameCount++
		if frameCount%16 != 0 || len(feet) >= maxFeet {
			return
		}
		for _, pl := range p.GameState().Participants().Playing() {
			if pl == nil || !pl.IsAlive() || pl.IsAirborne() {
				continue
			}
			pos := pl.Position()
			if math.IsNaN(pos.X) || math.IsNaN(pos.Y) || math.IsNaN(pos.Z) {
				continue
			}
			if pos.X == 0 && pos.Y == 0 && pos.Z == 0 {
				continue
			}
			if pos.X < minX {
				minX = pos.X
			}
			if pos.X > maxX {
				maxX = pos.X
			}
			if pos.Y < minY {
				minY = pos.Y
			}
			if pos.Y > maxY {
				maxY = pos.Y
			}
			if pos.Z < minZ {
				minZ = pos.Z
			}
			if pos.Z > maxZ {
				maxZ = pos.Z
			}
			feet = append(feet, [3]float32{float32(pos.X), float32(pos.Y), float32(pos.Z)})
			if len(feet) >= maxFeet {
				return
			}
		}
	})

	_ = p.ParseToEnd()
	if len(feet) == 0 {
		minX, maxX, minY, maxY, minZ, maxZ = 0, 0, 0, 0, 0, 0
	}

	out := probeOutput{
		Map:             hdr.MapName,
		DurationSeconds: dur,
		Ticks:           hdr.PlaybackTicks,
		TickRate:        rate,
		Rounds:          rounds,
		Bounds: probeBounds{
			MinX: minX, MaxX: maxX,
			MinY: minY, MaxY: maxY,
			MinZ: minZ, MaxZ: maxZ,
		},
		Feet: feet,
	}
	raw, err := json.Marshal(out)
	if err != nil {
		return err
	}
	if err := os.MkdirAll(filepath.Dir(outJsonPath), 0755); err != nil {
		return err
	}
	return os.WriteFile(outJsonPath, raw, 0644)
}

// Auto-discovers a recent CS2 PBDEMS2 demo (protocol >= 14172) to use as the schema/baseline donor.
func findDonorDemo(cs2Dir string) string {
	var dirs []string
	if cs2Dir != "" {
		dirs = append(dirs,
			filepath.Join(cs2Dir, "game", "csgo", "replays"),
			filepath.Join(cs2Dir, "game", "csgo"),
			filepath.Join(cs2Dir, "replays"),
			cs2Dir,
		)
	}
	if appData := os.Getenv("APPDATA"); appData != "" {
		dirs = append(dirs, filepath.Join(appData, "HLAE", "source_mvm", "demos", "cs2"))
	}

	type cand struct {
		path  string
		size  int64
		mtime int64
	}
	var cands []cand
	seen := map[string]bool{}
	for _, d := range dirs {
		entries, err := os.ReadDir(d)
		if err != nil {
			continue
		}
		for _, e := range entries {
			name := strings.ToLower(e.Name())
			if e.IsDir() || !strings.HasSuffix(name, ".dem") {
				continue
			}
			// Converted demos and smoke captures are not schema donors.
			if strings.HasPrefix(name, "csgo_port_") || strings.HasSuffix(name, ".native-smoke.dem") {
				continue
			}
			full := filepath.Join(d, e.Name())
			low := strings.ToLower(full)
			if seen[low] {
				continue
			}
			seen[low] = true
			st, err := e.Info()
			if err != nil || st.Size() < 1024*1024 {
				continue
			}
			// Quick 8-byte magic check: must be PBDEMS2\0
			f, err := os.Open(full)
			if err != nil {
				continue
			}
			var magic [8]byte
			n, _ := f.Read(magic[:])
			f.Close()
			if n == 8 && string(magic[:]) == "PBDEMS2\x00" {
				cands = append(cands, cand{path: full, size: st.Size(), mtime: st.ModTime().Unix()})
			}
		}
	}
	if len(cands) == 0 {
		return ""
	}
	// Prefer newest CS2 demo (highest chance of matching current CS2 client protocol & full weapon baselines)
	sort.Slice(cands, func(i, j int) bool {
		return cands[i].mtime > cands[j].mtime
	})
	for _, c := range cands {
		if ds, err := loadDonorSchema(c.path); err == nil && len(ds.finalBaselines) >= 40 {
			return c.path
		}
	}
	return cands[0].path
}

func emitJsonResult(ok bool, outPath, errMsg string, ticks int, dur float64) {
	res := map[string]any{
		"ok":       ok,
		"out":      outPath,
		"ticks":    ticks,
		"duration": dur,
	}
	if errMsg != "" {
		res["error"] = errMsg
	}
	b, _ := json.Marshal(res)
	fmt.Println(string(b))
}
