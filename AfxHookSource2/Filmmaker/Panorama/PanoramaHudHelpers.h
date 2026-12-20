#pragma once

// Shared lightweight helpers for Panorama HUD C++ state serializers.

namespace Filmmaker {

// Round a double to 2 decimal places, clamping NaN/inf/out-of-range values to 0.0 so JSON stays valid.
inline double Round2(double v) {
	if (!(v == v) || v > 1e15 || v < -1e15) return 0.0;
	const double s = (v < 0) ? -1.0 : 1.0;
	return s * (long long)(v * s * 100.0 + 0.5) / 100.0;
}

} // namespace Filmmaker
