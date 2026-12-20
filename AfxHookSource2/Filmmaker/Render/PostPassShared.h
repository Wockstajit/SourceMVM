#pragma once

#include <d3d11.h>

namespace Filmmaker::PostPassShared {

// Format conversion helpers shared across DX11 post-process passes.
DXGI_FORMAT TypedColorFormat(DXGI_FORMAT format);
DXGI_FORMAT DepthSrvFormat(DXGI_FORMAT format);
DXGI_FORMAT DepthTypelessFormat(DXGI_FORMAT format);

// Common fullscreen-triangle VS (outputs SV_Position + TEXCOORD0) and standard DX11 states.
struct CommonStates {
	ID3D11VertexShader* fullscreenVs = nullptr;
	ID3D11RasterizerState* raster = nullptr;
	ID3D11DepthStencilState* dsOff = nullptr;
	ID3D11BlendState* blendOpaque = nullptr;
	ID3D11SamplerState* linearClamp = nullptr;
};

struct DepthCopyView {
	ID3D11ShaderResourceView* srv = nullptr;
	UINT width = 0;
	UINT height = 0;
	bool isMsaa = false;
};

void BeginDevice(ID3D11Device* device);
void EndDevice();

// Marks a new post-process pass sequence on the render thread so the cached depth copy refreshes
// once for the first consumer and is reused by subsequent passes reading the same DSV.
void BeginFrame();

bool GetCommonStates(ID3D11Device* device, CommonStates& out);

// Copies the scene depth texture on `immediate` at most once per (frame, dsv) pair and returns
// a shader-readable view. Safe for deferred contexts that execute on `immediate` afterward.
bool AcquireDepthCopy(ID3D11Device* device, ID3D11DeviceContext* immediate,
	ID3D11DepthStencilView* dsv, DepthCopyView& out);

} // namespace Filmmaker::PostPassShared
