// Ported from ValveResourceFormat 20.0 (MIT): RubikonPhysics/*, PhysAggregateData.cs,
// Model.GetEmbeddedPhys and GltfModelExporter.Physics.cs (geometry only).
#include "MapPhysics.h"
#include "MapEntities.h"
#include "MapGeometry.h"

#include <cmath>
#include <cstring>

namespace Filmmaker::MapData {
namespace {

using Vec3 = std::array<float, 3>;

Vec3 ToVec3(const Kv3 &v) { return {float(v.At(0).Number()), float(v.At(1).Number()), float(v.At(2).Number())}; }

// Raw bytes of a field that is either a binary blob or an array of byte-sized integers.
std::vector<uint8_t> Bytes(const Kv3 &v) {
    if (v.type == Kv3::Type::Blob) return v.blob;
    std::vector<uint8_t> out;
    out.reserve(v.arr.size());
    for (const Kv3 &e : v.arr) out.push_back(uint8_t(e.Integer()));
    return out;
}

template <class T> std::vector<T> Cast(const std::vector<uint8_t> &bytes) {
    std::vector<T> out(bytes.size() / sizeof(T));
    if (!out.empty()) std::memcpy(out.data(), bytes.data(), out.size() * sizeof(T));
    return out;
}

void ReadVertices(const Kv3 &shape, std::vector<Vec3> &out) {
    out.clear();
    const Kv3 &v = shape["m_Vertices"];
    if (v.type != Kv3::Type::Blob) {
        out.reserve(v.arr.size());
        for (const Kv3 &e : v.arr) out.push_back(ToVec3(e));
        return;
    }
    // Since 2023-11 hulls index explicit positions; m_Vertices then holds byte indices.
    const Kv3 &posField = shape.Find("m_VertexPositions") ? shape["m_VertexPositions"] : v;
    if (posField.type == Kv3::Type::Blob) {
        const size_t n = posField.blob.size() / sizeof(Vec3);
        out.resize(n);
        if (n) std::memcpy(out.data(), posField.blob.data(), n * sizeof(Vec3));
        return;
    }
    const auto raw = Bytes(posField);
    const size_t n = raw.size() / sizeof(Vec3);
    out.resize(n);
    if (n) std::memcpy(out.data(), raw.data(), n * sizeof(Vec3));
}

struct Edge { uint8_t next, twin, origin, face; };

// Row-major 3x4 (or 4x4) pose: Vector3.Transform with the matrix VRF builds from it.
struct Pose {
    float m[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    Vec3 Apply(const Vec3 &p) const {
        return {p[0] * m[0] + p[1] * m[1] + p[2] * m[2] + m[3], p[0] * m[4] + p[1] * m[5] + p[2] * m[6] + m[7],
                p[0] * m[8] + p[1] * m[9] + p[2] * m[10] + m[11]};
    }
};

template <class EmitTri> void Sphere(EmitTri &&emit, Vec3 c, float r) {
    const int lat = 16, lon = 16;
    Vec3 v[(lat + 1) * (lon + 1)];
    for (int a = 0; a <= lat; ++a) {
        const float theta = a * 3.14159265358979f / lat, st = std::sin(theta), ct = std::cos(theta);
        for (int b = 0; b <= lon; ++b) {
            const float phi = b * 6.28318530717959f / lon;
            const Vec3 n{std::cos(phi) * st, ct, std::sin(phi) * st};
            v[a * (lon + 1) + b] = {c[0] + n[0] * r, c[1] + n[1] * r, c[2] + n[2] * r};
        }
    }
    for (int a = 0; a < lat; ++a)
        for (int b = 0; b < lon; ++b) {
            const int first = a * (lon + 1) + b, second = first + lon + 1;
            emit(v[first], v[second], v[first + 1]);
            emit(v[second], v[second + 1], v[first + 1]);
        }
}

Vec3 Normalize(Vec3 v) {
    const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    return {v[0] / l, v[1] / l, v[2] / l};
}
Vec3 Cross(Vec3 a, Vec3 b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }

template <class EmitTri> void Capsule(EmitTri &&emit, Vec3 s, Vec3 e, float r) {
    const Vec3 d = Normalize({e[0] - s[0], e[1] - s[1], e[2] - s[2]});
    const float len = std::sqrt((e[0] - s[0]) * (e[0] - s[0]) + (e[1] - s[1]) * (e[1] - s[1]) + (e[2] - s[2]) * (e[2] - s[2]));
    const Vec3 c{(s[0] + e[0]) * .5f, (s[1] + e[1]) * .5f, (s[2] + e[2]) * .5f};
    const Vec3 right = Normalize(Cross(d, std::fabs(d[1]) < .9f ? Vec3{0, 1, 0} : Vec3{1, 0, 0})), up = Cross(right, d);
    const int segments = 16, rings = 8;
    Vec3 v[(rings + 1) * (segments + 1)];
    for (int ring = 0; ring <= rings; ++ring) {
        const float y = (float(ring) / rings - .5f) * len;
        const Vec3 p{c[0] + d[0] * y, c[1] + d[1] * y, c[2] + d[2] * y};
        for (int seg = 0; seg <= segments; ++seg) {
            const float angle = seg * 6.28318530717959f / segments, x = std::cos(angle) * r, z = std::sin(angle) * r;
            const Vec3 n = Normalize({right[0] * x + up[0] * z, right[1] * x + up[1] * z, right[2] * x + up[2] * z});
            v[ring * (segments + 1) + seg] = {p[0] + n[0] * r, p[1] + n[1] * r, p[2] + n[2] * r};
        }
    }
    for (int ring = 0; ring < rings; ++ring)
        for (int seg = 0; seg < segments; ++seg) {
            const int cur = ring * (segments + 1) + seg, next = cur + segments + 1;
            emit(v[cur], v[next], v[cur + 1]);
            emit(v[next], v[next + 1], v[cur + 1]);
        }
    Sphere(emit, s, r);
    Sphere(emit, e, r);
}

std::string GroupName(const Kv3 &attributes, const std::string &surface) {
    const Kv3 *tags = attributes.Find("m_InteractAsStrings");
    if (!tags) tags = attributes.Find("m_PhysicsTagStrings");
    const std::string group = attributes["m_CollisionGroupString"].Str();
    std::string name = "physics_group";
    if (!group.empty() && _stricmp(group.c_str(), "default") != 0) name = "physics_" + group;
    if (tags && !tags->arr.empty()) {
        name = "physics";
        for (const Kv3 &t : tags->arr) name += "_" + t.Str();
    }
    if (!surface.empty() && _stricmp(surface.c_str(), "default") != 0) name += "_" + surface;
    return name;
}

Kv3 LoadPhysics(const Vpk &package, const std::string &map) {
    std::vector<uint8_t> bytes;
    const std::string base = "maps/" + map + "/world_physics";
    if (package.Read(base + ".vphys_c", bytes)) return ResourceView(bytes.data(), bytes.size()).Kv3Block("DATA");
    if (!package.Read(base + ".vmdl_c", bytes)) throw MapDataError("map has no world physics");
    ResourceView model(bytes.data(), bytes.size());
    const Kv3 ctrl = model.Kv3Block("CTRL");
    const Kv3 &embedded = ctrl["embedded_physics"];
    if (embedded.IsNull()) throw MapDataError("world physics model has no embedded physics");
    const int64_t index = embedded["phys_data_block"].Integer(-1);
    if (index < 0 || size_t(index) >= model.Blocks().size()) throw MapDataError("invalid embedded physics block");
    return model.Kv3Block(model.Blocks()[size_t(index)]);
}

enum class ShapeKind : uint8_t { Sphere, Capsule, Hull, Mesh };
struct ShapeRef {
    size_t part = 0;
    ShapeKind kind = ShapeKind::Hull;
    const Kv3 *desc = nullptr;
};

} // namespace

OcclusionMesh BuildOcclusionMesh(const Vpk &package, const std::string &map) {
    const Kv3 phys = LoadPhysics(package, map);
    std::vector<Pose> bindPose;
    bindPose.reserve(phys["m_bindPose"].arr.size());
    for (const Kv3 &m : phys["m_bindPose"].arr) {
        Pose p;
        for (size_t k = 0; k < 12; ++k) p.m[k] = float(m.At(k).Number());
        bindPose.push_back(p);
    }
    const auto &attributes = phys["m_collisionAttributes"].arr;
    std::vector<std::string> surfaces;
    surfaces.reserve(phys["m_surfacePropertyHashes"].arr.size());
    for (const Kv3 &h : phys["m_surfacePropertyHashes"].arr) surfaces.push_back(KnownEntityString(uint32_t(h.Integer())));
    const auto &parts = phys["m_parts"].arr;

    const size_t numAttr = attributes.size(), numSurf = surfaces.size();
    const size_t numBuckets = numAttr * numSurf;
    std::vector<uint8_t> skipBucket(numBuckets, 0);
    for (size_t ca = 0; ca < numAttr; ++ca) {
        bool attrSkip = false;
        for (const Kv3 &tag : attributes[ca]["m_InteractAsStrings"].arr) {
            const std::string &t = tag.Str();
            attrSkip |= t.find("clip") != std::string::npos || t == "sky" || t == "window";
        }
        for (size_t sp = 0; sp < numSurf; ++sp)
            skipBucket[ca * numSurf + sp] = uint8_t(attrSkip || surfaces[sp].find("glass") != std::string::npos);
    }

    // Single pass over all parts & shapes: bucket by (ca, sp) in exact encounter order instead of
    // rescanning every shape |attributes| * |surfaces| times.
    std::vector<std::vector<ShapeRef>> buckets(numBuckets);
    auto bucketShape = [&](size_t p, ShapeKind kind, const Kv3 &d) {
        const int64_t ca = d["m_nCollisionAttributeIndex"].Integer(-1);
        const int64_t sp = d["m_nSurfacePropertyIndex"].Integer(-1);
        if (ca < 0 || size_t(ca) >= numAttr || sp < 0 || size_t(sp) >= numSurf) return;
        buckets[size_t(ca) * numSurf + size_t(sp)].push_back({p, kind, &d});
    };
    for (size_t p = 0; p < parts.size(); ++p) {
        const Kv3 &shape = parts[p]["m_rnShape"];
        for (const Kv3 &d : shape["m_spheres"].arr) bucketShape(p, ShapeKind::Sphere, d);
        for (const Kv3 &d : shape["m_capsules"].arr) bucketShape(p, ShapeKind::Capsule, d);
        for (const Kv3 &d : shape["m_hulls"].arr) bucketShape(p, ShapeKind::Hull, d);
        for (const Kv3 &d : shape["m_meshes"].arr) bucketShape(p, ShapeKind::Mesh, d);
    }

    OccluderBuilder builder;
    OcclusionMesh mesh;
    std::vector<Vec3> vertsScratch;
    std::vector<Edge> edgesScratch;
    std::vector<uint8_t> facesScratch;
    std::vector<std::array<int32_t, 3>> trisScratch;

    auto emitToBuilder = [&](const Vec3 &a, const Vec3 &b, const Vec3 &c) { builder.AddTriangle(a, b, c); };

    for (size_t ca = 0; ca < numAttr; ++ca) {
        for (size_t sp = 0; sp < numSurf; ++sp) {
            const auto &list = buckets[ca * numSurf + sp];
            if (list.empty()) continue;

            if (skipBucket[ca * numSurf + sp]) {
                // Verify non-empty geometry for exact `mesh.excluded` parity without decoding all triangles.
                bool anyTri = false;
                for (const ShapeRef &ref : list) {
                    if (ref.kind == ShapeKind::Sphere || ref.kind == ShapeKind::Capsule) {
                        anyTri = true;
                        break;
                    }
                    if (ref.kind == ShapeKind::Hull) {
                        const Kv3 &s = (*ref.desc)["m_Hull"];
                        const Kv3 &eField = s["m_Edges"];
                        const Kv3 &fField = s["m_Faces"];
                        const Edge *edges = nullptr;
                        size_t edgeCount = 0;
                        if (eField.type == Kv3::Type::Blob) {
                            edgeCount = eField.blob.size() / sizeof(Edge);
                            edges = reinterpret_cast<const Edge *>(eField.blob.data());
                        } else {
                            edgesScratch.clear();
                            for (const Kv3 &e : eField.arr)
                                edgesScratch.push_back({uint8_t(e["m_nNext"].Integer()), uint8_t(e["m_nTwin"].Integer()),
                                                        uint8_t(e["m_nOrigin"].Integer()), uint8_t(e["m_nFace"].Integer())});
                            edges = edgesScratch.data();
                            edgeCount = edgesScratch.size();
                        }
                        const uint8_t *faces = nullptr;
                        size_t faceCount = 0;
                        if (fField.type == Kv3::Type::Blob) {
                            faces = fField.blob.data();
                            faceCount = fField.blob.size();
                        } else {
                            facesScratch.clear();
                            for (const Kv3 &f : fField.arr) facesScratch.push_back(uint8_t(f["m_nEdge"].Integer()));
                            faces = facesScratch.data();
                            faceCount = facesScratch.size();
                        }
                        for (size_t fi = 0; fi < faceCount; ++fi) {
                            const uint8_t start = faces[fi];
                            if (start >= edgeCount) throw MapDataError("invalid hull edge");
                            const uint8_t e1 = edges[start].next;
                            if (e1 != start && e1 < edgeCount && edges[e1].next != start) {
                                anyTri = true;
                                break;
                            }
                        }
                        if (anyTri) break;
                    } else {
                        const Kv3 &tField = (*ref.desc)["m_Mesh"]["m_Triangles"];
                        const size_t tCount = tField.type == Kv3::Type::Blob ? tField.blob.size() / 12 : tField.arr.size();
                        if (tCount > 0) {
                            anyTri = true;
                            break;
                        }
                    }
                }
                if (anyTri) mesh.excluded.push_back(GroupName(attributes[ca], surfaces[sp]));
                continue;
            }

            for (const ShapeRef &ref : list) {
                const Pose pose = bindPose.empty() ? Pose{} : bindPose.at(ref.part);
                const Kv3 &d = *ref.desc;
                if (ref.kind == ShapeKind::Sphere) {
                    const Kv3 &s = d["m_Sphere"];
                    Sphere(emitToBuilder, pose.Apply(ToVec3(s["m_vCenter"])), float(s["m_flRadius"].Number()));
                } else if (ref.kind == ShapeKind::Capsule) {
                    const Kv3 &s = d["m_Capsule"];
                    Capsule(emitToBuilder, pose.Apply(ToVec3(s["m_vCenter"].At(0))), pose.Apply(ToVec3(s["m_vCenter"].At(1))),
                            float(s["m_flRadius"].Number()));
                } else if (ref.kind == ShapeKind::Hull) {
                    const Kv3 &s = d["m_Hull"];
                    ReadVertices(s, vertsScratch);
                    for (Vec3 &x : vertsScratch) x = pose.Apply(x);
                    const Kv3 &eField = s["m_Edges"];
                    const Kv3 &fField = s["m_Faces"];
                    const Edge *edges = nullptr;
                    size_t edgeCount = 0;
                    if (eField.type == Kv3::Type::Blob) {
                        edgeCount = eField.blob.size() / sizeof(Edge);
                        edges = reinterpret_cast<const Edge *>(eField.blob.data());
                    } else {
                        edgesScratch.clear();
                        edgesScratch.reserve(eField.arr.size());
                        for (const Kv3 &e : eField.arr)
                            edgesScratch.push_back({uint8_t(e["m_nNext"].Integer()), uint8_t(e["m_nTwin"].Integer()),
                                                    uint8_t(e["m_nOrigin"].Integer()), uint8_t(e["m_nFace"].Integer())});
                        edges = edgesScratch.data();
                        edgeCount = edgesScratch.size();
                    }
                    const uint8_t *faces = nullptr;
                    size_t faceCount = 0;
                    if (fField.type == Kv3::Type::Blob) {
                        faces = fField.blob.data();
                        faceCount = fField.blob.size();
                    } else {
                        facesScratch.clear();
                        facesScratch.reserve(fField.arr.size());
                        for (const Kv3 &f : fField.arr) facesScratch.push_back(uint8_t(f["m_nEdge"].Integer()));
                        faces = facesScratch.data();
                        faceCount = facesScratch.size();
                    }
                    for (size_t fi = 0; fi < faceCount; ++fi) {
                        const uint8_t start = faces[fi];
                        if (start >= edgeCount) throw MapDataError("invalid hull edge");
                        for (uint8_t edge = edges[start].next; edge != start;) {
                            if (edge >= edgeCount) throw MapDataError("invalid hull edge");
                            const uint8_t next = edges[edge].next;
                            if (next == start) break;
                            if (edges[start].origin >= vertsScratch.size() || edges[edge].origin >= vertsScratch.size() ||
                                next >= edgeCount || edges[next].origin >= vertsScratch.size())
                                throw MapDataError("invalid hull vertex");
                            builder.AddTriangle(vertsScratch[edges[start].origin], vertsScratch[edges[edge].origin],
                                                vertsScratch[edges[next].origin]);
                            edge = next;
                        }
                    }
                } else {
                    const Kv3 &s = d["m_Mesh"];
                    ReadVertices(s, vertsScratch);
                    for (Vec3 &x : vertsScratch) x = pose.Apply(x);
                    const Kv3 &tField = s["m_Triangles"];
                    if (tField.type == Kv3::Type::Blob) {
                        const size_t tCount = tField.blob.size() / 12;
                        const uint8_t *raw = tField.blob.data();
                        for (size_t ti = 0; ti < tCount; ++ti) {
                            int32_t t[3];
                            std::memcpy(t, raw + ti * 12, 12);
                            for (int32_t i : t)
                                if (i < 0 || size_t(i) >= vertsScratch.size()) throw MapDataError("invalid physics mesh index");
                            builder.AddTriangle(vertsScratch[size_t(t[0])], vertsScratch[size_t(t[1])],
                                                vertsScratch[size_t(t[2])]);
                        }
                    } else {
                        trisScratch.clear();
                        trisScratch.reserve(tField.arr.size());
                        for (const Kv3 &t : tField.arr)
                            trisScratch.push_back({int32_t(t["m_nIndex"].At(0).Integer()), int32_t(t["m_nIndex"].At(1).Integer()),
                                                   int32_t(t["m_nIndex"].At(2).Integer())});
                        for (const auto &t : trisScratch) {
                            for (int32_t i : t)
                                if (i < 0 || size_t(i) >= vertsScratch.size()) throw MapDataError("invalid physics mesh index");
                            builder.AddTriangle(vertsScratch[size_t(t[0])], vertsScratch[size_t(t[1])],
                                                vertsScratch[size_t(t[2])]);
                        }
                    }
                }
            }
        }
    }
    if (builder.indices.empty()) throw MapDataError("no opaque collision geometry");
    if (builder.vertices.size() > OccluderBuilder::kMaxVertices || builder.indices.size() > OccluderBuilder::kMaxIndices)
        throw MapDataError("collision mesh exceeds runtime bounds: " + std::to_string(builder.vertices.size()) + " vertices, " +
                           std::to_string(builder.indices.size() / 3) + " triangles");
    builder.ClearLookup();
    mesh.vertices = std::move(builder.vertices);
    mesh.indices = std::move(builder.indices);
    BoundsOf(mesh.vertices, mesh.low, mesh.high);
    return mesh;
}

std::vector<uint8_t> SerializeOcclusion(const OcclusionMesh &mesh) {
    static_assert(sizeof(Float3) == 12, "Float3 layout");
    ByteWriter w;
    w.Reserve(8 + 8 + 24 + mesh.vertices.size() * 12 + mesh.indices.size() * 4);
    w.Bytes("MVMOCC01", 8);
    w.Put(int32_t(mesh.vertices.size()));
    w.Put(int32_t(mesh.indices.size()));
    w.Bytes(mesh.low.data(), 12);
    w.Bytes(mesh.high.data(), 12);
    w.Bytes(mesh.vertices.data(), mesh.vertices.size() * 12);
    w.Bytes(mesh.indices.data(), mesh.indices.size() * 4);
    return std::move(w.out);
}

} // namespace Filmmaker::MapData
