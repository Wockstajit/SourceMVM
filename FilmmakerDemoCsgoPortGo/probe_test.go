package main

import (
	"bytes"
	"os"
	"path/filepath"
	"reflect"
	"testing"
	"time"

	msg "github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs/msg"
	"google.golang.org/protobuf/proto"
)

func writeCandidate(t *testing.T, path, serverName string, size int64, age time.Duration) {
	t.Helper()
	var demo bytes.Buffer
	demo.WriteString("PBDEMS2\x00")
	demo.Write(make([]byte, 8))
	raw, err := proto.Marshal(&msg.CDemoFileHeader{DemoFileStamp: proto.String("PBDEMS2"),
		MapName: proto.String("de_dust2"), ServerName: proto.String(serverName)})
	if err != nil {
		t.Fatal(err)
	}
	appendDemoFrame(&demo, int32(msg.EDemoCommands_DEM_FileHeader), -1, raw, false)
	if err := os.MkdirAll(filepath.Dir(path), 0755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(path, demo.Bytes(), 0600); err != nil {
		t.Fatal(err)
	}
	if err := os.Truncate(path, size); err != nil {
		t.Fatal(err)
	}
	when := time.Now().Add(-age)
	if err := os.Chtimes(path, when, when); err != nil {
		t.Fatal(err)
	}
}

func TestDonorSearchLooksInSubfoldersAndSkipsConvertedDemos(t *testing.T) {
	const big = 2 << 20
	appData, user := t.TempDir(), t.TempDir()
	t.Setenv("APPDATA", appData)
	list := filepath.Join(appData, "HLAE", "filmmaker_demo_folders.txt")
	if err := os.MkdirAll(filepath.Dir(list), 0755); err != nil {
		t.Fatal(err)
	}
	// The nested folder is covered by its parent and must not be listed twice.
	if err := os.WriteFile(list, []byte(user+"\r\n"+filepath.Join(user, "matches")+"\r\n"), 0600); err != nil {
		t.Fatal(err)
	}
	newest := filepath.Join(user, "matches", "2026", "newest.dem")
	older := filepath.Join(user, "older.dem")
	writeCandidate(t, newest, "Valve CS2 server", big, time.Hour)
	writeCandidate(t, older, "Valve CS2 server", big, 2*time.Hour)
	writeCandidate(t, filepath.Join(user, "renamed.dem"), portServerName, big, 0)
	writeCandidate(t, filepath.Join(user, "small.dem"), "Valve CS2 server", 4096, 0)
	writeCandidate(t, filepath.Join(user, "repaired", "copy.dem"), "Valve CS2 server", big, 0)
	writeCandidate(t, filepath.Join(user, "project", "keyframed.dem"), "Valve CS2 server", big, 0)
	if err := os.WriteFile(filepath.Join(user, "csgo.dem"), append([]byte("HL2DEMO\x00"), make([]byte, big)...), 0600); err != nil {
		t.Fatal(err)
	}

	if got, want := donorCandidatePaths(""), []string{newest, older}; !reflect.DeepEqual(got, want) {
		t.Fatalf("donor candidates = %q, want %q", got, want)
	}
}

func TestOutermostDirsKeepsSiblingsWithACommonPrefix(t *testing.T) {
	got := outermostDirs([]string{`F:\Steam\csgo\replays`, `F:\Steam\csgo`, `F:\Steam\csgo2`, `f:\steam\CSGO\`})
	if want := []string{`F:\Steam\csgo`, `F:\Steam\csgo2`}; !reflect.DeepEqual(got, want) {
		t.Fatalf("outermost = %q, want %q", got, want)
	}
}
