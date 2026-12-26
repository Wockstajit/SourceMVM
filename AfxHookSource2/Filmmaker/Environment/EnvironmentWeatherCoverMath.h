#pragma once
// WEATHER COVER: how much of the open air reaches a place under a roof.
//
// The top-down sky map (the shelter map) answers "is the sky straight above this point" exactly,
// and that is all open ground needs. What it cannot say is how far snow and wet reach in under
// cover: past a doorway, under an arch, into a garage. Averaging the sky map around a point was the
// old answer, and it counted open sky on the far side of a wall, so rooms beside a street got
// patches of snow.
//
// This is a grid of voxels over the playable map, worked out once from the map's render triangles:
//   1. A voxel is OPEN when nothing is above it (rays straight down each column).
//   2. Two neighbouring voxels are joined when no triangle lies between their centres.
//   3. Open air spreads from the open voxels through the joins and loses a little at every step.
//      Walls do not pass it, a wide opening lets more through than a narrow one, and a crack
//      between two meshes lets through next to nothing.
// The lit passes read it with one trilinear lookup and take the larger of it and the sky map.
//
// A second value is kept beside it, TRAFFIC: how near a place is to the way indoors. It spreads the
// other way, out of the rooms that open air does not reach, so it is high in a doorway and for a
// few steps either side of it and nothing in the middle of a street or deep in a building. It is
// where people walk in and out: snow is trodden there and water is carried in.
#include "SurfaceRayGridMath.h"
#include <cstdint>
#include <vector>

