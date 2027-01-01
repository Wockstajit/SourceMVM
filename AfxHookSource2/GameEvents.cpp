#include "stdafx.h"

#include "GameEvents.h"

#include "../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../Deps/release/prop/cs2/sdk_src/public/igameevents.h"
#include "../Deps/release/prop/cs2/sdk_src/public/tier1/utlstring.h"

#include "../Shared/AfxConsole.h"
#include "../Shared/binutils.h"

#include "AfxHookSource2Rs.h"
#include "Filmmaker/Debug/MvmDebugLog.h"
#include "Filmmaker/Movie/ParticleFx.h"
#include "Filmmaker/Movie/RagdollWeapon.h"
#include "Filmmaker/Movie/DeathAnimations.h"
#include "Filmmaker/Movie/NervousSystem.h"
#include "Filmmaker/Movie/MethodActing.h"
#include "Filmmaker/Movie/CameraShakeStack.h"
#include "Filmmaker/Movie/WeaponBobProbe.h"
#include "Filmmaker/EasterEggs/EasterEggs.h"
#include "Filmmaker/EventFx/EventFx.h"
#include "Filmmaker/Platform/JsonParser.h"
#include "Filmmaker/Render/RenderSceneCapture.h"
#include "Filmmaker/Ui/Host/NativeUiHost.h"

#include <Windows.h>
#include "../Deps/release/Detours/src/detours.h"

#include <cstdint>
#include <cstring>
#include <string>

enum CS2GameEventKeyType
{
	CS2GameEventKeyType_Local = 0,
	CS2GameEventKeyType_CString = 1,
	CS2GameEventKeyType_Float = 2,
	CS2GameEventKeyType_Long = 3,
	CS2GameEventKeyType_Short = 4,
	CS2GameEventKeyType_Byte = 5,
	CS2GameEventKeyType_Bool = 6,
	CS2GameEventKeyType_Uint64 = 7
};


typedef SOURCESDK::CS2::CGameEvent * (*CGameEventManager_CreateEvent_t)( void * This, const char *name, bool bForce /*= false*/, int *pCookie /*= NULL*/ ); //:006
typedef bool (*CGameEventManager_FireEvent_t)( void * This, SOURCESDK::CS2::CGameEvent *event, bool bDontBroadcast /*= false*/ ); //:007
typedef bool (*CGameEventManager_FireEventClientSide_t)( void * This, SOURCESDK::CS2::CGameEvent *event ); //:008
typedef void (*CGameEventManager_FreeEvent_t)( void * This, SOURCESDK::CS2::CGameEvent *event ); //:010

void * g_pGameEventManager = nullptr;

CGameEventManager_CreateEvent_t g_CGameEventManager_CreateEvent = nullptr;
CGameEventManager_FreeEvent_t g_CGameEventManager_FreeEvent = nullptr;

CGameEventManager_FireEvent_t g_Old_CGameEventManager_FireEvent = nullptr;
CGameEventManager_FireEventClientSide_t g_Old_CGameEventManager_FireEventClientSide = nullptr;

//extern const char * GetStringForSymbol(int value);

//typedef void ( * DebugPrintKV3_t)(const struct KeyValues3 *);
typedef bool ( * SaveKV3AsJSON_t)( const struct SOURCESDK::CS2::KeyValues3* kv, SOURCESDK::CS2::CUtlString* error, SOURCESDK::CS2::CUtlString* output );

//DebugPrintKV3_t g_DebugPrintKV3 = nullptr;
SaveKV3AsJSON_t g_SaveKV3AsJSON = nullptr;

extern bool g_b_on_game_event;

