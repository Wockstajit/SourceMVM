#pragma once

// The engine settings World Effects needs while a mode is on. CS2 leaves out whatever its own straight
// view cannot see and sorts lights by where things stand on that view; both are wrong for a bent world.
// Every value is put back when the mode ends, the demo closes or its group is switched off.

#include <string>

namespace Filmmaker::WorldWarp {

// Main thread, every frame. `bending` is false whenever nothing may be changed (no demo or map).
void Convars_Run(bool bending);

// Fault finding: a group left off keeps the engine's own values. False for an unknown name.
bool Convars_SetGroup(const char* name, bool on);

// One line: the groups, and every convar held with its old and present value.
std::string Convars_Describe();

} // namespace Filmmaker::WorldWarp
