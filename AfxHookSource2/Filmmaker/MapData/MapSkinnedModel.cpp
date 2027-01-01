#include "MapSkinnedModel.h"

#include "MapMeshes.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <unordered_map>

namespace Filmmaker::MapData {
namespace {

enum : uint32_t {
    kR16G16B16A16_Unorm = 11, kR16G16B16A16_Uint = 12, kR16G16B16A16_Sint = 14, kR8G8B8A8_Unorm = 28,
    kR8G8B8A8_Uint = 30, kR16G16_Unorm = 35, kR32G32B32_Float = 6,
};

// The four bone indices or weights of one vertex. False for a format this does not read.
bool ReadInfluences(const GpuBuffer &b, const VertexAttribute &a, uint32_t vertex, bool weights, std::array<float, 4> &out) {
    const size_t at = size_t(vertex) * b.stride + a.offset;
    out = {};
    const auto fits = [&](size_t bytes) { return at <= b.data.size() && bytes <= b.data.size() - at; };
    const uint8_t *p = b.data.data() + at;
    switch (a.format) {
    case kR8G8B8A8_Uint:
    case kR8G8B8A8_Unorm:
        if (!fits(4)) return false;
        for (int k = 0; k < 4; ++k) out[k] = weights ? p[k] / 255.f : float(p[k]);
        return true;
    case kR16G16B16A16_Uint:
    case kR16G16B16A16_Sint:
    case kR16G16B16A16_Unorm: {
        if (!fits(8)) return false;
        for (int k = 0; k < 4; ++k) {
            uint16_t v;
            std::memcpy(&v, p + k * 2, 2);
            out[k] = weights ? v / 65535.f : float(v);
        }
        return true;
    }
    case kR16G16_Unorm: {
        if (!weights || !fits(4)) return false;
        for (int k = 0; k < 2; ++k) {
            uint16_t v;
            std::memcpy(&v, p + k * 2, 2);
            out[k] = v / 65535.f;
        }
        return true;
    }
    default:
        return false;
    }
}

struct Streams {
    const GpuBuffer *position = nullptr, *normal = nullptr, *uv = nullptr, *bones = nullptr, *weights = nullptr;
    const VertexAttribute *positionAttr = nullptr, *normalAttr = nullptr, *uvAttr = nullptr, *bonesAttr = nullptr,
                          *weightsAttr = nullptr;
};

Streams StreamsOf(const MeshData &mesh, const Kv3 &drawCall) {
    Streams s;
    for (const Kv3 &info : drawCall["m_vertexBuffers"].arr) {
        const int64_t index = info["m_hBuffer"].Integer(-1);
        if (index < 0 || size_t(index) >= mesh.vertexBuffers.size()) continue;
        const GpuBuffer &vb = mesh.vertexBuffers[size_t(index)];
        for (const VertexAttribute &a : vb.attributes) {
            if (a.semanticIndex != 0) continue;
            if (a.semantic == "POSITION") { s.position = &vb; s.positionAttr = &a; }
            else if (a.semantic == "NORMAL") { s.normal = &vb; s.normalAttr = &a; }
            else if (a.semantic == "TEXCOORD") { s.uv = &vb; s.uvAttr = &a; }
            else if (a.semantic == "BLENDINDICES") { s.bones = &vb; s.bonesAttr = &a; }
            else if (a.semantic == "BLENDWEIGHT" || a.semantic == "BLENDWEIGHTS") { s.weights = &vb; s.weightsAttr = &a; }
        }
    }
    return s;
}

} // namespace

SkinnedModel LoadSkinnedModel(const PackageSet &resources, const std::string &path) {
    std::vector<uint8_t> bytes;
    if (!resources.Read(path, bytes)) throw MapDataError("model not found: " + path);
    const ModelData model = LoadModel(std::move(bytes), -1);

    // Skeleton and the bind pose in model space.
    const Kv3 &skeleton = model.data["m_modelSkeleton"];
    const auto &names = skeleton["m_boneName"].arr;
    const size_t boneCount = names.size();
    std::vector<int32_t> parents(boneCount, -1);
    std::vector<BoneMatrix> local(boneCount, IdentityBone());
    for (size_t i = 0; i < boneCount; ++i) {
        parents[i] = int32_t(skeleton["m_nParent"].At(i).Integer(-1));
        const Kv3 &p = skeleton["m_bonePosParent"].At(i), &q = skeleton["m_boneRotParent"].At(i);
        local[i] = BoneFromPositionRotation(
            {float(p.At(0).Number()), float(p.At(1).Number()), float(p.At(2).Number())},
            {float(q.At(0).Number()), float(q.At(1).Number()), float(q.At(2).Number()), float(q.At(3).Number(1.0))});
    }
    const std::vector<BoneMatrix> bind = ModelSpaceBones(parents, local);

    // Each mesh numbers its bones through its own slice of the remap table.
    const auto &remap = model.data["m_remappingTable"].arr;
    const auto &starts = model.data["m_remappingTableStarts"].arr;
    const auto modelBone = [&](int meshIndex, uint32_t meshBone) -> size_t {
        if (remap.empty() || meshIndex < 0 || size_t(meshIndex) >= starts.size()) return meshBone;
        const size_t start = size_t(starts[size_t(meshIndex)].Integer());
        const size_t end = size_t(meshIndex) + 1 < starts.size() ? size_t(starts[size_t(meshIndex) + 1].Integer()) : remap.size();
        if (start + meshBone >= (std::min)(end, remap.size())) return 0;
        return size_t(remap[start + meshBone].Integer());
    };

    SkinnedModel out;
    std::unordered_map<size_t, uint8_t> compact; // model bone -> out bone
    const auto outBone = [&](size_t bone) -> uint8_t {
        if (bone >= boneCount) bone = 0;
        if (const auto it = compact.find(bone); it != compact.end()) return it->second;
        if (out.boneNames.size() >= 256) return 0;
        const uint8_t id = uint8_t(out.boneNames.size());
        out.boneNames.push_back(boneCount ? names[bone].Str() : "root");
        out.invBind.push_back(boneCount ? InvertBone(bind[bone]) : IdentityBone());
        compact.emplace(bone, id);
        return id;
    };

    // Meshes of the default body group at the most detailed level.
    const int lod = model.LowestLod();
    const auto &groupMasks = model.data["m_refMeshGroupMasks"].arr;
    const int64_t defaultGroups = model.data["m_nDefaultMeshGroupMask"].Integer(-1);
    const auto wanted = [&](int meshIndex) {
        if (!model.InLod(meshIndex, lod)) return false;
        if (meshIndex < 0 || size_t(meshIndex) >= groupMasks.size()) return true;
        return (groupMasks[size_t(meshIndex)].Integer(-1) & defaultGroups) != 0;
    };

    struct Entry {
        std::shared_ptr<MeshData> mesh;
        int meshIndex;
    };
    std::vector<Entry> meshes;
    for (const ModelMesh &e : model.embedded)
        if (e.mesh && wanted(e.meshIndex)) meshes.push_back({e.mesh, e.meshIndex});
    for (size_t k = 0; k < model.refMeshes.size(); ++k) {
        if (model.refMeshes[k].empty() || !wanted(int(k))) continue;
        std::vector<uint8_t> meshBytes;
        if (resources.Read(model.refMeshes[k], meshBytes)) meshes.push_back({LoadMesh(std::move(meshBytes)), int(k)});
    }

    for (const Entry &entry : meshes) {
        const MeshData &mesh = *entry.mesh;
        for (const Kv3 &sceneObject : mesh.data["m_sceneObjects"].arr) {
            for (const Kv3 &dc : sceneObject["m_drawCalls"].arr) {
                const Kv3 &prim = dc["m_nPrimitiveType"];
                if (!(prim.type == Kv3::Type::String ? prim.s == "RENDER_PRIM_TRIANGLES" : prim.Integer() == 5)) continue;
                const Streams s = StreamsOf(mesh, dc);
                if (!s.position || s.positionAttr->format != kR32G32B32_Float || !CanReadFloat3(*s.position, *s.positionAttr))
                    continue;
                const int64_t ibIndex = dc["m_indexBuffer"]["m_hBuffer"].Integer(-1);
                if (ibIndex < 0 || size_t(ibIndex) >= mesh.indexBuffers.size()) continue;
                const GpuBuffer &ib = mesh.indexBuffers[size_t(ibIndex)];
                const int64_t baseVertex = dc["m_nBaseVertex"].Integer();
                const int64_t startIndex = dc["m_nStartIndex"].Integer();
                const int64_t indexCount = dc["m_nIndexCount"].Integer();
                if (startIndex < 0 || indexCount < 3 || (ib.stride != 2 && ib.stride != 4) ||
                    uint64_t(startIndex + indexCount) > ib.count || uint64_t(ib.count) * ib.stride > ib.data.size())
                    continue;

                const bool normals = s.normal && CanReadNormals(*s.normal, *s.normalAttr);
                const bool uvs = s.uv && CanReadFloat2(*s.uv, *s.uvAttr);
                std::unordered_map<uint32_t, uint32_t> emitted; // source vertex -> out vertex
                for (int64_t i = startIndex; i + 2 < startIndex + indexCount; i += 3) {
                    uint32_t corner[3];
                    bool valid = true;
                    for (int c = 0; c < 3; ++c) {
                        uint32_t index = 0;
                        std::memcpy(&index, ib.data.data() + size_t(i + c) * ib.stride, ib.stride);
                        const int64_t vertex = int64_t(index) + baseVertex;
                        if (vertex < 0 || uint64_t(vertex) >= s.position->count) { valid = false; break; }
                        corner[c] = uint32_t(vertex);
                    }
                    if (!valid) continue;
                    for (int c = 0; c < 3; ++c) {
                        const uint32_t v = corner[c];
                        auto it = emitted.find(v);
                        if (it == emitted.end()) {
                            SkinnedVertex sv;
                            sv.position = ReadFloat3At(*s.position, *s.positionAttr, v);
                            if (normals && v < s.normal->count) sv.normal = ReadNormalAt(*s.normal, *s.normalAttr, v);
                            if (uvs && v < s.uv->count) sv.uv = ReadFloat2At(*s.uv, *s.uvAttr, v);
                            std::array<float, 4> meshBones{}, weights{1.f, 0.f, 0.f, 0.f};
                            const bool hasBones = s.bones && ReadInfluences(*s.bones, *s.bonesAttr, v, false, meshBones);
                            if (!hasBones) meshBones = {};
                            if (!s.weights || !ReadInfluences(*s.weights, *s.weightsAttr, v, true, weights))
                                weights = {1.f, 0.f, 0.f, 0.f};
                            sv.weights = PackBoneWeights(weights);
                            for (int k = 0; k < 4; ++k)
                                sv.bones[k] = sv.weights[k] ? outBone(modelBone(entry.meshIndex, uint32_t(meshBones[k]))) : 0;
                            it = emitted.emplace(v, uint32_t(out.vertices.size())).first;
                            out.vertices.push_back(sv);
                        }
                        out.indices.push_back(it->second);
                    }
                }
            }
        }
    }
    if (out.indices.empty()) throw MapDataError("model has no triangles: " + path);
    if (out.boneNames.empty()) {
        out.boneNames.push_back("root");
        out.invBind.push_back(IdentityBone());
    }
    return out;
}

} // namespace Filmmaker::MapData
