package main

import (
	"bytes"
	"encoding/json"
	"math"
	"math/rand"
	"os"
	"path/filepath"
	"testing"
	"time"

	"github.com/golang/geo/r3"
	msg "github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs/msg"
	"google.golang.org/protobuf/proto"
)

func TestBloodCollisionGridMatchesBruteForce(t *testing.T) {
	rng := rand.New(rand.NewSource(42))
	var verts []r3.Vector
	var indices []uint32
	for i := 0; i < 400; i++ {
		cx := (rng.Float64() - 0.5) * 2048
		cy := (rng.Float64() - 0.5) * 2048
		cz := (rng.Float64() - 0.5) * 512
		base := uint32(len(verts))
		verts = append(verts,
			r3.Vector{X: cx, Y: cy, Z: cz},
			r3.Vector{X: cx + rng.Float64()*200 - 100, Y: cy + rng.Float64()*200 - 100, Z: cz + rng.Float64()*120},
			r3.Vector{X: cx + rng.Float64()*200 - 100, Y: cy + rng.Float64()*200 - 100, Z: cz + rng.Float64()*120},
		)
		indices = append(indices, base, base+1, base+2)
	}
	sin, cos := math.Sincos(37.0 * math.Pi / 180)
	brute := &bloodCollision{
		vertices: verts,
		indices:  indices,
		offset:   r3.Vector{X: 12.5, Y: -34.25, Z: 8.0},
		sin:      sin,
		cos:      cos,
	}
	gridded := &bloodCollision{
		vertices: verts,
		indices:  indices,
		offset:   brute.offset,
		sin:      sin,
		cos:      cos,
		grid:     buildBloodGrid(verts, indices),
	}

	hits := 0
	for i := 0; i < 300; i++ {
		eff := impactEffect{
			origin: [3]float32{
				float32((rng.Float64() - 0.5) * 2048),
				float32((rng.Float64() - 0.5) * 2048),
				float32((rng.Float64() - 0.5) * 512),
			},
			normal: [3]float32{
				float32(rng.Float64()*2 - 1),
				float32(rng.Float64()*2 - 1),
				float32(rng.Float64()*2 - 1),
			},
		}
		a := brute.decal(eff)
		b := gridded.decal(eff)
		if a != nil {
			hits++
		}
		if !proto.Equal(a, b) {
			t.Fatalf("ray %d mismatch:\nbrute: %v\ngrid:  %v", i, a, b)
		}
	}
	if hits == 0 {
		t.Fatal("expected at least some ray hits in synthetic mesh")
	}
}

func TestMarshalProbeOutputRoundTrip(t *testing.T) {
	in := probeOutput{
		Map:             `de_cache"test`,
		DurationSeconds: 185,
		Ticks:           11840,
		TickRate:        64.5,
		Rounds:          12,
		Bounds: probeBounds{
			MinX: -1234.5, MaxX: 2345.25,
			MinY: -500, MaxY: 1000.125,
			MinZ: -64, MaxZ: 512.75,
		},
		Feet: [][3]float32{
			{1.5, -2.25, 3.0},
			{100.125, 200.5, -300.75},
		},
	}
	raw, err := marshalProbeOutput(in)
	if err != nil {
		t.Fatal(err)
	}
	var out probeOutput
	if err := json.Unmarshal(raw, &out); err != nil {
		t.Fatalf("unmarshal failed: %v\nraw=%s", err, string(raw))
	}
	if out.Map != in.Map || out.DurationSeconds != in.DurationSeconds || out.Ticks != in.Ticks ||
		out.TickRate != in.TickRate || out.Rounds != in.Rounds || out.Bounds != in.Bounds ||
		len(out.Feet) != len(in.Feet) || out.Feet[0] != in.Feet[0] || out.Feet[1] != in.Feet[1] {
		t.Fatalf("round-trip mismatch:\ngot:  %+v\nwant: %+v", out, in)
	}
}

func TestReadDemoFileHeader(t *testing.T) {
	var demo bytes.Buffer
	demo.WriteString("PBDEMS2\x00")
	demo.Write(make([]byte, 8))
	raw, err := proto.Marshal(&msg.CDemoFileHeader{
		DemoFileStamp: proto.String("PBDEMS2"),
		MapName:       proto.String("de_mirage"),
		Addons:        proto.String("3070244462"),
	})
	if err != nil {
		t.Fatal(err)
	}
	appendDemoFrame(&demo, int32(msg.EDemoCommands_DEM_FileHeader), -1, raw, true)
	path := filepath.Join(t.TempDir(), "smoke.dem")
	if err := os.WriteFile(path, demo.Bytes(), 0600); err != nil {
		t.Fatal(err)
	}
	fh, err := readDemoFileHeader(path)
	if err != nil {
		t.Fatal(err)
	}
	if fh.GetMapName() != "de_mirage" || fh.GetAddons() != "3070244462" {
		t.Fatalf("got map=%q addons=%q", fh.GetMapName(), fh.GetAddons())
	}
}

