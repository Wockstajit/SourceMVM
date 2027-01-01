#pragma once

// The text layer of the agent bridge (AgentCommand.cpp, Python/netcon/source-mvm-mcp.py). The CS2
// console cuts a line at 255 bytes and gives quotes, ';' and '//' a meaning of their own, so a
// request and its reply travel as base64url pieces, a line each. Engine-free.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Filmmaker::AgentWire {

inline constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

// base64url without padding.
inline std::string Encode(std::string_view bytes) {
	std::string out;
	out.reserve((bytes.size() * 4 + 2) / 3);
	uint32_t bits = 0;
	int held = 0;
	for (const char c : bytes) {
		bits = (bits << 8) | static_cast<unsigned char>(c);
		held += 8;
		while (held >= 6) { held -= 6; out += kAlphabet[(bits >> held) & 63]; }
	}
	if (held) out += kAlphabet[(bits << (6 - held)) & 63];
	return out;
}

// False on a character outside the alphabet or an impossible length.
inline bool Decode(std::string_view text, std::string& out) {
	out.clear();
	if (text.size() % 4 == 1) return false;
	out.reserve(text.size() * 3 / 4);
	uint32_t bits = 0;
	int held = 0;
	for (const char c : text) {
		int value;
		if (c >= 'A' && c <= 'Z') value = c - 'A';
		else if (c >= 'a' && c <= 'z') value = c - 'a' + 26;
		else if (c >= '0' && c <= '9') value = c - '0' + 52;
		else if (c == '-') value = 62;
		else if (c == '_') value = 63;
		else return false;
		bits = (bits << 6) | uint32_t(value);
		held += 6;
		if (held >= 8) { held -= 8; out += char((bits >> held) & 255); }
	}
	return true;
}

// One console line into arguments: spaces separate, double quotes group. A backslash is an ordinary
// character except before a quote or another backslash inside quotes, so an unquoted Windows path
// needs no escaping. False on an unclosed quote.
inline bool Tokenize(std::string_view line, std::vector<std::string>& out) {
	out.clear();
	size_t i = 0;
	const auto space = [](char c) { return c == ' ' || c == '\t'; };
	while (true) {
		while (i < line.size() && space(line[i])) ++i;
		if (i >= line.size()) return true;
		std::string word;
		if (line[i] == '"') {
			for (++i;; ++i) {
				if (i >= line.size()) return false;
				if (line[i] == '"') { ++i; break; }
				if (line[i] == '\\' && i + 1 < line.size() && (line[i + 1] == '"' || line[i + 1] == '\\')) ++i;
				word += line[i];
			}
		} else {
			while (i < line.size() && !space(line[i])) word += line[i++];
		}
		out.push_back(std::move(word));
	}
}

} // namespace Filmmaker::AgentWire
