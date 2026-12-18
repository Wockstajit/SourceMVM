#include "MapSceneEntities.h"

#include <algorithm>
#include <cctype>
#include <deque>
#include <map>
#include <set>
#include <unordered_map>

namespace Filmmaker::MapData {
namespace {

const char *const kDefaultCableEffect = "particles/entity/path_particle_cable_default.vpcf";

std::string Lower(std::string text) {
    for (char &c : text) c = char(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

bool EndsWith(const std::string &text, const std::string &suffix) {
    return text.size() >= suffix.size() && text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

void AppendJson(std::string &out, const Kv3 &v) {
    switch (v.type) {
    case Kv3::Type::Null:
    case Kv3::Type::Blob: out += "null"; break;
    case Kv3::Type::Bool: out += v.b ? "true" : "false"; break;
    case Kv3::Type::Int:
    case Kv3::Type::UInt:
    case Kv3::Type::Double: out += JsonNumber(v.Number()); break;
    case Kv3::Type::String: out += "\"" + JsonEscape(v.s) + "\""; break;
    case Kv3::Type::Array:
        out += '[';
        for (size_t i = 0; i < v.arr.size(); ++i) {
            if (i) out += ',';
            AppendJson(out, v.arr[i]);
        }
        out += ']';
        break;
    case Kv3::Type::Object:
        out += '{';
        for (size_t i = 0; i < v.obj.size(); ++i) {
            if (i) out += ',';
            out += "\"" + JsonEscape(v.obj[i].first) + "\":";
            AppendJson(out, v.obj[i].second);
        }
        out += '}';
        break;
    }
}

// Every string inside a value: file references and child event names.
void CollectStrings(const Kv3 &v, std::vector<std::string> &out) {
    if (v.type == Kv3::Type::String) out.push_back(v.s);
    for (const Kv3 &item : v.arr) CollectStrings(item, out);
    for (const auto &[key, item] : v.obj) CollectStrings(item, out);
}

std::string VecJson(const std::array<float, 3> &v) {
    return "[" + JsonNumber(v[0]) + "," + JsonNumber(v[1]) + "," + JsonNumber(v[2]) + "]";
}

// Sound events of every package the map mounts: the map's own first, so they win.
std::unordered_map<std::string, Kv3> ReadSoundEvents(const MapSources &sources) {
    std::unordered_map<std::string, Kv3> events;
    std::vector<std::shared_ptr<Vpk>> packages{sources.package};
    for (const auto &package : sources.resources.Packages())
        if (package && package != sources.package) packages.push_back(package);
    for (const auto &package : packages) {
        for (const std::string &path : package->List("vsndevts_c")) {
            std::vector<uint8_t> bytes;
            if (!package->Read(path, bytes)) continue;
            try {
                const Resource resource(std::move(bytes));
                Kv3 data = resource.Kv3Block("DATA");
                if (data.type != Kv3::Type::Object) continue;
                for (auto &[name, event] : data.obj)
                    if (event.type == Kv3::Type::Object) events.emplace(name, std::move(event));
            } catch (const std::exception &) {
                // A damaged or unsupported events file only costs its own events.
            }
        }
    }
    return events;
}

// The playback facts of a compiled sound (CVoiceContainer m_vSound), "" when unreadable.
std::string SoundJson(const PackageSet &resources, const std::string &path) {
    std::vector<uint8_t> bytes;
    if (!resources.Read(CompiledResourcePath(path), bytes)) return {};
    try {
        const Resource resource(std::move(bytes));
        const Kv3 control = resource.Kv3Block("CTRL");
        const Kv3 &sound = control["m_vSound"];
        if (sound.type != Kv3::Type::Object) return {};
        return std::string("{\"format\":\"") + JsonEscape(sound["m_nFormat"].type == Kv3::Type::String ? sound["m_nFormat"].s : "") +
               "\",\"rate\":" + JsonNumber(sound["m_nRate"].Number()) +
               ",\"channels\":" + JsonNumber(sound["m_nChannels"].Number()) +
               ",\"samples\":" + JsonNumber(sound["m_nSampleCount"].Number()) +
               ",\"loopStart\":" + JsonNumber(sound["m_nLoopStart"].Number(-1)) +
               ",\"loopEnd\":" + JsonNumber(sound["m_nLoopEnd"].Number(0)) +
               ",\"duration\":" + JsonNumber(sound["m_flDuration"].Number()) + "}";
    } catch (const std::exception &) {
        return {};
    }
}

} // namespace

bool IsSceneEntity(const std::string &classname) {
    const std::string kind = Lower(classname);
    for (const char *prefix : {"path_particle_rope", "snd_event_", "env_soundscape"})
        if (kind.rfind(prefix, 0) == 0) return true;
    return kind == "ambient_generic";
}

std::vector<std::string> EntitySoundEvents(const MapEntity &entity) {
    std::vector<std::string> names;
    for (const char *key : {"message", "soundname", "soundscape", "soundeventname"}) {
        const std::string value = entity.String(key);
        if (!value.empty()) names.push_back(value);
    }
    return names;
}

std::string Kv3Json(const Kv3 &value) {
    std::string out;
    AppendJson(out, value);
    return out;
}

std::string BuildSceneJson(const std::string &map, const std::vector<MapEntity> &entities, const MapSources &sources) {
    std::string listed;
    std::deque<std::string> pending;
    std::set<std::string> effectNames;
    for (const MapEntity &e : entities) {
        const std::string kind = e.String("classname");
        if (!IsSceneEntity(kind)) continue;
        if (Lower(kind).rfind("path_particle_rope", 0) == 0) {
            std::string effect = e.String("effect_name");
            effectNames.insert(effect.empty() ? kDefaultCableEffect : effect);
        }
        if (!listed.empty()) listed += ',';
        listed += "{\"classname\":\"" + JsonEscape(kind) + "\",\"origin\":" + VecJson(e.Vector("origin")) +
                  ",\"angles\":" + VecJson(e.Vector("angles")) + ",\"properties\":{";
        for (size_t k = 0; k < e.properties.size(); ++k) {
            if (k) listed += ',';
            listed += "\"" + JsonEscape(e.properties[k].key) + "\":" + Kv3Json(e.properties[k].raw);
        }
        listed += "}}";
        for (const std::string &name : EntitySoundEvents(e)) pending.push_back(name);
    }

    std::string events, sounds;
    if (!pending.empty()) {
        const auto library = ReadSoundEvents(sources);
        std::set<std::string> seen, files;
        while (!pending.empty()) {
            const std::string name = pending.front();
            pending.pop_front();
            if (!seen.insert(name).second) continue;
            const auto found = library.find(name);
            if (found == library.end()) continue;
            if (!events.empty()) events += ',';
            events += "\"" + JsonEscape(name) + "\":" + Kv3Json(found->second);
            std::vector<std::string> strings;
            CollectStrings(found->second, strings);
            for (std::string &text : strings) {
                std::replace(text.begin(), text.end(), '\\', '/');
                const std::string lower = Lower(text);
                if (EndsWith(lower, ".vsnd") || EndsWith(lower, ".vsnd_c")) {
                    files.insert(EndsWith(lower, "_c") ? lower.substr(0, lower.size() - 2) : lower);
                } else if (library.count(text) && !seen.count(text)) {
                    pending.push_back(text);
                }
            }
        }
        for (const std::string &file : files) {
            const std::string facts = SoundJson(sources.resources, file);
            if (facts.empty()) continue;
            if (!sounds.empty()) sounds += ',';
            sounds += "\"" + JsonEscape(file) + "\":" + facts;
        }
    }
    std::string effects;
    for (const std::string &name : effectNames) {
        std::vector<uint8_t> bytes;
        if (!sources.resources.Read(CompiledResourcePath(name), bytes)) continue;
        try {
            const Resource resource(std::move(bytes));
            const Kv3 data = resource.Kv3Block("DATA");
            if (data.type != Kv3::Type::Object) continue;
            if (!effects.empty()) effects += ',';
            effects += "\"" + JsonEscape(name) + "\":" + Kv3Json(data);
        } catch (const std::exception &) {
        }
    }
    return "{\"format\":1,\"map\":\"" + JsonEscape(map) + "\",\"entities\":[" + listed + "],\"soundEvents\":{" + events +
           "},\"sounds\":{" + sounds + "},\"effects\":{" + effects + "}}";
}

} // namespace Filmmaker::MapData
