#pragma once

// Reads the native UI's fonts out of the running CS2 install: Stratum2 and the Noto cuts in
// game/csgo/panorama/fonts. Nothing of Valve's is shipped (Docs/ui/native-ui.md, Rendering).
//
// Main thread, once (the bytes must outlive every atlas built from them).

#include "../UiFonts.h"

#include <string>

namespace Filmmaker {
namespace Ui {

// Fills out with the base UI fonts (Stratum2 or Noto Sans + symbols). Heavy CJK and Thai fallback
// cuts are loaded lazily on demand via LoadOptionalFontFallbacks. folder is the fonts folder used
// (UTF-8), empty when none was found. Returns out.Valid().
bool LoadFontSources(FontSources& out, std::string& folder);

// Lazily loads Noto CJK (Japanese/SC/TC), Korean, and/or Thai fallback cuts into out.fallbacks
// preserving priority order (jp -> kr -> sc -> tc -> thai). Returns true if any new file was loaded.
bool LoadOptionalFontFallbacks(FontSources& out, const std::string& folder, bool needCjk, bool needKr, bool needThai);

} // namespace Ui
} // namespace Filmmaker
