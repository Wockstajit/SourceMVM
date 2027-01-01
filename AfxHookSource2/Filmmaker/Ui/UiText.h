#pragma once

// UI copy for the native UI. Panels write English and wrap it in T("..."), the same keys the
// localization tables (Filmmaker/Localization/lang/<id>.json) already hold, so every existing
// translation carries over. Placeholders are {0}, {1}, ... as in the tables.
//
// The host loads the active language's table (SetTable) on a language change; the mockup can load
// any table from the repo. A missing key falls back to the English text.
//
// Engine-free.

#include <string>
#include <unordered_map>
#include <vector>

namespace Filmmaker {
namespace Ui {

void SetTable(std::unordered_map<std::string, std::string> table);
// The active language's plural entries: the key is "<one> || <other>" as in the tables, the value
// its forms in the order of the language's rule. lang is the table's id ("russian"), which picks
// the CLDR rule the same way the Panorama runtime did.
void SetPlurals(const std::string& lang, std::unordered_map<std::string, std::vector<std::string>> plurals);
// Every translated string of the active table, for the font atlas seed (UiFonts SetSeedText).
std::string TableText();

// TX("English") marks a literal that is translated later, when it reaches T() through a variable: a
// struct table's label, a helper's label or tooltip argument that the helper passes to T(). It
// returns the literal unchanged and only tells Automation/i18n/strings.mjs (the catalog and the
// localization test) that the text is UI copy, so every language table must carry it. Mark text,
// never ids, console commands, keys or format strings. T(var) stays legal.
#define TX(s) s

// The translation of english, or english. "Clear##weather": the part after ## only tells two senses
// of one English word apart in the tables and is never shown. The pointer stays valid until the next
// SetTable, or for the next few dozen ring calls when the text had a ## sense.
const char* T(const char* english);

// The plural form for count: TN(3, "{0} key", "{0} keys") -> "3 keys", in the active language's
// form. {0} is the count, {1} and {2} are a1 and a2. Returns a pointer into the ring, as TF.
const char* TN(int count, const char* one, const char* other, const char* a1 = nullptr, const char* a2 = nullptr);

// T() with {0}.. replaced. Returns a pointer into a small ring of buffers, valid for the next few
// dozen calls in the frame: copy it if it must live longer.
const char* TF(const char* english, const char* a0, const char* a1 = nullptr, const char* a2 = nullptr,
	const char* a3 = nullptr);
const char* TF(const char* english, int a0);
const char* TF(const char* english, int a0, int a1);
const char* TF(const char* english, int a0, int a1, int a2);

// A formatted scratch string from the same ring (numbers for values, ticks, times).
const char* Fmt(const char* fmt, ...);

// m:ss.cc (hundredths when tenths=true) or m:ss from seconds (demo times), into the ring.
const char* ClockText(double seconds, bool tenths = true);

// Fallback formatter turning raw backend enum/snake_case tokens ("STATUS_FAILED", "third_person")
// into clean sentence-case display text ("Failed", "Third person") in the string ring.
const char* HumanizeToken(const char* raw);

} // namespace Ui
} // namespace Filmmaker
