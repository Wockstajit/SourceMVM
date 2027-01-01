#pragma once

// Finds converted CS:GO demos that CS2 cannot load. The first converter left out the baselines of
// classes the template demo had not listed yet, and CS2 answers a missing one with a fatal
// "GetClassBaseline: FindStringIndex(45-CCSPlayerPawn) failed" that closes the game.
// Engine-free; Automation/tests/csgo-port-check-tests.cpp.

#include "../Platform/ProtobufWire.h"
#include "../Platform/SnappyDecode.h"

#include <cstdint>
#include <cstring>
#include <istream>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace Filmmaker {

// The first class every converted demo creates that has no baseline, or empty when the demo is
// complete. Reads only the sign-on data. A file it cannot follow counts as complete: this check
// names one known fault and must not block a demo for any other reason.
inline std::string CsgoPortMissingBaseline(std::istream& in) {
	static const char* const kNeeded[] = { "CWorld", "CCSPlayerController", "CCSPlayerPawn",
		"CCSObserverPawn", "CCSTeam", "CCSGameRulesProxy", "CCSPlayerResource" };
	constexpr uint32_t kCompressed = 0x40, kClassInfo = 5, kStringTables = 6, kFullPacket = 13;
	constexpr uint64_t kMaxFrame = 128u << 20;

	const auto varint = [&in](uint64_t& value) {
		value = 0;
		for (int shift = 0; shift < 64; shift += 7) {
			const int c = in.get();
			if (c == std::char_traits<char>::eof()) return false;
			value |= uint64_t(c & 0x7f) << shift;
			if (!(c & 0x80)) return true;
		}
		return false;
	};

	char head[16];
	if (!in.read(head, sizeof(head)) || 0 != std::memcmp(head, "PBDEMS2", 8)) return {};

	std::map<std::string, std::string> idByName; // network name -> class id as the table spells it
	std::set<std::string> baselines;
	bool sawTables = false;
	std::vector<uint8_t> raw, decoded;
	for (int frame = 0; frame < 4000; ++frame) {
		uint64_t cmd = 0, tick = 0, size = 0;
		if (!varint(cmd) || !varint(tick) || !varint(size) || size > kMaxFrame) break;
		const uint32_t kind = uint32_t(cmd) & ~kCompressed;
		if (kind == kFullPacket) break; // sign-on is over
		if (kind != kClassInfo && kind != kStringTables) {
			if (!in.seekg(std::streamoff(size), std::ios::cur)) break;
			continue;
		}
		raw.resize(size_t(size));
		if (size && !in.read(reinterpret_cast<char*>(raw.data()), std::streamsize(size))) break;
		const std::vector<uint8_t>* body = &raw;
		if (cmd & kCompressed) {
			if (!SnappyDecode(raw.data(), raw.size(), decoded)) return {};
			body = &decoded;
		}

		ProtobufReader message(body->data(), body->size());
		uint32_t field = 0;
		PbWire wire{};
		while (message.ReadTag(field, wire)) {
			if (field != 1 || wire != PbWire::LengthDelimited) { message.SkipField(wire); continue; }
			ProtobufReader entry = message.ReadSubMessage();
			std::string name, id;
			std::vector<std::string> items;
			while (entry.ReadTag(field, wire)) {
				const uint8_t* p = nullptr;
				size_t n = 0;
				if (kind == kClassInfo && field == 1 && wire == PbWire::Varint) {
					id = std::to_string(entry.ReadVarint());
				} else if (field == (kind == kClassInfo ? 2u : 1u) && wire == PbWire::LengthDelimited) {
					if (entry.ReadBytes(p, n)) name.assign(reinterpret_cast<const char*>(p), n);
				} else if (kind == kStringTables && field == 2 && wire == PbWire::LengthDelimited) {
					ProtobufReader item = entry.ReadSubMessage();
					while (item.ReadTag(field, wire)) {
						if (field == 1 && wire == PbWire::LengthDelimited) {
							if (item.ReadBytes(p, n)) items.emplace_back(reinterpret_cast<const char*>(p), n);
						} else item.SkipField(wire);
					}
				} else entry.SkipField(wire);
			}
			if (kind == kClassInfo) idByName[name] = id;
			else if (name == "instancebaseline") {
				sawTables = true;
				baselines.insert(items.begin(), items.end());
			}
		}
		if (message.HasError()) return {};
	}
	if (!sawTables) return {};
	for (const char* name : kNeeded) {
		const auto it = idByName.find(name);
		if (it != idByName.end() && !baselines.count(it->second)) return name;
	}
	return {};
}

} // namespace Filmmaker
