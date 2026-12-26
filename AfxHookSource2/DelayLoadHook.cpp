#ifdef _MSC_VER
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <delayimp.h>

#include <cstring>
#include <iterator>
#include <string>

namespace {

FARPROC WINAPI AfxDelayLoadNotifyHook(unsigned dliNotify, PDelayLoadInfo pdli) {
	if (dliNotify != dliNotePreLoadLibrary || !pdli || !pdli->szDll)
		return nullptr;

	// Only redirect companion DLLs shipped beside AfxHookSource2.dll (OpenEXR).
	// System DLLs (d3d12, gdiplus, Cabinet, WINHTTP, COMDLG32) must resolve through
	// the default Windows search order so nothing in bin\x64 can shadow them.
	if (_strnicmp(pdli->szDll, "OpenEXR", 7) != 0)
		return nullptr;

	HMODULE self = nullptr;
	if (!GetModuleHandleExW(
			GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			reinterpret_cast<LPCWSTR>(&AfxDelayLoadNotifyHook), &self) || !self)
		return nullptr;

	wchar_t modulePath[32768];
	const DWORD len = GetModuleFileNameW(self, modulePath, static_cast<DWORD>(std::size(modulePath)));
	if (len == 0 || len >= std::size(modulePath))
		return nullptr;

	std::wstring dir(modulePath, len);
	const size_t slash = dir.find_last_of(L"\\/");
	if (slash == std::wstring::npos)
		return nullptr;
	dir.resize(slash + 1);

	const int wlen = MultiByteToWideChar(CP_ACP, 0, pdli->szDll, -1, nullptr, 0);
	if (wlen <= 1)
		return nullptr;
	std::wstring dllName(static_cast<size_t>(wlen - 1), L'\0');
	if (MultiByteToWideChar(CP_ACP, 0, pdli->szDll, -1, dllName.data(), wlen) <= 0)
		return nullptr;

	// LOAD_WITH_ALTERED_SEARCH_PATH places AfxHookSource2.dll's directory first so OpenEXR's
	// companion DLLs (OpenEXRCore, Imath, Iex, IlmThread) resolve alongside it even when
	// cs2.exe's PATH does not include bin\x64.
	const std::wstring fullPath = dir + dllName;
	HMODULE loaded = LoadLibraryExW(fullPath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
	return reinterpret_cast<FARPROC>(loaded);
}

} // namespace

extern "C" const PfnDliHook __pfnDliNotifyHook2 = AfxDelayLoadNotifyHook;
#endif
