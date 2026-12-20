// The GPU sky rotation for the environment fixtures. The real module (World/SkyGpuRotation.cpp)
// caches CS2's sky.vfx constant uploads; the fixtures draw no CS2 sky, so there is never an upload
// to read and the caller's axes stay as it set them, which is what the real code does then too.
#include "../../AfxHookSource2/Filmmaker/World/SkyGpuRotation.h"

namespace Filmmaker {

void SkyGpuRotation_SetProceduralBlend(bool) {}
void SkyGpuRotation_ReadSkyAxes(ID3D11DeviceContext*, float (&)[16]) {}

} // namespace Filmmaker
