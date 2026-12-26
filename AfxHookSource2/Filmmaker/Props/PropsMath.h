#pragma once

// Engine-free half of PROPS (real CS2 models placed into a scene): reading the model catalog out of
// the game's VPK index, classifying and searching it, and naming entries for the UI. Tested by
// Automation/tests/props-math-tests.cpp.

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace Filmmaker::Props {

// ---- VPK directory -------------------------------------------------------------------------------
// pak01_dir.vpk, version 2: a 28-byte header, then the directory tree as nested NUL-terminated
// strings -- extension, then path, then file name -- each list closed by an empty string, and
// after each file name an 18-byte entry (crc u32, preload u16, archive u16, offset u32, length u32,
// terminator u16) followed by `preload` inline bytes. Only the tree is read; no file data.
// Appends every "models/....vmdl" (the runtime name of a compiled .vmdl_c) to `out`.
// Every file in a version-2 VPK directory tree, as (extension, path, name). False on a malformed tree.
// Zero-allocation VPK directory tree walker passing string_views; returning false from `visit` stops early.
template <class Visit>
inline bool ForEachVpkEntryView(const uint8_t* data, size_t size, Visit visit) {
	if (!data || size < 28) return false;
	uint32_t signature = 0, version = 0, treeSize = 0;
	std::memcpy(&signature, data, 4);
	std::memcpy(&version, data + 4, 4);
	std::memcpy(&treeSize, data + 8, 4);
	if (signature != 0x55aa1234u || version != 2) return false;
	size_t at = 28;
	const size_t end = std::min(size, size_t(28) + treeSize);
	auto readView = [&](std::string_view& s) -> bool {
		const size_t start = at;
		while (at < end && data[at]) ++at;
		if (at >= end) return false;
		s = std::string_view(reinterpret_cast<const char*>(data + start), at - start);
		++at;
		return true;
	};
	std::string_view ext, path, name;
	while (readView(ext) && !ext.empty()) {
		while (readView(path) && !path.empty()) {
			while (readView(name) && !name.empty()) {
				if (at + 18 > end) return false;
				uint16_t preload = 0;
				std::memcpy(&preload, data + at + 4, 2);
				at += 18 + preload;
				if (!visit(ext, path, name)) return true;
			}
		}
	}
	return true;
}

template <class Visit>
inline bool ForEachVpkEntry(const uint8_t* data, size_t size, Visit visit) {
	std::string ext, path, name;
	return ForEachVpkEntryView(data, size, [&](std::string_view e, std::string_view p, std::string_view n) {
		ext.assign(e.data(), e.size());
		path.assign(p.data(), p.size());
		name.assign(n.data(), n.size());
		visit(ext, path, name);
		return true;
	});
}

inline bool ParseVpkModelList(const uint8_t* data, size_t size, std::vector<std::string>& out) {
	return ForEachVpkEntryView(data, size, [&](std::string_view ext, std::string_view path, std::string_view name) {
		if (ext == "vmdl_c" && path.size() >= 7 && path.compare(0, 7, "models/") == 0) {
			std::string full;
			full.reserve(path.size() + 1 + name.size() + 5);
			full.append(path).push_back('/');
			full.append(name).append(".vmdl");
			out.push_back(std::move(full));
		}
		return true;
	});
}

// Appends every "particles/....vpcf" (a compiled particle system) to `out`.
inline bool ParseVpkEffectList(const uint8_t* data, size_t size, std::vector<std::string>& out) {
	return ForEachVpkEntryView(data, size, [&](std::string_view ext, std::string_view path, std::string_view name) {
		if (ext == "vpcf_c" && path.size() >= 10 && path.compare(0, 10, "particles/") == 0) {
			std::string full;
			full.reserve(path.size() + 1 + name.size() + 5);
			full.append(path).push_back('/');
			full.append(name).append(".vpcf");
			out.push_back(std::move(full));
		}
		return true;
	});
}

// Single-pass VPK parse collecting both placeable candidate models and particle effects.
inline bool ParseVpkAssets(const uint8_t* data, size_t size, std::vector<std::string>& models, std::vector<std::string>& effects) {
	return ForEachVpkEntryView(data, size, [&](std::string_view ext, std::string_view path, std::string_view name) {
		if (ext == "vmdl_c" && path.size() >= 7 && path.compare(0, 7, "models/") == 0) {
			std::string full;
			full.reserve(path.size() + 1 + name.size() + 5);
			full.append(path).push_back('/');
			full.append(name).append(".vmdl");
			models.push_back(std::move(full));
		} else if (ext == "vpcf_c" && path.size() >= 10 && path.compare(0, 10, "particles/") == 0) {
			std::string full;
			full.reserve(path.size() + 1 + name.size() + 5);
			full.append(path).push_back('/');
			full.append(name).append(".vpcf");
			effects.push_back(std::move(full));
		}
		return true;
	});
}

// Whether a VPK carries the map `mapName`: how a workshop map's package is found, since workshop
// packages are named by item ID, not by map. The workshop nests the map as its own VPK
// (maps/<mapName>.vpk; that inner VPK holds only the map's world and brush models, so the placeable
// ones are the package's own); a loose compiled map is maps/<mapName>.vmap_c.
inline bool VpkHasMap(const uint8_t* data, size_t size, const std::string& mapName) {
	bool found = false;
	ForEachVpkEntryView(data, size, [&](std::string_view ext, std::string_view path, std::string_view name) {
		if (path == "maps" && name == mapName && (ext == "vpk" || ext == "vmap_c")) {
			found = true;
			return false;
		}
		return true;
	});
	return found;
}

// ---- Catalog -------------------------------------------------------------------------------------
// Effects are particle systems (fire, embers, water streams, drips, steam), placed as
// info_particle_system entities; every other category lists models.
enum class Category { All = 0, Foliage, Props, Map, Effects };

inline std::string Lower(std::string s) {
	for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
	return s;
}

inline bool IsEffect(const std::string& path) {
	if (path.size() <= 5) return false;
	const char* p = path.data() + path.size() - 5;
	return p[0] == '.' &&
	       (p[1] == 'v' || p[1] == 'V') &&
	       (p[2] == 'p' || p[2] == 'P') &&
	       (p[3] == 'c' || p[3] == 'C') &&
	       (p[4] == 'f' || p[4] == 'F');
}

// Particle systems that are part of the gameplay pipeline, not world ambience: weapon, impact,
// blood and screen effects (they need a gun, a hit or a camera to make sense) and dev tests.
inline bool IsPlaceableEffect(const std::string& effect) {
	static const char* const kSkip[] = {
		"/weapons/", "weapon_fx", "muzzle", "tracer", "impact", "blood", "/ui/", "inventory",
		"/player/", "screen", "viewmodel", "_fp.", "_fps", "/dev/", "hud", "bullet", "shell",
		"/filmmaker/", "sticker", "spray", "c4_", "bumpmine", "taser", "healthshot"};
	const std::string m = Lower(effect);
	for (const char* skip : kSkip)
		if (m.find(skip) != std::string::npos) return false;
	return true;
}

// The control points an effect reads as NUMBERS, from its generated profile (PropsEffectProfiles.h,
// "cp:x,y,z;cp:x,y,z"): those get these values when it is placed, every other point the effect's
// position. A malformed entry is skipped.
struct EffectValue {
	int cp = 0;
	float value[3] = {0, 0, 0};
};
inline std::vector<EffectValue> ParseEffectValues(const char* text) {
	std::vector<EffectValue> out;
	if (!text) return out;
	const char* s = text;
	while (*s) {
		EffectValue v;
		char* end = nullptr;
		const long cp = std::strtol(s, &end, 10);
		bool ok = end != s && *end == ':' && cp > 0 && cp < 64;
		s = ok ? end + 1 : end;
		for (int c = 0; ok && c < 3; ++c) {
			v.value[c] = std::strtof(s, &end);
			ok = end != s;
			s = end;
			if (ok && c < 2) { ok = *s == ','; if (ok) ++s; }
		}
		if (ok) { v.cp = int(cp); out.push_back(v); }
		while (*s && *s != ';') ++s;
		if (*s == ';') ++s;
	}
	return out;
}

// Models that are not set dressing: the player and weapon pipeline, UI previews, debris gibs.
inline bool IsPlaceable(const std::string& model) {
	static const char* const kSkip[] = {
		"models/player/", "models/weapons/", "models/inventory_items/", "models/characters/",
		"models/chicken/", "models/hostage/", "models/ui/", "models/editor/", "models/dev/",
		"models/sticker", "_gib", "/gibs/", "models/tools/"};
	const std::string m = Lower(model);
	for (const char* skip : kSkip)
		if (m.find(skip) != std::string::npos) return false;
	return true;
}

// The words of a model path: "models/cs_italy/italy_signs_street_bixio.vmdl" -> models, cs, italy,
// italy, signs, street, bixio, vmdl. Digits stay in their word, so "de_dust2" gives "dust2". Matching on whole words (by prefix) is what keeps "tree" from
// finding every "street" sign, and "palm" from finding "napalm".
inline std::vector<std::string> Words(const std::string& lowerModel) {
	std::vector<std::string> words;
	std::string w;
	for (char c : lowerModel) {
		if (std::isalnum(static_cast<unsigned char>(c))) { w += c; continue; }
		if (!w.empty()) { words.push_back(w); w.clear(); }
	}
	if (!w.empty()) words.push_back(w);
	return words;
}

inline bool HasWordStarting(const std::vector<std::string>& words, const std::string& prefix) {
	for (const std::string& w : words)
		if (w.compare(0, prefix.size(), prefix) == 0) return true;
	return false;
}

inline bool HasWordStartingInLower(std::string_view lowerModel, std::string_view prefix) {
	if (prefix.empty()) return true;
	const size_t n = lowerModel.size();
	size_t i = 0;
	while (i < n) {
		while (i < n && !std::isalnum(static_cast<unsigned char>(lowerModel[i]))) ++i;
		const size_t start = i;
		while (i < n && std::isalnum(static_cast<unsigned char>(lowerModel[i]))) ++i;
		if (i - start >= prefix.size() && lowerModel.compare(start, prefix.size(), prefix) == 0) return true;
	}
	return false;
}

inline bool IsFoliage(const std::string& lowerModel) {
	static const char* const kWords[] = {"foliage", "tree", "plant", "grass", "bush", "palm", "fern",
		"ivy", "flower", "leaf", "leaves", "shrub", "hedge", "cactus", "vine", "weed", "reed", "moss"};
	const size_t n = lowerModel.size();
	size_t i = 0;
	while (i < n) {
		while (i < n && !std::isalnum(static_cast<unsigned char>(lowerModel[i]))) ++i;
		const size_t start = i;
		while (i < n && std::isalnum(static_cast<unsigned char>(lowerModel[i]))) ++i;
		const size_t wlen = i - start;
		if (wlen == 0) continue;
		const std::string_view word(lowerModel.data() + start, wlen);
		for (const char* w : kWords) {
			const size_t plen = std::strlen(w);
			if (wlen >= plen && word.compare(0, plen, w) == 0) return true;
		}
	}
	return false;
}

// "de_mirage" -> "mirage": map-made assets live under models/<map>/ or models/props/de_<map>/.
inline std::string MapToken(const std::string& mapName) {
	std::string m = Lower(mapName);
	const size_t underscore = m.find('_');
	if (underscore != std::string::npos && underscore <= 3) m = m.substr(underscore + 1);
	return m;
}

inline bool Matches(const std::string& lowerModel, Category category, const std::string& mapToken) {
	switch (category) {
	case Category::Effects: return IsEffect(lowerModel);
	case Category::Foliage: return !IsEffect(lowerModel) && IsFoliage(lowerModel);
	case Category::Map: return !mapToken.empty() && lowerModel.find(mapToken) != std::string::npos;
	case Category::Props: return !IsEffect(lowerModel) && !IsFoliage(lowerModel);
	case Category::All:
	default: return true;
	}
}

// Every space-separated word of `query` must start one of the model path's words (case-insensitive).
// Generic words: a searched word also matches the names CS2 files that kind of thing under, so
// "wood" finds crates and pallets and "grass" finds weeds and reeds. Prefixes, like the query.
inline const std::vector<const char*>* RelatedWords(const std::string& w) {
	static const struct { const char* word; std::vector<const char*> related; } kTable[] = {
		{"wood", {"wood", "plank", "pallet", "crate", "barrel", "fence", "beam", "log", "door", "shelf", "table", "bench", "chair"}},
		{"tree", {"tree", "palm", "pine", "oak", "trunk", "cypress", "birch", "willow"}},
		{"grass", {"grass", "weed", "reed", "fern", "tuft", "lawn"}},
		{"plant", {"plant", "fern", "bush", "shrub", "flower", "ivy", "vine", "cactus", "grass", "weed"}},
		{"fire", {"fire", "flame", "burn", "burning", "ember", "embers", "torch", "candle", "fireplace", "inferno"}},
		{"water", {"water", "drip", "splash", "stream", "fountain", "puddle", "rain", "waterfall", "leak", "wet"}},
		{"smoke", {"smoke", "steam", "fog", "mist", "dust", "haze"}},
		{"bush", {"bush", "shrub", "hedge"}},
		{"flower", {"flower", "pot", "planter"}},
		{"rock", {"rock", "stone", "boulder", "cliff", "rubble", "pebble"}},
		{"stone", {"stone", "rock", "boulder", "brick", "rubble"}},
		{"metal", {"metal", "steel", "iron", "pipe", "rail", "sheet", "girder", "scaffold"}},
		{"car", {"car", "vehicle", "truck", "van", "bus", "taxi", "forklift", "trailer"}},
		{"vehicle", {"vehicle", "car", "truck", "van", "bus", "taxi", "forklift", "trailer", "boat"}},
		{"light", {"light", "lamp", "lantern", "bulb", "fixture", "chandelier", "floodlight", "sconce"}},
		{"lamp", {"lamp", "light", "lantern", "bulb", "fixture", "chandelier", "floodlight", "sconce"}},
		{"box", {"box", "crate", "carton", "container"}},
		{"crate", {"crate", "box", "pallet"}},
		{"sign", {"sign", "poster", "billboard", "banner", "graffiti"}},
		{"trash", {"trash", "garbage", "bin", "dumpster", "rubbish", "debris", "litter"}},
		{"water", {"water", "fountain", "well", "pool"}},
	};
	for (const auto& e : kTable)
		if (w == e.word) return &e.related;
	return nullptr;
}

// A typed map name ("dust2", "mirage", "inferno") also finds that map's prop folders, which CS2
// names without the number: the props of de_dust2 live under models/props/de_dust/.
inline std::string MapBaseWord(const std::string& q) {
	size_t end = q.size();
	while (end > 0 && std::isdigit(static_cast<unsigned char>(q[end - 1]))) --end;
	return end >= 3 && end < q.size() ? q.substr(0, end) : std::string();
}

inline bool WordMatches(const std::vector<std::string>& words, const std::string& q) {
	if (HasWordStarting(words, q)) return true;
	if (const std::string base = MapBaseWord(q); !base.empty() && HasWordStarting(words, base)) return true;
	if (const auto* related = RelatedWords(q))
		for (const char* r : *related)
			if (HasWordStarting(words, r)) return true;
	return false;
}

inline bool QueryWordMatchesLower(std::string_view lowerModel, const std::string& q, const std::string& base,
                                  const std::vector<const char*>* related) {
	const size_t n = lowerModel.size();
	size_t i = 0;
	while (i < n) {
		while (i < n && !std::isalnum(static_cast<unsigned char>(lowerModel[i]))) ++i;
		const size_t start = i;
		while (i < n && std::isalnum(static_cast<unsigned char>(lowerModel[i]))) ++i;
		const size_t wlen = i - start;
		if (wlen == 0) continue;
		const std::string_view w(lowerModel.data() + start, wlen);
		if (wlen >= q.size() && w.compare(0, q.size(), q) == 0) return true;
		if (!base.empty() && wlen >= base.size() && w.compare(0, base.size(), base) == 0) return true;
		if (related) {
			for (const char* r : *related) {
				const size_t rlen = std::strlen(r);
				if (wlen >= rlen && w.compare(0, rlen, r) == 0) return true;
			}
		}
	}
	return false;
}

struct CompiledQueryTerm {
	std::string q;
	std::string base;
	const std::vector<const char*>* related = nullptr;
};

inline std::vector<CompiledQueryTerm> CompileQuery(const std::string& query) {
	std::vector<CompiledQueryTerm> terms;
	std::string q;
	for (size_t i = 0; i <= query.size(); ++i) {
		const char c = i < query.size() ? char(std::tolower(static_cast<unsigned char>(query[i]))) : ' ';
		if (c == ' ' || c == '_' || c == '/') {
			if (!q.empty()) {
				CompiledQueryTerm term;
				term.q = q;
				term.base = MapBaseWord(q);
				term.related = RelatedWords(q);
				terms.push_back(std::move(term));
				q.clear();
			}
		} else {
			q += c;
		}
	}
	return terms;
}

inline bool QueryMatchesCompiled(std::string_view lowerModel, const std::vector<CompiledQueryTerm>& terms) {
	for (const CompiledQueryTerm& t : terms)
		if (!QueryWordMatchesLower(lowerModel, t.q, t.base, t.related)) return false;
	return true;
}

inline bool QueryMatches(const std::string& lowerModel, const std::string& query) {
	const auto terms = CompileQuery(query);
	return QueryMatchesCompiled(lowerModel, terms);
}

struct SearchResult {
	std::vector<int> indices; // into the catalog, in catalog order
	int total = 0;            // matches before paging
};

struct IndexedCatalogEntry {
	std::string path;
	std::string lower;
	bool isEffect = false;
	bool isFoliage = false;
	bool fromMap = false;
};

inline IndexedCatalogEntry MakeCatalogEntry(std::string path, bool fromMap) {
	IndexedCatalogEntry e;
	e.lower = Lower(path);
	e.isEffect = IsEffect(e.lower);
	e.isFoliage = !e.isEffect && IsFoliage(e.lower);
	e.fromMap = fromMap;
	e.path = std::move(path);
	return e;
}

inline SearchResult SearchIndexed(const std::vector<IndexedCatalogEntry>& catalog, const std::string& query,
                                  Category category, const std::string& mapToken, int offset, int limit) {
	SearchResult result;
	const auto terms = CompileQuery(query);
	for (int i = 0; i < int(catalog.size()); ++i) {
		const IndexedCatalogEntry& e = catalog[i];
		bool catOk = true;
		switch (category) {
		case Category::Effects: catOk = e.isEffect; break;
		case Category::Foliage: catOk = e.isFoliage; break;
		case Category::Map:
			catOk = e.fromMap || (!mapToken.empty() && e.lower.find(mapToken) != std::string::npos);
			break;
		case Category::Props: catOk = !e.isEffect && !e.isFoliage; break;
		case Category::All:
		default: catOk = true; break;
		}
		if (!catOk) continue;
		if (!terms.empty() && !QueryMatchesCompiled(e.lower, terms)) continue;
		if (result.total >= offset && int(result.indices.size()) < limit) result.indices.push_back(i);
		++result.total;
	}
	return result;
}

// `fromMap` (optional, parallel to the catalog) marks models that ship inside the current map's own
// package (a workshop map): they count as "this map" whatever their folder.
inline SearchResult Search(const std::vector<std::string>& catalog, const std::string& query,
                           Category category, const std::string& mapToken, int offset, int limit,
                           const std::vector<char>* fromMap = nullptr) {
	SearchResult result;
	const auto terms = CompileQuery(query);
	for (int i = 0; i < int(catalog.size()); ++i) {
		const std::string m = Lower(catalog[i]);
		const bool own = fromMap && i < int(fromMap->size()) && (*fromMap)[i];
		if (!(own && category == Category::Map) && !Matches(m, category, mapToken)) continue;
		if (!terms.empty() && !QueryMatchesCompiled(m, terms)) continue;
		if (result.total >= offset && int(result.indices.size()) < limit) result.indices.push_back(i);
		++result.total;
	}
	return result;
}

// "models/anubis/foliage/palm_tree_01.vmdl" -> "palm tree 01"
inline std::string DisplayName(const std::string& model) {
	size_t slash = model.find_last_of('/');
	std::string name = slash == std::string::npos ? model : model.substr(slash + 1);
	size_t dot = name.rfind(".vmdl");
	if (dot == std::string::npos) dot = name.rfind(".vpcf");
	if (dot != std::string::npos) name.resize(dot);
	std::replace(name.begin(), name.end(), '_', ' ');
	return name;
}

// The map a model was made for, from its folders: "models/props/de_nuke/hr_nuke/..." -> "Nuke",
// "models/cs_italy/..." -> "Italy", "models/anubis/..." -> "Anubis"; "" for shared props
// (models/props/crates, models/generic). The first map folder wins.
inline std::string SourceMap(const std::string& model) {
	static const char* const kBare[] = {"anubis", "ancient", "mirage", "inferno", "nuke", "vertigo",
		"overpass", "train", "italy", "dust", "dust2", "cache", "aztec", "office", "baggage", "shoots",
		"vostok", "venice", "militia", "assault"};
	const std::string m = Lower(model);
	size_t start = m.find('/');
	while (start != std::string::npos) {
		const size_t end = m.find('/', start + 1);
		if (end == std::string::npos) break; // the file name is not a folder
		std::string seg = m.substr(start + 1, end - start - 1);
		std::string name;
		const size_t us = seg.find('_');
		const std::string prefix = us == std::string::npos ? "" : seg.substr(0, us);
		if (prefix == "de" || prefix == "cs" || prefix == "ar" || prefix == "dz" || prefix == "gd") {
			name = seg.substr(us + 1);
			const size_t more = name.find('_');
			if (more != std::string::npos) name.resize(more); // de_cache_s2 -> cache
		} else {
			for (const char* b : kBare)
				if (seg == b) name = seg;
		}
		if (!name.empty() && std::isalpha(static_cast<unsigned char>(name[0]))) {
			if (name == "dust2") return "Dust II";
			name[0] = char(std::toupper(static_cast<unsigned char>(name[0])));
			return name;
		}
		start = end;
	}
	return "";
}

// A map name as the UI shows it: "de_dust2" -> "Dust II", "workshop/123/de_dogtown" -> "Dogtown".
inline std::string MapLabel(const std::string& mapName) {
	std::string m = mapName;
	const size_t slash = m.find_last_of("/\\");
	if (slash != std::string::npos) m = m.substr(slash + 1);
	m = MapToken(m);
	if (m == "dust2") return "Dust II";
	if (!m.empty()) m[0] = char(std::toupper(static_cast<unsigned char>(m[0])));
	return m;
}

// "models/anubis/foliage/palm_tree_01.vmdl" -> "anubis/foliage"
inline std::string Folder(const std::string& model) {
	const size_t first = model.find('/');
	const size_t last = model.find_last_of('/');
	if (first == std::string::npos || last == std::string::npos || last <= first) return "";
	return model.substr(first + 1, last - first - 1);
}

} // namespace Filmmaker::Props
