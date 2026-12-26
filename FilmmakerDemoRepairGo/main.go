// FilmmakerDemoRepair - strip the legacy net message that breaks CS2 demo playback after the
// 2026-07-20 update.
//
// THE BUG (Valve's, not ours): CS2 build 14172 no longer accepts entity message type 138
// (CEntityMessageRemoveAllDecals). Any demo recorded before the update that contains one makes
// the client's netmessage reader desync the moment it hits it:
//
//	Netchan 'DEMO' closed unexpectedly: Unknown message type 138
//	Netchan 'DEMO' closed unexpectedly: Error parsing message type 9 (CNETMsg_SpawnGroup_ManifestUpdate)
//	Disconnect reason: NETWORK_DISCONNECT_MESSAGE_PARSE_ERROR
//
// Everything after the bad message decodes as garbage, so the tail of that log is noise -- the
// first "Unknown message type 138" is the real event. This reproduces on a clean client with no
// mods, which is how we know it is not an AfxHookSource2 problem.
//
// THE FIX: walk the demo container, and inside each packet frame drop only those type-138
// messages whose payload is a well-formed protobuf (the fail-closed guard). Every other byte of
// the file is copied through untouched, and kept messages are copied as verbatim BIT SPANS so
// nothing is re-encoded. Output is a separate file; the input is never modified.
//
// Usage:
//
//	FilmmakerDemoRepair -in <demo.dem> -out <repaired.dem>
//	FilmmakerDemoRepair -in <demo.dem> -check          (report only, writes nothing)
//
// Always prints a single JSON object on stdout so the C++ caller can parse the result, and
// returns non-zero on failure.
//
// Standalone by design: its own module, its own binary, no dependency on FilmmakerDemoInfo.
package main

import (
	"bufio"
	"encoding/binary"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"os"
	"runtime"
	"runtime/debug"
	"sync"

	"github.com/golang/snappy"
)

// Demo command ids (EDemoCommands). Only the packet-bearing ones matter here.
const (
	demSignonPacket = 8
	demPacket       = 7
	demFullPacket   = 13

	demIsCompressed = 64
)

// The offending entity message id.
const legacyRemoveAllDecals = 138

// Protobuf field numbers: CDemoPacket.data = 3, CDemoFullPacket.packet = 2.
const (
	fieldDemoPacketData   = 3
	fieldFullPacketPacket = 2
)

var demoMagic = []byte("PBDEMS2\x00")

type result struct {
	OK            bool   `json:"ok"`
	Error         string `json:"error,omitempty"`
	Input         string `json:"input"`
	Output        string `json:"output,omitempty"`
	NeededRepair  bool   `json:"neededRepair"`
	MessagesFound int    `json:"messagesFound"`
	FramesTouched int    `json:"framesTouched"`
	FramesTotal   int    `json:"framesTotal"`
	BytesIn       int    `json:"bytesIn"`
	BytesOut      int    `json:"bytesOut"`
}

func defaultRepairWorkers() int {
	w := runtime.GOMAXPROCS(0) / 2
	if w < 1 {
		w = 1
	}
	if w > 4 {
		w = 4
	}
	return w
}

const maxDecodedFrameBytes = 256 << 20

func main() {
	debug.SetGCPercent(400)
	debug.SetMemoryLimit(2 << 30)
	inPath := flag.String("in", "", "path to the source .dem")
	outPath := flag.String("out", "", "path to write the repaired .dem")
	check := flag.Bool("check", false, "only report whether a repair is needed")
	flag.Parse()

	res := result{Input: *inPath}
	if *inPath == "" || (!*check && *outPath == "") {
		res.Error = "usage: -in <demo.dem> (-out <repaired.dem> | -check)"
		emit(res, 2)
	}

	data, err := os.ReadFile(*inPath)
	if err != nil {
		res.Error = err.Error()
		emit(res, 1)
	}
	res.BytesIn = len(data)

	var stats stats
	if *check {
		_, stats, err = repair(data, true)
	} else {
		var bytesOut int
		bytesOut, stats, err = repairToFile(data, *outPath, defaultRepairWorkers())
		if err == nil && stats.messages > 0 {
			res.Output = *outPath
			res.BytesOut = bytesOut
		}
	}
	if err != nil {
		res.Error = err.Error()
		emit(res, 1)
	}
	res.MessagesFound = stats.messages
	res.FramesTouched = stats.framesTouched
	res.FramesTotal = stats.framesTotal
	res.NeededRepair = stats.messages > 0
	res.OK = true
	emit(res, 0)
}

