#pragma once

// D3D11 side of World Effects. Every world draw of CS2 keeps its own vertex and pixel shader and gets
// a hull and domain shader behind the vertex shader, which subdivide the triangles and move them
// (WorldWarpShader.h, WorldWarpDxbcMath.h). Depth pre-pass and color pass are bent alike, so occlusion,
// soft particles, light and cut-outs stay right. Nothing is ever stretched from the finished picture.

#include "WorldWarpMath.h"

#include <d3d11.h>
#include <string>

namespace Filmmaker::WorldWarp {

// Fault finding: `mirv_filmmaker worldwarp debug <name> <0|1>`.
enum RenderFlag : uint32_t {
	kFlagTessellate = 1u << 0, // off: strips and lists alike move only at their own corners
	kFlagPrepass = 1u << 1,    // off: depth-only draws are dropped, color draws write depth themselves
	kFlagExactDepth = 1u << 2, // off: EQUAL color draws test LESS_EQUAL with a small pull
	kFlagSkybox = 1u << 3,     // off: the 3D skybox never follows the bend
	kFlagBackfaces = 1u << 4,  // on: the back of one-sided walls is drawn too
	kFlagPicture = 1u << 5,    // on: surfaces are painted with the world position the bend works out
	kFlagStraight = 1u << 6,   // on: everything runs as for a bend, but the bend is zero
};
inline constexpr uint32_t kDefaultFlags = kFlagTessellate | kFlagPrepass | kFlagExactDepth | kFlagSkybox;

// One frame's worth of World Effects, built on the engine thread and handed over with the frame's
// other render commands. It stays in force for every pass of that frame.
struct FrameInput {
	bool bend = false;       // world and sky describe a bend
	bool skyFollows = false; // the 3D skybox is bent too (sky is valid)
	uint32_t flags = kDefaultFlags;
	WarpConstants world, sky;
	float worldToClip[16] = {}; // row-major, the engine's own matrix of this frame (probe)
};

void BeginDevice(ID3D11Device* device);
void EndDevice();

// Any thread: starts the background worker (shader compile and patching). Nothing on the game's
// threads waits for it; the picture stays normal until everything the scene draws is ready.
void EnsureWorker();

// True on this thread while World Effects creates its own vertex shader.
bool CreatingShader();
// New_CreateVertexShader, any thread: remembers the vertex shaders that transform with CS2's view.
void NoteVertexShader(ID3D11VertexShader* shader, const void* bytecode, size_t bytes);

// Render thread, before the frame's first draw.
void SetFrame(const FrameInput& frame);
bool HasFrame() noexcept;

// One line per fact, for `mirv_filmmaker worldwarp status`.
std::string DescribeRenderer();

// Any thread: reads the per-view constants of the next bent draws back from the graphics card and
// logs, for each different one, where a known world point lands with them and where it should
// (log category worldwarp.probe).
void RequestProbe();

// RAII scope around each of CS2's draw calls. A single flag test while no bend is active.
class DrawScope {
public:
	DrawScope(ID3D11DeviceContext* ctx, bool enabled = true) noexcept {
		if (enabled && HasFrame()) Enter(ctx);
	}
	~DrawScope() noexcept { End(); }
	// Puts CS2's pipeline back before the scope closes, for a replay that must not be bent.
	void End() noexcept {
		if (m_ctx) Exit();
	}
	bool ShouldSkip() const noexcept { return m_skip; }
	DrawScope(const DrawScope&) = delete;
	DrawScope& operator=(const DrawScope&) = delete;

private:
	void Enter(ID3D11DeviceContext* ctx) noexcept;
	void Exit() noexcept;

	ID3D11DeviceContext* m_ctx = nullptr; // set while something is changed
	ID3D11VertexShader* m_vs = nullptr;   // strip path: the game's shader and its b13
	ID3D11Buffer* m_vsCb = nullptr;
	ID3D11DepthStencilState* m_depth = nullptr;
	ID3D11RasterizerState* m_raster = nullptr;
	ID3D11PixelShader* m_ps = nullptr;    // debug picture: the game's shader and its b12, b13
	ID3D11Buffer* m_psCb[2] = {};
	bool m_painted = false;
	UINT m_stencilRef = 0;
	D3D11_PRIMITIVE_TOPOLOGY m_topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
	bool m_tessellated = false;
	bool m_depthSwapped = false;
	bool m_rasterSwapped = false;
	bool m_skip = false;
};

} // namespace Filmmaker::WorldWarp
