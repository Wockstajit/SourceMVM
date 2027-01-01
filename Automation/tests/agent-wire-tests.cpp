#include "../../AfxHookSource2/Filmmaker/Platform/AgentWire.h"

#include <cstdio>
#include <cstdlib>

using namespace Filmmaker::AgentWire;

static void Check(bool ok, const char* what) {
	if (!ok) { std::fprintf(stderr, "FAILED: %s\n", what); std::exit(1); }
}

int main() {
	// Every length and every byte value survives, and nothing the console would interpret is sent.
	std::string bytes;
	for (int n = 0; n < 600; ++n) {
		const std::string text = Encode(bytes);
		std::string back;
		Check(text.find_first_of("\"; /+=\\") == std::string::npos, "console-safe alphabet");
		Check(Decode(text, back) && back == bytes, "round trip");
		bytes += char((n * 37) & 255);
	}
	Check(Encode("Man") == "TWFu" && Encode("Ma") == "TWE" && Encode("M") == "TQ", "RFC 4648 vectors");
	std::string out;
	Check(!Decode("A", out) && !Decode("AB=C", out) && !Decode("AB C", out), "malformed input is refused");

	std::vector<std::string> args;
	Check(Tokenize("  mirv_filmmaker render  output path D:\\shots\\a ", args) && args.size() == 5
		&& args[4] == "D:\\shots\\a", "unquoted path keeps its backslashes");
	Check(Tokenize("cue add 10 \"two words\" \"\"", args) && args.size() == 5 && args[3] == "two words"
		&& args[4].empty(), "quoted and empty arguments");
	Check(Tokenize("x \"D:\\my shots\\a\" \"say \\\"hi\\\"\"", args) && args[1] == "D:\\my shots\\a"
		&& args[2] == "say \"hi\"", "quoted path and escaped quote");
	Check(!Tokenize("x \"open", args), "unclosed quote is refused");
	Check(Tokenize("", args) && args.empty(), "empty line");
	std::puts("agent wire tests passed");
}
