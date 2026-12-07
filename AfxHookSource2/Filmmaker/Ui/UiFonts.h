#pragma once

// The native UI's fonts: CS2's own Stratum2 for every role of the type scale (UiTheme.h FontRole),
// with Noto merged in for the scripts Stratum2 does not draw (CJK, Thai, symbols).
//
// The host hands over the font files' bytes. In game they are read from the user's CS2 install
// (game/csgo/panorama/fonts), so nothing of Valve's is shipped; the browser mockup's build copies
// the same files into its untracked output. Values use Stratum2's tabular-figure cut so numbers do
// not jitter while they change.
//
// Glyphs: the atlas holds Latin, Latin Extended, Cyrillic, Greek and the punctuation and shapes the
// UI draws, plus every character of the active language table (SeedText). Text that comes from a demo
// (player and map names) can hold anything, so each draw notes characters the atlas lacks; the host
// rebuilds the atlas the next frame with them added. A character no font has is remembered and never
// asked for again.
//
// Engine-free.

#include "UiTheme.h"

#include <imgui.h>

#include <string>
#include <unordered_set>
#include <vector>

namespace Filmmaker {
namespace Ui {

struct FontFile {
	std::string name;                 // for logs
	std::vector<unsigned char> bytes; // the whole .otf / .ttf; must outlive the atlas built from it
	bool Valid() const { return bytes.size() > 64; }
};

struct FontSources {
	FontFile regular;     // stratum2-regular.otf
	FontFile medium;      // stratum2-medium.otf
	FontFile bold;        // stratum2-bold.otf
	FontFile numMedium;   // stratum2_tf_medium.otf (tabular figures)
	FontFile numBold;     // stratum2_tf_bold.otf
	// Merged after Stratum2, in order, for the glyphs it lacks: notosans-regular, then the CJK, Thai
	// and symbol cuts.
	std::vector<FontFile> fallbacks;
	bool Valid() const { return regular.Valid(); }
};

class Fonts {
public:
	// Text whose characters must be in the atlas from the start: the active language table. Takes
	// effect at the next Build.
	void SetSeedText(const std::string& utf8);

	// (Re)builds atlas for scale. Clears the atlas first. Returns false when no usable font was given
	// (the atlas then holds ImGui's default font for every role, so the UI still draws).
	bool Build(ImFontAtlas* atlas, const FontSources& sources, float scale);

	ImFont* Get(FontRole role) const;
	float BuiltScale() const { return m_scale; }

	// Records characters of text the atlas has no glyph for. Cheap; call for any text that does not
	// come from the language table.
	void NoteText(const char* utf8, const char* end = nullptr);
	// True when NoteText found characters worth a rebuild.
	bool WantsRebuild() const { return !m_pending.empty(); }

private:
	void BuildRanges(ImVector<ImWchar>& out) const;

	ImFont* m_fonts[(int)FontRole::Count] = {};
	float m_scale = 0.0f;
	std::string m_seed;
	std::unordered_set<unsigned> m_extra;      // characters added after a NoteText
	std::unordered_set<unsigned> m_pending;    // noted since the last build
	std::unordered_set<unsigned> m_unavailable;// asked for and still missing after a build
};

// The process-wide font set the widgets draw with (set by the host after it builds the atlas).
Fonts& GlobalFonts();
inline ImFont* Font(FontRole role) { return GlobalFonts().Get(role); }

} // namespace Ui
} // namespace Filmmaker
