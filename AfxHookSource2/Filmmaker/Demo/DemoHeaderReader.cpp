#include "DemoHeaderReader.h"

#include "../Platform/ProtobufWire.h"

#include <fstream>
#include <filesystem>
#include <vector>
#include <cstring>

namespace Filmmaker {

namespace {

constexpr unsigned char k_DemoMagic[8] = { 'P','B','D','E','M','S','2','\0' };
constexpr unsigned char k_CsgoDemoMagic[8] = { 'H','L','2','D','E','M','O','\0' };

// Demo packet command ids (low 6 bits; bit 0x40 = compressed).
constexpr uint32_t k_DemCompressedFlag = 0x40;
constexpr uint32_t k_DemFileHeader = 1;
constexpr uint32_t k_DemFileInfo = 2;

// Reads (cmd, tick, size) framing varints from a reader and returns the payload
// view. Returns false on error/short buffer.
bool ReadPacketFraming(ProtobufReader& r, uint32_t& cmd, const uint8_t*& payload, size_t& payloadLen) {
	cmd = (uint32_t)r.ReadVarint();
	r.ReadVarint(); // tick (unused)
	const uint64_t size = r.ReadVarint();
	if (r.HasError())
		return false;
	if (size > r.Remaining())
		return false;
	payload = r.Cursor();
	payloadLen = (size_t)size;
	return true;
}

// Extracts map_name (5), network_protocol (2) and build_num (13) from a CDemoFileHeader
// payload. One pass: the protocol/build are what DemoRepair classifies on, and pulling them
// here keeps that classification free -- this packet is read for the map regardless.
void ParseFileHeader(const uint8_t* data, size_t len, DemoHeaderInfo& out) {
	ProtobufReader r(data, len);
	uint32_t field; PbWire wire;
	while (r.ReadTag(field, wire)) {
		if ((field == 5 || field == 10) && wire == PbWire::LengthDelimited) {
			const uint8_t* p; size_t l;
			if (r.ReadBytes(p, l)) {
				(field == 5 ? out.map : out.addons).assign((const char*)p, l);
				continue;
			}
			return;
		}
		if (field == 3 && wire == PbWire::LengthDelimited) {
			const uint8_t* p; size_t l;
			constexpr char converterName[] = "SOURCE:MVM CS:GO Port";
			if (!r.ReadBytes(p, l)) return;
			out.isCsgoPort = l == sizeof(converterName) - 1 && 0 == std::memcmp(p, converterName, l);
			continue;
		}
		if (field == 2 && wire == PbWire::Varint) { out.networkProtocol = (int)r.ReadVarint(); continue; }
		if (field == 13 && wire == PbWire::Varint) { out.buildNum = (int)r.ReadVarint(); continue; }
		r.SkipField(wire);
	}
}

// Extracts playback_time (field 1, float) and playback_ticks (field 2, varint)
// from a CDemoFileInfo payload.
void ParseFileInfo(const uint8_t* data, size_t len, int& outDurationSeconds, int& outPlaybackTicks) {
	outDurationSeconds = 0;
	outPlaybackTicks = 0;
	ProtobufReader r(data, len);
	uint32_t field; PbWire wire;
	while (r.ReadTag(field, wire)) {
		if (field == 1 && wire == PbWire::Fixed32) {
			uint32_t bits = r.ReadFixed32();
			float seconds;
			std::memcpy(&seconds, &bits, sizeof(seconds));
			if (seconds >= 0.0f && seconds <= 1.0e7f)
				outDurationSeconds = (int)seconds;
			continue;
		}
		if (field == 2 && wire == PbWire::Varint) {
			uint64_t ticks = r.ReadVarint();
			if (ticks <= 0x7fffffffull)
				outPlaybackTicks = (int)ticks;
			continue;
		}
		r.SkipField(wire);
	}
}

} // namespace

DemoHeaderInfo ReadDemoHeader(const std::wstring& path) {
	DemoHeaderInfo info;

	std::error_code ec;
	std::ifstream f(std::filesystem::path(path), std::ios::binary);
	if (!f.is_open())
		return info;

	// Read the fixed 16-byte header (magic + two int32 offsets).
	unsigned char head[16];
	f.read((char*)head, sizeof(head));
	if (f.gcount() != (std::streamsize)sizeof(head))
		return info;
	if (0 == std::memcmp(head, k_CsgoDemoMagic, sizeof(k_CsgoDemoMagic))) {
		// Source 1 HL2DEMO header (1072 bytes):
		//   [8..11]    demo_protocol (int32, 4 for CS:GO)
		//   [12..15]   network_protocol (int32)
		//   [536..795] map_name (char[260])
		//   [1056..1059] playback_time (float)
		//   [1060..1063] playback_ticks (int32)
		unsigned char s1[1072];
		std::memcpy(s1, head, sizeof(head));
		f.read((char*)(s1 + sizeof(head)), (std::streamsize)(sizeof(s1) - sizeof(head)));
		if (f.gcount() != (std::streamsize)(sizeof(s1) - sizeof(head)))
			return info;
		int32_t demoProto = 0, netProto = 0, ticks = 0;
		float pbTime = 0.0f;
		std::memcpy(&demoProto, s1 + 8, sizeof(demoProto));
		std::memcpy(&netProto, s1 + 12, sizeof(netProto));
		std::memcpy(&pbTime, s1 + 1056, sizeof(pbTime));
		std::memcpy(&ticks, s1 + 1060, sizeof(ticks));
		if (demoProto != 4)
			return info;
		const char* mapPtr = (const char*)(s1 + 536);
		size_t mapLen = 0;
		while (mapLen < 260 && mapPtr[mapLen] != '\0') ++mapLen;
		info.map.assign(mapPtr, mapLen);
		info.networkProtocol = netProto;
		if (pbTime >= 0.0f && pbTime <= 1.0e7f)
			info.durationSeconds = (int)pbTime;
		if (ticks > 0)
			info.playbackTicks = ticks;
		info.isCsgo = true;
		info.ok = true;
		return info;
	}
	if (0 != std::memcmp(head, k_DemoMagic, sizeof(k_DemoMagic)))
		return info;

	int32_t fileInfoOffset = 0;
	std::memcpy(&fileInfoOffset, head + 8, sizeof(fileInfoOffset));

	// The DEM_FileHeader is the first packet and is small + uncompressed (~100-500 bytes); read
	// into a 4 KiB stack buffer first and only fall back to a larger heap read if framing shows a
	// larger payload (up to 64 KiB).
	uint8_t stackBuf[4096];
	f.read((char*)stackBuf, (std::streamsize)sizeof(stackBuf));
	const size_t got = (size_t)f.gcount();
	if (got > 0) {
		ProtobufReader r(stackBuf, got);
		uint32_t cmd = 0; const uint8_t* payload = nullptr; size_t payloadLen = 0;
		if (ReadPacketFraming(r, cmd, payload, payloadLen)
			&& (cmd & ~k_DemCompressedFlag) == k_DemFileHeader
			&& 0 == (cmd & k_DemCompressedFlag)) {
			ParseFileHeader(payload, payloadLen, info);
		} else if (got == sizeof(stackBuf)) {
			// Check if payload exceeded the 4 KiB stack chunk (bounded at 64 KiB).
			ProtobufReader probe(stackBuf, got);
			const uint32_t pCmd = (uint32_t)probe.ReadVarint();
			probe.ReadVarint();
			const uint64_t pSize = probe.ReadVarint();
			const size_t hdrBytes = got - probe.Remaining();
			if (!probe.HasError() && (pCmd & ~k_DemCompressedFlag) == k_DemFileHeader
				&& 0 == (pCmd & k_DemCompressedFlag) && pSize > probe.Remaining()
				&& hdrBytes + pSize <= 64 * 1024) {
				std::vector<uint8_t> buf(hdrBytes + (size_t)pSize);
				std::memcpy(buf.data(), stackBuf, got);
				f.read((char*)(buf.data() + got), (std::streamsize)(buf.size() - got));
				const size_t total = got + (size_t)f.gcount();
				ProtobufReader r2(buf.data(), total);
				if (ReadPacketFraming(r2, cmd, payload, payloadLen))
					ParseFileHeader(payload, payloadLen, info);
			}
		}
	}

	// Duration lives in the DEM_FileInfo packet at the offset from the header.
	if (fileInfoOffset > 16) {
		f.clear();
		f.seekg((std::streamoff)fileInfoOffset, std::ios::beg);
		unsigned char infoBuf[512];
		f.read((char*)infoBuf, sizeof(infoBuf));
		const size_t infoGot = (size_t)f.gcount();
		if (infoGot > 0) {
			ProtobufReader r(infoBuf, infoGot);
			uint32_t cmd; const uint8_t* payload; size_t payloadLen;
			if (ReadPacketFraming(r, cmd, payload, payloadLen)
				&& (cmd & ~k_DemCompressedFlag) == k_DemFileInfo
				&& 0 == (cmd & k_DemCompressedFlag)) {
				ParseFileInfo(payload, payloadLen, info.durationSeconds, info.playbackTicks);
			}
		}
	}

	info.ok = true;
	return info;
}

} // namespace Filmmaker
