#include "RtActorModelLoader.h"

#include "../Debug/MvmDebugLog.h"
#include "../MapData/MapSkinnedModel.h"
#include "../MapData/MapSources.h"

#include <exception>

namespace Filmmaker::RtLighting {
namespace {

RtActorRestModelDesc ToRestModel(const std::string& modelKey, const MapData::SkinnedModel& model) {
    RtActorRestModelDesc desc;
    desc.modelKey = modelKey;
    desc.vertices.reserve(model.vertices.size());
    for (const MapData::SkinnedVertex& v : model.vertices) {
        RestSkinVertex rv{};
        rv.pos = {v.position[0], v.position[1], v.position[2]};
        rv.uv = {v.uv[0], v.uv[1]};
        rv.octNormal = RtPackOctNormal(v.normal[0], v.normal[1], v.normal[2]);
        rv.colorBlend = 0xFFFFFFFFu;
        rv.packedBoneIndices = uint32_t(v.bones[0]) | uint32_t(v.bones[1]) << 8 |
                               uint32_t(v.bones[2]) << 16 | uint32_t(v.bones[3]) << 24;
        rv.packedBoneWeights = uint32_t(v.weights[0]) | uint32_t(v.weights[1]) << 8 |
                               uint32_t(v.weights[2]) << 16 | uint32_t(v.weights[3]) << 24;
        desc.vertices.push_back(rv);
    }
    desc.indices = model.indices;
    desc.boneNames = model.boneNames;
    desc.invBindPoses.reserve(model.invBind.size());
    for (const MapData::BoneMatrix& m : model.invBind) {
        RtFloat3x4 out;
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c) out.m[r][c] = m[r * 4 + c];
        desc.invBindPoses.push_back(out);
    }
    return desc;
}

} // namespace

void RtActorModelLoader::Request(const std::string& modelKey) {
    if (modelKey.empty()) return;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_seen.insert(modelKey).second) return;
        m_requests.push_back(modelKey);
        if (!m_thread.joinable()) m_thread = std::thread([this] { Run(); });
    }
    m_wake.notify_one();
}

bool RtActorModelLoader::TakeReady(RtActorRestModelDesc& out) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_ready.empty()) return false;
    out = std::move(m_ready.front());
    m_ready.pop_front();
    return true;
}

void RtActorModelLoader::Stop() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stop = true;
    }
    m_wake.notify_one();
    if (m_thread.joinable()) m_thread.join();
    std::lock_guard<std::mutex> lock(m_mutex);
    m_requests.clear();
    m_ready.clear();
    m_seen.clear();
    m_stop = false;
}

void RtActorModelLoader::Run() {
    MapData::PackageSet packages;
    bool mounted = false;
    for (;;) {
        std::string modelKey;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_wake.wait(lock, [this] { return m_stop || !m_requests.empty(); });
            if (m_stop) return;
            modelKey = std::move(m_requests.front());
            m_requests.pop_front();
        }
        try {
            if (!mounted) {
                MapData::MountGamePackages(packages, MapData::ResolveCs2Root());
                mounted = true;
            }
            RtActorRestModelDesc desc = ToRestModel(modelKey, MapData::LoadSkinnedModel(packages, modelKey));
            if (MvmDebugLog_Active())
                MvmDebugLog_Linef("rt.actormodel", "loaded %s: %zu vertices, %zu triangles, %zu bones",
                                  modelKey.c_str(), desc.vertices.size(), desc.indices.size() / 3u, desc.boneNames.size());
            std::lock_guard<std::mutex> lock(m_mutex);
            m_ready.push_back(std::move(desc));
        } catch (const std::exception& e) {
            if (MvmDebugLog_Active())
                MvmDebugLog_Linef("rt.actormodel", "cannot load %s: %s", modelKey.c_str(), e.what());
        }
    }
}

} // namespace Filmmaker::RtLighting
