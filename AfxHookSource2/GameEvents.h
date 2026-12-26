#pragma once

namespace SOURCESDK { namespace CS2 { class CGameEvent; } }
namespace Filmmaker { struct JsonValue; }

bool Hook_CGameEventManager(void* addrClientDll);

// Dispatch-scoped KV3->JSON caches valid on the main thread during FireEvent / FireEventClientSide
// callbacks. Multiple subscribers inspecting the same CGameEvent* share a single SaveKV3AsJSON
// call and a single JsonParse pass instead of re-converting KV3 4-6x per event.
// Returns nullptr outside an active dispatch (or if KV3->JSON / JsonParse fails).
const char* AfxGameEvent_GetJsonString(SOURCESDK::CS2::CGameEvent* event);
const Filmmaker::JsonValue* AfxGameEvent_GetParsedJson(SOURCESDK::CS2::CGameEvent* event);