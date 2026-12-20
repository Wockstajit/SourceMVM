#pragma once

// Which part of CS2's world depth texture holds the picture. With render scale below 100% (the
// FidelityFX Super Resolution video setting) the world is drawn into the top left of a full-size
// depth buffer, while the effects after the upscale cover the whole window. Mapping the window onto
// the whole texture then drew depth of field into the top left corner only (issue #237).

namespace Filmmaker {

struct DepthExtent {
	float width = 0, height = 0;
};

// The world pass's viewport as last seen on the render thread; 0 until one was.
inline DepthExtent g_worldViewport;

// CS2 draws the world into its own slice of the depth range (0 to 0.95; the sky and viewmodel use
// the rest). Below 100% render scale a later pass sets a 0 to 1 viewport before the world depth is
// unbound, so the slice is remembered from the world pass itself: reading it as 0 to 1 turns every
// distance into a near one.
inline bool IsWorldDepthBand(float minDepth, float maxDepth) {
	return minDepth == 0.f && maxDepth > .5f && maxDepth < 1.f;
}

// The rendered part of a texWidth x texHeight depth texture. A viewport that is unknown or does
// not fit inside the texture leaves the whole texture, the mapping at 100% render scale.
inline DepthExtent UsedDepthExtent(unsigned texWidth, unsigned texHeight, const DepthExtent& viewport) {
	const DepthExtent whole{ (float)texWidth, (float)texHeight };
	if (!(viewport.width >= 1.f && viewport.height >= 1.f)
		|| viewport.width > whole.width || viewport.height > whole.height)
		return whole;
	// Both axes scale together, so a viewport that does not (a shadow map, a cube face) is not the world's.
	const float sx = viewport.width / whole.width, sy = viewport.height / whole.height;
	if (sx - sy > 0.02f || sy - sx > 0.02f)
		return whole;
	return viewport;
}

} // namespace Filmmaker
