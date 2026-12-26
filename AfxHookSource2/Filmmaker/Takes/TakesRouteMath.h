#pragma once

// BOT TAKES, a way of its own: routes over the map's nav mesh for a bot that comes along with someone. It
// guesses where the leader is heading and finds another way there, clear of the leader's path and of the ways
// the other bots took (Docs/features/bot-takes.md, "Bots that come along"). Engine-free; the triangles are the
// walkable floor the map data already carries.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <queue>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Filmmaker::Takes {

struct RoutePoint {
	float x = 0.f, y = 0.f, z = 0.f;
};

inline float RouteDistance(const RoutePoint &a, const RoutePoint &b) {
	return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
}

constexpr float kRouteStep = 20.f; // the height a player walks up without a jump, with a little to spare

// The walkable triangles and which ones touch.
struct RouteMesh {
	struct Link {
		int to = -1;
		RoutePoint at; // where to cross over
	};
	std::vector<RoutePoint> corners; // three per triangle
	std::vector<RoutePoint> centers;
	std::vector<std::vector<Link>> links;
	std::vector<int> piece; // triangles that can reach each other share a number
	std::unordered_map<int64_t, std::vector<int>> cells;

	static constexpr float kCell = 128.f;
	static int64_t Key(int x, int y) { return (int64_t(x) << 32) ^ int64_t(uint32_t(y)); }
	static int Cell(float v) { return int(std::floor(v / kCell)); }

	bool Empty() const { return centers.empty(); }

	// The floor of this triangle under or over the point, if the point is inside it seen from above.
	bool HeightAt(int t, float x, float y, float &z) const {
		const RoutePoint &a = corners[t * 3], &b = corners[t * 3 + 1], &c = corners[t * 3 + 2];
		const float det = (b.y - c.y) * (a.x - c.x) + (c.x - b.x) * (a.y - c.y);
		if (std::fabs(det) < 1e-3f) return false;
		const float u = ((b.y - c.y) * (x - c.x) + (c.x - b.x) * (y - c.y)) / det;
		const float v = ((c.y - a.y) * (x - c.x) + (a.x - c.x) * (y - c.y)) / det;
		const float w = 1.f - u - v;
		constexpr float kEdge = -0.002f;
		if (u < kEdge || v < kEdge || w < kEdge) return false;
		z = u * a.z + v * b.z + w * c.z;
		return true;
	}

	// The triangle at a point with its floor within `reach` of the height given, or -1.
	int Find(float x, float y, float z, float reach, float *floor = nullptr) const {
		const auto it = cells.find(Key(Cell(x), Cell(y)));
		if (it == cells.end()) return -1;
		int found = -1;
		float best = reach;
		for (int t : it->second) {
			float h = 0.f;
			if (!HeightAt(t, x, y, h) || std::fabs(h - z) > best) continue;
			best = std::fabs(h - z);
			found = t;
			if (floor) *floor = h;
		}
		return found;
	}

	// The same for someone standing just off the mesh: at a wall, on a ledge.
	int FindNear(const RoutePoint &p) const {
		int t = Find(p.x, p.y, p.z, 40.f);
		for (float r = 16.f; t < 0 && r <= 80.f; r += 16.f)
			for (int i = 0; t < 0 && i < 8; ++i) t = Find(p.x + std::cos(i * 0.785398f) * r, p.y + std::sin(i * 0.785398f) * r, p.z, 56.f);
		return t;
	}

	// Every step of the straight line is walkable floor, with no step too high.
	bool StraightWalk(const RoutePoint &from, const RoutePoint &to) const {
		const float dx = to.x - from.x, dy = to.y - from.y, len = std::sqrt(dx * dx + dy * dy);
		const int steps = int(len / 12.f) + 1;
		float z = from.z;
		if (Find(from.x, from.y, z, 40.f, &z) < 0) return false;
		for (int i = 1; i <= steps; ++i) {
			const float k = float(i) / float(steps);
			if (Find(from.x + dx * k, from.y + dy * k, z, kRouteStep, &z) < 0) return false;
		}
		return std::fabs(z - to.z) < 48.f;
	}
};

