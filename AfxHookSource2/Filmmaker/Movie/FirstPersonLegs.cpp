#include "FirstPersonLegs.h"

#include "../../WrpConsole.h"
#include "../../../Shared/AfxConsole.h"
#include "../../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"
#include "../../../Deps/release/prop/cs2/sdk_src/public/icvar.h"

#include <atomic>

extern SOURCESDK::CS2::ISource2EngineToClient* g_pEngineToClient;

namespace Filmmaker {

namespace {

std::atomic<bool> g_shown{ true };
std::atomic<bool> g_pending{ false };

bool ConVarExists() {
	using namespace SOURCESDK::CS2;
	return g_pCVar && g_pCVar->GetCvar(g_pCVar->FindConVar("cl_firstperson_legs", false).Get());
}

} // namespace

bool FirstPersonLegs_Shown() { return g_shown.load(); }

void FirstPersonLegs_SetShown(bool shown) {
	g_shown.store(shown);
	g_pending.store(true);
}

void FirstPersonLegs_RunFrame() {
	if (!g_pending.load() || !g_pEngineToClient || !ConVarExists())
		return;
	g_pending.store(false);
	g_pEngineToClient->ExecuteClientCmd(0, g_shown.load() ? "cl_firstperson_legs 1" : "cl_firstperson_legs 0", true);
}

} // namespace Filmmaker
