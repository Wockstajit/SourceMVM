#pragma once

// Whether the first-person view draws the player's legs. This is CS2's own cl_firstperson_legs
// convar, so third person and the free camera keep their legs. The convar is written only after
// the switch changes: a value the user set in their own config is left alone until then.

namespace Filmmaker {

bool FirstPersonLegs_Shown();
void FirstPersonLegs_SetShown(bool shown);
// Main thread: applies a pending change once the engine has the convar.
void FirstPersonLegs_RunFrame();

} // namespace Filmmaker
