#include "mockup-render.h"

#include "../AfxHookSource2/Filmmaker/Ui/UiDraw.h"
#include "../AfxHookSource2/Filmmaker/Ui/Huds/HudCommon.h" // HudBackgroundMark: where the HUDs begin

#include <GLES3/gl3.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace Mock {

namespace {

const char* kUiVs = R"(#version 300 es
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUv;
layout(location = 2) in vec4 aCol;
uniform vec2 uScale;
out vec2 vUv;
out vec4 vCol;
void main() {
	vUv = aUv;
	vCol = aCol;
	gl_Position = vec4(aPos * uScale + vec2(-1.0, 1.0), 0.0, 1.0);
}
)";

const char* kUiFs = R"(#version 300 es
precision highp float;
uniform sampler2D uTex;
in vec2 vUv;
in vec4 vCol;
out vec4 oColor;
void main() {
	oColor = vCol * texture(uTex, vUv);
}
)";

// A full-target triangle with a texture window: the game picture, and the blur passes.
const char* kPicVs = R"(#version 300 es
uniform vec2 uUvScale;
uniform vec2 uUvOffset;
uniform float uFlip;
out vec2 vUv;
void main() {
	vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
	gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
	vec2 q = p;
	if (uFlip > 0.5) q.y = 1.0 - q.y;
	vUv = uUvOffset + q * uUvScale;
}
)";

const char* kPicFs = R"(#version 300 es
precision highp float;
uniform sampler2D uTex;
uniform float uTint;
in vec2 vUv;
out vec4 oColor;
void main() {
	oColor = vec4(texture(uTex, vUv).rgb * uTint, 1.0);
}
)";

const char* kBlurFs = R"(#version 300 es
precision highp float;
uniform sampler2D uTex;
uniform vec2 uStep;
uniform float uSigma;
uniform int uRadius;
in vec2 vUv;
out vec4 oColor;
void main() {
	vec3 sum = texture(uTex, vUv).rgb;
	float total = 1.0;
	for (int i = 1; i <= 64; ++i) {
		if (i > uRadius) break;
		float f = float(i);
		float w = exp(-0.5 * f * f / (uSigma * uSigma));
		sum += w * (texture(uTex, vUv + uStep * f).rgb + texture(uTex, vUv - uStep * f).rgb);
		total += 2.0 * w;
	}
	oColor = vec4(sum / total, 1.0);
}
)";

} // namespace

unsigned Renderer::Compile(const char* vs, const char* fs) {
	auto shader = [](GLenum type, const char* src) {
		const GLuint s = glCreateShader(type);
		glShaderSource(s, 1, &src, nullptr);
		glCompileShader(s);
		GLint ok = 0;
		glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
		if (!ok) {
			char log[1024];
			glGetShaderInfoLog(s, sizeof(log), nullptr, log);
			std::fprintf(stderr, "shader error: %s\n", log);
		}
		return s;
	};
	const GLuint v = shader(GL_VERTEX_SHADER, vs);
	const GLuint f = shader(GL_FRAGMENT_SHADER, fs);
	const GLuint p = glCreateProgram();
	glAttachShader(p, v);
	glAttachShader(p, f);
	glLinkProgram(p);
	GLint ok = 0;
	glGetProgramiv(p, GL_LINK_STATUS, &ok);
	if (!ok) {
		char log[1024];
		glGetProgramInfoLog(p, sizeof(log), nullptr, log);
		std::fprintf(stderr, "link error: %s\n", log);
	}
	glDeleteShader(v);
	glDeleteShader(f);
	return p;
}