// Areas next to each other do not share corners in the game's file, so each side is probed from outside.
inline RouteMesh BuildRouteMesh(const float *positions, size_t positionCount, const uint32_t *indices, size_t indexCount) {
	RouteMesh m;
	for (size_t i = 0; i + 2 < indexCount; i += 3) {
		if (indices[i] >= positionCount || indices[i + 1] >= positionCount || indices[i + 2] >= positionCount) continue;
		RoutePoint c;
		RoutePoint corner[3];
		for (int k = 0; k < 3; ++k) {
			const float *p = positions + size_t(indices[i + k]) * 3;
			corner[k] = {p[0], p[1], p[2]};
			c.x += p[0] / 3.f, c.y += p[1] / 3.f, c.z += p[2] / 3.f;
		}
		const int t = int(m.centers.size());
		m.corners.insert(m.corners.end(), corner, corner + 3);
		m.centers.push_back(c);
		const int x0 = RouteMesh::Cell((std::min)({corner[0].x, corner[1].x, corner[2].x})), x1 = RouteMesh::Cell((std::max)({corner[0].x, corner[1].x, corner[2].x}));
		const int y0 = RouteMesh::Cell((std::min)({corner[0].y, corner[1].y, corner[2].y})), y1 = RouteMesh::Cell((std::max)({corner[0].y, corner[1].y, corner[2].y}));
		for (int x = x0; x <= x1; ++x)
			for (int y = y0; y <= y1; ++y) m.cells[RouteMesh::Key(x, y)].push_back(t);
	}
	const int count = int(m.centers.size());
	m.links.resize(count);
	for (int t = 0; t < count; ++t) {
		for (int e = 0; e < 3; ++e) {
			const RoutePoint &a = m.corners[t * 3 + e], &b = m.corners[t * 3 + (e + 1) % 3];
			const float ex = b.x - a.x, ey = b.y - a.y, len = std::sqrt(ex * ex + ey * ey);
			if (len < 1.f) continue;
			float nx = ey / len, ny = -ex / len; // away from the middle
			if ((m.centers[t].x - a.x) * nx + (m.centers[t].y - a.y) * ny > 0.f) nx = -nx, ny = -ny;
			const int samples = (std::max)(1, (std::min)(24, int(len / 24.f)));
			for (int s = 0; s < samples; ++s) {
				const float k = (float(s) + 0.5f) / float(samples);
				const RoutePoint at{a.x + ex * k, a.y + ey * k, a.z + (b.z - a.z) * k};
				const int to = m.Find(at.x + nx * 3.f, at.y + ny * 3.f, at.z, kRouteStep);
				if (to < 0 || to == t) continue;
				RouteMesh::Link *known = nullptr;
				for (RouteMesh::Link &l : m.links[t])
					if (l.to == to) known = &l;
				// Of the places one side touches another, the one nearest the middle keeps clear of the corners.
				const float mid = std::fabs(k - 0.5f);
				if (!known) m.links[t].push_back({to, at});
				else if (mid < std::fabs(((known->at.x - a.x) * ex + (known->at.y - a.y) * ey) / (len * len) - 0.5f)) known->at = at;
			}
		}
	}
	m.piece.assign(count, -1);
	int pieces = 0;
	std::vector<int> stack;
	for (int t = 0; t < count; ++t) {
		if (m.piece[t] >= 0) continue;
		stack.push_back(t);
		m.piece[t] = pieces;
		while (!stack.empty()) {
			const int at = stack.back();
			stack.pop_back();
			for (const RouteMesh::Link &l : m.links[at])
				if (m.piece[l.to] < 0) m.piece[l.to] = pieces, stack.push_back(l.to);
		}
		++pieces;
	}
	return m;
}

struct Route {
	std::vector<RoutePoint> points; // ends at the goal
	float length = 0.f;
};

// Everything reachable from one place, up to `limit` units of walking.
struct RouteField {
	std::vector<float> cost;    // what the search saw, with the avoided places made longer
	std::vector<int> from;      // the triangle before, or -1
	std::vector<RoutePoint> at; // where it was entered
};

