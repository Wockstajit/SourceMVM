// CsgoPortMissingBaseline: a converted CS:GO demo without the baselines CS2 needs closes the game,
// so it has to be recognised before playback, and a healthy demo must never be blocked.
// With file paths as arguments it prints the verdict for real demos instead.
#include "../../AfxHookSource2/Filmmaker/Demo/CsgoPortCheck.h"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace Filmmaker;

namespace {
int g_failed = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAILED line %d: %s\n", __LINE__, #c); ++g_failed; } } while (0)

void Varint(std::string& s, uint64_t v) {
	do { uint8_t b = uint8_t(v & 0x7f); v >>= 7; if (v) b |= 0x80; s.push_back(char(b)); } while (v);
}
std::string Str(uint32_t n, const std::string& v) { std::string s; Varint(s, (n << 3) | 2); Varint(s, v.size()); return s + v; }
std::string Num(uint32_t n, uint64_t v) { std::string s; Varint(s, n << 3); Varint(s, v); return s; }
std::string Frame(uint64_t cmd, const std::string& payload) {
	std::string s;
	Varint(s, cmd); Varint(s, 0); Varint(s, payload.size());
	return s + payload;
}
std::string SnappyLiteral(const std::string& raw) {
	std::string s;
	Varint(s, raw.size());
	const size_t n = raw.size() - 1;
	s.push_back(char(61 << 2)); s.push_back(char(n & 0xff)); s.push_back(char((n >> 8) & 0xff));
	return s + raw;
}

std::string Classes() {
	const std::vector<std::pair<int, std::string>> classes = { { 45, "CCSPlayerPawn" }, { 44, "CCSPlayerController" },
		{ 219, "CWorld" }, { 40, "CCSObserverPawn" }, { 50, "CCSTeam" }, { 38, "CCSGameRulesProxy" },
		{ 47, "CCSPlayerResource" }, { 7, "CBaseAnimGraph" } };
	std::string s;
	for (const auto& c : classes) s += Str(1, Num(1, uint64_t(c.first)) + Str(2, c.second));
	return s;
}
std::string Baselines(const std::vector<std::string>& ids) {
	std::string items;
	for (const auto& id : ids) items += Str(2, Str(1, id) + Str(2, std::string("\0\x01", 2)));
	return Str(1, Str(1, "userinfo") + Str(2, Str(1, "0"))) + Str(1, Str(1, "instancebaseline") + items);
}
const std::vector<std::string> kAll = { "45", "44", "219", "40", "50", "38", "47" };

std::string Missing(const std::string& frames) {
	std::istringstream in(std::string("PBDEMS2\0", 8) + std::string(8, '\0') + frames);
	return CsgoPortMissingBaseline(in);
}
} // namespace

int main(int argc, char** argv) {
	if (argc > 1) {
		for (int i = 1; i < argc; ++i) {
			std::ifstream in(argv[i], std::ios::binary);
			const std::string missing = CsgoPortMissingBaseline(in);
			std::printf("%s %s\n", missing.empty() ? "complete" : ("missing " + missing).c_str(), argv[i]);
		}
		return 0;
	}

	const std::string header = Frame(1, Str(3, "SOURCE:MVM CS:GO Port"));
	CHECK(Missing(header + Frame(5, Classes()) + Frame(6, Baselines(kAll))).empty());
	// The order of the two records does not matter, and both can be compressed.
	CHECK(Missing(header + Frame(6 | 0x40, SnappyLiteral(Baselines(kAll))) + Frame(5 | 0x40, SnappyLiteral(Classes()))).empty());

	const std::vector<std::string> noPawn = { "44", "219", "40", "50", "38", "47" };
	CHECK(Missing(header + Frame(5, Classes()) + Frame(6, Baselines(noPawn))) == "CCSPlayerPawn");
	CHECK(Missing(header + Frame(5 | 0x40, SnappyLiteral(Classes())) + Frame(6 | 0x40, SnappyLiteral(Baselines(noPawn)))) == "CCSPlayerPawn");
	// A baseline that only arrives with the first full packet is too late.
	CHECK(Missing(header + Frame(5, Classes()) + Frame(6, Baselines(noPawn)) + Frame(13, "") + Frame(6, Baselines(kAll))) == "CCSPlayerPawn");

	// Anything it cannot follow is left to CS2.
	CHECK(Missing(header).empty());
	CHECK(Missing(header + Frame(5, Classes())).empty());
	CHECK(Missing(header + Frame(5, Classes()) + Frame(6 | 0x40, "\xff\xff\xff")).empty());
	{
		std::istringstream csgo("HL2DEMO");
		CHECK(CsgoPortMissingBaseline(csgo).empty());
	}

	if (!g_failed) std::printf("CsgoPortCheckTests passed\n");
	return g_failed ? 1 : 0;
}
