#pragma once
// What the weather works out ONCE A FRAME for every pixel and particle to look up, instead of each of
// them working it out again: the gusts between the eye and each depth, on a small grid over the view
// (GustFroxelCS), and two tiling images of rain landing on the ground and running down walls
// (RainMapCS). The shaders are the Environment's own and are handed in. Render thread only.
#include <d3d11.h>

namespace Filmmaker::Environment {
// Draws the rain images for this demo time (nothing when they already hold it). `constants` is the
// Environment's constant buffer. False when there is no shader or no texture.
bool DrawRainMaps(ID3D11DeviceContext *ctx, ID3D11ComputeShader *shader, ID3D11Buffer *constants, float time, float seed);
// Walks the gusts for this view. The caller has bound everything the shader reads to the compute stage.
bool DrawGustGrid(ID3D11DeviceContext *ctx, ID3D11ComputeShader *shader);
// t66 the gust grid, t67/t68/s13 the rain images, for the pixel, vertex and compute stages. A map that is
// off is bound as null, which the shaders read as no gusts and no rain on the ground.
void BindWeatherMaps(ID3D11DeviceContext *ctx, bool gusts, bool rain);
void EndWeatherMaps();
} // namespace Filmmaker::Environment
