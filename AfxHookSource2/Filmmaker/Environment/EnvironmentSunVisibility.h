#pragma once
#include "EnvironmentShadowMath.h"
#include <d3d11.h>
#include <memory>

namespace Filmmaker::Environment {
void BeginSunVisibility(ID3D11Device*);
void EndSunVisibility();
void NextSunVisibilityFrame();
// What the pass reads: the four sun cascades as they sit in the shadow atlas.
struct SunVisibilityInput {
    const Matrix* cascades=nullptr;          // 4 world->clip matrices, finest first (native loop order)
    const float* rects=nullptr;              // 4 x (offsetU, offsetV, scaleU, scaleV): uv = clip.xy*scale+offset
    ID3D11ShaderResourceView* atlas=nullptr; // R32_FLOAT shadow atlas
    float atlasWidth=0,atlasHeight=0,tileSize=0;
    Vec3 camera{};
    Vec3 sunDirection{};
    const Matrix* clipToWorld=nullptr;
    float tanHalfAngle=0;                    // tan(sun angular diameter / 2); 0 is a point sun
    float bias=0;                            // normalized depth bias
    float maxSearchDistance=8192;            // farthest blocker the search looks for, world units
    // Depth summary of the sun tiles (EnvironmentShadowMaps SunShadowPyramid) and its mip count;
    // null runs every pixel's full search and filter.
    ID3D11ShaderResourceView* summary=nullptr;
    unsigned summaryLevels=0;
    std::shared_ptr<const OcclusionMesh> occlusion;
    bool hasFirstPersonHead=false;
    Vec3 firstPersonHead{};
    Vec3 firstPersonNeck{};
};
// Per-pixel sun visibility for the main world pass: RGB is visibility, alpha is shared-footprint
// validity. Ambiguous MSAA receivers keep the native filter unless all covered samples are shadowed.
// Evaluated once per frame after the depth prepass; null keeps the native filter for this draw.
ID3D11ShaderResourceView* SunVisibility(ID3D11DeviceContext* immediate,const D3D11_VIEWPORT&,const SunVisibilityInput&);
// True when the last call returned null only because the depth prepass had not finished: a later
// draw of the same frame gets the result, so this draw's inputs must not be kept for the next one.
bool SunVisibilityProvisional();
} // namespace Filmmaker::Environment