func emit(r result, code int) {
	b, _ := json.Marshal(r)
	fmt.Println(string(b))
	os.Exit(code)
}

type stats struct {
	messages      int
	framesTouched int
	framesTotal   int
}

type frameSpan struct {
	start        int
	end          int
	payloadStart int
	cmd          uint64
	tick         uint64
}

type frameEdit struct {
	index    int
	messages int
	encoded  []byte // full rewritten frame (cmd + tick + size + payload), nil when checkOnly
}

func repair(data []byte, checkOnly bool) ([]byte, stats, error) {
	return repairWithWorkers(data, checkOnly, defaultRepairWorkers())
}

func repairWithWorkers(data []byte, checkOnly bool, workers int) ([]byte, stats, error) {
	var st stats
	if len(data) < len(demoMagic)+8 {
		return nil, st, errors.New("file too small to be a CS2 demo")
	}
	if string(data[:len(demoMagic)]) != string(demoMagic) {
		return nil, st, errors.New("not a PBDEMS2 demo (wrong magic)")
	}

	// Pass 1: index all container frame spans in one fast linear pass.
	headerLen := len(demoMagic) + 8
	frames := make([]frameSpan, 0, max(64, len(data)/2048))
	packetIdxs := make([]int, 0, max(64, len(data)/2048))

	pos := headerLen
	for pos < len(data) {
		frameStart := pos
		cmd, n, err := readUvarint(data, pos)
		if err != nil {
			break // trailing garbage / clean EOF
		}
		pos = n
		tick, n, err := readUvarint(data, pos)
		if err != nil {
			break
		}
		pos = n
		size, n, err := readUvarint(data, pos)
		if err != nil {
			break
		}
		pos = n
		if uint64(len(data)-pos) < size {
			break
		}
		payloadStart := pos
		pos += int(size)

		idx := len(frames)
		frames = append(frames, frameSpan{
			start:        frameStart,
			end:          pos,
			payloadStart: payloadStart,
			cmd:          cmd,
			tick:         tick,
		})
		baseCmd := cmd &^ demIsCompressed
		if baseCmd == demPacket || baseCmd == demSignonPacket || baseCmd == demFullPacket {
			packetIdxs = append(packetIdxs, idx)
		}
	}
	st.framesTotal = len(frames)
	if len(packetIdxs) == 0 {
		return nil, st, nil
	}

	// Pass 2: decompress & inspect packet-bearing frames in parallel with per-worker scratch buffers.
	if workers < 1 {
		workers = 1
	}
	if workers > len(packetIdxs) {
		workers = len(packetIdxs)
	}

	perWorkerEdits := make([][]frameEdit, workers)
	var wg sync.WaitGroup
	wg.Add(workers)
	for w := 0; w < workers; w++ {
		start := w * len(packetIdxs) / workers
		end := (w + 1) * len(packetIdxs) / workers
		go func(workerID, lo, hi int) {
			defer wg.Done()
			var decBuf []byte
			var encBuf []byte
			var edits []frameEdit
			for _, fIdx := range packetIdxs[lo:hi] {
				f := frames[fIdx]
				payload := data[f.payloadStart:f.end]
				compressed := f.cmd&demIsCompressed != 0
				baseCmd := f.cmd &^ demIsCompressed

				raw := payload
				if compressed {
					if dl, derr := snappy.DecodedLen(payload); derr != nil || dl < 0 || dl > maxDecodedFrameBytes {
						continue // corrupt or oversized snappy block -> leave it alone
					}
					dec, err := snappy.Decode(decBuf, payload)
					if err != nil {
						continue // can't read it -> leave it alone
					}
					decBuf = dec
					raw = dec
				}

				newRaw, found, err := stripFromFrame(raw, baseCmd)
				if err != nil || found == 0 {
					continue
				}
				edit := frameEdit{index: fIdx, messages: found}
				if !checkOnly {
					newPayload := newRaw
					if compressed {
						encBuf = snappy.Encode(encBuf, newRaw)
						newPayload = encBuf
					}
					frameBytes := make([]byte, 0, len(newPayload)+30)
					frameBytes = appendUvarint(frameBytes, f.cmd)
					frameBytes = appendUvarint(frameBytes, f.tick)
					frameBytes = appendUvarint(frameBytes, uint64(len(newPayload)))
					frameBytes = append(frameBytes, newPayload...)
					edit.encoded = frameBytes
				}
				edits = append(edits, edit)
			}
			perWorkerEdits[workerID] = edits
		}(w, start, end)
	}
	wg.Wait()

	// Collect ordered edits (workers processed disjoint contiguous ranges of packetIdxs).
	totalEdits := 0
	for _, list := range perWorkerEdits {
		totalEdits += len(list)
		for _, e := range list {
			st.messages += e.messages
		}
	}
	st.framesTouched = totalEdits
	if st.messages == 0 || checkOnly {
		return nil, st, nil
	}

	allEdits := make([]frameEdit, 0, totalEdits)
	for _, list := range perWorkerEdits {
		allEdits = append(allEdits, list...)
	}

	// Pass 3: assemble output copying untouched contiguous byte runs verbatim and remapping
	// the two absolute header offsets (fileinfo / spawngroups).
	origFileInfo := int(int32(binary.LittleEndian.Uint32(data[len(demoMagic):])))
	origSpawnGroups := int(int32(binary.LittleEndian.Uint32(data[len(demoMagic)+4:])))
	newFileInfo, newSpawnGroups := origFileInfo, origSpawnGroups

	out := make([]byte, 0, len(data))
	out = append(out, data[:headerLen]...)

	editCursor := 0
	copyStart := headerLen
	flushRun := func(runEnd int) {
		if runEnd > copyStart {
			out = append(out, data[copyStart:runEnd]...)
		}
		copyStart = runEnd
	}

	for i, f := range frames {
		// Current output offset for frameStart = len(out) + (f.start - copyStart).
		outPos := len(out) + (f.start - copyStart)
		if f.start == origFileInfo {
			newFileInfo = outPos
		}
		if f.start == origSpawnGroups {
			newSpawnGroups = outPos
		}

		if editCursor < len(allEdits) && allEdits[editCursor].index == i {
			flushRun(f.start)
			out = append(out, allEdits[editCursor].encoded...)
			copyStart = f.end
			editCursor++
		}
	}
	// Copy any remaining frames after the last edited frame.
	if len(frames) > 0 {
		flushRun(frames[len(frames)-1].end)
	}

	binary.LittleEndian.PutUint32(out[len(demoMagic):], uint32(int32(newFileInfo)))
	binary.LittleEndian.PutUint32(out[len(demoMagic)+4:], uint32(int32(newSpawnGroups)))
	return out, st, nil
}

