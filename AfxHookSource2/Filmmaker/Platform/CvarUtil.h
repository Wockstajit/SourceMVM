#pragma once

#include "../../../Deps/release/prop/cs2/sdk_src/public/icvar.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace Filmmaker {

// SEH-guarded CS2 ICvar lookup and typed value readers.
// All raw Cvar_s dereferences live inside functions with no C++ objects requiring unwinding
// (MSVC C2712), so an engine-side Cvar_s layout change degrades cleanly instead of crashing.

inline SOURCESDK::CS2::Cvar_s* FindCvar(const char* name) {
	if (!name || !*name || !SOURCESDK::CS2::g_pCVar)
		return nullptr;
	__try {
		SOURCESDK::CS2::ConVarHandle handle = SOURCESDK::CS2::g_pCVar->FindConVar(name, false);
		if (!handle.IsValid())
			return nullptr;
		return SOURCESDK::CS2::g_pCVar->GetCvar(handle.Get());
	} __except (1) {
		return nullptr;
	}
}

inline bool TryReadCvarBool(SOURCESDK::CS2::Cvar_s* cvar, bool* out) {
	if (!cvar || !out)
		return false;
	__try {
		using namespace SOURCESDK::CS2;
		switch (cvar->m_eVarType) {
		case EConVarType_Bool:
			*out = cvar->m_Value.m_bValue;
			return true;
		case EConVarType_Int16:
			*out = cvar->m_Value.m_i16Value != 0;
			return true;
		case EConVarType_UInt16:
			*out = cvar->m_Value.m_u16Value != 0;
			return true;
		case EConVarType_Int32:
			*out = cvar->m_Value.m_i32Value != 0;
			return true;
		case EConVarType_UInt32:
			*out = cvar->m_Value.m_u32Value != 0;
			return true;
		case EConVarType_Int64:
			*out = cvar->m_Value.m_i64Value != 0;
			return true;
		case EConVarType_UInt64:
			*out = cvar->m_Value.m_u64Value != 0;
			return true;
		case EConVarType_Float32:
			*out = cvar->m_Value.m_flValue != 0.0f;
			return true;
		case EConVarType_Float64:
			*out = cvar->m_Value.m_dbValue != 0.0;
			return true;
		case EConVarType_String: {
			const char* s = cvar->m_Value.m_szValue.Get();
			if (!s)
				return false;
			*out = atoi(s) != 0;
			return true;
		}
		default:
			return false;
		}
	} __except (1) {
		return false;
	}
}

inline bool ReadCvarBool(const char* name, bool fallback) {
	bool val = fallback;
	if (SOURCESDK::CS2::Cvar_s* cvar = FindCvar(name)) {
		if (TryReadCvarBool(cvar, &val))
			return val;
	}
	return fallback;
}

inline bool TryReadCvarInt(SOURCESDK::CS2::Cvar_s* cvar, int* out) {
	if (!cvar || !out)
		return false;
	__try {
		using namespace SOURCESDK::CS2;
		switch (cvar->m_eVarType) {
		case EConVarType_Bool:
			*out = cvar->m_Value.m_bValue ? 1 : 0;
			return true;
		case EConVarType_Int16:
			*out = (int)cvar->m_Value.m_i16Value;
			return true;
		case EConVarType_UInt16:
			*out = (int)cvar->m_Value.m_u16Value;
			return true;
		case EConVarType_Int32:
			*out = cvar->m_Value.m_i32Value;
			return true;
		case EConVarType_UInt32:
			*out = (int)cvar->m_Value.m_u32Value;
			return true;
		case EConVarType_Int64:
			*out = (int)cvar->m_Value.m_i64Value;
			return true;
		case EConVarType_UInt64:
			*out = (int)cvar->m_Value.m_u64Value;
			return true;
		case EConVarType_Float32:
			*out = (int)cvar->m_Value.m_flValue;
			return true;
		case EConVarType_Float64:
			*out = (int)cvar->m_Value.m_dbValue;
			return true;
		case EConVarType_String: {
			const char* s = cvar->m_Value.m_szValue.Get();
			if (!s)
				return false;
			*out = atoi(s);
			return true;
		}
		default:
			return false;
		}
	} __except (1) {
		return false;
	}
}

inline int ReadCvarInt(const char* name, int fallback) {
	int val = fallback;
	if (SOURCESDK::CS2::Cvar_s* cvar = FindCvar(name)) {
		if (TryReadCvarInt(cvar, &val))
			return val;
	}
	return fallback;
}

inline bool TryReadCvarTextBuf(SOURCESDK::CS2::Cvar_s* cvar, char* buf, size_t bufSize) {
	if (!cvar || !buf || bufSize == 0)
		return false;
	__try {
		using namespace SOURCESDK::CS2;
		switch (cvar->m_eVarType) {
		case EConVarType_Bool:
			std::snprintf(buf, bufSize, "%d", cvar->m_Value.m_bValue ? 1 : 0);
			return true;
		case EConVarType_Int16:
			std::snprintf(buf, bufSize, "%d", (int)cvar->m_Value.m_i16Value);
			return true;
		case EConVarType_UInt16:
			std::snprintf(buf, bufSize, "%u", (unsigned)cvar->m_Value.m_u16Value);
			return true;
		case EConVarType_Int32:
			std::snprintf(buf, bufSize, "%d", cvar->m_Value.m_i32Value);
			return true;
		case EConVarType_UInt32:
			std::snprintf(buf, bufSize, "%u", cvar->m_Value.m_u32Value);
			return true;
		case EConVarType_Int64:
			std::snprintf(buf, bufSize, "%lld", (long long)cvar->m_Value.m_i64Value);
			return true;
		case EConVarType_UInt64:
			std::snprintf(buf, bufSize, "%llu", (unsigned long long)cvar->m_Value.m_u64Value);
			return true;
		case EConVarType_Float32:
			std::snprintf(buf, bufSize, "%g", (double)cvar->m_Value.m_flValue);
			return true;
		case EConVarType_Float64:
			std::snprintf(buf, bufSize, "%g", cvar->m_Value.m_dbValue);
			return true;
		case EConVarType_String: {
			const char* s = cvar->m_Value.m_szValue.Get();
			if (!s)
				return false;
			std::snprintf(buf, bufSize, "%s", s);
			return true;
		}
		default:
			return false;
		}
	} __except (1) {
		return false;
	}
}

inline bool ReadCvarText(const char* name, std::string& out) {
	out.clear();
	SOURCESDK::CS2::Cvar_s* cvar = FindCvar(name);
	if (!cvar)
		return false;
	char buf[256];
	if (!TryReadCvarTextBuf(cvar, buf, sizeof(buf)))
		return false;
	out = buf;
	return true;
}

} // namespace Filmmaker
