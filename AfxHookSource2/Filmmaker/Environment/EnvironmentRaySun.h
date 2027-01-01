#pragma once
#include "EnvironmentShadowMath.h"
#include "EnvironmentAnimatedCasters.h"
#include <d3d11.h>
#include <memory>
#include <string>
#include <vector>

namespace Filmmaker::Environment {

void BeginRaySun(ID3D11Device *device);
void EndRaySun();
// Render-thread poll to safely release D3D12/BLAS/TLAS/shared resources after SetDxrSunEnabled(false).
void PollRaySunRelease();

void SetDxrSunEnabled(bool enabled);
bool DxrSunEnabled();
void SetDxrSunSamples(unsigned samples);
unsigned DxrSunSamples();
std::string DxrSunStatus();

// Evaluates screen-space sun visibility via DXR 1.1 on shared D3D11<->D3D12 textures.
// Traces static render geometry (VisualCasters), alpha-cutout foliage, and live dynamic actors
// (players, weapons, doors, props). Returns nullptr if unavailable so caller falls back to raster.
ID3D11ShaderResourceView *RaySunVisibility(
    ID3D11DeviceContext *immediate,
    ID3D11ShaderResourceView *depthSrv,
    UINT width,
    UINT height,
    unsigned msaaSamples,
    bool reversedDepth,
    const D3D11_VIEWPORT &vp,
    const Matrix &clipToWorld,
    Vec3 camera,
    Vec3 sunDirection,
    float tanHalfAngle,
    const std::shared_ptr<const OcclusionMesh> &occlusion,
    const std::vector<DynamicCasterStream> &dynamicStreams = {},
    bool hasFirstPersonHead = false,
    Vec3 firstPersonHead = {},
    Vec3 firstPersonNeck = {});

} // namespace Filmmaker::Environment
