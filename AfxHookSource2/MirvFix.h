#pragma once

#include "Globals.h"
#include "../Shared/AfxDetours.h"

#include <atomic>

extern CAfxImportsHook g_Import_SceneSystem;
extern CAfxImportsHook g_Import_panorama;

struct MirvFix {
    struct Time {
        std::atomic<bool> enabled{ true };
        std::atomic<float> value{ -1.0f };
        float oldValue = -1;

        enum Mode {
            AUTO = 0,
            USER
        }; 

        std::atomic<Mode> mode{ AUTO };

    } time;
};

extern MirvFix g_MirvFix;