namespace Filmmaker::Environment {
inline constexpr float kWeatherCoverCell = 16.f;
inline constexpr unsigned kWeatherCoverMaxWide = 320, kWeatherCoverMaxTall = 96;
// How many voxel steps under cover the spread is followed. Past it the value is under 1 %.
inline constexpr unsigned kWeatherCoverReach = 24;
inline constexpr unsigned kWeatherCoverSweeps = 40;
// What one 16-unit step under cover keeps, across a wide opening. Half is left 48 units in.
inline constexpr float kWeatherCoverStepKeep = .79f;
// Traffic falls off faster: it is a few steps either side of a doorway.
inline constexpr unsigned kWeatherTrafficReach = 14, kWeatherTrafficSweeps = 28;
inline constexpr float kWeatherTrafficStepKeep = .78f;
// A covered place holding less open air than this (about three steps in from a wide doorway) is
// indoors, and a source of traffic.
inline constexpr float kWeatherIndoors = .3f;

struct WeatherCoverLayout {
    Vec3 low{}, high{};
    unsigned nx = 0, ny = 0, nz = 0;
    size_t Cells() const { return size_t(nx) * ny * nz; }
    Vec3 Cell() const { return {(high.x - low.x) / nx, (high.y - low.y) / ny, (high.z - low.z) / nz}; }
    size_t Index(unsigned x, unsigned y, unsigned z) const { return (size_t(z) * ny + y) * nx + x; }
    Vec3 Centre(unsigned x, unsigned y, unsigned z) const {
        const Vec3 c = Cell();
        return {low.x + (x + .5f) * c.x, low.y + (y + .5f) * c.y, low.z + (z + .5f) * c.z};
    }
    bool operator==(const WeatherCoverLayout &o) const {
        return nx == o.nx && ny == o.ny && nz == o.nz && low.x == o.low.x && low.y == o.low.y && low.z == o.low.z &&
               high.x == o.high.x && high.y == o.high.y && high.z == o.high.z;
    }
};
// Voxels about 16 units across. A map too large for the caps gets wider voxels, not more of them.
inline WeatherCoverLayout MakeWeatherCoverLayout(Vec3 low, Vec3 high) {
    WeatherCoverLayout l;
    l.low = low;
    l.high = high;
    auto count = [](float extent, unsigned cap) {
        return unsigned(std::clamp(std::ceil((std::max)(extent, 1.f) / kWeatherCoverCell), 1.f, float(cap)));
    };
    l.nx = count(high.x - low.x, kWeatherCoverMaxWide);
    l.ny = count(high.y - low.y, kWeatherCoverMaxWide);
    l.nz = count(high.z - low.z, kWeatherCoverMaxTall);
    return l;
}
// The share a voxel loses per sweep so that a step of `cell` units keeps kWeatherCoverStepKeep per
// 16 units. From the plane-wave solution of e = (1 - loss) * mean of six neighbours, four of them
// level with the voxel: r = (1 - loss)(r^2 + 4r + 1) / 6.
inline float WeatherCoverLoss(float cell, float stepKeep = kWeatherCoverStepKeep) {
    const float r = std::pow(stepKeep, (std::max)(cell, 1.f) / 16.f);
    return 1 - 6 * r / (r * r + 4 * r + 1);
}
struct WeatherCoverMesh {
    const std::vector<Vec3> *positions = nullptr;
    const std::vector<uint32_t> *indices = nullptr;
    const SurfaceRayGrid *grid = nullptr;
    bool Ray(Vec3 origin, Vec3 direction, float range, SurfaceGridRayHit *hit = nullptr) const {
        return SurfaceGridRay(*positions, *indices, *grid, origin, direction, range, hit);
    }
};
inline constexpr uint8_t kCoverJoinX = 1, kCoverJoinY = 2, kCoverJoinZ = 4;
struct WeatherCoverBake {
    WeatherCoverLayout layout;
    std::vector<uint8_t> open;     // 1 = majority open sky above this voxel
    std::vector<float> openFrac;   // 0..1 continuous sky fraction (0 for 1-ray roof seams)
    std::vector<float> colMaxHitZ; // per (x,y) column: highest surface over it (WeatherCoverTop)
    std::vector<uint8_t> joins;    // kCoverJoin bits toward +x, +y, +z
    std::vector<float> exposure, traffic;
    std::vector<float> wallProx, cornerConc;
    std::vector<float> slantN, slantE, slantS, slantW;
    void Resize(const WeatherCoverLayout &l) {
        layout = l;
        open.assign(l.Cells(), 0);
        openFrac.assign(l.Cells(), 0.f);
        colMaxHitZ.assign(size_t(l.nx) * l.ny, -1e30f);
        joins.assign(l.Cells(), 0);
        exposure.assign(l.Cells(), 0.f);
        traffic.assign(l.Cells(), 0.f);
        wallProx.assign(l.Cells(), 0.f);
        cornerConc.assign(l.Cells(), 0.f);
        slantN.assign(l.Cells(), 0.f);
        slantE.assign(l.Cells(), 0.f);
        slantS.assign(l.Cells(), 0.f);
        slantW.assign(l.Cells(), 0.f);
    }
};
// Columns [first,last) of the nx*ny columns. Five rays come straight down each column (centre and
// four quarter-cell corners). A voxel is open when at least 3 of 5 rays (or 2 including the centre)
// clear down to it: narrow open-top alleys/courtyard gaps stay open and overhead wires/eaves do not
// seal a column, while a 1-ray seam between two roof meshes stays strictly 0 (no indoor leaks).
// colMaxHitZ is the highest surface over the column's whole square, so WeatherCoverJoins still tests
// freestanding thin outdoor yard walls and parapets beneath open sky.
//
// Highest surface over [x0,x1] x [y0,y1], from the triangles and not from rays: a fence a few units
// thick stands between the five rays of its column. Never too low; a big slanted triangle can make
// it a little too high, which only costs a few rays more.
inline float WeatherCoverTop(const WeatherCoverMesh &mesh, float x0, float y0, float x1, float y1) {
    const auto &g = *mesh.grid;
    const auto &points = *mesh.positions;
    const auto &indices = *mesh.indices;
    float top = -1e30f;
    if (!g.Valid() || x1 < g.low.x || x0 > g.high.x || y1 < g.low.y || y0 > g.high.y) return top;
    auto at = [&](float v, float low, int axis) {
        return std::clamp(int(std::floor((v - low) * g.inverseCell[axis])), 0, g.dim[axis] - 1);
    };
    const int cx0 = at(x0, g.low.x, 0), cx1 = at(x1, g.low.x, 0), cy0 = at(y0, g.low.y, 1), cy1 = at(y1, g.low.y, 1);
    for (int cz = g.dim[2] - 1; cz >= 0; --cz) {
        // Everything left lies at or under this layer's top.
        if (top >= g.low.z + (cz + 1) * g.cell[2]) break;
        for (int cy = cy0; cy <= cy1; ++cy)
            for (int cx = cx0; cx <= cx1; ++cx) {
                const int index = g.Index(cx, cy, cz);
                for (uint32_t s = g.cellStart[index]; s < g.cellStart[index + 1]; ++s) {
                    const size_t t = size_t(g.triangles[s]) * 3;
                    if (t + 2 >= indices.size()) continue;
                    const Vec3 &a = points[indices[t]], &b = points[indices[t + 1]], &c = points[indices[t + 2]];
                    float high = (std::max)(a.z, (std::max)(b.z, c.z));
                    if (high <= top || (std::max)(a.x, (std::max)(b.x, c.x)) < x0 || (std::min)(a.x, (std::min)(b.x, c.x)) > x1 ||
                        (std::max)(a.y, (std::max)(b.y, c.y)) < y0 || (std::min)(a.y, (std::min)(b.y, c.y)) > y1)
                        continue;
                    const Vec3 n = Cross(b - a, c - a);
                    if (std::fabs(n.z) > 1e-3f * (std::fabs(n.x) + std::fabs(n.y)) && n.z != 0) {
                        const float sx = -n.x / n.z, sy = -n.y / n.z;
                        high = (std::min)(high, a.z + (std::max)(sx * (x0 - a.x), sx * (x1 - a.x)) + (std::max)(sy * (y0 - a.y), sy * (y1 - a.y)));
                    }
                    top = (std::max)(top, high);
                }
            }
    }
    return top;
}
inline void WeatherCoverColumns(const WeatherCoverMesh &mesh, WeatherCoverBake &bake, size_t first, size_t last) {
    const auto &l = bake.layout;
    const Vec3 cell = l.Cell();
    const float top = (std::max)(l.high.z, mesh.grid->high.z) + 1, range = top - l.low.z + 1;
    static const float offsets[5][2] = {{0, 0}, {-.25f, -.25f}, {.25f, -.25f}, {-.25f, .25f}, {.25f, .25f}};
    for (size_t column = first; column < last; ++column) {
        const unsigned x = unsigned(column % l.nx), y = unsigned(column / l.nx);
        const Vec3 centre = l.Centre(x, y, 0);
        float hits[5] = {-1e30f, -1e30f, -1e30f, -1e30f, -1e30f};
        for (int k = 0; k < 5; ++k) {
            SurfaceGridRayHit hit;
            if (mesh.Ray({centre.x + offsets[k][0] * cell.x, centre.y + offsets[k][1] * cell.y, top}, {0, 0, -1}, range, &hit))
                hits[k] = top - hit.distance;
        }
        bake.colMaxHitZ[column] = WeatherCoverTop(mesh, centre.x - .5f * cell.x, centre.y - .5f * cell.y,
                                                  centre.x + .5f * cell.x, centre.y + .5f * cell.y);
        for (unsigned z = 0; z < l.nz; ++z) {
            const float zc = l.low.z + (z + .5f) * cell.z;
            int clear = 0;
            for (int k = 0; k < 5; ++k)
                if (hits[k] < zc) ++clear;
            const bool centerClear = hits[0] < zc;
            const size_t idx = l.Index(x, y, z);
            bake.open[idx] = (clear >= 3 || (clear == 2 && centerClear)) ? 1 : 0;
            bake.openFrac[idx] = (clear >= 2) ? (float(clear) * .2f) : 0.f;
        }
    }
}
// Voxels [first,last): which of the three neighbours on the positive side each is joined to. Two
// open voxels well above any geometry in either column are joined without asking; at or below
// colMaxHitZ + cell.z we still cast so freestanding thin outdoor yard walls, curbs and parapets
// appear in bake.joins for wallProximity, cornerConcavity and slantSky.
// A JOIN NEEDS A REAL OPENING. Five parallel rays cross the face between the two voxels (through its
// centre and 0.15 of a voxel out each way across it, close enough to stay on the centre's side of a roof):
// the centre one and most of them must get through. A doorway or a window is clear across most of
// the face and joins; a mesh seam or crack does not.
inline void WeatherCoverJoins(const WeatherCoverMesh &mesh, WeatherCoverBake &bake, size_t first, size_t last) {
    const auto &l = bake.layout;
    const Vec3 cell = l.Cell();
    const size_t stride[3] = {1, l.nx, size_t(l.nx) * l.ny};
    const unsigned dims[3] = {l.nx, l.ny, l.nz};
    const Vec3 axes[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    const float lengths[3] = {cell.x, cell.y, cell.z};
    static const float offsets[5][2] = {{0, 0}, {-.15f, -.15f}, {.15f, -.15f}, {-.15f, .15f}, {.15f, .15f}};
    const bool hasMaxZ = bake.colMaxHitZ.size() == size_t(l.nx) * l.ny;
    for (size_t i = first; i < last; ++i) {
        const unsigned at[3] = {unsigned(i % l.nx), unsigned(i / l.nx % l.ny), unsigned(i / stride[2])};
        const Vec3 centre = l.Centre(at[0], at[1], at[2]);
        const size_t colI = size_t(at[1]) * l.nx + at[0];
        uint8_t bits = 0;
        for (int a = 0; a < 3; ++a) {
            if (at[a] + 1 >= dims[a]) continue;
            const size_t j = i + stride[a];
            if (bake.open[i] && bake.open[j]) {
                bool clearAbove = true;
                if (hasMaxZ) {
                    const size_t colJ = a == 0 ? colI + 1 : (a == 1 ? colI + l.nx : colI);
                    const float maxHit = (std::max)(bake.colMaxHitZ[colI], bake.colMaxHitZ[colJ]);
                    clearAbove = centre.z > maxHit + cell.z;
                }
                if (clearAbove) {
                    bits |= uint8_t(1 << a);
                    continue;
                }
            }
            const int u = (a + 1) % 3, v = (a + 2) % 3;
            // The centre must be clear (as one ray always required), and so must most of the five: a
            // voxel cut by a roof or a wall top has offset rays above it that are clear while the
            // centre, which is what the voxel stands for, is not.
            int clear = 0;
            for (int k = 0; k < 5 && clear < 3 && clear + (5 - k) >= 3 && (k == 0 || clear > 0); ++k) {
                Vec3 origin = centre;
                (&origin.x)[u] += offsets[k][0] * lengths[u];
                (&origin.x)[v] += offsets[k][1] * lengths[v];
                if (!mesh.Ray(origin, axes[a], lengths[a])) ++clear;
            }
            if (clear >= 3) bits |= uint8_t(1 << a);
        }
        bake.joins[i] = bits;
    }
}
// The joined neighbours of voxel i, as indices. Returns how many.
inline int WeatherCoverNeighbours(const WeatherCoverBake &bake, size_t i, size_t out[6]) {
    const auto &l = bake.layout;
    const size_t stride[3] = {1, l.nx, size_t(l.nx) * l.ny};
    const unsigned at[3] = {unsigned(i % l.nx), unsigned(i / l.nx % l.ny), unsigned(i / stride[2])};
    int n = 0;
    for (int a = 0; a < 3; ++a) {
        if (bake.joins[i] & (1 << a)) out[n++] = i + stride[a];
        if (at[a] > 0 && (bake.joins[i - stride[a]] & (1 << a))) out[n++] = i - stride[a];
    }
    return n;
}
// Spreads open air under cover. `parallel(count, body)` runs body(first,last) over [0,count), on as
// many threads as the caller likes: voxels are swept in two colours (a checkerboard), and a voxel's
// neighbours are all the other colour, so one colour can be swept from any number of threads.
template <class Parallel> inline void WeatherCoverSolve(WeatherCoverBake &bake, Parallel parallel) {
    const auto &l = bake.layout;
    const size_t cells = l.Cells();
    // The covered voxels within reach of open air, by breadth-first steps through the joins.
    std::vector<uint8_t> steps(cells, 255);
    std::vector<uint32_t> front, next, active[2];
    const bool hasFrac = bake.openFrac.size() == cells;
    for (size_t i = 0; i < cells; ++i) {
        const float seed = (hasFrac && bake.openFrac[i] > 0.f) ? bake.openFrac[i] : 1.f;
        bake.exposure[i] = bake.open[i] ? seed : 0.f;
        if (!bake.open[i]) continue;
        steps[i] = 0;
        size_t around[6];
        const int n = WeatherCoverNeighbours(bake, i, around);
        for (int k = 0; k < n; ++k)
            if (!bake.open[around[k]]) {
                front.push_back(uint32_t(i));
                break;
            }
    }
    for (unsigned step = 1; step <= kWeatherCoverReach && !front.empty(); ++step) {
        next.clear();
        for (const uint32_t i : front) {
            size_t around[6];
            const int n = WeatherCoverNeighbours(bake, i, around);
            for (int k = 0; k < n; ++k) {
                const size_t j = around[k];
                if (steps[j] != 255) continue;
                steps[j] = uint8_t(step);
                next.push_back(uint32_t(j));
                const unsigned x = unsigned(j % l.nx), y = unsigned(j / l.nx % l.ny), z = unsigned(j / (size_t(l.nx) * l.ny));
                active[(x + y + z) & 1].push_back(uint32_t(j));
            }
        }
        front.swap(next);
    }
    const Vec3 cell = l.Cell();
    const float keep = 1 - WeatherCoverLoss((cell.x + cell.y + cell.z) / 3);
    for (unsigned sweep = 0; sweep < kWeatherCoverSweeps; ++sweep)
        for (const auto &colour : active)
            parallel(colour.size(), [&](size_t first, size_t last) {
                for (size_t k = first; k < last; ++k) {
                    const size_t i = colour[k];
                    size_t around[6];
                    const int n = WeatherCoverNeighbours(bake, i, around);
                    float sum = 0;
                    for (int q = 0; q < n; ++q) sum += bake.exposure[around[q]];
                    const float localKeep = keep * (n <= 2 ? .84f : (n == 3 ? .92f : 1.f));
                    bake.exposure[i] = n ? localKeep * sum / n : 0.f;
                }
            });
    // FLOORS. A lookup half a voxel above a floor blends in the voxel under it, which is inside the
    // ground and holds nothing. That voxel takes the value of the air above it, so a floor reads
    // what the air over it holds. Downward only: sideways it would carry a street into the room
    // behind a thin wall.
    const size_t layer = size_t(l.nx) * l.ny;
    for (size_t i = 0; i + layer < cells; ++i)
        if (steps[i] == 255 && steps[i + layer] != 255) bake.exposure[i] = bake.exposure[i + layer];
}
// TRAFFIC, after WeatherCoverSolve. Its sources are the rooms: covered voxels that open air does not
// reach but that are joined to it somewhere (a voxel inside a wall or under the ground is joined to
// nothing outside and is no room). From them it spreads through the joins, into the open as well,
// and loses more per step than open air does.
template <class Parallel> inline void WeatherCoverTraffic(WeatherCoverBake &bake, Parallel parallel) {
    const auto &l = bake.layout;
    const size_t cells = l.Cells();
    // Everything joined to open air, however far in.
    std::vector<uint8_t> air(cells, 0);
    std::vector<uint32_t> front, next;
    for (size_t i = 0; i < cells; ++i)
        if (bake.open[i]) {
            air[i] = 1;
            front.push_back(uint32_t(i));
        }
    while (!front.empty()) {
        next.clear();
        for (const uint32_t i : front) {
            size_t around[6];
            const int n = WeatherCoverNeighbours(bake, i, around);
            for (int k = 0; k < n; ++k)
                if (!air[around[k]]) {
                    air[around[k]] = 1;
                    next.push_back(uint32_t(around[k]));
                }
        }
        front.swap(next);
    }
    std::vector<uint8_t> steps(cells, 255);
    std::vector<uint32_t> active[2];
    front.clear();
    for (size_t i = 0; i < cells; ++i) {
        const bool room = air[i] && !bake.open[i] && bake.exposure[i] < kWeatherIndoors;
        bake.traffic[i] = room ? 1.f : 0.f;
        if (room) {
            steps[i] = 0;
            front.push_back(uint32_t(i));
        }
    }
    for (unsigned step = 1; step <= kWeatherTrafficReach && !front.empty(); ++step) {
        next.clear();
        for (const uint32_t i : front) {
            size_t around[6];
            const int n = WeatherCoverNeighbours(bake, i, around);
            for (int k = 0; k < n; ++k) {
                const size_t j = around[k];
                if (steps[j] != 255) continue;
                steps[j] = uint8_t(step);
                next.push_back(uint32_t(j));
                const unsigned x = unsigned(j % l.nx), y = unsigned(j / l.nx % l.ny), z = unsigned(j / (size_t(l.nx) * l.ny));
                active[(x + y + z) & 1].push_back(uint32_t(j));
            }
        }
        front.swap(next);
    }
    const Vec3 cell = l.Cell();
    const float keep = 1 - WeatherCoverLoss((cell.x + cell.y + cell.z) / 3, kWeatherTrafficStepKeep);
    for (unsigned sweep = 0; sweep < kWeatherTrafficSweeps; ++sweep)
        for (const auto &colour : active)
            parallel(colour.size(), [&](size_t first, size_t last) {
                for (size_t k = first; k < last; ++k) {
                    const size_t i = colour[k];
                    size_t around[6];
                    const int n = WeatherCoverNeighbours(bake, i, around);
                    float sum = 0;
                    for (int q = 0; q < n; ++q) sum += bake.traffic[around[q]];
                    bake.traffic[i] = n ? keep * sum / n : 0.f;
                }
            });
    // Floors, as for open air: the voxel in the ground under a floor takes the value above it.
    const size_t layer = size_t(l.nx) * l.ny;
    for (size_t i = 0; i + layer < cells; ++i)
        if (!air[i]) bake.traffic[i] = bake.traffic[i + layer];
}
// Reachable air mask shared by WeatherCoverDriftFields and WeatherCoverSlantSky.
inline std::vector<uint8_t> WeatherCoverAirMask(const WeatherCoverBake &bake) {
    const size_t cells = bake.layout.Cells();
    std::vector<uint8_t> air(cells, 0);
    std::vector<uint32_t> front, next;
    for (size_t i = 0; i < cells; ++i)
        if (bake.open[i]) {
            air[i] = 1;
            front.push_back(uint32_t(i));
        }
    while (!front.empty()) {
        next.clear();
        for (const uint32_t i : front) {
            size_t around[6];
            const int n = WeatherCoverNeighbours(bake, i, around);
            for (int k = 0; k < n; ++k)
                if (!air[around[k]]) {
                    air[around[k]] = 1;
                    next.push_back(uint32_t(around[k]));
                }
        }
        front.swap(next);
    }
    return air;
}
// 3D WALL PROXIMITY & CONCAVE INNER-CORNER POCKETS (Slab 0 B & A), computed purely from bake.joins
// with zero extra triangle raycasts. Distinguishes open ground / outer convex corners (0.0), flat
// walls (~0.22), 90-degree inner corners (~0.78), and 3-sided alcoves (1.0), diffusing horizontally
// through open joins only so drift fields never bleed through solid walls.
template <class Parallel> inline void WeatherCoverDriftFields(WeatherCoverBake &bake, Parallel parallel) {
    const auto &l = bake.layout;
    const size_t cells = l.Cells(), layer = size_t(l.nx) * l.ny;
    bake.wallProx.assign(cells, 0.f);
    bake.cornerConc.assign(cells, 0.f);
    if (!cells) return;
    const std::vector<uint8_t> air = WeatherCoverAirMask(bake);
    std::vector<uint8_t> floorDist(cells, 255);
    for (size_t col = 0; col < layer; ++col) {
        uint8_t dist = 255;
        for (unsigned z = 0; z < l.nz; ++z) {
            const size_t idx = size_t(z) * layer + col;
            if (!air[idx]) {
                dist = 255;
                continue;
            }
            const bool floorBelow = (z == 0) || !(bake.joins[idx - layer] & kCoverJoinZ);
            dist = floorBelow ? 0 : (dist < 254 ? uint8_t(dist + 1) : uint8_t(254));
            floorDist[idx] = dist;
        }
    }
    auto blocked = [&](size_t idx, unsigned x, unsigned y, int dir) -> bool {
        if (dir == 0) return (x + 1 < l.nx) && !(bake.joins[idx] & kCoverJoinX);
        if (dir == 1) return (x > 0) && !(bake.joins[idx - 1] & kCoverJoinX);
        if (dir == 2) return (y + 1 < l.ny) && !(bake.joins[idx] & kCoverJoinY);
        return (y > 0) && !(bake.joins[idx - l.nx] & kCoverJoinY);
    };
    std::vector<float> wallSeed(cells, 0.f), cornerSeed(cells, 0.f);
    std::vector<uint32_t> active[2];
    for (unsigned z = 0; z < l.nz; ++z)
        for (unsigned y = 0; y < l.ny; ++y)
            for (unsigned x = 0; x < l.nx; ++x) {
                const size_t i = l.Index(x, y, z);
                if (!air[i] || floorDist[i] > 6) continue;
                active[(x + y + z) & 1].push_back(uint32_t(i));
                if (floorDist[i] > 5) continue;
                const bool blkPX = blocked(i, x, y, 0), blkNX = blocked(i, x, y, 1);
                const bool blkPY = blocked(i, x, y, 2), blkNY = blocked(i, x, y, 3);
                const int hBlk = int(blkPX) + int(blkNX) + int(blkPY) + int(blkNY);
                if (!hBlk) continue;
                wallSeed[i] = 1.f;
                const bool bx = blkPX || blkNX, by = blkPY || blkNY;
                if (bx && by) {
                    cornerSeed[i] = hBlk >= 3 ? 1.f : .78f;
                } else if (hBlk == 2) {
                    cornerSeed[i] = .30f; // narrow corridor between parallel walls
                } else {
                    bool adjPerp = false, continuesWall = false;
                    if (bx) {
                        const int wallDir = blkPX ? 0 : 1;
                        if (y + 1 < l.ny && (bake.joins[i] & kCoverJoinY)) {
                            const size_t nb = i + l.nx;
                            if (blocked(nb, x, y + 1, wallDir)) continuesWall = true;
                            if (blocked(nb, x, y + 1, 2)) adjPerp = true;
                        }
                        if (y > 0 && (bake.joins[i - l.nx] & kCoverJoinY)) {
                            const size_t nb = i - l.nx;
                            if (blocked(nb, x, y - 1, wallDir)) continuesWall = true;
                            if (blocked(nb, x, y - 1, 3)) adjPerp = true;
                        }
                    } else {
                        const int wallDir = blkPY ? 2 : 3;
                        if (x + 1 < l.nx && (bake.joins[i] & kCoverJoinX)) {
                            const size_t nb = i + 1;
                            if (blocked(nb, x + 1, y, wallDir)) continuesWall = true;
                            if (blocked(nb, x + 1, y, 0)) adjPerp = true;
                        }
                        if (x > 0 && (bake.joins[i - 1] & kCoverJoinX)) {
                            const size_t nb = i - 1;
                            if (blocked(nb, x - 1, y, wallDir)) continuesWall = true;
                            if (blocked(nb, x - 1, y, 1)) adjPerp = true;
                        }
                    }
                    cornerSeed[i] = adjPerp ? .48f : (continuesWall ? .22f : .08f);
                }
            }
    bake.wallProx = wallSeed;
    bake.cornerConc = cornerSeed;
    auto horizStep = [&](const std::vector<float> &field, const std::vector<float> &seed,
                         std::vector<float> &dst, float decay, float maxMix, bool carryUp) {
        for (const auto &colour : active)
            parallel(colour.size(), [&](size_t first, size_t last) {
                for (size_t k = first; k < last; ++k) {
                    const size_t i = colour[k];
                    const unsigned x = unsigned(i % l.nx), y = unsigned(i / l.nx % l.ny), z = unsigned(i / layer);
                    float sum = 0.f, hi = 0.f;
                    int n = 0;
                    auto tap = [&](size_t j) {
                        const float v = field[j];
                        sum += v;
                        hi = (std::max)(hi, v);
                        ++n;
                    };
                    if (x + 1 < l.nx && (bake.joins[i] & kCoverJoinX)) tap(i + 1);
                    if (x > 0 && (bake.joins[i - 1] & kCoverJoinX)) tap(i - 1);
                    if (y + 1 < l.ny && (bake.joins[i] & kCoverJoinY)) tap(i + l.nx);
                    if (y > 0 && (bake.joins[i - l.nx] & kCoverJoinY)) tap(i - l.nx);
                    float val = seed[i];
                    if (n > 0) val = (std::max)(val, decay * (maxMix * hi + (1.f - maxMix) * (sum / n)));
                    if (carryUp && z > 0 && floorDist[i] <= 5 && (bake.joins[i - layer] & kCoverJoinZ))
                        val = (std::max)(val, field[i - layer] * .76f);
                    dst[i] = std::clamp(val, 0.f, 1.f);
                }
            });
    };
    for (int sweep = 0; sweep < 5; ++sweep) horizStep(bake.wallProx, wallSeed, bake.wallProx, .74f, .65f, false);
    for (int sweep = 0; sweep < 4; ++sweep) horizStep(bake.cornerConc, cornerSeed, bake.cornerConc, .68f, .60f, true);
    for (size_t i = 0; i + layer < cells; ++i)
        if (!air[i] && air[i + layer]) {
            bake.wallProx[i] = bake.wallProx[i + layer];
            bake.cornerConc[i] = bake.cornerConc[i + layer];
        }
}
// 4-BEARING DIRECTIONAL SLANT-SKY VISIBILITY (Slab 1: N/+Y, E/+X, S/-Y, W/-X), traced top-down
// through bake.joins in O(Cells) with zero extra triangle raycasts. Distinguishes exposed open
// roofs (mean ~1.0) from open-top courtyard/alley gaps (mean ~0.15-0.65) and drives windward vs
// leeward overhang spillover without a per-pixel SkyTap ray loop.
template <class Parallel> inline void WeatherCoverSlantSky(WeatherCoverBake &bake, Parallel parallel) {
    const auto &l = bake.layout;
    const size_t cells = l.Cells(), layer = size_t(l.nx) * l.ny;
    bake.slantN.assign(cells, 0.f);
    bake.slantE.assign(cells, 0.f);
    bake.slantS.assign(cells, 0.f);
    bake.slantW.assign(cells, 0.f);
    if (!cells) return;
    const std::vector<uint8_t> air = WeatherCoverAirMask(bake);
    struct Bearing { int dx, dy; std::vector<float> *dst; };
    Bearing bearings[4] = {
        {0, 1, &bake.slantN}, {1, 0, &bake.slantE}, {0, -1, &bake.slantS}, {-1, 0, &bake.slantW}};
    std::vector<float> tmp(cells, 0.f);
    for (auto &b : bearings) {
        auto &out = *b.dst;
        for (int zi = int(l.nz) - 1; zi >= 0; --zi) {
            const unsigned z = unsigned(zi);
            const size_t zBase = size_t(z) * layer;
            parallel(layer, [&](size_t first, size_t last) {
                for (size_t col = first; col < last; ++col) {
                    const unsigned x = unsigned(col % l.nx), y = unsigned(col / l.nx);
                    const size_t i = zBase + col;
                    if (z + 1 >= l.nz) {
                        out[i] = bake.open[i] ? 1.f : 0.f;
                        continue;
                    }
                    const int nx = int(x) + b.dx, ny = int(y) + b.dy;
                    if (nx < 0 || nx >= int(l.nx) || ny < 0 || ny >= int(l.ny)) {
                        out[i] = bake.open[i] ? 1.f : ((bake.joins[i] & kCoverJoinZ) ? out[i + layer] : 0.f);
                        continue;
                    }
                    const size_t iH = zBase + size_t(ny) * l.nx + size_t(nx);
                    const size_t iV = i + layer;
                    const size_t iDiag = iH + layer;
                    auto joinedH = [&](size_t a) -> bool {
                        if (b.dx > 0) return (bake.joins[a] & kCoverJoinX) != 0;
                        if (b.dx < 0) return (bake.joins[a - 1] & kCoverJoinX) != 0;
                        if (b.dy > 0) return (bake.joins[a] & kCoverJoinY) != 0;
                        return (bake.joins[a - l.nx] & kCoverJoinY) != 0;
                    };
                    const bool pathHV = joinedH(i) && ((bake.joins[iH] & kCoverJoinZ) != 0);
                    const bool pathVH = ((bake.joins[i] & kCoverJoinZ) != 0) && joinedH(iV);
                    if (pathHV && pathVH) out[i] = out[iDiag];
                    else if (pathHV || pathVH) out[i] = out[iDiag] * .55f;
                    else out[i] = 0.f;
                }
            });
        }
        // One gentle horizontal smoothing pass through open joins softens 16-unit voxel steps.
        parallel(cells, [&](size_t first, size_t last) {
            for (size_t i = first; i < last; ++i) {
                if (!air[i]) { tmp[i] = out[i]; continue; }
                const unsigned x = unsigned(i % l.nx), y = unsigned(i / l.nx % l.ny);
                float sum = out[i] * 2.f;
                int w = 2;
                if (x + 1 < l.nx && (bake.joins[i] & kCoverJoinX)) { sum += out[i + 1]; ++w; }
                if (x > 0 && (bake.joins[i - 1] & kCoverJoinX)) { sum += out[i - 1]; ++w; }
                if (y + 1 < l.ny && (bake.joins[i] & kCoverJoinY)) { sum += out[i + l.nx]; ++w; }
                if (y > 0 && (bake.joins[i - l.nx] & kCoverJoinY)) { sum += out[i - l.nx]; ++w; }
                tmp[i] = sum / float(w);
            }
        });
        out.swap(tmp);
        for (size_t i = 0; i + layer < cells; ++i)
            if (!air[i] && air[i + layer]) out[i] = out[i + layer];
    }
}
// STORED AS THE EIGHTH ROOT. Between a street (1) and the room behind a thin wall (0) a trilinear
// lookup has nothing to go on and blends the two. Blending eighth roots and raising the result to
// the eighth power keeps that blend under 20 % until the lookup is less than a fifth of a voxel
// from the street's own voxel, so the wall leaks about 3 units and not 13. Under cover the value
// falls by a fixed share per step, which an eighth root keeps linear.
inline uint8_t WeatherCoverEncode(float exposure) {
    if (exposure <= 0.f) return 0;
    if (exposure >= 1.f) return 255;
    return uint8_t(std::lround(255 * std::pow(exposure, .125f)));
}
inline uint8_t WeatherCoverEncodeLinear(float v) {
    return uint8_t(std::lround(std::clamp(v, 0.f, 1.f) * 255.f));
}
inline float WeatherCoverDecode(float stored) {
    const float a = stored * stored, b = a * a;
    return b * b;
}
// 2-slab RGBA8 texture laid out as Width = 2*nx, Height = ny, Depth = nz:
// every (y,z) row interleaves [Slab0 row (nx RGBA8) | Slab1 row (nx RGBA8)].
// Slab 0: (exposure^1/8, traffic^1/8, wallProx, cornerConc).
// Slab 1: (slantN, slantE, slantS, slantW).
inline std::vector<uint8_t> WeatherCoverTexels(const WeatherCoverBake &bake) {
    const auto &l = bake.layout;
    const size_t cells = l.Cells();
    std::vector<uint8_t> texels(cells * 8, 0);
    const bool hasDrift = bake.wallProx.size() == cells && bake.cornerConc.size() == cells;
    const bool hasSlant = bake.slantN.size() == cells && bake.slantE.size() == cells &&
                          bake.slantS.size() == cells && bake.slantW.size() == cells;
    for (unsigned z = 0; z < l.nz; ++z)
        for (unsigned y = 0; y < l.ny; ++y) {
            const size_t rowTexels = (size_t(z) * l.ny + y) * (size_t(l.nx) * 2);
            for (unsigned x = 0; x < l.nx; ++x) {
                const size_t idx = l.Index(x, y, z);
                const size_t p0 = (rowTexels + x) * 4;
                texels[p0 + 0] = WeatherCoverEncode(bake.exposure[idx]);
                texels[p0 + 1] = WeatherCoverEncode(bake.traffic[idx]);
                texels[p0 + 2] = hasDrift ? WeatherCoverEncodeLinear(bake.wallProx[idx]) : 0;
                texels[p0 + 3] = hasDrift ? WeatherCoverEncodeLinear(bake.cornerConc[idx]) : 0;
                const size_t p1 = (rowTexels + l.nx + x) * 4;
                texels[p1 + 0] = hasSlant ? WeatherCoverEncodeLinear(bake.slantN[idx]) : 255;
                texels[p1 + 1] = hasSlant ? WeatherCoverEncodeLinear(bake.slantE[idx]) : 255;
                texels[p1 + 2] = hasSlant ? WeatherCoverEncodeLinear(bake.slantS[idx]) : 255;
                texels[p1 + 3] = hasSlant ? WeatherCoverEncodeLinear(bake.slantW[idx]) : 255;
            }
        }
    return texels;
}
// Compact 1-byte/voxel open-air exposure array extracted from the 2-slab RGBA8 texture for CPU
// queries (WeatherCoverAt, WeatherCoverTopOf, WriteWeatherCoverPlan), saving ~87.5% permanent RAM.
inline std::vector<uint8_t> WeatherCoverExposureTexels(const WeatherCoverLayout &l, const std::vector<uint8_t> &rgba2Slab) {
    const size_t cells = l.Cells();
    if (rgba2Slab.size() != cells * 8) return {};
    std::vector<uint8_t> out(cells);
    for (unsigned z = 0; z < l.nz; ++z)
        for (unsigned y = 0; y < l.ny; ++y) {
            const size_t rowTexels = (size_t(z) * l.ny + y) * (size_t(l.nx) * 2);
            for (unsigned x = 0; x < l.nx; ++x)
                out[l.Index(x, y, z)] = rgba2Slab[(rowTexels + x) * 4];
        }
    return out;
}
inline float WeatherCoverSampleExposure(const WeatherCoverLayout &l, const std::vector<uint8_t> &exposure1B, Vec3 p) {
    if (exposure1B.size() != l.Cells()) return 0.f;
    const Vec3 cell = l.Cell();
    const float g[3] = {(p.x - l.low.x) / cell.x - .5f, (p.y - l.low.y) / cell.y - .5f, (p.z - l.low.z) / cell.z - .5f};
    const unsigned dims[3] = {l.nx, l.ny, l.nz};
    int base[3];
    float f[3];
    for (int a = 0; a < 3; ++a) {
        const float c = std::clamp(g[a], 0.f, float(dims[a] - 1));
        base[a] = (std::min)(int(c), int(dims[a]) - 1);
        f[a] = c - base[a];
    }
    float sum = 0;
    for (int k = 0; k < 8; ++k) {
        const unsigned x = (std::min)(unsigned(base[0] + (k & 1)), l.nx - 1), y = (std::min)(unsigned(base[1] + (k >> 1 & 1)), l.ny - 1),
                       z = (std::min)(unsigned(base[2] + (k >> 2)), l.nz - 1);
        sum += exposure1B[l.Index(x, y, z)] / 255.f * (k & 1 ? f[0] : 1 - f[0]) * (k & 2 ? f[1] : 1 - f[1]) * (k & 4 ? f[2] : 1 - f[2]);
    }
    return WeatherCoverDecode(sum);
}
// What the shader reads at a world point from the 2-slab RGBA8 texture: slab 0 (exposure, traffic,
// wallProx, cornerConc) or slab 1 (slantN, slantE, slantS, slantW), channel 0..3.
inline float WeatherCoverSample(const WeatherCoverLayout &l, const std::vector<uint8_t> &texels, Vec3 p,
                                unsigned channel = 0, unsigned slab = 0) {
    if (texels.size() != l.Cells() * 8 || channel >= 4 || slab >= 2) return 0.f;
    const Vec3 cell = l.Cell();
    const float g[3] = {(p.x - l.low.x) / cell.x - .5f, (p.y - l.low.y) / cell.y - .5f, (p.z - l.low.z) / cell.z - .5f};
    const unsigned dims[3] = {l.nx, l.ny, l.nz};
    int base[3];
    float f[3];
    for (int a = 0; a < 3; ++a) {
        const float c = std::clamp(g[a], 0.f, float(dims[a] - 1));
        base[a] = (std::min)(int(c), int(dims[a]) - 1);
        f[a] = c - base[a];
    }
    float sum = 0;
    for (int k = 0; k < 8; ++k) {
        const unsigned x = (std::min)(unsigned(base[0] + (k & 1)), l.nx - 1), y = (std::min)(unsigned(base[1] + (k >> 1 & 1)), l.ny - 1),
                       z = (std::min)(unsigned(base[2] + (k >> 2)), l.nz - 1);
        const size_t rowTexels = (size_t(z) * l.ny + y) * (size_t(l.nx) * 2);
        const size_t at = (rowTexels + size_t(slab) * l.nx + x) * 4 + channel;
        sum += texels[at] / 255.f * (k & 1 ? f[0] : 1 - f[0]) * (k & 2 ? f[1] : 1 - f[1]) * (k & 4 ? f[2] : 1 - f[2]);
    }
    return (slab == 0 && channel < 2) ? WeatherCoverDecode(sum) : sum;
}
} // namespace Filmmaker::Environment
