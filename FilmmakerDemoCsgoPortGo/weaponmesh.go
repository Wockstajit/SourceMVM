package main

import (
	"bufio"
	"bytes"
	"crypto/sha256"
	"encoding/binary"
	"encoding/gob"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"text/scanner"
)

const weaponAppearanceCacheVersion = 1

type weaponAppearanceCacheData struct {
	Version int
	Models  map[int]string
}

type weaponAppearance struct {
	models map[int]string
}

func weaponAppearanceCachePath(vpkPath string) string {
	st, err := os.Stat(vpkPath)
	if err != nil {
		return ""
	}
	absPath, err := filepath.Abs(vpkPath)
	if err != nil {
		absPath = vpkPath
	}
	key := fmt.Sprintf("weapon_v%d|%s|%d|%d", weaponAppearanceCacheVersion, absPath, st.Size(), st.ModTime().UnixNano())
	sum := sha256.Sum256([]byte(key))
	return filepath.Join(os.TempDir(), "source_mvm_csgoport_cache", fmt.Sprintf("weapon_%x.gob", sum[:12]))
}

func loadWeaponAppearanceCache(cachePath string) (weaponAppearance, bool) {
	if cachePath == "" {
		return weaponAppearance{}, false
	}
	f, err := os.Open(cachePath)
	if err != nil {
		return weaponAppearance{}, false
	}
	defer f.Close()
	var data weaponAppearanceCacheData
	if err := gob.NewDecoder(bufio.NewReaderSize(f, 32*1024)).Decode(&data); err != nil {
		return weaponAppearance{}, false
	}
	if data.Version != weaponAppearanceCacheVersion || len(data.Models) == 0 {
		return weaponAppearance{}, false
	}
	return weaponAppearance{models: data.Models}, true
}

func saveWeaponAppearanceCache(cachePath string, app weaponAppearance) {
	if cachePath == "" || len(app.models) == 0 {
		return
	}
	dir := filepath.Dir(cachePath)
	if err := os.MkdirAll(dir, 0755); err != nil {
		return
	}
	tmp, err := os.CreateTemp(dir, "weapon_*.tmp")
	if err != nil {
		return
	}
	tmpName := tmp.Name()
	bw := bufio.NewWriterSize(tmp, 32*1024)
	encErr := gob.NewEncoder(bw).Encode(&weaponAppearanceCacheData{
		Version: weaponAppearanceCacheVersion,
		Models:  app.models,
	})
	flushErr := bw.Flush()
	closeErr := tmp.Close()
	if encErr != nil || flushErr != nil || closeErr != nil {
		_ = os.Remove(tmpName)
		return
	}
	if err := os.Rename(tmpName, cachePath); err != nil {
		_ = os.Remove(cachePath)
		if err := os.Rename(tmpName, cachePath); err != nil {
			_ = os.Remove(tmpName)
		}
	}
}

// Read the target version's econ schema without extracting or modifying the game install.
func loadWeaponAppearance(cs2Dir string) (weaponAppearance, error) {
	csgo := filepath.Join(cs2Dir, "game", "csgo")
	cachePath := weaponAppearanceCachePath(filepath.Join(csgo, "pak01_dir.vpk"))
	if cached, ok := loadWeaponAppearanceCache(cachePath); ok {
		return cached, nil
	}
	contents, err := readItemsGame(csgo)
	if err != nil {
		return weaponAppearance{}, err
	}
	app, err := parseWeaponAppearance(contents)
	if err != nil {
		return weaponAppearance{}, err
	}
	saveWeaponAppearanceCache(cachePath, app)
	return app, nil
}

func readItemsGame(csgo string) ([]byte, error) {
	index, err := os.Open(filepath.Join(csgo, "pak01_dir.vpk"))
	if err != nil {
		return nil, err
	}
	defer index.Close()
	var header [7]uint32
	if err := binary.Read(index, binary.LittleEndian, &header); err != nil {
		return nil, err
	}
	if header[0] != 0x55aa1234 || header[1] != 2 || header[2] > 64<<20 {
		return nil, fmt.Errorf("invalid CS2 VPK directory")
	}
	tree := make([]byte, header[2])
	if _, err := io.ReadFull(index, tree); err != nil {
		return nil, err
	}
	pos := 0
	readCStr := func() ([]byte, error) {
		idx := bytes.IndexByte(tree[pos:], 0)
		if idx < 0 {
			return nil, io.EOF
		}
		s := tree[pos : pos+idx]
		pos += idx + 1
		return s, nil
	}
	for {
		ext, err := readCStr()
		if err != nil || len(ext) == 0 {
			break
		}
		isTxt := string(ext) == "txt"
		for {
			dir, err := readCStr()
			if err != nil {
				return nil, err
			}
			if len(dir) == 0 {
				break
			}
			isItemsDir := isTxt && string(dir) == "scripts/items"
			for {
				name, err := readCStr()
				if err != nil {
					return nil, err
				}
				if len(name) == 0 {
					break
				}
				if pos+18 > len(tree) {
					return nil, fmt.Errorf("invalid CS2 VPK entry")
				}
				entry := tree[pos : pos+18]
				pos += 18
				if binary.LittleEndian.Uint16(entry[16:]) != 0xffff {
					return nil, fmt.Errorf("invalid CS2 VPK entry")
				}
				preloadLen := int(binary.LittleEndian.Uint16(entry[4:]))
				if pos+preloadLen > len(tree) {
					return nil, fmt.Errorf("invalid CS2 VPK entry")
				}
				preload := tree[pos : pos+preloadLen]
				pos += preloadLen
				if !isItemsDir || string(name) != "items_game" {
					continue
				}
				archive := binary.LittleEndian.Uint16(entry[6:])
				offset := int64(binary.LittleEndian.Uint32(entry[8:]))
				length := binary.LittleEndian.Uint32(entry[12:])
				if length > 64<<20 {
					return nil, fmt.Errorf("invalid items_game size")
				}
				file := index
				if archive == 0x7fff {
					offset += 28 + int64(len(tree))
				} else {
					file, err = os.Open(filepath.Join(csgo, fmt.Sprintf("pak01_%03d.vpk", archive)))
					if err != nil {
						return nil, err
					}
					defer file.Close()
				}
				data := make([]byte, len(preload)+int(length))
				copy(data, preload)
				_, err = io.ReadFull(io.NewSectionReader(file, offset, int64(length)), data[len(preload):])
				return data, err
			}
		}
	}
	return nil, fmt.Errorf("items_game.txt is missing from the CS2 VPK")
}

