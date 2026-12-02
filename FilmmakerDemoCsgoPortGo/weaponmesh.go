package main

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"text/scanner"
)

type weaponAppearance struct {
	models map[int]string
}

// Read the target version's econ schema without extracting or modifying the game install.
func loadWeaponAppearance(cs2Dir string) (weaponAppearance, error) {
	csgo := filepath.Join(cs2Dir, "game", "csgo")
	contents, err := readItemsGame(csgo)
	if err != nil {
		return weaponAppearance{}, err
	}
	return parseWeaponAppearance(contents)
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
	reader := bytes.NewBuffer(tree)
	for {
		ext, err := reader.ReadString(0)
		if err != nil || ext == "\x00" {
			break
		}
		for {
			dir, err := reader.ReadString(0)
			if err != nil {
				return nil, err
			}
			if dir == "\x00" {
				break
			}
			for {
				name, err := reader.ReadString(0)
				if err != nil {
					return nil, err
				}
				if name == "\x00" {
					break
				}
				entry := reader.Next(18)
				if len(entry) != 18 || binary.LittleEndian.Uint16(entry[16:]) != 0xffff {
					return nil, fmt.Errorf("invalid CS2 VPK entry")
				}
				preload := reader.Next(int(binary.LittleEndian.Uint16(entry[4:])))
				if ext != "txt\x00" || dir != "scripts/items\x00" || name != "items_game\x00" {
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
