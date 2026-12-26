#pragma once

// Pre-playback map selection. Scores installed CS2 and Workshop floors against grounded demo
// positions. CS:GO demos are converted using that map and alignment. CS2 demos use the existing
// Alternative Environment world replacement.

#include <cstdint>
#include <string>

namespace advancedfx { class ICommandArgs; }

namespace Filmmaker {

// Opens the map picker for a Source 1 or Source 2 demo.
void DemoCsgoPort_Open(const std::wstring& demoPath);

// Closes the modal and cancels any in-flight work.
void DemoCsgoPort_Close();

// True while the pre-launch modal is open.
bool DemoCsgoPort_IsOpen();

// Monotonic version bumped whenever UI state changes (drives FilmmakerMenu::PushCsgoPort).
uint64_t DemoCsgoPort_Version();

// Serializes the modal state to JSON for the Panorama UI.
std::string DemoCsgoPort_BuildJson();

// Handles commands queued from Panorama ("csgoport pick ...", "csgoport align", "csgoport launch", etc.).
// Returns true if `line` was a csgoport command.
bool DemoCsgoPort_HandleCommand(const std::string& line);

// Console command handler (`mirv_filmmaker csgoport ...`).
void DemoCsgoPort_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd);

// Main-thread per-frame pump (harvests completed background jobs and launches converted demos).
void DemoCsgoPort_Tick();

// Reads a converted demo to the end and says what in it would crash or freeze CS2; empty when it is
// fine. Takes seconds for a full match, so call it from a worker.
std::string DemoCsgoPort_FindDamage(const std::wstring& convertedDemo);

// Joins background workers cleanly on DLL shutdown.
void DemoCsgoPort_Shutdown();

} // namespace Filmmaker
