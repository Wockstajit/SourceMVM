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

#include "UiLinemap.h"
#include "UiTheme.h"

#include <imgui.h>

#include <memory>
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

// For a CS2 install without loose Stratum2 files: Noto Sans regular (taken out of the fallbacks) and
// the given bold become the text faces. Does nothing when a Stratum2 regular was loaded or the
// fallbacks hold no notosans-regular.ttf.
void UseNotoFaces(FontSources& sources, FontFile&& bold);

// Output of an off-thread atlas build (BuildAtlasStandalone), adopted on the main thread between frames.
struct FontBuildResult {
	std::unique_ptr<ImFontAtlas> atlas;
	ImFont* fonts[(int)FontRole::Count] = {};
	float opticalOffsetY[(int)FontRole::Count] = {};
	LinemapData linemap;
	float scale = 0.0f;
	bool ok = false;
	std::vector<unsigned> unavailable;
	unsigned char* pixels = nullptr; // owned by atlas->TexPixelsAlpha8
	int texW = 0, texH = 0;
};

// Inspects the seed/extra/pending glyph sets to determine whether heavy optional script fallbacks
// (CJK Han/Kana, Korean Hangul, Thai) need to be loaded into FontSources before building the atlas.
void RequiredScriptFallbacks(const std::string& seed, const std::unordered_set<unsigned>& extra,
	const std::unordered_set<unsigned>& pending, bool& needCjk, bool& needKr, bool& needThai);

// Builds a fresh ImFontAtlas off the main thread without touching global state. `sources` must stay
// alive and immutable for the duration of the call.
FontBuildResult BuildAtlasStandalone(const FontSources& sources, float scale, const std::string& seed,
	const std::unordered_set<unsigned>& extra, const std::unordered_set<unsigned>& asked);

class Fonts {
public:
	// Text whose characters must be in the atlas from the start: the active language table. Takes
	// effect at the next Build.
	void SetSeedText(const std::string& utf8);

	// (Re)builds atlas for scale. Clears the atlas first. Returns false when no usable font was given
	// (the atlas then holds ImGui's default font for every role, so the UI still draws).
	bool Build(ImFontAtlas* atlas, const FontSources& sources, float scale);

	// Snapshots the current seed/extra/pending glyph sets for an async BuildAtlasStandalone call and
	// folds pending into extra.
	void SnapshotInputs(std::string& seed, std::unordered_set<unsigned>& extra, std::unordered_set<unsigned>& asked);
	// Adopts a completed BuildAtlasStandalone result on the main thread (caller swaps io.Fonts).
	void Adopt(const FontBuildResult& res);

	ImFont* Get(FontRole role) const;
	// Cap-height centering delta measured from the 'H' glyph at built atlas scale (multiplied by TextScale).
	float OpticalOffsetY(FontRole role) const;
	float BuiltScale() const { return m_scale; }
	// Ratio of current UI scale to the atlas's built scale: 1.0 when settled, smoothly != 1.0 while
	// the UI size eases and the worker thread builds the new atlas.
	float TextScale() const { return m_scale > 1e-4f ? (Scale() / m_scale) : 1.0f; }

	// Records characters of text the atlas has no glyph for. Cheap; call for any text that does not
	// come from the language table.
	void NoteText(const char* utf8, const char* end = nullptr);
	// True when NoteText found characters worth a rebuild.
	bool WantsRebuild() const { return !m_pending.empty(); }
	// Checks which optional script fallbacks (CJK / Korean / Thai) are needed by seed + extra + pending.
	void QueryScriptFallbacks(bool& needCjk, bool& needKr, bool& needThai) const;
	// Clears cached unavailable glyphs after new fallback font files are lazily loaded so previously
	// missing codepoints can now be rasterized.
	void ClearUnavailable() { m_unavailable.clear(); }

private:
	void BuildRanges(ImVector<ImWchar>& out) const;

	ImFont* m_fonts[(int)FontRole::Count] = {};
	float m_opticalOffsetY[(int)FontRole::Count] = {};
	float m_scale = 0.0f;
	std::string m_seed;
	std::unordered_set<unsigned> m_extra;      // characters added after a NoteText
	std::unordered_set<unsigned> m_pending;    // noted since the last build
	std::unordered_set<unsigned> m_unavailable;// asked for and still missing after a build
};

// The process-wide font set the widgets draw with (set by the host after it builds the atlas).
Fonts& GlobalFonts();
inline ImFont* Font(FontRole role) { return GlobalFonts().Get(role); }
inline float FontDrawSize(const ImFont* f) { return f ? f->FontSize * GlobalFonts().TextScale() : 13.0f * Scale(); }
inline float FontDrawSize(FontRole role) { return FontDrawSize(Font(role)); }

// Scale-aware line height (= FontDrawSize(role)) and optical cap-height vertical centering delta.
float FontLineHeight(FontRole role);
float FontOpticalOffsetY(FontRole role);

} // namespace Ui
} // namespace Filmmaker