namespace {

enum class EventKind : uint8_t {
    Other = 0,
    WeaponFire,
    WeaponReload,
    PlayerFootstep,
    BulletImpact,
    PlayerHurt,
    PlayerDeath,
    PlayerBlind,
    HegrenadeDetonate,
    FlashbangDetonate,
    SmokegrenadeDetonate,
    InfernoStartburn,
    InfernoExpire,
    InfernoExtinguish,
    BombPlanted,
    BombDefused,
    BombExploded,
    RoundStart,
    RoundEnd,
    RoundFreezeEnd,
};

EventKind ClassifyEventName(const char* name) {
    if (!name || !*name) return EventKind::Other;
    switch (name[0]) {
    case 'w':
    case 'W':
        if (0 == _stricmp(name, "weapon_fire")) return EventKind::WeaponFire;
        if (0 == _stricmp(name, "weapon_reload")) return EventKind::WeaponReload;
        return EventKind::Other;
    case 'p':
    case 'P':
        if (0 == _stricmp(name, "player_footstep")) return EventKind::PlayerFootstep;
        if (0 == _stricmp(name, "player_hurt")) return EventKind::PlayerHurt;
        if (0 == _stricmp(name, "player_death")) return EventKind::PlayerDeath;
        if (0 == _stricmp(name, "player_blind")) return EventKind::PlayerBlind;
        return EventKind::Other;
    case 'b':
    case 'B':
        if (0 == _stricmp(name, "bullet_impact")) return EventKind::BulletImpact;
        if (0 == _stricmp(name, "bomb_planted")) return EventKind::BombPlanted;
        if (0 == _stricmp(name, "bomb_defused")) return EventKind::BombDefused;
        if (0 == _stricmp(name, "bomb_exploded")) return EventKind::BombExploded;
        return EventKind::Other;
    case 'r':
    case 'R':
        if (0 == _stricmp(name, "round_start")) return EventKind::RoundStart;
        if (0 == _stricmp(name, "round_end")) return EventKind::RoundEnd;
        if (0 == _stricmp(name, "round_freeze_end")) return EventKind::RoundFreezeEnd;
        return EventKind::Other;
    case 'i':
    case 'I':
        if (0 == _stricmp(name, "inferno_startburn")) return EventKind::InfernoStartburn;
        if (0 == _stricmp(name, "inferno_expire")) return EventKind::InfernoExpire;
        if (0 == _stricmp(name, "inferno_extinguish")) return EventKind::InfernoExtinguish;
        return EventKind::Other;
    case 'f':
    case 'F':
        if (0 == _stricmp(name, "flashbang_detonate")) return EventKind::FlashbangDetonate;
        return EventKind::Other;
    case 'h':
    case 'H':
        if (0 == _stricmp(name, "hegrenade_detonate")) return EventKind::HegrenadeDetonate;
        return EventKind::Other;
    case 's':
    case 'S':
        if (0 == _stricmp(name, "smokegrenade_detonate")) return EventKind::SmokegrenadeDetonate;
        return EventKind::Other;
    default:
        return EventKind::Other;
    }
}

void EnsureSaveKV3Resolved() {
    static bool firstRun = true;
    if (firstRun) {
        firstRun = false;
        if (HMODULE hModule = GetModuleHandleA("tier0.dll")) {
            g_SaveKV3AsJSON = (SaveKV3AsJSON_t)GetProcAddress(hModule, "?SaveKV3AsJSON@@YA_NPEBVKeyValues3@@PEAVCUtlString@@1@Z");
        }
    }
}

struct ActiveEventScope;
thread_local ActiveEventScope* t_activeEventScope = nullptr;

struct ActiveEventScope {
    SOURCESDK::CS2::CGameEvent* event = nullptr;
    bool jsonTried = false;
    bool jsonOk = false;
    std::string jsonStr;
    bool parseTried = false;
    bool parseOk = false;
    Filmmaker::JsonValue parsed;
    ActiveEventScope* prev = nullptr;

    ~ActiveEventScope() {
        if (t_activeEventScope == this)
            t_activeEventScope = prev;
    }

    const char* EnsureJson(std::string* outError = nullptr) {
        if (!jsonTried) {
            jsonTried = true;
            EnsureSaveKV3Resolved();
            SOURCESDK::CS2::CUtlString error;
            SOURCESDK::CS2::CUtlString output;
            if (g_SaveKV3AsJSON && event && g_SaveKV3AsJSON(event->GetDataKeys(), &error, &output) && output.Get()) {
                jsonStr.assign(output.Get());
                jsonOk = true;
            } else if (outError) {
                *outError = error.Get() ? error.Get() : "[nullptr]";
            }
        }
        return jsonOk ? jsonStr.c_str() : nullptr;
    }

