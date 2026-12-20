#pragma once

#include <algorithm>

namespace Filmmaker {

inline double PovBlendWeight(double elapsed, double duration) {
	const double t = std::clamp(elapsed / duration, 0.0, 1.0);
	return t * t * t * (t * (6.0 * t - 15.0) + 10.0);
}

} // namespace Filmmaker