// `weight(triangle)` is 1 or more: how much longer a place counts than it is.
template <class Weight>
RouteField SearchRoutes(const RouteMesh &m, const RoutePoint &start, int startTriangle, float limit, int stopAt, const Weight &weight) {
	RouteField f;
	const size_t n = m.centers.size();
	f.cost.assign(n, 1e30f);
	f.from.assign(n, -1);
	f.at.assign(n, start);
	using Entry = std::pair<float, int>;
	std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> open;
	f.cost[startTriangle] = 0.f;
	open.push({0.f, startTriangle});
	while (!open.empty()) {
		const auto [cost, t] = open.top();
		open.pop();
		if (cost > f.cost[t]) continue;
		if (t == stopAt || cost > limit) break;
		for (const RouteMesh::Link &l : m.links[t]) {
			const float next = cost + (std::max)(1.f, RouteDistance(f.at[t], l.at)) * weight(l.to);
			if (next >= f.cost[l.to]) continue;
			f.cost[l.to] = next;
			f.from[l.to] = t;
			f.at[l.to] = l.at;
			open.push({next, l.to});
		}
	}
	return f;
}

inline Route RouteTo(const RouteField &f, const RoutePoint &start, int goalTriangle, const RoutePoint &goal) {
	Route r;
	if (goalTriangle < 0 || f.cost[goalTriangle] >= 1e30f) return r;
	r.points.push_back(goal);
	for (int t = goalTriangle; f.from[t] >= 0; t = f.from[t]) r.points.push_back(f.at[t]);
	std::reverse(r.points.begin(), r.points.end());
	RoutePoint before = start;
	for (const RoutePoint &p : r.points) r.length += RouteDistance(before, p), before = p;
	return r;
}

// How close a point comes to a route.
inline float DistanceToRoute(const Route &r, const RoutePoint &p) {
	float best = 1e9f;
	for (size_t i = 0; i < r.points.size(); ++i) {
		const RoutePoint &a = r.points[i ? i - 1 : 0], &b = r.points[i];
		const float dx = b.x - a.x, dy = b.y - a.y, len2 = dx * dx + dy * dy;
		const float k = len2 > 0.f ? (std::max)(0.f, (std::min)(1.f, ((p.x - a.x) * dx + (p.y - a.y) * dy) / len2)) : 0.f;
		best = (std::min)(best, RouteDistance({a.x + dx * k, a.y + dy * k, a.z + (b.z - a.z) * k}, p));
	}
	return best;
}

// Where someone going this way will probably be in a while: the place about `ahead` units of walking from
// them that lies furthest that way. `direct` is their likely way there.
inline bool GuessDestination(const RouteMesh &m, const RoutePoint &leader, float heading, float ahead, RoutePoint &goal, int &goalTriangle, Route &direct) {
	const int start = m.FindNear(leader);
	if (start < 0) return false;
	const RouteField f = SearchRoutes(m, leader, start, ahead * 1.15f, -1, [](int) { return 1.f; });
	const float hx = std::cos(heading * 0.0174532925f), hy = std::sin(heading * 0.0174532925f);
	float best = ahead * 0.25f; // a dead end this way: no guess
	goalTriangle = -1;
	for (size_t t = 0; t < m.centers.size(); ++t) {
		if (f.cost[t] < ahead * 0.6f || f.cost[t] > ahead * 1.15f) continue;
		const float dx = m.centers[t].x - leader.x, dy = m.centers[t].y - leader.y;
		const float along = dx * hx + dy * hy, aside = std::fabs(-dx * hy + dy * hx);
		const float score = along - aside * 0.35f;
		if (score > best) best = score, goalTriangle = int(t);
	}
	if (goalTriangle < 0) return false;
	goal = m.centers[goalTriangle];
	direct = RouteTo(f, leader, goalTriangle, goal);
	return true;
}