    const Filmmaker::JsonValue* EnsureParsed() {
        if (!parseTried) {
            parseTried = true;
            const char* text = EnsureJson();
            if (text) {
                parseOk = Filmmaker::JsonParse(text, parsed)
                    && parsed.type == Filmmaker::JsonValue::Type::Object;
            }
        }
        return parseOk ? &parsed : nullptr;
    }
};

void DispatchGameEvent(SOURCESDK::CS2::CGameEvent* event, bool clientSide) {
    if (!event) return;
    const char* name = event->GetName();
    if (!name || !*name) return;

    ActiveEventScope scope;
    scope.event = event;
    scope.prev = t_activeEventScope;
    t_activeEventScope = &scope;

    const EventKind kind = ClassifyEventName(name);

    // ParticleFx + EnvironmentVfxLighting
    switch (kind) {
    case EventKind::WeaponFire:
    case EventKind::HegrenadeDetonate:
    case EventKind::FlashbangDetonate:
    case EventKind::InfernoStartburn:
    case EventKind::InfernoExpire:
    case EventKind::InfernoExtinguish:
    case EventKind::BombExploded:
    case EventKind::RoundStart:
    case EventKind::PlayerHurt:
    case EventKind::PlayerDeath:
        Filmmaker::ParticleFx_OnGameEvent(event);
        break;
    default:
        break;
    }

    // RagdollWeapon: keep victim's gun + optional visual discharge (round_start / player_death)
    if ((kind == EventKind::PlayerDeath || kind == EventKind::RoundStart)
        && Filmmaker::RagdollWeapon_KeepEnabled()) {
        Filmmaker::RagdollWeapon_OnGameEvent(event);
    }

    // DeathAnimations + NervousSystem (player_hurt / player_death)
    if (kind == EventKind::PlayerHurt || kind == EventKind::PlayerDeath) {
        if (Filmmaker::DeathAnimations_Enabled()) {
            Filmmaker::DeathAnimations_OnGameEvent(event);
            if (Filmmaker::NervousSystem_Enabled())
                Filmmaker::NervousSystem_OnGameEvent(event);
        }
    }

    // MethodActing (weapon_fire, bullet_impact, player_hurt, player_blind)
    if ((kind == EventKind::WeaponFire || kind == EventKind::BulletImpact
        || kind == EventKind::PlayerHurt || kind == EventKind::PlayerBlind)
        && Filmmaker::MethodActing_Enabled()) {
        Filmmaker::MethodActing_OnGameEvent(event);
    }

    // CameraShake: weapon_fire -> recoil (+ mvm_debug fire trace), player_footstep -> step bob
    if ((kind == EventKind::WeaponFire || kind == EventKind::PlayerFootstep)
        && (Filmmaker::CameraShake_Active() || Filmmaker::MvmDebugLog_Active())) {
        Filmmaker::CameraShake_OnGameEvent(event);
    }

    // WeaponBobProbe: Phase 0 research probe (armed + mvm_debug only)
    if ((kind == EventKind::WeaponReload || kind == EventKind::PlayerFootstep || kind == EventKind::WeaponFire)
        && Filmmaker::MvmDebugLog_Active()) {
        Filmmaker::WeaponBobProbe_OnGameEvent(event);
    }

    // EasterEggs: Michael Bay (death), UwU (death/fire), Wes Anderson (round_freeze_end)
    if (Filmmaker::EasterEgg_Active(Filmmaker::EasterEgg::MichaelBay)
        || Filmmaker::EasterEgg_Active(Filmmaker::EasterEgg::EGirl)
        || Filmmaker::EasterEgg_Active(Filmmaker::EasterEgg::WesAnderson)) {
        Filmmaker::EasterEggs_OnGameEvent(event);
    }

    // EventFx: kill, headshot, grenade pops, bomb planted/exploded, round_start
    switch (kind) {
    case EventKind::PlayerDeath:
    case EventKind::FlashbangDetonate:
    case EventKind::HegrenadeDetonate:
    case EventKind::SmokegrenadeDetonate:
    case EventKind::InfernoStartburn:
    case EventKind::BombPlanted:
    case EventKind::BombExploded:
    case EventKind::RoundStart:
        Filmmaker::EventFx_OnGameEvent(event);
        break;
    default:
        break;
    }

    // NativeUi timeline kill, round, and bomb markers
    switch (kind) {
    case EventKind::RoundStart:
    case EventKind::RoundEnd:
    case EventKind::BombPlanted:
    case EventKind::BombDefused:
    case EventKind::BombExploded:
    case EventKind::PlayerDeath:
        Filmmaker::NativeUi_OnGameEvent(event);
        break;
    default:
        break;
    }

    if (clientSide) {
        const bool captureScene = Filmmaker::RenderSceneCapture_WantsEvent(name);
        if (g_b_on_game_event || captureScene) {
            std::string err;
            const char* jsonText = scope.EnsureJson(&err);
            if (jsonText) {
                if (captureScene) Filmmaker::RenderSceneCapture_GameEvent(name, jsonText);
                if (g_b_on_game_event) AfxHookSourceRs_Engine_OnGameEvent(name, event->GetID(), jsonText);
            } else {
                advancedfx::Warning("Event: \"%s\" (%i): SaveKV3AsJSON failed: \"%s\"\n", name, event->GetID(), err.c_str());
            }
        }
    }
}

} // namespace