// repairToFile runs the same parallel pass as repairWithWorkers, but streams the repaired output
// directly to disk with a 4 MiB buffered writer instead of allocating a second full-demo slice in RAM.
func repairToFile(data []byte, outPath string, workers int) (int, stats, error) {
	var st stats
	if len(data) < len(demoMagic)+8 {
		return 0, st, errors.New("file too small to be a CS2 demo")
	}
	if string(data[:len(demoMagic)]) != string(demoMagic) {
		return 0, st, errors.New("not a PBDEMS2 demo (wrong magic)")
	}

	headerLen := len(demoMagic) + 8
	frames := make([]frameSpan, 0, max(64, len(data)/2048))
	packetIdxs := make([]int, 0, max(64, len(data)/2048))

	pos := headerLen
	for pos < len(data) {
		frameStart := pos
		cmd, n, err := readUvarint(data, pos)
		if err != nil {
			break
		}
		pos = n
		tick, n, err := readUvarint(data, pos)
		if err != nil {
			break
		}
		pos = n
		size, n, err := readUvarint(data, pos)
		if err != nil {
			break
		}
		pos = n
		if uint64(len(data)-pos) < size {
			break
		}
		payloadStart := pos
		pos += int(size)

		idx := len(frames)
		frames = append(frames, frameSpan{
			start:        frameStart,
			end:          pos,
			payloadStart: payloadStart,
			cmd:          cmd,
			tick:         tick,
		})
		baseCmd := cmd &^ demIsCompressed
		if baseCmd == demPacket || baseCmd == demSignonPacket || baseCmd == demFullPacket {
			packetIdxs = append(packetIdxs, idx)
		}
	}
	st.framesTotal = len(frames)
	if len(packetIdxs) == 0 {
		return 0, st, nil
	}

	if workers < 1 {
		workers = 1
	}
	if workers > len(packetIdxs) {
		workers = len(packetIdxs)
	}

	perWorkerEdits := make([][]frameEdit, workers)
	var wg sync.WaitGroup
	wg.Add(workers)
	for w := 0; w < workers; w++ {
		start := w * len(packetIdxs) / workers
		end := (w + 1) * len(packetIdxs) / workers
		go func(workerID, lo, hi int) {
			defer wg.Done()
			var decBuf []byte
			var encBuf []byte
			var edits []frameEdit
			for _, fIdx := range packetIdxs[lo:hi] {
				f := frames[fIdx]
				payload := data[f.payloadStart:f.end]
				compressed := f.cmd&demIsCompressed != 0
				baseCmd := f.cmd &^ demIsCompressed

				raw := payload
				if compressed {
					if dl, derr := snappy.DecodedLen(payload); derr != nil || dl < 0 || dl > maxDecodedFrameBytes {
						continue
					}
					dec, err := snappy.Decode(decBuf, payload)
					if err != nil {
						continue
					}
					decBuf = dec
					raw = dec
				}

				newRaw, found, err := stripFromFrame(raw, baseCmd)
				if err != nil || found == 0 {
					continue
				}
				newPayload := newRaw
				if compressed {
					encBuf = snappy.Encode(encBuf, newRaw)
					newPayload = encBuf
				}
				frameBytes := make([]byte, 0, len(newPayload)+30)
				frameBytes = appendUvarint(frameBytes, f.cmd)
				frameBytes = appendUvarint(frameBytes, f.tick)
				frameBytes = appendUvarint(frameBytes, uint64(len(newPayload)))
				frameBytes = append(frameBytes, newPayload...)
				edits = append(edits, frameEdit{index: fIdx, messages: found, encoded: frameBytes})
			}
			perWorkerEdits[workerID] = edits
		}(w, start, end)
	}
	wg.Wait()

	totalEdits := 0
	for _, list := range perWorkerEdits {
		totalEdits += len(list)
		for _, e := range list {
			st.messages += e.messages
		}
	}
	st.framesTouched = totalEdits
	if st.messages == 0 {
		return 0, st, nil
	}

	allEdits := make([]frameEdit, 0, totalEdits)
	for _, list := range perWorkerEdits {
		allEdits = append(allEdits, list...)
	}

	origFileInfo := int(int32(binary.LittleEndian.Uint32(data[len(demoMagic):])))
	origSpawnGroups := int(int32(binary.LittleEndian.Uint32(data[len(demoMagic)+4:])))
	newFileInfo, newSpawnGroups := origFileInfo, origSpawnGroups

	f, err := os.Create(outPath)
	if err != nil {
		return 0, st, err
	}
	bw := bufio.NewWriterSize(f, 4<<20)
	written := 0
	writeChunk := func(b []byte) error {
		n, werr := bw.Write(b)
		written += n
		return werr
	}
	if err := writeChunk(data[:headerLen]); err != nil {
		f.Close()
		os.Remove(outPath)
		return 0, st, err
	}

	editCursor := 0
	copyStart := headerLen
	flushRun := func(runEnd int) error {
		if runEnd > copyStart {
			if err := writeChunk(data[copyStart:runEnd]); err != nil {
				return err
			}
		}
		copyStart = runEnd
		return nil
	}

	for i, fr := range frames {
		outPos := written + (fr.start - copyStart)
		if fr.start == origFileInfo {
			newFileInfo = outPos
		}
		if fr.start == origSpawnGroups {
			newSpawnGroups = outPos
		}
		if editCursor < len(allEdits) && allEdits[editCursor].index == i {
			if err := flushRun(fr.start); err != nil {
				f.Close()
				os.Remove(outPath)
				return 0, st, err
			}
			if err := writeChunk(allEdits[editCursor].encoded); err != nil {
				f.Close()
				os.Remove(outPath)
				return 0, st, err
			}
			copyStart = fr.end
			editCursor++
		}
	}
	if len(frames) > 0 {
		if err := flushRun(frames[len(frames)-1].end); err != nil {
			f.Close()
			os.Remove(outPath)
			return 0, st, err
		}
	}
	if err := bw.Flush(); err != nil {
		f.Close()
		os.Remove(outPath)
		return 0, st, err
	}
	var hdrPatch [8]byte
	binary.LittleEndian.PutUint32(hdrPatch[0:4], uint32(int32(newFileInfo)))
	binary.LittleEndian.PutUint32(hdrPatch[4:8], uint32(int32(newSpawnGroups)))
	if _, err := f.Seek(int64(len(demoMagic)), io.SeekStart); err != nil {
		f.Close()
		os.Remove(outPath)
		return 0, st, err
	}
	if _, err := f.Write(hdrPatch[:]); err != nil {
		f.Close()
		os.Remove(outPath)
		return 0, st, err
	}
	if err := f.Close(); err != nil {
		os.Remove(outPath)
		return 0, st, err
	}
	return written, st, nil
}

