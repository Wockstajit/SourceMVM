#include "MarkerHud.h"

#include "../Movie/CameraPath.h"

#include "../../DeathMsg.h" // AfxHookSource2_GetPanoramaHudPanel

namespace Filmmaker {

namespace {

// Hides every visible panel of the HUD context and keeps the list, so the restore shows exactly
// those again and nothing CS2 had hidden itself.
const char* const kHideJs =
	"(function(){var c=$.GetContextPanel(); var l=$.MvmPreviewHidden||[];"
	"var n=c.GetChildCount?c.GetChildCount():0;"
	"for(var i=0;i<n;i++){var p=c.GetChild(i); if(p&&p.visible){l.push(p); try{p.visible=false;}catch(e){}}}"
	"$.MvmPreviewHidden=l;})();";
const char* const kShowJs =
	"(function(){var l=$.MvmPreviewHidden; $.MvmPreviewHidden=null; if(!l) return;"
	"for(var i=0;i<l.length;i++){try{l[i].visible=true;}catch(e){}}})();";

} // namespace

MarkerHud& MarkerHudRef() {
	static MarkerHud s_instance;
	return s_instance;
}

void MarkerHud::RunFrame() {
	const bool hide = CameraPathRef().PreviewHudHidden();
	if (hide == m_hidden && (!hide || AfxHookSource2_GetPanoramaHudPanel() == m_hudPanel)) return;
	m_bridge.Init();
	unsigned char* hud = AfxHookSource2_GetPanoramaHudPanel();
	if (!hud || hud != m_hudPanel) {
		// A new HUD context (or none): whatever was hidden went with the old one.
		m_hudPanel = hud;
		m_hidden = false;
		if (!hud || !hide) return;
	}
	m_bridge.SetContextPanel(hud);
	if (!m_bridge.CanRunScript() || !m_bridge.ContextPanel()) return;
	if (m_bridge.RunScriptCached(hide ? kHideJs : kShowJs, hide ? "mvm/markerhud.hide" : "mvm/markerhud.show")) m_hidden = hide;
}

} // namespace Filmmaker
