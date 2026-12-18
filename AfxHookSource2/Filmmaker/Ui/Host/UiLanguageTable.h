#pragma once

// The native UI's copy in the active language: the same tables the Panorama panels use
// (Filmmaker/Localization/lang/<id>.json, compiled into the DLL as MVMLANG_<ID> resources), handed to
// the engine-free text layer (Ui/UiText.h). String entries go to SetTable, plural entries (arrays,
// keyed "<one> || <other>") to SetPlurals.
//
// Main thread.

namespace Filmmaker {
namespace Ui {

// Loads id's table ("english", or no table: the English text everywhere). Returns the number of
// strings and plural entries loaded.
int LoadLanguageTable(const char* id);

} // namespace Ui
} // namespace Filmmaker