// stripFromFrame rewrites one decompressed frame payload, returning the new bytes and how many
// messages were dropped.
func stripFromFrame(raw []byte, baseCmd uint64) ([]byte, int, error) {
	fields, err := parseFields(raw)
	if err != nil {
		return nil, 0, err
	}

	if baseCmd == demFullPacket {
		// CDemoFullPacket.packet (field 2) wraps a CDemoPacket.
		for _, f := range fields {
			if f.num != fieldFullPacketPacket || f.wire != wireBytes {
				continue
			}
			inner, found, err := stripFromFrame(f.val, demPacket)
			if err != nil || found == 0 {
				return nil, 0, err
			}
			return replaceBytesField(fields, fieldFullPacketPacket, inner), found, nil
		}
		return nil, 0, nil
	}

	// CDemoPacket.data (field 3) is the netmessage bitstream.
	for _, f := range fields {
		if f.num != fieldDemoPacketData || f.wire != wireBytes {
			continue
		}
		newData, found := stripMessages(f.val)
		if found == 0 {
			return nil, 0, nil
		}
		return replaceBytesField(fields, fieldDemoPacketData, newData), found, nil
	}
	return nil, 0, nil
}

// stripMessages walks the unaligned netmessage bitstream. It fast-scans without allocating a
// bitWriter until a well-formed type-138 message is actually seen (99.98% of frames have none).
func stripMessages(data []byte) ([]byte, int) {
	r := newBitReader(data)
	var w *bitWriter
	dropped := 0

	for {
		msgStart := r.pos
		msgType, ok := r.readUBitVar()
		if !ok {
			break
		}
		size, ok := r.readVarUInt32()
		if !ok {
			break
		}
		payloadStart := r.pos
		if r.bitsLeft() < int(size)*8 {
			// Truncated tail: copy the remainder verbatim and stop.
			if w != nil {
				r.pos = msgStart
				w.copyBits(data, msgStart, r.bitsLeft())
			}
			break
		}
		r.skipBits(int(size) * 8)
		msgEnd := r.pos

		if msgType == legacyRemoveAllDecals {
			// Fail-closed: only drop it if the payload really is a protobuf message. A
			// mis-framed stream could land us anywhere, and dropping the wrong span would
			// corrupt the demo far worse than the original bug.
			pl, ok := readBytesAt(data, payloadStart, int(size))
			if ok && isWellFormed(pl) {
				if w == nil {
					w = newBitWriterCap(len(data))
					w.copyBits(data, 0, msgStart)
				}
				dropped++
				continue // skip: not copied to the output
			}
		}
		if w != nil {
			w.copyBits(data, msgStart, msgEnd-msgStart)
		}
	}

	if dropped == 0 {
		return nil, 0
	}
	return w.bytes(), dropped
}

func readUvarint(b []byte, i int) (uint64, int, error) {
	var v uint64
	for s := uint(0); ; s += 7 {
		if i >= len(b) || s > 63 {
			return 0, 0, errTruncated
		}
		c := b[i]
		i++
		v |= uint64(c&0x7F) << s
		if c&0x80 == 0 {
			return v, i, nil
		}
	}
}

func appendUvarint(dst []byte, v uint64) []byte { return appendVarint(dst, v) }
