package main

import (
	"bufio"
	"bytes"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"io"
	"math"
	"os"
	"sort"
	"strings"

	"github.com/golang/snappy"
	"github.com/markus-wa/demoinfocs-golang/v5/pkg/demoinfocs/msg"
	"google.golang.org/protobuf/proto"
)

const (
	demIsCompressed = 0x40
	demFileHeader   = 1
	demFileInfo     = 2
	demStringTables = 6
	demSignonPacket = 8
	demFullPacket   = 13

	svcCreateStringTable = 44
	svcUpdateStringTable = 45
)

// A compressed frame states its own decoded size and snappy.Decode allocates that much before it
// reads any data, so a broken demo can ask for 4 GiB. Real frames are a few MiB.
const maxDecodedFrame = 256 << 20

func decodeFrame(dst, raw []byte) ([]byte, error) {
	n, err := snappy.DecodedLen(raw)
	if err != nil {
		return nil, err
	}
	if n > maxDecodedFrame {
		return nil, fmt.Errorf("decoded frame too large: %d", n)
	}
	return snappy.Decode(dst, raw)
}

type fastMetaResult struct {
	OK              bool        `json:"ok"`
	V               int         `json:"v"`
	Fast            bool        `json:"fast"`
	Format          string      `json:"format"`
	Map             string      `json:"map"`
	NetworkProtocol int         `json:"networkProtocol,omitempty"`
	BuildNum        int         `json:"buildNum,omitempty"`
	Compatibility   string      `json:"compatibility,omitempty"`
	DurationSecs    int         `json:"durationSeconds"`
	DurationTicks   int         `json:"durationTicks"`
	Players         []playerOut `json:"players"`
	Error           string      `json:"error,omitempty"`
}

func classifyProtocol(protocol int) string {
	if protocol <= 0 {
		return "unknown"
	}
	if protocol < 13948 {
		return "unsupported"
	}
	if protocol <= 14141 {
		return "upgrade"
	}
	if protocol < 14172 {
		return "check"
	}
	return "supported"
}

func readStreamVarint(r io.ByteReader) (uint64, error) {
	var v uint64
	for shift := uint(0); shift < 64; shift += 7 {
		b, err := r.ReadByte()
		if err != nil {
			return 0, err
		}
		v |= uint64(b&0x7F) << shift
		if b < 0x80 {
			return v, nil
		}
	}
	return 0, fmt.Errorf("varint overflow")
}

func readFileVarintAt(f *os.File, off *int64) (uint64, error) {
	var b [1]byte
	var v uint64
	for shift := uint(0); shift < 64; shift += 7 {
		if _, err := f.ReadAt(b[:], *off); err != nil {
			return 0, err
		}
		*off++
		v |= uint64(b[0]&0x7F) << shift
		if b[0] < 0x80 {
			return v, nil
		}
	}
	return 0, fmt.Errorf("varint overflow")
}

func decodeDemoFrameAt(f *os.File, off *int64) (baseCmd uint64, tick int32, payload []byte, err error) {
	cmd, err := readFileVarintAt(f, off)
	if err != nil {
		return 0, 0, nil, err
	}
	tickU, err := readFileVarintAt(f, off)
	if err != nil {
		return 0, 0, nil, err
	}
	size, err := readFileVarintAt(f, off)
	if err != nil {
		return 0, 0, nil, err
	}
	if size > 128<<20 {
		return 0, 0, nil, fmt.Errorf("frame too large: %d", size)
	}
	raw := make([]byte, size)
	if _, err := f.ReadAt(raw, *off); err != nil {
		return 0, 0, nil, err
	}
	*off += int64(size)
	if cmd&demIsCompressed != 0 {
		raw, err = decodeFrame(nil, raw)
		if err != nil {
			return 0, 0, nil, err
		}
	}
	return cmd &^ demIsCompressed, int32(tickU), raw, nil
}

func readCString(b []byte) string {
	if i := bytes.IndexByte(b, 0); i >= 0 {
		b = b[:i]
	}
	return strings.TrimSpace(string(b))
}

