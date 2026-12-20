#pragma once

// The mockup's renderer: draws the game picture, blurs it for the panels, and draws the UI's ImGui
// draw lists with WebGL2. It plays the part of the CS2 host's D3D11 renderer (Ui/Host), including the
// texture ids both understand: kTexFont is the font atlas, kTexBackdrop the blurred game picture.

#include <imgui.h>

#include <cstdint>
#include <unordered_map>

namespace Filmmaker {
namespace Ui {
namespace Mock {

class Renderer {
public:
	bool Init();

	// Uploads the font atlas (single channel in the UI's code, expanded to white with alpha here).
	void UploadFont(ImFontAtlas* atlas);
	// The game picture: RGBA8, top row first. Replaces the drawn stand-in.
	void SetGameImage(const unsigned char* rgba, int width, int height);
	void SetSize(int width, int height) { m_width = width; m_height = height; }
	// A picture the UI draws by id (kTexFirstImage and up, the Customize thumbnails): RGBA8, top row first.
	void SetImage(uint64_t id, const unsigned char* rgba, int width, int height);

	// One frame: the game picture cover-fitted into game (client px), the blurred copy of that same
	// picture for the panels, then the UI. dark draws the picture black (blackout). When the game is
	// framed (Studio), the background draw list's frame goes first and the picture over it, then the
	// HUDs' part of that list (from Huds/HudCommon.h's HudBackgroundMark on), as the game shows them,
	// then the rest.
	void Draw(ImDrawData* data, ImVec2 gameMin, ImVec2 gameMax, bool framed, const ImDrawList* background, bool dark,
		const float clear[3]);

private:
	struct Pass {
		unsigned program = 0;
		int uTex = -1, uUvScale = -1, uUvOffset = -1, uFlip = -1, uStep = -1, uSigma = -1, uRadius = -1, uTint = -1;
	};
	struct Target {
		unsigned fbo = 0, tex = 0;
		int w = 0, h = 0;
	};

	unsigned Compile(const char* vs, const char* fs);
	void MakeTarget(Target& t, int w, int h);
	void FreeTarget(Target& t);
	void DrawPicture(const Pass& pass, unsigned tex, float uvScaleX, float uvScaleY, float uvOffX, float uvOffY, bool flip, float tint);
	// Commands [from, to) of the list; to < 0 is to the end.
	void DrawList(const ImDrawData* data, const ImDrawList* list, int from = 0, int to = -1);
	void BuildBackdrop(float gameAspect);
	void BuildFallbackImage();

	int m_width = 1920, m_height = 1080;

	Pass m_ui{}, m_pic{}, m_blur{};
	unsigned m_vao = 0, m_vbo = 0, m_ibo = 0;
	unsigned m_emptyVao = 0;
	unsigned m_fontTex = 0, m_whiteTex = 0, m_gameTex = 0;
	int m_gameW = 0, m_gameH = 0;
	unsigned m_gameRevision = 0;
	std::unordered_map<uint64_t, unsigned> m_images;

	Target m_a, m_b;               // the backdrop (a) and its blur scratch (b)
	float m_builtAspect = 0.0f;
	int m_builtW = 0, m_builtH = 0;
	unsigned m_builtRevision = ~0u;
};

} // namespace Mock
} // namespace Ui
} // namespace Filmmaker
