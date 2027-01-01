#pragma once

// The native UI's D3D11 renderer (Docs/ui/native-ui.md, Rendering).
//
// The main thread builds a frame with ImGui and deep-copies its draw data into a DrawSnapshot
// (NativeUiHost.cpp); the render thread draws the newest snapshot over the back buffer in
// Before_Present, with its own pipeline, and puts every piece of D3D11 state it touched back.
//
// Textures the draw lists name (Ui/UiDraw.h):
//   kTexNone (0)       a white pixel
//   kTexFont (1)       the font atlas, single channel: white, alpha from the texture
//   kTexBackdrop (2)   the blurred copy of the game picture under the panels. Before the UI is drawn
//                      the renderer copies the snapshot's backdrop rect out of the back buffer (the
//                      viewer in Studio, the whole screen in Viewfinder), shrinks it to a quarter
//                      and runs a separable gaussian over it twice (about CSS blur(28px) at 1080p).
//                      Texture coordinates 0..1 span that rect.
//   16 and up          RGBA images the host registers (SetImage)
//   kTexFirstShot up   parts of the frame kept as pictures (DrawSnapshot::Shot)
//
// Snapshots are handed over through three buffers: the main thread fills one, publishes it, and the
// render thread takes the newest published one, so neither waits on the other.

#include <imgui.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>

struct ID3D11Device;
struct IDXGISwapChain;

namespace Filmmaker {
namespace Ui {

struct DrawSnapshot {
	struct Cmd {
		float clip[4] = {};         // x0 y0 x1 y1 in display px
		uint64_t texture = 0;
		uint32_t indexOffset = 0;
		uint32_t indexCount = 0;
		uint32_t vertexOffset = 0;
	};
	std::vector<ImDrawVert> vertices;
	std::vector<ImDrawIdx> indices;
	std::vector<Cmd> cmds;
	float displayW = 0.0f, displayH = 0.0f; // the space the vertices are in (the game window's client px)
	bool backdrop = false;                  // a command samples kTexBackdrop, or a shot is due
	float backdropRect[4] = {};             // x0 y0 x1 y1 in display px: what the blurred copy shows
	float hole[4] = {};                     // x0 y0 x1 y1 in display px: left out of the blurred copy
	// A picture to keep: the part of the frame under rect, before the UI is drawn, as texture `texture`
	// (kTexFirstShot and up). Asked for in every snapshot until Renderer::ShotDone() reaches the serial.
	struct Shot {
		uint64_t serial = 0;                // 0: none
		uint64_t texture = 0;
		float rect[4] = {};                 // x0 y0 x1 y1 in display px
		int w = 0, h = 0;                   // the size it is kept at
	} shot;
	uint64_t frame = 0;                     // the main frame that built it
	unsigned long long publishedMs = 0;     // GetTickCount64 when it was published

	void Clear() {
		vertices.clear(); indices.clear(); cmds.clear();
		shot = Shot(); hole[0] = hole[1] = hole[2] = hole[3] = 0.0f; backdrop = false; displayW = displayH = 0.0f; frame = 0; publishedMs = 0;
	}
};

struct RendererStats {
	uint64_t frames = 0;          // Render calls that drew a snapshot
	uint64_t calls = 0;           // Render calls
	uint32_t lastVertices = 0, lastIndices = 0, lastCmds = 0;
	uint32_t backBufferW = 0, backBufferH = 0;
	int backBufferFormat = 0;
	bool shadersReady = false;
	bool shadersFailed = false;
	uint32_t backdropW = 0, backdropH = 0; // the blurred texture's size, 0 when unused
};

class Renderer {
public:
	// ---- main thread
	// The buffer to fill for the next frame. Publish hands it to the render thread.
	DrawSnapshot& WriteBuffer() { return m_buf[m_write]; }
	void Publish();
	// The font atlas (one byte per pixel, alpha). Copied; uploaded on the render thread.
	void SetFont(const unsigned char* alpha, int w, int h);
	// An RGBA8 image for texture id (>= kTexFirstImage). Copied. w or h 0 removes it.
	void SetImage(uint64_t id, const unsigned char* rgba, int w, int h);
	// Queues releasing a kept shot texture (or all of them) on the render thread.
	void ReleaseShot(uint64_t id);
	void ReleaseAllShots();

	// ---- render thread
	// Draws the newest snapshot over the swap chain's back buffer. Cheap no-op with nothing to draw.
	void Render(ID3D11Device* device, IDXGISwapChain* swapChain);
	// The device is going away (or changing): release everything made on it.
	void EndDevice();

	// ---- any thread
	RendererStats Stats() const;
	// The newest DrawSnapshot::Shot taken, and a number that changes when every kept picture was lost
	// with its device.
	uint64_t ShotDone() const { return m_shotDone.load(std::memory_order_relaxed); }
	uint32_t ShotEpoch() const { return m_shotEpoch.load(std::memory_order_relaxed); }
	// Bumped whenever the D3D11 device resets or changes (font & image caches re-upload cleanly).
	uint32_t DeviceEpoch() const { return m_deviceEpoch.load(std::memory_order_relaxed); }

private:
	struct Impl;
	Impl* Get();

	DrawSnapshot m_buf[3];
	int m_write = 0, m_ready = 1, m_read = 2; // m_write: main thread only; m_read: render thread only
	std::atomic<bool> m_fresh{ false };       // m_ready holds a snapshot the render thread has not taken
	mutable std::mutex m_swapMutex;

	struct PendingFont { std::vector<unsigned char> alpha; int w = 0, h = 0; uint64_t version = 0; };
	struct PendingImage { std::vector<unsigned char> rgba; int w = 0, h = 0; uint64_t version = 0; bool remove = false; };
	std::mutex m_texMutex;
	PendingFont m_font;
	std::unordered_map<uint64_t, PendingImage> m_images;
	std::vector<uint64_t> m_releaseShots;
	bool m_releaseAllShots = false;
	uint64_t m_texVersion = 0;

	std::atomic<uint64_t> m_shotDone{ 0 };
	std::atomic<uint32_t> m_shotEpoch{ 0 };
	std::atomic<uint32_t> m_deviceEpoch{ 0 };
	std::atomic<bool> m_hasBackdrop{ false };
	std::atomic<bool> m_hasPendingReleases{ false };
	std::atomic<uint64_t> m_calls{ 0 };

	mutable std::mutex m_statsMutex;
	RendererStats m_stats;

	std::mutex m_renderMutex; // Render against EndDevice (the target-rebuild hook)
	Impl* m_impl = nullptr;
};

Renderer& RendererRef();

} // namespace Ui
} // namespace Filmmaker
