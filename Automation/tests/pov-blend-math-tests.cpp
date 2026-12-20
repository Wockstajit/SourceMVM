#include "../../AfxHookSource2/Filmmaker/Movie/PovBlendMath.h"

int main() {
	using Filmmaker::PovBlendWeight;
	if (PovBlendWeight(-1.0, 2.0) != 0.0 || PovBlendWeight(0.0, 2.0) != 0.0) return 1;
	if (PovBlendWeight(1.0, 2.0) != 0.5) return 2;
	if (PovBlendWeight(2.0, 2.0) != 1.0 || PovBlendWeight(3.0, 2.0) != 1.0) return 3;
	double previous = 0.0;
	for (int i = 1; i <= 100; ++i) {
		const double weight = PovBlendWeight(i * 0.02, 2.0);
		if (weight < previous || weight > 1.0) return 4;
		previous = weight;
	}
	if (PovBlendWeight(0.002, 2.0) >= 0.00001) return 5;
	if (1.0 - PovBlendWeight(1.998, 2.0) >= 0.00001) return 6;
}