func TestAG2CacheRoundTrip(t *testing.T) {
	cachePath := filepath.Join(t.TempDir(), "ag2_test.gob")
	orig := &ag2MotionBank{
		graphDefAG2:    123456789,
		primaryGraphID: 987654321,
		slots:          [][]byte{{1, 2, 3}, {4, 5, 6, 7}},
		slotByTopo:     map[string]uint32{string([]byte{1, 2, 3}): 0, string([]byte{4, 5, 6, 7}): 1},
		clips: map[ag2ClipKey][]ag2Frame{
			{wepCat: "rifle", moveState: "run_fwd"}: {
				{slotIdx: 0, dyn: []byte{1, 0, 0, 0, 9}},
				{slotIdx: 1, dyn: []byte{2, 0, 0, 0, 8}},
			},
		},
	}
	saveAG2Cache(cachePath, orig)
	loaded := loadAG2Cache(cachePath)
	if loaded == nil {
		t.Fatal("loadAG2Cache returned nil")
	}
	if loaded.graphDefAG2 != orig.graphDefAG2 || loaded.primaryGraphID != orig.primaryGraphID ||
		len(loaded.slots) != len(orig.slots) || len(loaded.clips) != len(orig.clips) {
		t.Fatalf("cache mismatch: %+v vs %+v", loaded, orig)
	}
	gotFrames := loaded.clips[ag2ClipKey{wepCat: "rifle", moveState: "run_fwd"}]
	if len(gotFrames) != 2 || gotFrames[1].slotIdx != 1 || !bytes.Equal(gotFrames[1].dyn, []byte{2, 0, 0, 0, 8}) {
		t.Fatalf("frames mismatch: %+v", gotFrames)
	}
}

func TestPerfRealDonorTiming(t *testing.T) {
	if os.Getenv("CSGOPORT_BENCH") == "" {
		t.Skip("set CSGOPORT_BENCH=1 to run real-donor timing check")
	}
	cs2Dir := `F:\SteamLibrary\steamapps\common\Counter-Strike Global Offensive`
	donorPath := filepath.Join(cs2Dir, "game", "csgo", "PlayApex_upgraded.dem")
	if _, err := os.Stat(donorPath); err != nil {
		t.Skipf("donor not present: %v", err)
	}

	// 1. loadDonorSchema
	t0 := time.Now()
	ds, err := loadDonorSchema(donorPath)
	dSchema := time.Since(t0)
	if err != nil {
		t.Fatalf("loadDonorSchema: %v", err)
	}
	t.Logf("loadDonorSchema: %v (classes=%d baselines=%d effects=%d world=%v skybox=%v startTick=%d)",
		dSchema, len(ds.classIDByName), len(ds.finalBaselines), len(ds.effectNames),
		ds.worldSpawnGroup != nil, ds.skyboxSpawnGroup != nil, ds.startServerTick)

	// 2. readDemoFileHeader
	t0 = time.Now()
	fh, err := readDemoFileHeader(donorPath)
	dHdr := time.Since(t0)
	if err != nil {
		t.Fatalf("readDemoFileHeader: %v", err)
	}
	t.Logf("readDemoFileHeader: %v (map=%q)", dHdr, fh.GetMapName())

	// 3. extractDonorAG2Bank cold vs warm
	if cp := ag2CacheFilePath(donorPath); cp != "" {
		_ = os.Remove(cp)
	}
	t0 = time.Now()
	bankCold := extractDonorAG2Bank(donorPath)
	dAG2Cold := time.Since(t0)
	t0 = time.Now()
	bankWarm := extractDonorAG2Bank(donorPath)
	dAG2Warm := time.Since(t0)
	t.Logf("extractDonorAG2Bank: cold=%v warm=%v (slots=%d clips=%d)",
		dAG2Cold, dAG2Warm, len(bankWarm.slots), len(bankWarm.clips))
	if len(bankCold.slots) != len(bankWarm.slots) || len(bankCold.clips) != len(bankWarm.clips) {
		t.Fatalf("AG2 cold/warm mismatch: (%d,%d) vs (%d,%d)",
			len(bankCold.slots), len(bankCold.clips), len(bankWarm.slots), len(bankWarm.clips))
	}

	// 4. loadWeaponAppearance cold vs warm
	vpkPath := filepath.Join(cs2Dir, "game", "csgo", "pak01_dir.vpk")
	if cp := weaponAppearanceCachePath(vpkPath); cp != "" {
		_ = os.Remove(cp)
	}
	t0 = time.Now()
	appCold, err := loadWeaponAppearance(cs2Dir)
	dWepCold := time.Since(t0)
	if err != nil {
		t.Fatalf("loadWeaponAppearance cold: %v", err)
	}
	t0 = time.Now()
	appWarm, err := loadWeaponAppearance(cs2Dir)
	dWepWarm := time.Since(t0)
	if err != nil {
		t.Fatalf("loadWeaponAppearance warm: %v", err)
	}
	t.Logf("loadWeaponAppearance: cold=%v warm=%v (models=%d)", dWepCold, dWepWarm, len(appWarm.models))
	if len(appCold.models) != len(appWarm.models) {
		t.Fatalf("weaponAppearance cold/warm mismatch: %d vs %d", len(appCold.models), len(appWarm.models))
	}
}
