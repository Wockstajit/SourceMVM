#include "MirvFix.h"
#include "MirvTime.h"
#include "RenderSystemDX11Hooks.h"

#undef min
#undef max

#include <atomic>
#include <mutex>
#include <algorithm>

MirvFix g_MirvFix;

typedef double (* Plat_FloatTime_t)(void);
double new_cs2_tier0_Plat_FloatTime(void);

CAfxImportFuncHook<Plat_FloatTime_t> g_Import_SceneSystem_tier0_Plat_FloatTime("Plat_FloatTime", &new_cs2_tier0_Plat_FloatTime);
CAfxImportDllHook g_Import_SceneSystem_tier0("tier0.dll", CAfxImportDllHooks({ &g_Import_SceneSystem_tier0_Plat_FloatTime }));
CAfxImportsHook g_Import_SceneSystem(CAfxImportsHooks({ &g_Import_SceneSystem_tier0 }));

CAfxImportFuncHook<Plat_FloatTime_t> g_Import_panorama_tier0_Plat_FloatTime("Plat_FloatTime", &new_cs2_tier0_Plat_FloatTime);
CAfxImportDllHook g_Import_panorama_tier0("tier0.dll", CAfxImportDllHooks({ &g_Import_panorama_tier0_Plat_FloatTime }));
CAfxImportsHook g_Import_panorama(CAfxImportsHooks({ &g_Import_panorama_tier0 }));

std::mutex g_Plat_FloatTime_mutex;
std::atomic<bool> g_Plat_FloatTime_inActiveMode{ false };
std::atomic<bool> g_Plat_FloatTime_hasOffset{ false };
std::atomic<double> g_Plat_FloatTime_passthroughOffset{ 0.0 };

static Plat_FloatTime_t GetTruePlatFloatTime() {
	if (g_Import_SceneSystem_tier0_Plat_FloatTime.TrueFunc)
		return (Plat_FloatTime_t)g_Import_SceneSystem_tier0_Plat_FloatTime.TrueFunc;
	return (Plat_FloatTime_t)g_Import_panorama_tier0_Plat_FloatTime.TrueFunc;
}

double new_cs2_tier0_Plat_FloatTime(void) {
    Plat_FloatTime_t trueFn = GetTruePlatFloatTime();

    // Lock-free passthrough fast path when time fix is idle (normal playback / not recording).
    // Both scenesystem.dll (render thread) and panorama.dll (main thread) call Plat_FloatTime
    // heavily, so avoiding g_Plat_FloatTime_mutex when inactive eliminates cross-thread contention.
    {
        const bool enabled = g_MirvFix.time.enabled.load(std::memory_order_relaxed);
        const MirvFix::Time::Mode mode = g_MirvFix.time.mode.load(std::memory_order_relaxed);
        const bool auto_fps = (MirvFix::Time::Mode::AUTO == mode) && AfxStreams_IsRcording();
        const bool fixActive = enabled && (auto_fps || MirvFix::Time::Mode::USER == mode);
        if (!fixActive && !g_Plat_FloatTime_inActiveMode.load(std::memory_order_acquire)) {
            const double t = trueFn();
            return g_Plat_FloatTime_hasOffset.load(std::memory_order_relaxed)
                ? (t + g_Plat_FloatTime_passthroughOffset.load(std::memory_order_relaxed))
                : t;
        }
    }

    std::unique_lock<std::mutex> lock(g_Plat_FloatTime_mutex);

    static double lastTime = 0.0;
	static double lastTimeResult = 0.0;
    static int lastFrameCount = 0;
	static double frameTime = 0.0;

    const double new_time = trueFn();

    const bool enabled = g_MirvFix.time.enabled.load(std::memory_order_relaxed);
    const MirvFix::Time::Mode mode = g_MirvFix.time.mode.load(std::memory_order_relaxed);
    const float value = g_MirvFix.time.value.load(std::memory_order_relaxed);
	const bool auto_fps = MirvFix::Time::Mode::AUTO == mode && AfxStreams_IsRcording();

	if (
		enabled
		&& ( auto_fps || MirvFix::Time::Mode::USER == mode ) 
	) 
	{
		if (!g_Plat_FloatTime_inActiveMode.load(std::memory_order_relaxed)) {
			lastTime = new_time;
			lastTimeResult = g_Plat_FloatTime_hasOffset.load(std::memory_order_relaxed)
				? (new_time + g_Plat_FloatTime_passthroughOffset.load(std::memory_order_relaxed))
				: new_time;
			g_Plat_FloatTime_inActiveMode.store(true, std::memory_order_release);
		}

		const double delta = new_time - lastTime;
		auto frame_count = g_MirvTime.framecount_get();
		if (
			(auto_fps || 0 < value) // drive by FPS
			&& 0 != frame_count // we are actually counting FPS and not in other awkward loading state
		) {
			// The code is a bit tricky, since we must not return a 0 delta time or panorama will go apeshit,
			/// but also not progress too much or too few time.
			if(frame_count != lastFrameCount) {
				lastTimeResult += frameTime; // catch up
				frameTime = auto_fps ? g_MirvTime.frametime_get() : 1.0f / value;
				lastTime = new_time;
				lastFrameCount = frame_count;
			}
			double ratio = std::min(std::max(0.0,frameTime ? delta / frameTime : 0.0), 1.0);
			double useTime = ratio * frameTime * 0.6180340;
			frameTime -= useTime;
			lastTimeResult += useTime;
		}
		else if (0 > value) {
			lastTimeResult += frameTime + delta * -value;
			frameTime = 0;
			lastTime = new_time;
			lastFrameCount = 0;
		}
		else {
			lastTimeResult += frameTime + delta;
			frameTime = 0;
			lastTime = new_time;
			lastFrameCount = 0;
		}
	}
	else {
		if (g_Plat_FloatTime_inActiveMode.load(std::memory_order_relaxed)) {
			const double delta = new_time - lastTime;
			lastTimeResult += delta;
			lastTime = new_time;
			lastFrameCount = 0;
			g_Plat_FloatTime_passthroughOffset.store(lastTimeResult - new_time, std::memory_order_relaxed);
			g_Plat_FloatTime_hasOffset.store(true, std::memory_order_relaxed);
			g_Plat_FloatTime_inActiveMode.store(false, std::memory_order_release);
		} else {
			return g_Plat_FloatTime_hasOffset.load(std::memory_order_relaxed)
				? (new_time + g_Plat_FloatTime_passthroughOffset.load(std::memory_order_relaxed))
				: new_time;
		}
	}

    return lastTimeResult;
}