void Renderer::MakeTarget(Target& t, int w, int h) {
	FreeTarget(t);
	t.w = w;
	t.h = h;
	glGenTextures(1, &t.tex);
	glBindTexture(GL_TEXTURE_2D, t.tex);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glGenFramebuffers(1, &t.fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.tex, 0);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void Renderer::FreeTarget(Target& t) {
	if (t.fbo) glDeleteFramebuffers(1, &t.fbo);
	if (t.tex) glDeleteTextures(1, &t.tex);
	t = Target();
}

bool Renderer::Init() {
	const unsigned ui = Compile(kUiVs, kUiFs);
	m_ui.program = ui;
	m_ui.uTex = glGetUniformLocation(ui, "uTex");
	m_ui.uStep = glGetUniformLocation(ui, "uScale");

	auto fillPic = [&](Pass& p, unsigned prog) {
		p.program = prog;
		p.uTex = glGetUniformLocation(prog, "uTex");
		p.uUvScale = glGetUniformLocation(prog, "uUvScale");
		p.uUvOffset = glGetUniformLocation(prog, "uUvOffset");
		p.uFlip = glGetUniformLocation(prog, "uFlip");
		p.uStep = glGetUniformLocation(prog, "uStep");
		p.uSigma = glGetUniformLocation(prog, "uSigma");
		p.uRadius = glGetUniformLocation(prog, "uRadius");
		p.uTint = glGetUniformLocation(prog, "uTint");
	};
	fillPic(m_pic, Compile(kPicVs, kPicFs));
	fillPic(m_blur, Compile(kPicVs, kBlurFs));

	glGenVertexArrays(1, &m_vao);
	glGenBuffers(1, &m_vbo);
	glGenBuffers(1, &m_ibo);
	glBindVertexArray(m_vao);
	glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_ibo);
	glEnableVertexAttribArray(0);
	glEnableVertexAttribArray(1);
	glEnableVertexAttribArray(2);
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(ImDrawVert), (const void*)offsetof(ImDrawVert, pos));
	glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(ImDrawVert), (const void*)offsetof(ImDrawVert, uv));
	glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(ImDrawVert), (const void*)offsetof(ImDrawVert, col));
	glBindVertexArray(0);
	glGenVertexArrays(1, &m_emptyVao);

	const unsigned char white[4] = { 255, 255, 255, 255 };
	glGenTextures(1, &m_whiteTex);
	glBindTexture(GL_TEXTURE_2D, m_whiteTex);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

	glGenTextures(1, &m_fontTex);
	glGenTextures(1, &m_gameTex);
	BuildFallbackImage();
	return m_ui.program && m_pic.program && m_blur.program;
}