// Another way from `start` to `goal`: places near a route in `avoid` count as much longer, and every seed sees
// the map a little differently. Empty when the only other ways are far too long.
// `longest`: how many times the shortest way it may be. With `nearTo`, places further than `spread` from that route are kept out of.
inline Route FindOwnRoute(const RouteMesh &m, const RoutePoint &start, const RoutePoint &goal, int goalTriangle, const std::vector<const Route *> &avoid,
                          uint32_t seed, float longest = 2.4f, const Route *nearTo = nullptr, float spread = 0.f) {
	const int from = m.FindNear(start);
	if (from < 0 || goalTriangle < 0 || m.piece[from] != m.piece[goalTriangle]) return {};
	const Route shortest = RouteTo(SearchRoutes(m, start, from, 1e9f, goalTriangle, [](int) { return 1.f; }), start, goalTriangle, goal);
	std::vector<float> known(m.centers.size(), 0.f); // each place is weighed once
	const auto weight = [&](int t) {
		float &w = known[t];
		if (w > 0.f) return w;
		const RoutePoint &c = m.centers[t];
		const uint32_t cell = uint32_t(int(std::floor(c.x / 420.f)) * 73856093) ^ uint32_t(int(std::floor(c.y / 420.f)) * 19349663) ^ (seed * 2654435761u);
		w = 1.f + float((cell * 2246822519u) >> 24) / 255.f * 0.9f;
		// The two ends are shared by every way there is.
		if (RouteDistance(c, goal) > 300.f && RouteDistance(c, start) > 200.f)
			for (const Route *r : avoid)
				if (DistanceToRoute(*r, c) < 260.f) w += 3.f;
		if (nearTo && DistanceToRoute(*nearTo, c) > spread) w += 12.f;
		return w;
	};
	Route own = RouteTo(SearchRoutes(m, start, from, 1e9f, goalTriangle, weight), start, goalTriangle, goal);
	if (own.length > shortest.length * longest + 500.f) return {};
	return own;
}

// How much of a route runs apart from another one, 0 to 1.
inline float RouteApart(const Route &r, const Route &from) {
	float apart = 0.f, total = 0.f;
	for (size_t i = 1; i < r.points.size(); ++i) {
		const float d = RouteDistance(r.points[i - 1], r.points[i]);
		total += d;
		if (DistanceToRoute(from, r.points[i]) > 260.f) apart += d;
	}
	return total > 0.f ? apart / total : 0.f;
}

// A detour to where the leader is heading. Looks further ahead until there is a way that is really another one:
// next door there usually is only the same corridor. `spread` is how far from the leader's way it may go; the
// smaller it is, the less far ahead it looks. Empty when the map has no other way that close.
constexpr float kSpreadMax = 3000.f, kSpreadDefault = 1000.f, kSpreadLeast = 300.f; // below the least they only stay near
inline Route PlanLoop(const RouteMesh &m, const RoutePoint &bot, const RoutePoint &leader, float heading, const std::vector<const Route *> &others,
                      uint32_t seed, float spread) {
	for (const float ahead : {1400.f, 2000.f, 2600.f, 3200.f}) {
		if (ahead > 1000.f + spread * 1.2f) break;
		RoutePoint goal;
		int goalTriangle = -1;
		Route direct;
		if (!GuessDestination(m, leader, heading, ahead, goal, goalTriangle, direct)) continue;
		std::vector<const Route *> avoid = others;
		avoid.push_back(&direct);
		Route own = FindOwnRoute(m, bot, goal, goalTriangle, avoid, seed, 2.4f, &direct, spread);
		float strays = 0.f;
		for (const RoutePoint &p : own.points) strays = (std::max)(strays, DistanceToRoute(direct, p));
		if (!own.points.empty() && strays <= spread * 1.1f && own.length < direct.length + spread * 1.5f && RouteApart(own, direct) > 0.3f) return own;
	}
	return {};
}

