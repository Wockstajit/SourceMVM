#pragma once

#include <d3d11.h>

namespace Filmmaker::PostPassShared {

// Format conversion helpers shared across DX11 post-process passes.
DXGI_FORMAT TypedColorFormat(DXGI_FORMAT format);
DXGI_FORMAT TypelessColorFormat(DXGI_FORMAT format);
DXGI_FORMAT DepthSrvFormat(DXGI_FORMAT format);
DXGI_FORMAT DepthTypelessFormat(DXGI_FORMAT format);

// Common fullscreen-triangle VS (outputs SV_Position + TEXCOORD0) and standard DX11 states.
struct CommonStates {
	ID3D11VertexShader* fullscreenVs = nullptr;
	ID3D11RasterizerState* raster = nullptr;
	ID3D11DepthStencilState* dsOff = nullptr;
	ID3D11BlendState* blendOpaque = nullptr;
	ID3D11BlendState* blendAlpha = nullptr;
	ID3D11SamplerState* linearClamp = nullptr;
	ID3D11SamplerState* pointClamp = nullptr;
};

struct DepthCopyView {
	ID3D11ShaderResourceView* srv = nullptr;
	UINT width = 0;
	UINT height = 0;
	bool isMsaa = false;
};

struct ColorCopyView {
	ID3D11Texture2D* tex = nullptr;          // single-sample resolved/copied scene colour (borrowed)
	ID3D11ShaderResourceView* srv = nullptr; // typed SRV matching viewFormat (borrowed)
	UINT width = 0;
	UINT height = 0;
	UINT mipLevels = 1;
	DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;     // underlying texture storage format
	DXGI_FORMAT viewFormat = DXGI_FORMAT_UNKNOWN; // typed SRV format
};

// Render thread lifecycle.
void BeginDevice(ID3D11Device* device);
void EndDevice();
// Releases size-dependent transient RTs (depth & colour scratch) while keeping device states.
void OnResize();

// Marks a new post-process pass sequence on the render thread so per-frame depth/colour caches
// refresh for the first consumer and reuse across subsequent passes of the same render.
// Automatically evicts transient RTs after 120 consecutive unused frames.
void BeginFrame();

// Render thread, once per present in After_Present (before clearing the BeforeUi flag):
// when BeforeUi did not run (e.g. menu / loading screen), advances idle RT eviction via
// BeginFrame(); otherwise clears cross-present source bindings without double-bumping frameId.
void EndPresent(bool beforeUiRan);

// Call after any post-pass writes into the bound scene colour target (or mutates a borrowed colour
// copy in place, e.g. ReShade) so downstream readers refresh their snapshot.
void InvalidateSceneColor();

bool GetCommonStates(ID3D11Device* device, CommonStates& out);

// Returns a lazily created shared deferred context on `device` (borrowed, render thread only).
ID3D11DeviceContext* SharedDeferredContext(ID3D11Device* device);

// Unwraps an RTV's backing Texture2D (caller Releases `outTex`), its desc, and typed view format.
bool ResolveTargetInfo(ID3D11RenderTargetView* target, ID3D11Texture2D** outTex,
	D3D11_TEXTURE2D_DESC& outDesc, DXGI_FORMAT& outViewFormat);

// Copies the scene depth texture on `immediate` at most once per (frame, dsv) pair and returns
// a shader-readable view. Safe for deferred contexts that execute on `immediate` afterward.
bool AcquireDepthCopy(ID3D11Device* device, ID3D11DeviceContext* immediate,
	ID3D11DepthStencilView* dsv, DepthCopyView& out);

// Copies/resolves the scene colour target into the shared single-sample scratch texture (typeless
// storage with BIND_SHADER_RESOURCE | BIND_RENDER_TARGET). When `copyCtx` is the immediate context
// and the scene colour has not been invalidated since the last copy this frame, reuses the cached
// snapshot without issuing a duplicate GPU copy. When `needMips` is true, uses a dedicated
// mipmapped scratch slot (up to 9 levels) and calls GenerateMips on refresh.
bool AcquireColorCopy(ID3D11Device* device, ID3D11DeviceContext* copyCtx,
	ID3D11RenderTargetView* target, ColorCopyView& out,
	bool needMips = false, bool forceRefresh = false);

// Same as AcquireColorCopy when the caller has already unwrapped `srcTex`, `srcDesc`, and `viewFormat`.
bool AcquireColorCopyFromTexture(ID3D11Device* device, ID3D11DeviceContext* copyCtx,
	ID3D11Texture2D* srcTex, const D3D11_TEXTURE2D_DESC& srcDesc, DXGI_FORMAT viewFormat,
	ColorCopyView& out, bool needMips = false, bool forceRefresh = false);

} // namespace Filmmaker::PostPassShared