void Renderer::UploadFont(ImFontAtlas* atlas) {
	unsigned char* pixels = nullptr;
	int w = 0, h = 0;
	atlas->GetTexDataAsRGBA32(&pixels, &w, &h);
	glBindTexture(GL_TEXTURE_2D, m_fontTex);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

void Renderer::SetGameImage(const unsigned char* rgba, int width, int height) {
	if (!rgba || width < 2 || height < 2) return;
	glBindTexture(GL_TEXTURE_2D, m_gameTex);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
	glGenerateMipmap(GL_TEXTURE_2D);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	m_gameW = width;
	m_gameH = height;
	++m_gameRevision;
}

void Renderer::SetImage(uint64_t id, const unsigned char* rgba, int width, int height) {
	if (!rgba || width < 1 || height < 1) return;
	unsigned& tex = m_images[id];
	if (!tex) glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
	glGenerateMipmap(GL_TEXTURE_2D);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

// A drawn desert street stands in until the page loads a capture: sky, a sandstone wall, a tan floor
// and a few crates, so the blur and the panels' contrast can be judged without any game pixels.
void Renderer::BuildFallbackImage() {
	const int w = 960, h = 540;
	std::vector<unsigned char> px((size_t)w * h * 4);
	auto put = [&](int x, int y, int r, int g, int b) {
		unsigned char* p = &px[((size_t)y * w + x) * 4];
		p[0] = (unsigned char)std::clamp(r, 0, 255);
		p[1] = (unsigned char)std::clamp(g, 0, 255);
		p[2] = (unsigned char)std::clamp(b, 0, 255);
		p[3] = 255;
	};
	for (int y = 0; y < h; ++y) {
		for (int x = 0; x < w; ++x) {
			const float v = (float)y / (float)h;
			int r, g, b;
			if (v < 0.30f) { r = 120 + (int)(v * 300); g = 170 + (int)(v * 150); b = 235 - (int)(v * 120); }
			else if (v < 0.62f) {
				const int brick = ((x / 22 + (y / 11) * 7) % 5) * 5;
				r = 196 + brick; g = 160 + brick; b = 112 + brick / 2;
			} else { const int tile = (((x / 48) + (y / 30)) & 1) * 10; r = 214 - tile; g = 184 - tile; b = 140 - tile; }
			put(x, y, r, g, b);
		}
	}
	auto box = [&](int x0, int y0, int x1, int y1, int r, int g, int b) {
		for (int y = y0; y < y1; ++y)
			for (int x = x0; x < x1; ++x) put(x, y, r - (y - y0) / 12, g - (y - y0) / 12, b - (y - y0) / 14);
	};
	box(0, 250, 300, 520, 168, 124, 76);
	box(660, 300, 960, 500, 150, 118, 82);
	box(410, 270, 520, 330, 192, 148, 96);
	SetGameImage(px.data(), w, h);
}

void Renderer::DrawPicture(const Pass& pass, unsigned tex, float uvScaleX, float uvScaleY, float uvOffX, float uvOffY, bool flip, float tint) {
	glUseProgram(pass.program);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, tex);
	glUniform1i(pass.uTex, 0);
	glUniform2f(pass.uUvScale, uvScaleX, uvScaleY);
	glUniform2f(pass.uUvOffset, uvOffX, uvOffY);
	glUniform1f(pass.uFlip, flip ? 1.0f : 0.0f);
	if (pass.uTint >= 0) glUniform1f(pass.uTint, tint);
	glBindVertexArray(m_emptyVao);
	glDrawArrays(GL_TRIANGLES, 0, 3);
}

namespace {
// The part of a w x h source a target of aspect shows, centred (cover fit).
void CoverUv(float srcW, float srcH, float targetAspect, float& sx, float& sy, float& ox, float& oy) {
	const float srcAspect = srcW / srcH;
	sx = sy = 1.0f;
	if (srcAspect > targetAspect) sx = targetAspect / srcAspect;
	else sy = srcAspect / targetAspect;
	ox = (1.0f - sx) * 0.5f;
	oy = (1.0f - sy) * 0.5f;
}
} // namespace

// The panels' blurred copy of the game picture: the picture as the viewer shows it, small, then a
// separable gaussian that reads like CSS backdrop-filter: blur(28px) at 1080p. It is mapped over the
// screen with cover fit (BackdropUv), so sigma is converted from screen px to texels through that fit.
void Renderer::BuildBackdrop(float gameAspect) {
	const int texH = std::max(96, (int)std::lround(m_height / 4.0f));
	const int texW = std::clamp((int)std::lround(texH * gameAspect), 64, 2048);
	if (m_builtRevision == m_gameRevision && m_builtW == m_width && m_builtH == m_height && std::fabs(m_builtAspect - gameAspect) < 1e-4f &&
		m_a.tex && m_a.w == texW && m_a.h == texH)
		return;
	if (m_a.w != texW || m_a.h != texH || !m_a.tex) {
		MakeTarget(m_a, texW, texH);
		MakeTarget(m_b, texW, texH);
	}
	m_builtRevision = m_gameRevision;
	m_builtW = m_width;
	m_builtH = m_height;
	m_builtAspect = gameAspect;

	glDisable(GL_BLEND);
	glDisable(GL_SCISSOR_TEST);
	glViewport(0, 0, texW, texH);
	float sx, sy, ox, oy;
	CoverUv((float)m_gameW, (float)m_gameH, gameAspect, sx, sy, ox, oy);
	glBindFramebuffer(GL_FRAMEBUFFER, m_a.fbo);
	DrawPicture(m_pic, m_gameTex, sx, sy, ox, oy, false, 1.0f);

	const float screenW = (float)m_width, screenH = (float)m_height;
	const float coverScale = std::max(screenW / (float)texW, screenH / (float)texH); // screen px per texel
	const float sigmaScreen = 28.0f * (screenH / 1080.0f);
	const float sigma = std::max(0.5f, sigmaScreen / coverScale);
	const int radius = std::clamp((int)std::ceil(sigma * 3.0f), 1, 64);

	auto blur = [&](const Target& from, const Target& to, float dx, float dy) {
		glBindFramebuffer(GL_FRAMEBUFFER, to.fbo);
		glUseProgram(m_blur.program);
		glUniform2f(m_blur.uStep, dx / (float)from.w, dy / (float)from.h);
		glUniform1f(m_blur.uSigma, sigma);
		glUniform1i(m_blur.uRadius, radius);
		DrawPicture(m_blur, from.tex, 1.0f, 1.0f, 0.0f, 0.0f, false, 1.0f);
	};
	blur(m_a, m_b, 1.0f, 0.0f);
	blur(m_b, m_a, 0.0f, 1.0f);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void Renderer::Draw(ImDrawData* data, ImVec2 gameMin, ImVec2 gameMax, bool framed, const ImDrawList* background, bool dark,
	const float clear[3]) {
	const float gw = std::max(1.0f, gameMax.x - gameMin.x), gh = std::max(1.0f, gameMax.y - gameMin.y);
	BuildBackdrop(gw / gh);

	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glDisable(GL_BLEND);
	glDisable(GL_CULL_FACE);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_SCISSOR_TEST);
	glViewport(0, 0, m_width, m_height);
	glClearColor(clear[0], clear[1], clear[2], 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);

	// Studio paints the blurred frame on the background list and frames the game picture over it, so
	// that list goes first, up to where the HUDs begin; their part goes over the picture, as in the
	// game. Viewfinder's game picture is the bottom of everything.
	int hudsFrom = -1;
	if (framed && background) {
		for (int c = 0; c < background->CmdBuffer.Size; ++c)
			if (background->CmdBuffer[c].UserCallback == &HudBackgroundMark) { hudsFrom = c; break; }
		DrawList(data, background, 0, hudsFrom);
	}

	// The game picture, where the host puts the real frame.
	{
		const int x0 = (int)std::floor(gameMin.x), x1 = (int)std::ceil(gameMax.x);
		const int y0 = (int)std::floor(gameMin.y), y1 = (int)std::ceil(gameMax.y);
		glViewport(x0, m_height - y1, std::max(1, x1 - x0), std::max(1, y1 - y0));
		float sx, sy, ox, oy;
		CoverUv((float)m_gameW, (float)m_gameH, gw / gh, sx, sy, ox, oy);
		DrawPicture(m_pic, m_gameTex, sx, sy, ox, oy, true, dark ? 0.0f : 1.0f);
		glViewport(0, 0, m_width, m_height);
	}

	if (!data) return;
	for (int n = 0; n < data->CmdListsCount; ++n) {
		const ImDrawList* list = data->CmdLists[n];
		if (framed && list == background) { // its frame was drawn before the game picture
			if (hudsFrom >= 0) DrawList(data, list, hudsFrom);
			continue;
		}
		DrawList(data, list);
	}
}

// One ImGui draw list, with the texture ids of the UI's code (kTexFont, kTexBackdrop) mapped to
// the GL textures here.
void Renderer::DrawList(const ImDrawData*, const ImDrawList* list, int from, int to) {
	if (!list || list->CmdBuffer.Size == 0) return;
	if (to < 0 || to > list->CmdBuffer.Size) to = list->CmdBuffer.Size;
	if (from >= to) return;
	glEnable(GL_BLEND);
	glBlendEquation(GL_FUNC_ADD);
	glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
	glEnable(GL_SCISSOR_TEST);
	glUseProgram(m_ui.program);
	glUniform1i(m_ui.uTex, 0);
	glUniform2f(m_ui.uStep, 2.0f / (float)m_width, -2.0f / (float)m_height);
	glBindVertexArray(m_vao);
	glActiveTexture(GL_TEXTURE0);
	glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
	glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)list->VtxBuffer.Size * (GLsizeiptr)sizeof(ImDrawVert), list->VtxBuffer.Data, GL_STREAM_DRAW);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_ibo);
	glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)list->IdxBuffer.Size * (GLsizeiptr)sizeof(ImDrawIdx), list->IdxBuffer.Data, GL_STREAM_DRAW);
	for (int c = from; c < to; ++c) {
		const ImDrawCmd& cmd = list->CmdBuffer[c];
		if (cmd.UserCallback) continue;
		const float cx0 = cmd.ClipRect.x, cy0 = cmd.ClipRect.y, cx1 = cmd.ClipRect.z, cy1 = cmd.ClipRect.w;
		if (cx1 <= cx0 || cy1 <= cy0) continue;
		glScissor((GLint)cx0, (GLint)((float)m_height - cy1), (GLsizei)(cx1 - cx0), (GLsizei)(cy1 - cy0));
		const uint64_t id = (uint64_t)(uintptr_t)cmd.GetTexID();
		unsigned tex = m_whiteTex;
		if (id == Filmmaker::Ui::kTexFont) tex = m_fontTex;
		else if (id == Filmmaker::Ui::kTexBackdrop && m_a.tex) tex = m_a.tex;
		else if (id >= Filmmaker::Ui::kTexFirstImage) {
			const auto it = m_images.find(id);
			if (it != m_images.end()) tex = it->second;
		}
		glBindTexture(GL_TEXTURE_2D, tex);
		glDrawElements(GL_TRIANGLES, (GLsizei)cmd.ElemCount, GL_UNSIGNED_INT, (const void*)(uintptr_t)(cmd.IdxOffset * sizeof(ImDrawIdx)));
	}
	glDisable(GL_SCISSOR_TEST);
	glBindVertexArray(0);
}

} // namespace Mock
} // namespace Ui
} // namespace Filmmaker