// A look at a place beside the leader's way, no further off it than `spread` and clear of where the others went:
// a side room, the next corridor, a corner to hold.
inline Route PlanSideTrip(const RouteMesh &m, const RoutePoint &bot, const RoutePoint &leader, float heading, const std::vector<const Route *> &others,
                          uint32_t seed, float spread) {
	RoutePoint ahead;
	int aheadAt = -1;
	Route direct;
	if (!GuessDestination(m, leader, heading, 1400.f, ahead, aheadAt, direct)) direct.points = {leader};
	direct.points.insert(direct.points.begin(), leader);
	const int from = m.FindNear(bot);
	if (from < 0) return {};
	const float furthest = 900.f + spread * 0.8f, least = (std::max)(240.f, (std::min)(500.f, spread * 0.4f));
	const RouteField f = SearchRoutes(m, bot, from, furthest, -1, [](int) { return 1.f; });
	const float hx = std::cos(heading * 0.0174532925f), hy = std::sin(heading * 0.0174532925f);
	uint32_t random = seed * 2654435761u + 77u;
	float best = 0.f;
	int goal = -1;
	for (size_t t = 0; t < m.centers.size(); ++t) {
		if (f.cost[t] < 450.f || f.cost[t] > furthest) continue;
		const RoutePoint &p = m.centers[t];
		if ((p.x - leader.x) * hx + (p.y - leader.y) * hy < 250.f) continue; // ahead of them, not back the way they came
		const float off = DistanceToRoute(direct, p);
		if (off < least || off > spread) continue;
		bool taken = false;
		for (const Route *r : others) taken = taken || (!r->points.empty() && RouteDistance(r->points.back(), p) < 450.f);
		if (taken) continue;
		random ^= random << 13, random ^= random >> 17, random ^= random << 5;
		const float score = float(random & 0xffff) / 65536.f + 0.001f;
		if (score > best) best = score, goal = int(t);
	}
	if (goal < 0) return {};
	return RouteTo(f, bot, goal, m.centers[goal]);
}

// What a bot does next on its own: usually the long way round, and a look to the side when the map has no other
// way that close, or just now and then.
inline Route PlanDetour(const RouteMesh &m, const RoutePoint &bot, const RoutePoint &leader, float heading, const std::vector<const Route *> &others,
                        uint32_t seed, float spread) {
	if (spread < kSpreadLeast) return {};
	const bool sideFirst = seed % 3 == 0;
	Route r = sideFirst ? PlanSideTrip(m, bot, leader, heading, others, seed, spread) : PlanLoop(m, bot, leader, heading, others, seed, spread);
	if (r.points.empty()) r = sideFirst ? PlanLoop(m, bot, leader, heading, others, seed, spread) : PlanSideTrip(m, bot, leader, heading, others, seed, spread);
	return r;
}

// Back to the leader, by a way the others are not taking when there is one.
inline Route PlanRejoin(const RouteMesh &m, const RoutePoint &bot, const RoutePoint &leader, const std::vector<const Route *> &others, uint32_t seed) {
	return FindOwnRoute(m, bot, leader, m.FindNear(leader), others, seed, 1.4f);
}

// What a bot that comes along is up to when it is not at the leader's side.
struct Errand {
	enum class Kind { None, Detour, Hold, Rejoin };
	Kind kind = Kind::None;
	Route route;
	RoutePoint goal;
	int ticks = 0;    // left of a hold, or spent on the way
	int cooldown = 96;
	int stuckTicks = 0;
	int leaderRunning = 0; // rises while the leader runs, falls while they stand
};

// The point to walk to now: as far along the route as a straight walk reaches, so it rounds corners instead
// of zigzagging between the crossing points. Drops what is behind.
inline bool NextOnRoute(const RouteMesh &m, Route &r, const RoutePoint &pos, RoutePoint &next) {
	while (!r.points.empty() && std::hypot(r.points[0].x - pos.x, r.points[0].y - pos.y) < 22.f && std::fabs(r.points[0].z - pos.z) < 60.f)
		r.points.erase(r.points.begin());
	if (r.points.empty()) return false;
	size_t reach = 0;
	for (size_t i = 1; i < r.points.size() && i < 24 && RouteDistance(pos, r.points[i]) < 700.f; ++i)
		if (m.StraightWalk(pos, r.points[i])) reach = i;
	if (reach > 0) r.points.erase(r.points.begin(), r.points.begin() + reach);
	next = r.points[0];
	return true;
}

} // namespace Filmmaker::Takes
