#pragma once

// Shared helpers for line-delimited UTF-8 Windows path list stores
// (DemoFileStore, DemoFolderStore, HiddenDemoStore).

#include "../Platform/AtomicFile.h"
#include "../Platform/TextEncoding.h"

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

namespace Filmmaker {

inline std::wstring LinePathKey(std::wstring path) {
	std::transform(path.begin(), path.end(), path.begin(), [](wchar_t c) -> wchar_t {
		return c == L'/' ? L'\\' : std::towlower(c);
	});
	// Preserve the distinction between a drive root and a drive-relative path.
	const size_t rootLength = std::filesystem::path(path).root_path().native().size();
	while (path.size() > rootLength && path.back() == L'\\')
		path.pop_back();
	return path;
}

inline bool SamePath(const std::wstring& a, const std::wstring& b) {
	return LinePathKey(a) == LinePathKey(b);
}

inline void LoadLinePaths(const std::wstring& filePath, std::vector<std::wstring>& outPaths) {
	outPaths.clear();
	std::ifstream f(std::filesystem::path(filePath), std::ios::binary);
	if (!f.is_open())
		return;

	std::unordered_set<std::wstring> seen;
	std::string line;
	while (std::getline(f, line)) {
		while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ' || line.back() == '\t'))
			line.pop_back();
		if (line.empty())
			continue;
		std::wstring w = Utf8ToWide(line);
		if (w.empty())
			continue;
		if (seen.insert(LinePathKey(w)).second)
			outPaths.push_back(std::move(w));
	}
}

inline bool SaveLinePaths(const std::wstring& filePath, const std::vector<std::wstring>& paths) {
	const std::filesystem::path file(filePath);
	std::error_code ec;
	std::filesystem::create_directories(file.parent_path(), ec);
	std::ostringstream out;
	for (const auto& path : paths)
		out << WideToUtf8(path) << "\n";
	return WriteFileAtomic(file.wstring(), out.str()) == ERROR_SUCCESS;
}

} // namespace Filmmaker
