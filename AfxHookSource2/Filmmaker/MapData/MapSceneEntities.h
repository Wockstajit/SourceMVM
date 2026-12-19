#pragma once

// Map entities the Blender take importer rebuilds beyond lighting: hanging cables
// (`path_particle_rope*`) and the map's own sounds (`ambient_generic`, `snd_event_*`,
// `env_soundscape*`), with the sound events they start and the sound files those events play.

#include "MapEntities.h"
#include "MapSources.h"

#include <string>
#include <vector>

namespace Filmmaker::MapData {

// True for the entity classes the scene document lists.
bool IsSceneEntity(const std::string &classname);

// The sound event names an entity starts ("" entries are dropped).
std::vector<std::string> EntitySoundEvents(const MapEntity &entity);

// The format-1 scene document:
// {"format":1,"map":...,"entities":[{"classname","origin","angles","properties":{key: value}}],
//  "soundEvents":{name: {...}},"sounds":{"sounds/....vsnd":{"rate","channels","samples","loopStart",
//  "loopEnd","duration","format"}},"effects":{"particles/....vpcf":{...}}}
// Property values, sound events and the cables' particle effects keep their KeyValues3 types as
// JSON values. Only the events reachable from the listed entities (through child-event
// references), the files they play and the effects the cables use are included. Missing events,
// files or effects are left out.
std::string BuildSceneJson(const std::string &map, const std::vector<MapEntity> &entities, const MapSources &sources);

// KeyValues3 value as JSON (binary blobs become null).
std::string Kv3Json(const Kv3 &value);

} // namespace Filmmaker::MapData