const char* AfxGameEvent_GetJsonString(SOURCESDK::CS2::CGameEvent* event) {
    if (!event) return nullptr;
    if (t_activeEventScope && t_activeEventScope->event == event)
        return t_activeEventScope->EnsureJson();
    return nullptr;
}

const Filmmaker::JsonValue* AfxGameEvent_GetParsedJson(SOURCESDK::CS2::CGameEvent* event) {
    if (!event) return nullptr;
    if (t_activeEventScope && t_activeEventScope->event == event)
        return t_activeEventScope->EnsureParsed();
    return nullptr;
}

bool New_CGameEventManager_FireEvent( void * This, SOURCESDK::CS2::CGameEvent *event, bool bDontBroadcast /*= false*/ ) {
    g_pGameEventManager = This;

    //advancedfx::Message("Server Event: %s\n", event->GetName());
    DispatchGameEvent(event, false);

    return g_Old_CGameEventManager_FireEvent(This, event, bDontBroadcast);
}

bool New_CGameEventManager_FireEventClientSide( void * This, SOURCESDK::CS2::CGameEvent *event ) {
    g_pGameEventManager = This;

    DispatchGameEvent(event, true);

    return g_Old_CGameEventManager_FireEventClientSide(This, event);
}

bool Hook_CGameEventManager(void* addrClientDll) {
    static bool firstResult = false;
    static bool firstRun = true;

    if(firstRun) {
        firstRun = false;

        if(size_t arddrVtable = Afx::BinUtils::FindClassVtable((HMODULE)addrClientDll,".?AVCGameEventManager@@",0,0)) {
            void ** vtable = (void**)arddrVtable;
            g_CGameEventManager_CreateEvent = (CGameEventManager_CreateEvent_t)vtable[6];
            g_Old_CGameEventManager_FireEvent = (CGameEventManager_FireEvent_t)vtable[7];
            g_Old_CGameEventManager_FireEventClientSide = (CGameEventManager_FireEventClientSide_t)vtable[8];
            g_CGameEventManager_FreeEvent = (CGameEventManager_FreeEvent_t)vtable[10];
            DetourTransactionBegin();
            DetourUpdateThread(GetCurrentThread());
            DetourAttach(&(PVOID&)g_Old_CGameEventManager_FireEvent, New_CGameEventManager_FireEvent);
            DetourAttach(&(PVOID&)g_Old_CGameEventManager_FireEventClientSide, New_CGameEventManager_FireEventClientSide);
            firstResult = NO_ERROR == DetourTransactionCommit();
        }
    }

    return firstResult;
}