extern bool g_bForceClInterpRatio;

CON_COMMAND(mirv_fix, "Various fixes")
{
	int argc = args->ArgC();
	auto arg0 = args->ArgV(0);
	if (2 <= argc)
	{
		auto arg1 = args->ArgV(1);
		if (0 == _stricmp("time", arg1))
		{
			auto arg2 = args->ArgV(2);
			if (3 <= argc)
			{
				if (0 == _stricmp("enabled", arg2)) {
					if (4 <= argc) {
						g_MirvFix.time.enabled.store(0 != atoi(args->ArgV(3)), std::memory_order_relaxed);
						return;
					}
					advancedfx::Message(
						"%s time enabled <0|1> - Enable (1) or disable (0) fix (default: 1).\n"
						"Current value: %d\n"
						, arg0, g_MirvFix.time.enabled.load(std::memory_order_relaxed) ? 1 : 0
					);
					return;
				} else if (0 == _stricmp("factor", arg2) && 4 <= argc) {
					float value = (float)atof(args->ArgV(3));
					if(0 < value)
						g_MirvFix.time.value.store(-value, std::memory_order_relaxed);
					else
						advancedfx::Warning("Error: <fFactor> must be greater than 0.\n");
					return;
				} else if (0 == _stricmp("framerate", arg2) && 4 <= argc) {
					float value = (float)atof(args->ArgV(3));
					if(0 < value)
						g_MirvFix.time.value.store(value, std::memory_order_relaxed);
					else
						advancedfx::Warning("Error: <fFps> must be greater than 0.\n");
					return;
				} else if (0 == _stricmp("mode", arg2)) {
					if (4 <= argc) {
						auto arg3 = args->ArgV(3);
						if (0 == _stricmp("auto", arg3)) {
							g_MirvFix.time.mode.store(MirvFix::Time::Mode::AUTO, std::memory_order_relaxed);
						} else if (0 == _stricmp("user", arg3)) {
							g_MirvFix.time.mode.store(MirvFix::Time::Mode::USER, std::memory_order_relaxed);
						}
						return;
					}
					advancedfx::Message(
						"%s time mode auto|user - Set mode (default: auto).\n"
						"Current value: %s\n"
						, arg0, g_MirvFix.time.mode.load(std::memory_order_relaxed) == MirvFix::Time::Mode::AUTO ? "auto" : "user"
					);
					return;
				}
			}

			advancedfx::Message(
				"%s time enabled <0|1> - Enable (1) or disable (0) fix (default: 1).\n"
				"%s time factor <fFactor> - Use realtime multiplied with <fFactor>.\n"
				"%s time framerate <fFps> - Use time based on fps.\n"
				"%s time mode <auto|user> - Set mode (default: auto).\n"
				"\"auto\" means it will calculate time from recording settings and will apply only on recording.\n"
				, arg0, arg0, arg0, arg0
			);
			const auto curMode = g_MirvFix.time.mode.load(std::memory_order_relaxed);
			const float curValue = g_MirvFix.time.value.load(std::memory_order_relaxed);
			if (MirvFix::Time::Mode::AUTO == curMode) {
				advancedfx::Message("Current value: auto\n");
			} else if (0 > curValue) {
				advancedfx::Message("Current value: factor %f\n", -curValue);
			} else {
				advancedfx::Message("Current value: framerate %f\n", curValue);
			}

			return;
		}
		else if (0 == _stricmp("forceClInterpRatio", arg1)) {
			if (3 <= argc) {
				g_bForceClInterpRatio = 0 != atoi(args->ArgV(2));
				return;
			}
			advancedfx::Message(
				"%s forceClInterpRatio 0|1 - Enable (1) or disable (0) fix (default: 1).\n"
				"Current value: %d\n"
				, arg0, (g_bForceClInterpRatio?1:0)
			);
			return;
		}		
	}
	advancedfx::Message(
		"%s time [...] - Apply various time fixes (panorama and scene system).\n"
		, arg0
	);
	advancedfx::Message(
		"%s forceClInterpRatio [...] - Whether to force cl_interp_ratio to 1 if it is 0 during demo playback for smooth animations during recording.\n"
		, arg0
	);
}
