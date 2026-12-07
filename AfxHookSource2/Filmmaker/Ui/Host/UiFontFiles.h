#pragma once

// Reads the native UI's fonts out of the running CS2 install: Stratum2 and the Noto cuts in
// game/csgo/panorama/fonts. Nothing of Valve's is shipped (Docs/ui/native-ui.md, Rendering).
//
// Main thread, once (the bytes must outlive every atlas built from them).

#include "../UiFonts.h"

#include <string>

namespace Filmmaker {
namespace Ui {

// Fills out with every file found. folder is the fonts folder used (UTF-8), empty when none was
// found. Returns out.Valid().
bool LoadFontSources(FontSources& out, std::string& folder);

} // namespace Ui
} // namespace Filmmaker
