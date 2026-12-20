// The render-capture hooks the viewmodel pass calls, for the environment fixtures. The real ones
// (Render/RenderSceneCapture.cpp, the AfxStreams recorder in RenderSystemDX11Hooks.cpp) are
// engine-bound; the fixtures record nothing, so no capture wants the projection and no source
// frame has been recorded, which is what the real code reports outside a render too.
#include "../../AfxHookSource2/Filmmaker/Render/RenderSceneCapture.h"

namespace Filmmaker {

bool RenderSceneCapture_WantsProjection() { return false; }
void RenderSceneCapture_ViewProjection(int, const float*, const float*) {}

} // namespace Filmmaker

int AfxStreams_GetRecordedSourceFrameCount() { return 0; }
