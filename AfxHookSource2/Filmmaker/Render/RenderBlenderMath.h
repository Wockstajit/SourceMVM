#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <string_view>

namespace Filmmaker::RenderBlenderArea {

constexpr float MinRadius = 4.0f;
constexpr float MaxRadius = 150.0f;
constexpr float CoordinateLimit = 1000000.0f;
constexpr double MetresPerUnit = 0.0254;
constexpr int Shot = 0, Selected = 1, FullMap = 2;

inline bool ParseNumber(std::string_view token, float& value) {
	if (token.empty()) return false;
	if (token.front() == '+') {
		token.remove_prefix(1);
		if (token.empty() || token.front() == '-') return false;
	}
	float result = 0.0f;
	const auto parsed = std::from_chars(token.data(), token.data() + token.size(), result);
	if (parsed.ec != std::errc{} || parsed.ptr != token.data() + token.size()
		|| !std::isfinite(result)) return false;
	value = result;
	return true;
}

inline bool ValidCenter(float x, float y, float z) {
	return std::abs(x) <= CoordinateLimit && std::abs(y) <= CoordinateLimit
		&& std::abs(z) <= CoordinateLimit;
}

inline bool ValidRadius(float radius) {
	return radius >= MinRadius && radius <= MaxRadius;
}

inline int ExportScope(int mode, int demoScope) {
	if (mode == 0) return FullMap;
	if (mode == 1) return Selected;
	if (mode == 2 && demoScope >= Shot && demoScope <= FullMap) return demoScope;
	return -1;
}

struct Point {
	double x, y, z;
};

inline Point Corner(Point centre, double radiusMetres, unsigned mask) {
	const double distance = radiusMetres / MetresPerUnit;
	return {centre.x + ((mask & 1u) ? distance : -distance),
			centre.y + ((mask & 2u) ? distance : -distance),
			centre.z + ((mask & 4u) ? distance : -distance) * 0.5};
}

struct Pixel {
	float x, y;
};

// p.x and p.y are the signed screen extents BEFORE dividing by eye depth.
// Clip there instead of discarding an entire edge when one corner is behind
// the camera. This also keeps all ImGui coordinates within the viewport.
inline bool ClipEdge(Point a, Point b, double width, double height, Pixel& start, Pixel& end) {
	if (!(width > 0 && height > 0 && std::isfinite(width) && std::isfinite(height)
		&& std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z)
		&& std::isfinite(b.x) && std::isfinite(b.y) && std::isfinite(b.z))) return false;
	double low = 0.0, high = 1.0;
	const auto clip = [&](double da, double db) {
		if (da >= 0 && db >= 0) return true;
		if (da < 0 && db < 0) return false;
		const double t = da / (da - db);
		if (da < 0) low = (std::max)(low, t);
		else high = (std::min)(high, t);
		return low <= high;
	};
	constexpr double nearDepth = 2.0;
	if (!clip(a.z - nearDepth, b.z - nearDepth) ||
		!clip(a.z + a.x, b.z + b.x) || !clip(a.z - a.x, b.z - b.x) ||
		!clip(a.z + a.y, b.z + b.y) || !clip(a.z - a.y, b.z - b.y)) return false;
	const auto project = [&](double t) {
		const double z = a.z + (b.z - a.z) * t;
		const double x = (a.x + (b.x - a.x) * t) / z;
		const double y = (a.y + (b.y - a.y) * t) / z;
		return Pixel{static_cast<float>(width * std::clamp((1.0 + x) * 0.5, 0.0, 1.0)),
					 static_cast<float>(height * std::clamp((1.0 - y) * 0.5, 0.0, 1.0))};
	};
	start = project(low);
	end = project(high);
	return true;
}

// Source uses a horizontal 4:3 reference FOV. Compute the camera basis once
// for all eight corners. Z is up, positive pitch points down.
struct View {
	Point eye, right, up, forward;
	double width, height;

	Point ToClip(Point p) const {
		const auto dot = [&](Point axis) {
			return (p.x - eye.x) * axis.x + (p.y - eye.y) * axis.y + (p.z - eye.z) * axis.z;
		};
		return {dot(right), dot(up), dot(forward)};
	}
};

inline bool MakeView(Point eye, double pitch, double yaw, double roll, double fov,
					 double width, double height, View& view) {
	if (!(width > 0.0 && height > 0.0 && fov > 0.0 && fov < 180.0
		&& std::isfinite(width) && std::isfinite(height)
		&& std::isfinite(eye.x) && std::isfinite(eye.y) && std::isfinite(eye.z)
		&& std::isfinite(pitch) && std::isfinite(yaw) && std::isfinite(roll))) return false;
	constexpr double rad = 3.14159265358979323846 / 180.0;
	const double cp = std::cos(pitch * rad), sp = std::sin(pitch * rad);
	const double cy = std::cos(yaw * rad), sy = std::sin(yaw * rad);
	const double cr = std::cos(roll * rad), sr = std::sin(roll * rad);
	const double scaleY = (4.0 / 3.0) / std::tan(fov * rad * 0.5);
	const double scaleX = scaleY * height / width;
	view = {eye,
			{(cr * sy - sr * sp * cy) * scaleX, (-cr * cy - sr * sp * sy) * scaleX, -sr * cp * scaleX},
			{(sr * sy + cr * sp * cy) * scaleY, (-sr * cy + cr * sp * sy) * scaleY, cr * cp * scaleY},
			{cp * cy, cp * sy, -sp}, width, height};
	return true;
}

template<class Draw>
inline unsigned DrawBounds(const View& view, Point centre, float radius, Draw draw) {
	if (!ValidCenter(static_cast<float>(centre.x), static_cast<float>(centre.y),
					 static_cast<float>(centre.z)) || !ValidRadius(radius)) return 0;
	std::array<Point, 8> corners;
	for (unsigned i = 0; i < 8; ++i) corners[i] = view.ToClip(Corner(centre, radius, i));
	unsigned visible = 0;
	for (unsigned i = 0; i < 8; ++i) {
		for (unsigned bit : {1u, 2u, 4u}) {
			if (i & bit) continue;
			Pixel a{}, b{};
			if (ClipEdge(corners[i], corners[i | bit], view.width, view.height, a, b)) {
				draw(a, b);
				++visible;
			}
		}
	}
	return visible;
}

} // namespace Filmmaker::RenderBlenderArea
