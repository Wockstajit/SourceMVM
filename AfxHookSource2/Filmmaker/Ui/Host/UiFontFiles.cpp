// The native UI's font files from the CS2 install. See UiFontFiles.h.

#include "UiFontFiles.h"

#include "../../Debug/MvmDebugLog.h"
#include "../../../hlaeFolder.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <filesystem>
#include <fstream>
#include <system_error>

namespace Filmmaker {
namespace Ui {

namespace {

namespace fs = std::filesystem;

// cs2.exe runs from game/bin/win64; the fonts are in game/csgo/panorama/fonts.
fs::path FindFontsFolder() {
	const wchar_t* process = GetProcessFolderW();
	if (!process || !*process) return {};
	std::error_code ec;
	fs::path dir = fs::path(process);
	for (int up = 0; up < 5 && !dir.empty(); ++up) {
		const fs::path candidate = dir / L"csgo" / L"panorama" / L"fonts";
		// Current CS2 builds pack Stratum2 into stratum2.uifont, so Noto alone also marks the folder.
		if (fs::is_regular_file(candidate / L"stratum2-regular.otf", ec)
			|| fs::is_regular_file(candidate / L"notosans-regular.ttf", ec)) return candidate;
		const fs::path parent = dir.parent_path();
		if (parent == dir) break;
		dir = parent;
	}
	return {};
}

bool ReadFontFile(const fs::path& path, FontFile& out) {
	out.name = path.filename().string();
	out.bytes.clear();
	std::ifstream in(path, std::ios::binary | std::ios::ate);
	if (!in) return false;
	const std::streamoff size = in.tellg();
	if (size <= 64 || size > 64ll * 1024 * 1024) return false;
	out.bytes.resize((size_t)size);
	in.seekg(0);
	in.read(reinterpret_cast<char*>(out.bytes.data()), size);
	if (!in) { out.bytes.clear(); return false; }
	return true;
}

std::string Utf8(const fs::path& p) {
	const std::wstring w = p.wstring();
	if (w.empty()) return {};
	const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
	std::string s((size_t)(n > 0 ? n : 0), '\0');
	if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
	return s;
}

} // namespace

bool LoadFontSources(FontSources& out, std::string& folder) {
	const unsigned long long t0 = GetTickCount64();
	out = FontSources();
	const fs::path dir = FindFontsFolder();
	folder = Utf8(dir);
	if (dir.empty()) {
		MvmDebugLog_LinefAlways("nativeui.fonts", "no game/csgo/panorama/fonts beside the process: ImGui's default font only");
		return false;
	}

	size_t bytes = 0;
	int files = 0;
	auto load = [&](const wchar_t* name, FontFile& f) {
		if (ReadFontFile(dir / name, f)) { bytes += f.bytes.size(); ++files; }
		else if (MvmDebugLog_Active()) MvmDebugLog_Linef("nativeui.fonts", "missing %ls", name);
	};
	load(L"stratum2-regular.otf", out.regular);
	load(L"stratum2-medium.otf", out.medium);
	load(L"stratum2-bold.otf", out.bold);
	load(L"stratum2_tf_medium.otf", out.numMedium);
	load(L"stratum2_tf_bold.otf", out.numBold);
	// Base fallbacks only: Latin/Greek/Cyrillic extras and symbols (~1-3 MB). Heavy CJK/Thai cuts
	// (~40-80+ MB total) are loaded lazily via LoadOptionalFontFallbacks only when a locale or
	// demo text actually contains codepoints in those scripts.
	const wchar_t* const baseFallbacks[] = {
		L"notosans-regular.ttf", L"notosanssymbols-regular.ttf",
	};
	for (const wchar_t* name : baseFallbacks) {
		FontFile f;
		load(name, f);
		if (f.Valid()) out.fallbacks.push_back(std::move(f));
	}
	const bool stratum = out.regular.Valid();
	if (!stratum) {
		FontFile notoBold;
		load(L"notosans-bold.ttf", notoBold);
		UseNotoFaces(out, std::move(notoBold));
	}
	MvmDebugLog_LinefAlways("nativeui.fonts", "read %d base font files (%.1f MB) from %s in %llu ms, text face %s", files,
		(double)bytes / (1024.0 * 1024.0), folder.c_str(), GetTickCount64() - t0,
		stratum ? "Stratum2" : out.Valid() ? "Noto Sans (no loose Stratum2)" : "ImGui default");
	return out.Valid();
}

bool LoadOptionalFontFallbacks(FontSources& out, const std::string& folder, bool needCjk, bool needKr, bool needThai) {
	if (folder.empty() || (!needCjk && !needKr && !needThai)) return false;
	const fs::path dir = fs::u8path(folder);
	auto has = [&](const char* name) {
		for (const FontFile& f : out.fallbacks)
			if (f.name == name) return true;
		return false;
	};
	// Desired optional order: Japanese first (so shared Han glyphs take its shapes), then Korean,
	// Simplified/Traditional Chinese, then Thai.
	struct OptFont { const wchar_t* wide; const char* utf8; bool want; };
	const OptFont opts[] = {
		{ L"notosansjp-regular.ttf", "notosansjp-regular.ttf", needCjk },
		{ L"notosanskr-regular.ttf", "notosanskr-regular.ttf", needKr || needCjk },
		{ L"notosanssc-regular.ttf", "notosanssc-regular.ttf", needCjk },
		{ L"notosanstc-regular.ttf", "notosanstc-regular.ttf", needCjk },
		{ L"notosansthai-regular.ttf", "notosansthai-regular.ttf", needThai },
	};
	bool anyNeeded = false;
	for (const OptFont& o : opts)
		if (o.want && !has(o.utf8)) { anyNeeded = true; break; }
	if (!anyNeeded) return false;

	const unsigned long long t0 = GetTickCount64();
	// Rebuild the optional suffix in canonical priority order, preserving any already-loaded files.
	std::vector<FontFile> baseList;
	std::vector<FontFile> existingOpt;
	auto isOpt = [&](const std::string& name) {
		for (const OptFont& o : opts) if (name == o.utf8) return true;
		return false;
	};
	for (FontFile& f : out.fallbacks) {
		if (isOpt(f.name)) existingOpt.push_back(std::move(f));
		else baseList.push_back(std::move(f));
	}
	int loadedCount = 0;
	size_t loadedBytes = 0;
	for (const OptFont& o : opts) {
		bool moved = false;
		for (FontFile& f : existingOpt) {
			if (f.name == o.utf8 && f.Valid()) {
				baseList.push_back(std::move(f));
				moved = true;
				break;
			}
		}
		if (moved || !o.want) continue;
		FontFile f;
		if (ReadFontFile(dir / o.wide, f) && f.Valid()) {
			loadedBytes += f.bytes.size();
			++loadedCount;
			baseList.push_back(std::move(f));
		}
	}
	out.fallbacks = std::move(baseList);
	if (loadedCount > 0)
		MvmDebugLog_LinefAlways("nativeui.fonts", "lazy-loaded %d script font files (%.1f MB) in %llu ms",
			loadedCount, (double)loadedBytes / (1024.0 * 1024.0), GetTickCount64() - t0);
	return loadedCount > 0;
}

} // namespace Ui
} // namespace Filmmaker
