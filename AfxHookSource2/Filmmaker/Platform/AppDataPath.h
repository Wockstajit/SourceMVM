#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <ShlObj.h>

#include <string>

namespace Filmmaker {

// Wide-character %APPDATA%\HLAE root path. Safe for non-ASCII Windows usernames
// and usable from CS2, Deadlock, and standalone tools/tests without linking
// hlaeFolder.cpp. Checks %APPDATA% first so test harnesses can redirect it,
// falling back to SHGetKnownFolderPath(FOLDERID_RoamingAppData).
inline std::wstring HlaeAppDataRootW() {
	DWORD len = GetEnvironmentVariableW(L"APPDATA", nullptr, 0);
	if (len > 1) {
		std::wstring base(len - 1, L'\0');
		DWORD got = GetEnvironmentVariableW(L"APPDATA", &base[0], len);
		if (got > 0 && got < len) {
			base.resize(got);
			if (!base.empty() && base.back() != L'\\' && base.back() != L'/')
				base += L'\\';
			base += L"HLAE";
			return base;
		}
	}
	PWSTR known = nullptr;
	if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &known)) && known) {
		std::wstring base(known);
		CoTaskMemFree(known);
		if (!base.empty() && base.back() != L'\\' && base.back() != L'/')
			base += L'\\';
		base += L"HLAE";
		return base;
	}
	return L"HLAE";
}

inline std::wstring HlaeAppDataPathW(const wchar_t* relPath) {
	std::wstring root = HlaeAppDataRootW();
	if (!relPath || !*relPath) return root;
	if (!root.empty() && root.back() != L'\\' && root.back() != L'/')
		root += L'\\';
	if (*relPath == L'\\' || *relPath == L'/') ++relPath;
	root += relPath;
	return root;
}

} // namespace Filmmaker
