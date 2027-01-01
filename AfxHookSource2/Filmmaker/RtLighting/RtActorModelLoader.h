#pragma once

// Loads the real player and weapon models (.vmdl_c) from the game's packages on a worker thread,
// so the renderer can pose them instead of the capsule stand-in. The render thread asks for a
// model by the name the entity reports and picks finished ones up to upload. Touches no D3D.

#include "RtActorSkin.h"

#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>

namespace Filmmaker::RtLighting {

class RtActorModelLoader {
public:
    RtActorModelLoader() = default;
    ~RtActorModelLoader() { Stop(); }
    RtActorModelLoader(const RtActorModelLoader&) = delete;
    RtActorModelLoader& operator=(const RtActorModelLoader&) = delete;

    // Asks for a model once; later calls with the same key do nothing. A model that cannot be
    // loaded is logged and never becomes ready.
    void Request(const std::string& modelKey);
    // One finished model, if any.
    bool TakeReady(RtActorRestModelDesc& out);
    // Ends the worker and forgets every request.
    void Stop();

private:
    void Run();

    std::mutex                        m_mutex;
    std::condition_variable           m_wake;
    std::deque<std::string>           m_requests;
    std::deque<RtActorRestModelDesc>  m_ready;
    std::unordered_set<std::string>   m_seen;
    std::thread                       m_thread;
    bool                              m_stop = false;
};

} // namespace Filmmaker::RtLighting
