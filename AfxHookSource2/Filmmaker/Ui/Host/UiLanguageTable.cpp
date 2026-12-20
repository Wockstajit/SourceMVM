// The active language's table for the native UI. See UiLanguageTable.h.

#include "UiLanguageTable.h"

#include "../UiText.h"
#include "../../Debug/MvmDebugLog.h"
#include "../../Platform/JsonParser.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cctype>
#include <string>
#include <unordered_map>
#include <vector>

namespace Filmmaker {
namespace Ui {

namespace {

// LocalizationTables.rc names each table MVMLANG_<ID> (RT_RCDATA), as Localization.cpp reads it.
bool ReadTableResource(const char* id, std::string& out) {
	HMODULE module = nullptr;
	if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			reinterpret_cast<LPCWSTR>(&ReadTableResource), &module) || !module)
		return false;
	std::string name = "MVMLANG_";
	for (const char* p = id; *p; ++p) name += (char)std::toupper((unsigned char)*p);
	HRSRC resource = FindResourceA(module, name.c_str(), MAKEINTRESOURCEA(10) /* RT_RCDATA */);
	if (!resource) return false;
	HGLOBAL handle = LoadResource(module, resource);
	const DWORD size = SizeofResource(module, resource);
	const char* data = handle ? static_cast<const char*>(LockResource(handle)) : nullptr;
	if (!data || size < 2) return false;
	const size_t skip = (size >= 3 && (unsigned char)data[0] == 0xEF) ? 3 : 0; // BOM
	out.assign(data + skip, size - skip);
	return true;
}

} // namespace

int LoadLanguageTable(const char* id) {
	if (!id || !*id) id = "english";
	std::unordered_map<std::string, std::string> strings;
	std::unordered_map<std::string, std::vector<std::string>> plurals;
	std::string text;
	if (ReadTableResource(id, text)) {
		JsonValue root;
		if (JsonParse(text, root) && root.type == JsonValue::Type::Object) {
			strings.reserve(root.obj.size());
			for (const auto& kv : root.obj) {
				if (kv.second.type == JsonValue::Type::String) {
					strings[kv.first] = kv.second.str;
				} else if (kv.second.type == JsonValue::Type::Array) {
					std::vector<std::string> forms;
					for (const JsonValue& v : kv.second.arr)
						if (v.type == JsonValue::Type::String) forms.push_back(v.str);
					if (!forms.empty()) plurals[kv.first] = std::move(forms);
				}
			}
		} else {
			MvmDebugLog_LinefAlways("nativeui.text", "table %s does not parse: English text", id);
		}
	}
	const int count = (int)(strings.size() + plurals.size());
	const size_t nStrings = strings.size(), nPlurals = plurals.size();
	SetTable(std::move(strings));
	SetPlurals(id, std::move(plurals));
	MvmDebugLog_LinefAlways("nativeui.text", "language %s: %zu strings, %zu plural entries", id, nStrings, nPlurals);
	return count;
}

} // namespace Ui
} // namespace Filmmaker