// parseFileHeaderRaw extracts map_name (5), network_protocol (2), build_num (13) from CDemoFileHeader.
func parseFileHeaderRaw(b []byte) (mapName string, protocol int, buildNum int) {
	pos := 0
	for pos < len(b) {
		tag, n := readSliceVarint(b, pos)
		if n <= 0 {
			break
		}
		pos += n
		field := tag >> 3
		wire := tag & 7
		switch wire {
		case 0:
			v, m := readSliceVarint(b, pos)
			if m <= 0 {
				return
			}
			pos += m
			switch field {
			case 2:
				protocol = int(v)
			case 13:
				buildNum = int(v)
			}
		case 1:
			pos += 8
		case 2:
			ln, m := readSliceVarint(b, pos)
			if m <= 0 || pos+m+int(ln) > len(b) {
				return
			}
			pos += m
			if field == 5 {
				mn := string(b[pos : pos+int(ln)])
				if i := lastSlash(mn); i >= 0 {
					mn = mn[i+1:]
				}
				mapName = mn
			}
			pos += int(ln)
		case 5:
			pos += 4
		default:
			return
		}
	}
	return
}

func readSliceVarint(b []byte, pos int) (uint64, int) {
	var v uint64
	start := pos
	for shift := uint(0); shift < 64; shift += 7 {
		if pos >= len(b) {
			return 0, 0
		}
		c := b[pos]
		pos++
		v |= uint64(c&0x7F) << shift
		if c < 0x80 {
			return v, pos - start
		}
	}
	return 0, 0
}

func collectUserInfoFromTables(tbls *msg.CDemoStringTables, seen map[uint64]playerOut) {
	if tbls == nil {
		return
	}
	for _, tab := range tbls.GetTables() {
		if tab.GetTableName() != "userinfo" {
			continue
		}
		for _, item := range tab.GetItems() {
			data := item.GetData()
			if len(data) == 0 {
				continue
			}
			var ui msg.CMsgPlayerInfo
			if err := proto.Unmarshal(data, &ui); err != nil {
				continue
			}
			xuid := ui.GetXuid()
			if xuid == 0 || ui.GetIshltv() || ui.GetFakeplayer() {
				continue
			}
			if xuid <= steamID64Base {
				continue
			}
			name := ui.GetName()
			if name == "" {
				name = "[unknown]"
			}
			seen[xuid] = playerOut{
				Name:      name,
				SteamID:   fmt.Sprintf("%d", xuid),
				AccountID: accountID(xuid),
				Team:      -1,
			}
		}
	}
}

