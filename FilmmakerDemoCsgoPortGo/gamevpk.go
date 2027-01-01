package main

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"io"
	"os"
	"path/filepath"
)

// Read-only access to files in the installed game's pak01 archive.
type gameVPK struct {
	folder  string
	base    int64 // start of the data stored inside the directory file
	entries map[string]vpkEntry
}

type vpkEntry struct {
	archive        uint16
	offset, length uint32
	preload        []byte
}

// openGameVPK lists the files that keep accepts by folder and extension.
func openGameVPK(folder string, keep func(dir, ext string) bool) (*gameVPK, error) {
	index, err := os.Open(filepath.Join(folder, "pak01_dir.vpk"))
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
	vpk := &gameVPK{folder: folder, base: 28 + int64(len(tree)), entries: make(map[string]vpkEntry)}
	damaged := fmt.Errorf("invalid CS2 VPK entry")
	next := func() (string, error) {
		end := bytes.IndexByte(tree, 0)
		if end < 0 {
			return "", damaged
		}
		text := string(tree[:end])
		tree = tree[end+1:]
		return text, nil
	}
	for {
		ext, err := next()
		if err != nil || ext == "" {
			return vpk, err
		}
		for {
			dir, err := next()
			if err != nil {
				return nil, err
			}
			if dir == "" {
				break
			}
			wanted := keep(dir, ext)
			for {
				end := bytes.IndexByte(tree, 0)
				if end < 0 {
					return nil, damaged
				}
				name := tree[:end]
				tree = tree[end+1:]
				if len(name) == 0 {
					break
				}
				if len(tree) < 18 || binary.LittleEndian.Uint16(tree[16:]) != 0xffff {
					return nil, damaged
				}
				entry := vpkEntry{
					archive: binary.LittleEndian.Uint16(tree[6:]),
					offset:  binary.LittleEndian.Uint32(tree[8:]),
					length:  binary.LittleEndian.Uint32(tree[12:]),
				}
				size := 18 + int(binary.LittleEndian.Uint16(tree[4:]))
				if len(tree) < size {
					return nil, damaged
				}
				entry.preload = tree[18:size]
				tree = tree[size:]
				if wanted {
					vpk.entries[dir+"/"+string(name)+"."+ext] = entry
				}
			}
		}
	}
}

func (v *gameVPK) read(path string) ([]byte, error) {
	entry, ok := v.entries[path]
	if !ok {
		return nil, fmt.Errorf("%s is missing from the CS2 VPK", path)
	}
	if entry.length > 64<<20 {
		return nil, fmt.Errorf("%s is too large", path)
	}
	name, offset := fmt.Sprintf("pak01_%03d.vpk", entry.archive), int64(entry.offset)
	if entry.archive == 0x7fff {
		name, offset = "pak01_dir.vpk", offset+v.base
	}
	file, err := os.Open(filepath.Join(v.folder, name))
	if err != nil {
		return nil, err
	}
	defer file.Close()
	data := make([]byte, len(entry.preload)+int(entry.length))
	copy(data, entry.preload)
	_, err = io.ReadFull(io.NewSectionReader(file, offset, int64(entry.length)), data[len(entry.preload):])
	return data, err
}
