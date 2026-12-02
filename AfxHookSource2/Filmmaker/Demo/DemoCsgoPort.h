#pragma once

// Pre-launch CS:GO (Source 1 HL2DEMO) demo port & alignment workflow.
//
// When a user selects a CS:GO demo to watch, instead of handing CS2 an incompatible HL2DEMO file,
// SOURCE:MVM opens a compact pre-launch map picker & Auto Map Alignment modal:
//   1. Informs the user this is a CS:GO demo and recommends a matching installed Workshop map port
//      (or suggests subscribing to one / using a CS2 map with Auto Align).
//   2. Extracts walked player paths from the CS:GO demo (FilmmakerDemoCsgoPort.exe -probe-paths)
//      and runs AltEnvironmentMath::AutoAlign against the selected CS2/Workshop map's floor raster.
//   3. Serves a compact top-down alignment preview PNG over LocalImageServer ("csgoport").
//   4. Converts & caches the playable CS2 PBDEMS2 demo with FilmmakerDemoCsgoPort.exe and launches it.

#include <cstdint>
#include <string>

namespace advancedfx { class ICommandArgs; }

namespace Filmmaker {

// Opens the compact pre-launch CS:GO map picker & alignment modal for `demoPath`.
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

// Joins background workers cleanly on DLL shutdown.
void DemoCsgoPort_Shutdown();

} // namespace Filmmaker