func parseWeaponAppearance(data []byte) (weaponAppearance, error) {
	var scan scanner.Scanner
	scan.Init(bytes.NewReader(data))
	scan.Mode = scanner.ScanStrings | scanner.ScanIdents | scanner.ScanInts | scanner.ScanComments | scanner.SkipComments
	// Only braces, decimal IDs and fixed keys are used. Other quoted KV1 values
	// can contain Valve-specific escapes that do not follow Go's string syntax.
	scan.Error = func(*scanner.Scanner, string) {}
	appearance := weaponAppearance{models: make(map[int]string)}
	type modelEntry struct{ prefab, world, player string }
	items, prefabs := make(map[string]modelEntry), make(map[string]modelEntry)
	var readBlock func([]string) error
	readBlock = func(section []string) error {
		for token := scan.Scan(); token != scanner.EOF; token = scan.Scan() {
			if token == '}' {
				return nil
			}
			key := strings.Trim(scan.TokenText(), `"`)
			valueToken := scan.Scan()
			if valueToken == '{' {
				if err := readBlock(append(section, key)); err != nil {
					return err
				}
				continue
			}
			if valueToken == scanner.EOF {
				return io.ErrUnexpectedEOF
			}
			if len(section) != 3 || section[0] != "items_game" {
				continue
			}
			value := strings.Trim(scan.TokenText(), `"`)
			entries := items
			switch section[1] {
			case "prefabs":
				entries = prefabs
			case "items":
			default:
				continue
			}
			entry := entries[section[2]]
			switch key {
			case "prefab":
				entry.prefab = value
			case "model_world":
				entry.world = value
			case "model_player":
				entry.player = value
			default:
				continue
			}
			entries[section[2]] = entry
		}
		if len(section) != 0 {
			return io.ErrUnexpectedEOF
		}
		return nil
	}
	if err := readBlock(nil); err != nil {
		return weaponAppearance{}, err
	}
	var resolveModel func(modelEntry, int) string
	resolveModel = func(entry modelEntry, depth int) string {
		for _, model := range []string{entry.world, entry.player} {
			if strings.HasPrefix(model, "weapons/models/") && strings.HasSuffix(model, ".vmdl") {
				return model
			}
		}
		if depth < 8 {
			for _, name := range strings.Fields(entry.prefab) {
				if model := resolveModel(prefabs[name], depth+1); model != "" {
					return model
				}
			}
		}
		return ""
	}
	for key, entry := range items {
		id, err := strconv.Atoi(key)
		if model := resolveModel(entry, 0); err == nil && model != "" {
			appearance.models[id] = model
		}
	}
	if len(appearance.models) == 0 {
		return weaponAppearance{}, fmt.Errorf("no weapon models found in items_game.txt")
	}
	return appearance, nil
}

func recordedWeaponMesh(definition int, item weaponItem) uint64 {
	// In CS2 the stock AWP's olive factory material is on the modern mesh.
	// Its legacy mesh carries the unpainted substrate for legacy finishes.
	if definition == 9 && item.recordedPaintKit() == 0 {
		return 1
	}
	// These CS:GO firearm models expose body_hd at bit 0 and body_legacy
	// at bit 1 in CS2. A replay preserves the original geometry regardless
	// of the CS2 paint kit's preferred mesh.
	switch definition {
	case 1, 2, 3, 4, 30, 32, 36, 61, 63, 64, // pistols
		7, 8, 10, 13, 16, 39, 60, // rifles
		9, 11, 38, 40, // sniper rifles
		17, 19, 23, 24, 26, 33, 34, // SMGs
		25, 27, 29, 35, // shotguns
		14, 28: // machine guns
		return 1 << 1
	}
	// Knives, grenades, and equipment keep their single native body.
	return ^uint64(0)
}
