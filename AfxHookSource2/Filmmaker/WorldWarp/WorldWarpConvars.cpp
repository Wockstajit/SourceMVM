#define NOMINMAX
#include "WorldWarpConvars.h"

#include "../Debug/MvmDebugLog.h"
#include "../Platform/CvarUtil.h"

#include <cstring>

namespace Filmmaker::WorldWarp {
namespace {

using namespace SOURCESDK::CS2;

enum Group { kCull, kGpu, kOcclusion, kSize, kLight, kHud, kGroupCount };
constexpr const char* kGroupNames[kGroupCount] = { "cull", "gpu", "occlusion", "size", "light", "hud" };

struct Rule {
	const char* name;
	double value;
	Group group;
};

// The names, types and defaults were read from the game's own registration code. Which of them each
// scene needs has to be judged in the game, group by group.
constexpr Rule kRules[] = {
	// What the straight view does not see is drawn all the same: the bend may bring it into sight.
	{ "sc_no_cull", 1, kCull },
	{ "sc_no_vis", 1, kCull },
	{ "sc_fog_cull", 0, kCull },
	{ "sc_disable_culling_boxes", 1, kCull },
	{ "vis_enable", 0, kCull },
	// The same tests done by the graphics card.
	{ "sc_aggregate_gpu_culling", 0, kGpu },
	{ "sc_instanced_mesh_gpu_culling", 0, kGpu },
	{ "sc_instanced_mesh_gpu_vis_culling", 0, kGpu },
	{ "sc_mesh_gpu_volume_culling", 0, kGpu },
	{ "r_csgo_gpu_culling", 0, kGpu },
	// Hidden behind something in the straight view, or in the last frame's view.
	{ "sc_aggregate_gpu_occlusion_culling", 0, kOcclusion },
	{ "sc_instanced_mesh_gpu_occlusion_culling", 0, kOcclusion },
	{ "sc_mesh_gpu_occlusion_culling", 0, kOcclusion },
	{ "r_csgo_sky_occluder", 0, kOcclusion },
	{ "r_csgo_player_occlusion_query", 0, kOcclusion },
	// Far and small there, near and large on the bend.
	{ "r_size_cull_threshold", 0, kSize },
	// Off, every light reaches every screen tile: tiles are sorted by unbent depth.
	{ "lb_enable_binning", 0, kLight },
	// Labels placed over players where the unbent view has them.
	{ "hud_showtargetid", 0, kHud },
	{ "cl_drawhud_force_teamid_overhead", -1, kHud },
};
constexpr size_t kRuleCount = sizeof(kRules) / sizeof(kRules[0]);

struct Held {
	bool held = false;
	bool missing = false; // reported once per session
	double before = 0.0;
};
Held g_held[kRuleCount];
bool g_groupOn[kGroupCount] = { true, true, true, true, true, true };

bool Read(Cvar_s* cvar, double& out) {
	__try {
		switch (cvar->m_eVarType) {
		case EConVarType_Bool: out = cvar->m_Value.m_bValue ? 1.0 : 0.0; return true;
		case EConVarType_Int32: out = cvar->m_Value.m_i32Value; return true;
		case EConVarType_UInt32: out = cvar->m_Value.m_u32Value; return true;
		case EConVarType_Float32: out = cvar->m_Value.m_flValue; return true;
		default: return false;
		}
	} __except (1) {
		return false;
	}
}

// Straight into the convar and through its change callback, like NightMode's exposure: it works the
// moment it is needed and does not depend on sv_cheats.
bool WriteUnguarded(Cvar_s* cvar, const ConVarHandle& handle, double value) {
	CVValue_t before = {}, after = {};
	switch (cvar->m_eVarType) {
	case EConVarType_Bool:
		before.m_bValue = cvar->m_Value.m_bValue;
		cvar->m_Value.m_bValue = after.m_bValue = value != 0.0;
		break;
	case EConVarType_Int32:
		before.m_i32Value = cvar->m_Value.m_i32Value;
		cvar->m_Value.m_i32Value = after.m_i32Value = (int)value;
		break;
	case EConVarType_UInt32:
		before.m_u32Value = cvar->m_Value.m_u32Value;
		cvar->m_Value.m_u32Value = after.m_u32Value = (unsigned)value;
		break;
	case EConVarType_Float32:
		before.m_flValue = cvar->m_Value.m_flValue;
		cvar->m_Value.m_flValue = after.m_flValue = (float)value;
		break;
	default: return false;
	}
	++cvar->m_iTimesChanged;
	g_pCVar->CallChangeCallback(handle, 0, &after, &before);
	return true;
}

bool Write(Cvar_s* cvar, const ConVarHandle& handle, double value) {
	__try {
		return WriteUnguarded(cvar, handle, value);
	} __except (1) {
		return false;
	}
}

void Log(const char* what, const char* name, double from, double to) {
	MvmDebugLog_LinefAlways("worldwarp.convar", "%s %s %g -> %g", what, name, from, to);
}

} // namespace

void Convars_Run(bool bending) {
	if (!g_pCVar) return;
	for (size_t i = 0; i < kRuleCount; ++i) {
		const Rule& rule = kRules[i];
		Held& h = g_held[i];
		const bool hold = bending && g_groupOn[rule.group];
		if (hold == h.held) continue;
		if (hold && h.missing) continue;
		Cvar_s* cvar = FindCvar(rule.name);
		double now = 0.0;
		if (!cvar || !Read(cvar, now)) {
			if (hold) MvmDebugLog_LinefAlways("worldwarp.convar", "%s is not in this build of the game", rule.name);
			h.missing = hold;
			h.held = false;
			continue;
		}
		const ConVarHandle handle = g_pCVar->FindConVar(rule.name, false);
		if (hold) {
			h.before = now;
			if (now != rule.value && !Write(cvar, handle, rule.value)) {
				h.missing = true;
				continue;
			}
			h.held = true;
			Log("set", rule.name, now, rule.value);
		} else {
			// Somebody else's change made meanwhile stays.
			if (now == rule.value && now != h.before) Write(cvar, handle, h.before);
			h.held = false;
			Log("restored", rule.name, now, now == rule.value ? h.before : now);
		}
	}
	if (!bending)
		for (Held& h : g_held) h.missing = false;
}

bool Convars_SetGroup(const char* name, bool on) {
	for (int i = 0; i < kGroupCount; ++i) {
		if (0 != _stricmp(name, kGroupNames[i])) continue;
		g_groupOn[i] = on;
		return true;
	}
	return false;
}

std::string Convars_Describe() {
	std::string out = "groups";
	for (int i = 0; i < kGroupCount; ++i) out += std::string(" ") + kGroupNames[i] + (g_groupOn[i] ? "=1" : "=0");
	out += " | held";
	char text[128];
	for (size_t i = 0; i < kRuleCount; ++i) {
		if (!g_held[i].held) continue;
		double now = 0.0;
		Cvar_s* cvar = FindCvar(kRules[i].name);
		if (cvar) Read(cvar, now);
		std::snprintf(text, sizeof(text), " %s=%g(was %g)", kRules[i].name, now, g_held[i].before);
		out += text;
	}
	return out;
}

} // namespace Filmmaker::WorldWarp