// runFastMeta extracts map, protocol, duration, ticks, and connected player list in milliseconds
// without scanning or decompressing the demo body.
func runFastMeta(path string) {
	f, err := os.Open(path)
	if err != nil {
		fail("file not found")
		os.Exit(2)
	}
	defer f.Close()

	var head [16]byte
	if _, err := io.ReadFull(f, head[:]); err != nil {
		fail("failed to read demo header")
		os.Exit(1)
	}

	// CS:GO (Source 1) HL2DEMO header: 1072 bytes fixed layout.
	if string(head[:7]) == "HL2DEMO" {
		var csgo [1072]byte
		copy(csgo[:16], head[:])
		if _, err := io.ReadFull(f, csgo[16:]); err != nil {
			fail("truncated CS:GO demo header")
			os.Exit(1)
		}
		netProto := int(binary.LittleEndian.Uint32(csgo[12:16]))
		mapName := readCString(csgo[536:796])
		if i := lastSlash(mapName); i >= 0 {
			mapName = mapName[i+1:]
		}
		secs := 0
		ticks := int(binary.LittleEndian.Uint32(csgo[1060:1064]))
		pbFloat := binary.LittleEndian.Uint32(csgo[1056:1060])
		if pbFloat != 0 {
			f32 := math.Float32frombits(pbFloat)
			if f32 >= 0 && f32 < 1e7 {
				secs = int(f32)
			}
		}
		out := fastMetaResult{
			OK:              false,
			V:               schemaVersion,
			Fast:            true,
			Format:          "csgo",
			Map:             mapName,
			NetworkProtocol: netProto,
			Compatibility:   "csgo_port_required",
			DurationSecs:    secs,
			DurationTicks:   ticks,
			Players:         []playerOut{},
			Error:           "CS:GO demo requires porting to CS2 before Blender export.",
		}
		b, _ := json.Marshal(out)
		os.Stdout.Write(b)
		return
	}

	if string(head[:8]) != "PBDEMS2\x00" {
		fail("not a CS2 or CS:GO demo")
		os.Exit(1)
	}

	fileInfoOffset := int64(int32(binary.LittleEndian.Uint32(head[8:12])))
	st, err := f.Stat()
	if err != nil {
		fail(err.Error())
		os.Exit(1)
	}
	fileSize := st.Size()

	out := fastMetaResult{
		V:       schemaVersion,
		Fast:    true,
		Format:  "cs2",
		Players: []playerOut{},
	}

	// 1. Read DEM_FileHeader (first frame at offset 16).
	off := int64(16)
	if baseCmd, _, payload, err := decodeDemoFrameAt(f, &off); err == nil && baseCmd == demFileHeader {
		out.Map, out.NetworkProtocol, out.BuildNum = parseFileHeaderRaw(payload)
		out.Compatibility = classifyProtocol(out.NetworkProtocol)
	}

	// 2. Read DEM_FileInfo directly via header offset (O(1) seek!).
	if fileInfoOffset > 16 && fileInfoOffset < fileSize {
		infoOff := fileInfoOffset
		if baseCmd, _, payload, err := decodeDemoFrameAt(f, &infoOff); err == nil && baseCmd == demFileInfo {
			var fi msg.CDemoFileInfo
			if proto.Unmarshal(payload, &fi) == nil {
				if fi.PlaybackTime != nil && *fi.PlaybackTime >= 0 {
					out.DurationSecs = int(*fi.PlaybackTime)
				}
				if fi.PlaybackTicks != nil && *fi.PlaybackTicks > 0 {
					out.DurationTicks = int(*fi.PlaybackTicks)
				}
			}
		}
	}

	// 3. Scan only the start of the demo sequentially with a large buffer until we hit the first
	// DEM_FullPacket (or DEM_StringTables) that yields players. Usually within the first 2-15 MB,
	// avoiding reading the rest of a 300-500 MB file (sub-30ms even cold!).
	seen := map[uint64]playerOut{}
	if _, err := f.Seek(16, io.SeekStart); err == nil {
		br := bufio.NewReaderSize(f, 1<<20)
		var scratch []byte
		fullPacketsSeen := 0
		for {
			cmd, err := readStreamVarint(br)
			if err != nil {
				break
			}
			_, err = readStreamVarint(br)
			if err != nil {
				break
			}
			size, err := readStreamVarint(br)
			if err != nil || size > 128<<20 {
				break
			}
			baseCmd := cmd &^ demIsCompressed
			if baseCmd == demFullPacket || baseCmd == demStringTables {
				raw := make([]byte, size)
				if _, err := io.ReadFull(br, raw); err != nil {
					break
				}
				if cmd&demIsCompressed != 0 {
					dec, derr := decodeFrame(scratch, raw)
					if derr != nil {
						continue
					}
					scratch = dec
					raw = dec
				}
				if baseCmd == demFullPacket {
					var fp msg.CDemoFullPacket
					if proto.Unmarshal(raw, &fp) == nil {
						collectUserInfoFromTables(fp.GetStringTable(), seen)
					}
					fullPacketsSeen++
					// Once we have seen at least 2 full packets (or 1 full packet with >=10 players),
					// stop immediately without reading the rest of the demo.
					if len(seen) >= 10 || (fullPacketsSeen >= 2 && len(seen) > 0) {
						break
					}
				} else {
					var tbls msg.CDemoStringTables
					if proto.Unmarshal(raw, &tbls) == nil {
						collectUserInfoFromTables(&tbls, seen)
					}
					if len(seen) >= 10 {
						break
					}
				}
			} else {
				if _, err := br.Discard(int(size)); err != nil {
					break
				}
			}
		}
	}

	players := make([]playerOut, 0, len(seen))
	for _, pl := range seen {
		players = append(players, pl)
	}
	sort.Slice(players, func(i, j int) bool {
		return strings.ToLower(players[i].Name) < strings.ToLower(players[j].Name)
	})
	out.Players = players
	out.OK = out.Map != "" || len(players) > 0 || out.DurationTicks > 0

	b, err := json.Marshal(out)
	if err != nil {
		fail("encode: " + err.Error())
		os.Exit(1)
	}
	os.Stdout.Write(b)
}
