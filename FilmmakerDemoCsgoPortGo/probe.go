package main

import (
	"bufio"
	"encoding/json"
	"fmt"
	"io/fs"
	"math"
	"math/rand"
	"os"
	"path/filepath"
	"sort"
	"strconv"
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
// and up to 40,000 sampled walkable player foot positions for AltEnvironment AutoAlign.
func probeCsgoPaths(inPath, outJsonPath string) (probeOutput, error) {
	f, err := os.Open(inPath)
	if err != nil {
		return probeOutput{}, err
	}
	defer f.Close()

	p := dem3.NewParser(bufio.NewReaderSize(f, 256*1024))
	defer p.Close()

	hdr, err := p.ParseHeader()
	if err != nil {
		return probeOutput{}, err
	}
	rounds := 0
	p.RegisterEventHandler(func(events3.RoundStart) {
		rounds++
	})

	minX, maxX := 1e9, -1e9
	minY, maxY := 1e9, -1e9
	minZ, maxZ := 1e9, -1e9
	feet := make([][3]float32, 0, 8192)
	frameCount := 0
	// Keep a deterministic sample across the whole demo, even after the buffer fills.
	const maxFeet = 40000
	seen := int64(0)
	sample := rand.New(rand.NewSource(0))
	p.RegisterEventHandler(func(events3.FrameDone) {
		frameCount++
		if frameCount%16 != 0 {
			return
		}
		for _, pl := range p.GameState().Participants().Playing() {
			if pl == nil || !pl.IsAlive() || pl.IsAirborne() {
				continue
			}
			pos := pl.Position()
			if math.IsNaN(pos.X) || math.IsNaN(pos.Y) || math.IsNaN(pos.Z) ||
				math.IsInf(pos.X, 0) || math.IsInf(pos.Y, 0) || math.IsInf(pos.Z, 0) {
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
			point := [3]float32{float32(pos.X), float32(pos.Y), float32(pos.Z)}
			seen++
			if len(feet) < maxFeet {
				feet = append(feet, point)
			} else if i := sample.Int63n(seen); i < maxFeet {
				feet[i] = point
			}
		}
	})

	if err := p.ParseToEnd(); err != nil {
		return probeOutput{}, fmt.Errorf("reading CS:GO player paths: %w", err)
	}
	// The demo frame count measures stored snapshots, which can be much less
	// frequent than simulation ticks. Prefer the server interval after parsing.
	rate := p.TickRate()
	if rate <= 0 || math.IsNaN(rate) || math.IsInf(rate, 0) {
		rate = 64
	}
	dur := int(math.Round(hdr.PlaybackTime.Seconds()))
	if dur <= 0 && hdr.PlaybackTicks > 0 {
		dur = int(math.Round(float64(hdr.PlaybackTicks) / rate))
	}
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
	raw, err := marshalProbeOutput(out)
	if err != nil {
		return probeOutput{}, err
	}
	if err := os.MkdirAll(filepath.Dir(outJsonPath), 0755); err != nil {
		return probeOutput{}, err
	}
	return out, os.WriteFile(outJsonPath, raw, 0644)
}

func marshalProbeOutput(out probeOutput) ([]byte, error) {
	mapJSON, err := json.Marshal(out.Map)
	if err != nil {
		return nil, err
	}
	buf := make([]byte, 0, 256+len(out.Feet)*32)
	buf = append(buf, `{"map":`...)
	buf = append(buf, mapJSON...)
	buf = append(buf, `,"durationSeconds":`...)
	buf = strconv.AppendInt(buf, int64(out.DurationSeconds), 10)
	buf = append(buf, `,"ticks":`...)
	buf = strconv.AppendInt(buf, int64(out.Ticks), 10)
	buf = append(buf, `,"tickRate":`...)
	buf = strconv.AppendFloat(buf, out.TickRate, 'g', -1, 64)
	buf = append(buf, `,"rounds":`...)
	buf = strconv.AppendInt(buf, int64(out.Rounds), 10)
	buf = append(buf, `,"bounds":{"minX":`...)
	buf = strconv.AppendFloat(buf, out.Bounds.MinX, 'g', -1, 64)
	buf = append(buf, `,"maxX":`...)
	buf = strconv.AppendFloat(buf, out.Bounds.MaxX, 'g', -1, 64)
	buf = append(buf, `,"minY":`...)
	buf = strconv.AppendFloat(buf, out.Bounds.MinY, 'g', -1, 64)
	buf = append(buf, `,"maxY":`...)
	buf = strconv.AppendFloat(buf, out.Bounds.MaxY, 'g', -1, 64)
	buf = append(buf, `,"minZ":`...)
	buf = strconv.AppendFloat(buf, out.Bounds.MinZ, 'g', -1, 64)
	buf = append(buf, `,"maxZ":`...)
	buf = strconv.AppendFloat(buf, out.Bounds.MaxZ, 'g', -1, 64)
	buf = append(buf, `},"feet":[`...)
	for i, pt := range out.Feet {
		if i > 0 {
			buf = append(buf, ',')
		}
		buf = append(buf, '[')
		buf = strconv.AppendFloat(buf, float64(pt[0]), 'g', -1, 32)
		buf = append(buf, ',')
		buf = strconv.AppendFloat(buf, float64(pt[1]), 'g', -1, 32)
		buf = append(buf, ',')
		buf = strconv.AppendFloat(buf, float64(pt[2]), 'g', -1, 32)
		buf = append(buf, ']')
	}
	buf = append(buf, `]}`...)
	return buf, nil
}

// The header server name of every demo this tool writes.
const portServerName = "SOURCE:MVM CS:GO Port"

// Auto-discovers recent CS2 PBDEMS2 demos (protocol >= 14172) to use as schema/baseline/AG2 donors.
func donorCandidatePaths(cs2Dir string) []string {
	var dirs, userDirs []string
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
		// Also scan the user's configured custom demo folders (DemoFolderStore).
		if raw, err := os.ReadFile(filepath.Join(appData, "HLAE", "filmmaker_demo_folders.txt")); err == nil {
			for _, line := range strings.Split(string(raw), "\n") {
				dir := strings.TrimSpace(strings.TrimPrefix(line, "\xef\xbb\xbf"))
				if dir != "" {
					userDirs = append(userDirs, dir)
				}
			}
		}
	}

	type cand struct {
		path  string
		size  int64
		mtime int64
	}
	var cands []cand
	seen := map[string]bool{}
	add := func(full string, e fs.DirEntry) {
		name := strings.ToLower(e.Name())
		if !strings.HasSuffix(name, ".dem") {
			return
		}
		// Converted demos and smoke captures are not schema donors.
		if strings.HasPrefix(name, "csgo_port_") || strings.HasSuffix(name, ".native-smoke.dem") ||
			name == "repaired.dem" || name == "keyframed.dem" {
			return
		}
		low := strings.ToLower(full)
		if seen[low] {
			return
		}
		seen[low] = true
		st, err := e.Info()
		if err != nil || st.Size() < 1024*1024 {
			return
		}
		cands = append(cands, cand{path: full, size: st.Size(), mtime: st.ModTime().Unix()})
	}
	for _, d := range dirs {
		entries, err := os.ReadDir(d)
		if err != nil {
			continue
		}
		for _, e := range entries {
			if !e.IsDir() {
				add(filepath.Join(d, e.Name()), e)
			}
		}
	}
	// The demo list shows demos in subfolders of the user's own folders, so look there as well.
	for _, root := range outermostDirs(userDirs) {
		_ = filepath.WalkDir(root, func(path string, e fs.DirEntry, err error) error {
			if err != nil {
				if e != nil && e.IsDir() {
					return fs.SkipDir
				}
				return nil
			}
			if e.IsDir() {
				name := strings.ToLower(e.Name())
				if path != root && (name == "repaired" || name == ".git" || name == "node_modules") {
					return fs.SkipDir
				}
				return nil
			}
			add(path, e)
			return nil
		})
	}
	// Prefer newest CS2 demo (highest chance of matching current CS2 client protocol & full weapon baselines)
	sort.Slice(cands, func(i, j int) bool {
		return cands[i].mtime > cands[j].mtime
	})
	var paths []string
	for _, c := range cands {
		// A demo this tool made is built from another donor and lacks most of the match data.
		header, err := readDemoFileHeader(c.path)
		if err != nil || header.GetServerName() == portServerName {
			continue
		}
		paths = append(paths, c.path)
	}
	return paths
}

// Roots without the ones that another root already covers, so nothing is walked twice.
func outermostDirs(dirs []string) []string {
	key := func(dir string) string {
		return strings.TrimRight(strings.ToLower(filepath.Clean(dir)), `\/`) + string(filepath.Separator)
	}
	var out []string
	for i, dir := range dirs {
		covered := false
		for j, other := range dirs {
			if i == j {
				continue
			}
			if key(dir) == key(other) {
				covered = covered || j < i
			} else if strings.HasPrefix(key(dir), key(other)) {
				covered = true
			}
		}
		if !covered {
			out = append(out, dir)
		}
	}
	return out
}

// The newest demo with full baselines. One that also recorded a 3D skybox wins, because maps with
// a 3D sky cannot be converted without it.
func findDonorDemo(cs2Dir string) (string, *donorSchema) {
	const maxLoads = 12
	var plainPath string
	var plain *donorSchema
	for i, c := range donorCandidatePaths(cs2Dir) {
		if i == maxLoads {
			break
		}
		ds, err := loadDonorSchema(c)
		if err != nil || len(ds.finalBaselines) < 40 {
			continue
		}
		if ds.skyboxSpawnGroup != nil {
			return c, ds
		}
		if plain == nil {
			plainPath, plain = c, ds
		}
	}
	return plainPath, plain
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
