#pragma once

// BOT TAKES, the engine-free half (see Docs/features/bot-takes.md).
//
// A take is a recording of what one player did in a private match: every user command the server
// ran for them, tick by tick, next to where that command left them. Playing a take hands those
// commands to a real bot, so it walks, jumps, shoots and throws through the game's own code.
//
// Commands are stored as CSGOUserCmdPB wire bytes. The wire format is stable across game updates
// (the field numbers below are read from the descriptors inside server.dll), while the C++ layout
// of the generated message is not, so a saved take survives an update that moves those fields.

#include "ActorAnimationsMath.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace Filmmaker::Takes {

// -- Protobuf wire format --------------------------------------------------------------------------

enum WireType : uint32_t { WireVarint = 0, WireFixed64 = 1, WireBytes = 2, WireFixed32 = 5 };

inline bool ReadVarint(const uint8_t *&p, const uint8_t *end, uint64_t &out) {
	out = 0;
	for (int shift = 0; shift < 70 && p < end; shift += 7) {
		const uint8_t c = *p++;
		out |= uint64_t(c & 0x7f) << shift;
		if (!(c & 0x80)) return true;
	}
	return false;
}

inline void WriteVarint(std::vector<uint8_t> &out, uint64_t v) {
	while (v >= 0x80) {
		out.push_back(uint8_t(v) | 0x80);
		v >>= 7;
	}
	out.push_back(uint8_t(v));
}

inline void WriteTag(std::vector<uint8_t> &out, uint32_t field, WireType type) {
	WriteVarint(out, (uint64_t(field) << 3) | type);
}

// An int32 field: protobuf encodes negative values as ten-byte varints.
inline void WriteInt32Field(std::vector<uint8_t> &out, uint32_t field, int32_t v) {
	WriteTag(out, field, WireVarint);
	WriteVarint(out, uint64_t(int64_t(v)));
}

inline void WriteUint32Field(std::vector<uint8_t> &out, uint32_t field, uint32_t v) {
	WriteTag(out, field, WireVarint);
	WriteVarint(out, v);
}

inline void WriteFloatField(std::vector<uint8_t> &out, uint32_t field, float v) {
	WriteTag(out, field, WireFixed32);
	const size_t at = out.size();
	out.resize(at + 4);
	std::memcpy(out.data() + at, &v, 4);
}

inline void WriteBytesField(std::vector<uint8_t> &out, uint32_t field, const uint8_t *data, size_t size) {
	WriteTag(out, field, WireBytes);
	WriteVarint(out, size);
	out.insert(out.end(), data, data + size);
}

struct WireField {
	uint32_t number = 0;
	uint32_t type = 0;
	uint64_t varint = 0;           // WireVarint
	uint32_t fixed32 = 0;          // WireFixed32
	const uint8_t *data = nullptr; // WireBytes payload
	size_t size = 0;               // WireBytes payload size
	const uint8_t *rawBegin = nullptr; // the whole field, tag included
	const uint8_t *rawEnd = nullptr;
};

// Calls fn(field) for each field. False when the bytes are not valid wire data.
template <class Fn> inline bool ForEachField(const uint8_t *data, size_t size, Fn &&fn) {
	const uint8_t *p = data, *end = data + size;
	while (p < end) {
		WireField f;
		f.rawBegin = p;
		uint64_t tag = 0;
		if (!ReadVarint(p, end, tag)) return false;
		f.number = uint32_t(tag >> 3);
		f.type = uint32_t(tag & 7);
		switch (f.type) {
		case WireVarint:
			if (!ReadVarint(p, end, f.varint)) return false;
			break;
		case WireFixed64:
			if (end - p < 8) return false;
			p += 8;
			break;
		case WireBytes: {
			uint64_t n = 0;
			if (!ReadVarint(p, end, n) || n > uint64_t(end - p)) return false;
			f.data = p;
			f.size = size_t(n);
			p += n;
			break;
		}
		case WireFixed32:
			if (end - p < 4) return false;
			std::memcpy(&f.fixed32, p, 4);
			p += 4;
			break;
		default:
			return false;
		}
		f.rawEnd = p;
		fn(f);
	}
	return true;
}

inline float FixedToFloat(uint32_t v) {
	float out;
	std::memcpy(&out, &v, 4);
	return out;
}

// Field numbers, from usercmd.proto and cs_usercmd.proto as embedded in server.dll.
namespace Field {
// CSGOUserCmdPB
constexpr uint32_t kBase = 1, kInputHistory = 2, kPredictBodyFx = 11, kPredictHeadFx = 12, kPredictRagdolls = 13;
// CBaseUserCmdPB
constexpr uint32_t kLegacyCommandNumber = 1, kClientTick = 2, kButtons = 3, kViewAngles = 4, kForward = 5, kLeft = 6,
                   kUp = 7, kWeaponSelect = 9, kPawnHandle = 14, kPredictionOffset = 17, kMoveCrc = 19,
                   kSubtickMoves = 18, kConsumedAngleChanges = 20, kExecutionNotes = 22;
// CInButtonStatePB
constexpr uint32_t kButtonState1 = 1;
// CSubtickMoveStep: button, pressed and when; the rest are analog stick and mouse steps
constexpr uint32_t kStepButton = 1, kStepWhen = 3;
// CSGOInputHistoryEntryPB
constexpr uint32_t kHistoryViewAngles = 2, kHistoryTargetEnt = 65, kHistoryShootPos = 66, kHistoryTargetHead = 67, kHistoryTargetAbs = 68,
                   kHistoryTargetAng = 69;
} // namespace Field

// The parts of a recorded command the rest of the feature reads.
struct CmdSummary {
	bool valid = false;
	int32_t clientTick = 0;
	int32_t weaponSelect = 0;
	uint64_t buttons = 0;
	float pitch = 0, yaw = 0, roll = 0;
	float forward = 0, left = 0, up = 0;
	int subtickMoves = 0;
	int historyEntries = 0;
};

inline CmdSummary SummarizeCmd(const uint8_t *data, size_t size) {
	CmdSummary s;
	s.valid = ForEachField(data, size, [&](const WireField &f) {
		if (f.number == Field::kInputHistory && f.type == WireBytes) {
			++s.historyEntries;
			return;
		}
		if (f.number != Field::kBase || f.type != WireBytes) return;
		ForEachField(f.data, f.size, [&](const WireField &b) {
			switch (b.number) {
			case Field::kClientTick: s.clientTick = int32_t(b.varint); break;
			case Field::kWeaponSelect: s.weaponSelect = int32_t(b.varint); break;
			case Field::kForward: s.forward = FixedToFloat(b.fixed32); break;
			case Field::kLeft: s.left = FixedToFloat(b.fixed32); break;
			case Field::kUp: s.up = FixedToFloat(b.fixed32); break;
			case 18: ++s.subtickMoves; break;
			case Field::kButtons:
				ForEachField(b.data, b.size, [&](const WireField &bs) {
					if (bs.number == Field::kButtonState1) s.buttons = bs.varint;
				});
				break;
			case Field::kViewAngles:
				ForEachField(b.data, b.size, [&](const WireField &a) {
					if (a.number == 1) s.pitch = FixedToFloat(a.fixed32);
					if (a.number == 2) s.yaw = FixedToFloat(a.fixed32);
					if (a.number == 3) s.roll = FixedToFloat(a.fixed32);
				});
				break;
			default: break;
			}
		});
	});
	return s;
}

// What a recorded command needs changed before it can drive a bot instead of the player.
struct CmdRewrite {
	int32_t clientTick = 0;
	uint32_t pawnHandle = 0;
	int32_t weaponSelect = 0;     // the entity index of the BOT's weapon; 0 sends no switch
	bool hasEye = false;          // shots leave from here instead of the recorded eye
	float eye[3] = {0, 0, 0};
	bool stripAttack = false;     // "bot_dont_shoot" for one take: the buttons survive, attacks do not
	float yawOffset = 0.f;        // spatial yaw rotation (degrees) applied in Scene Editor
	bool hasAim = false;          // looks here instead of where the recording looked (yawOffset is then unused)
	float aimPitch = 0.f, aimYaw = 0.f;
	bool hasMove = false;         // walks this way (relative to the final view) instead of the recorded keys
	float forward = 0.f, left = 0.f;
};

inline float WrapAngleDeg(float deg) {
	if (!std::isfinite(deg)) return 0.f;
	float x = std::fmod(deg, 360.f);
	if (x > 180.f) x -= 360.f;
	if (x < -180.f) x += 360.f;
	return x;
}

constexpr uint64_t kInAttack = 1ull << 0, kInAttack2 = 1ull << 11;
constexpr uint64_t kInJump = 1ull << 1, kInDuck = 1ull << 2, kInForward = 1ull << 3, kInBack = 1ull << 4,
                   kInMoveLeft = 1ull << 9, kInMoveRight = 1ull << 10, kInReload = 1ull << 13;
constexpr uint64_t kInMoveKeys = kInForward | kInBack | kInMoveLeft | kInMoveRight;

// The movement keys a player would hold to walk this way (forward and left run from -1 to 1). The game
// does not move without a key, so a slow walk holds the same ones as a run.
inline uint64_t MoveKeys(float forward, float left) {
	constexpr float kHeld = 0.35f; // about sin(20 degrees): closer to an axis than this is one key, not two
	uint64_t keys = 0;
	const float len = std::sqrt(forward * forward + left * left);
	if (len < 0.02f) return keys;
	forward /= len;
	left /= len;
	if (forward > kHeld) keys |= kInForward;
	if (forward < -kHeld) keys |= kInBack;
	if (left > kHeld) keys |= kInMoveLeft;
	if (left < -kHeld) keys |= kInMoveRight;
	return keys;
}

inline void WriteVectorMessage(std::vector<uint8_t> &out, uint32_t field, const float v[3]) {
	uint8_t inner[15];
	inner[0] = uint8_t((1u << 3) | WireFixed32);
	std::memcpy(inner + 1, &v[0], 4);
	inner[5] = uint8_t((2u << 3) | WireFixed32);
	std::memcpy(inner + 6, &v[1], 4);
	inner[10] = uint8_t((3u << 3) | WireFixed32);
	std::memcpy(inner + 11, &v[2], 4);
	WriteBytesField(out, field, inner, sizeof(inner));
}

// Reusable scratch buffers for zero-allocation per-tick bot command construction/rewriting.
struct CmdScratch {
	std::vector<uint8_t> out;
	std::vector<uint8_t> base;
	std::vector<uint8_t> entry;
	std::vector<uint8_t> inner;
};

inline bool ChangesView(const CmdRewrite &r) { return r.hasAim || std::fabs(r.yawOffset) > 1e-4f; }

// A CMsgQAngle turned to where the rewritten command looks.
inline void WriteTurnedAngles(std::vector<uint8_t> &out, uint32_t field, const uint8_t *data, size_t size, const CmdRewrite &r) {
	float ang[3] = {0, 0, 0};
	ForEachField(data, size, [&](const WireField &a) {
		if (a.type == WireFixed32 && a.number >= 1 && a.number <= 3) ang[a.number - 1] = FixedToFloat(a.fixed32);
	});
	if (r.hasAim) {
		ang[0] = r.aimPitch;
		ang[1] = r.aimYaw;
	} else {
		ang[1] += r.yawOffset;
	}
	ang[1] = WrapAngleDeg(ang[1]);
	WriteVectorMessage(out, field, ang);
}

inline void RewriteHistoryEntryInto(const uint8_t *data, size_t size, const CmdRewrite &r, std::vector<uint8_t> &out) {
	out.clear();
	out.reserve(size + 16);
	ForEachField(data, size, [&](const WireField &f) {
		switch (f.number) {
		case Field::kHistoryViewAngles:
			// A shot goes where its history entry looked, not where the command does.
			if (f.type == WireBytes && ChangesView(r)) {
				WriteTurnedAngles(out, f.number, f.data, f.size, r);
				return;
			}
			break;
		// Aimed at whatever the player's client had under the crosshair: entity indexes and poses
		// from the recording session, which mean nothing to this bot.
		case Field::kHistoryTargetEnt:
		case Field::kHistoryTargetHead:
		case Field::kHistoryTargetAbs:
		case Field::kHistoryTargetAng:
			return;
		case Field::kHistoryShootPos:
			if (r.hasEye) return; // written below
			break;
		default: break;
		}
		out.insert(out.end(), f.rawBegin, f.rawEnd);
	});
	if (r.hasEye) WriteVectorMessage(out, Field::kHistoryShootPos, r.eye);
}

inline std::vector<uint8_t> RewriteHistoryEntry(const uint8_t *data, size_t size, const CmdRewrite &r) {
	std::vector<uint8_t> out;
	RewriteHistoryEntryInto(data, size, r, out);
	return out;
}

inline void RewriteBaseInto(const uint8_t *data, size_t size, const CmdRewrite &r,
                            std::vector<uint8_t> &out, std::vector<uint8_t> &inner) {
	out.clear();
	out.reserve(size + 16);
	const uint64_t strip = (r.stripAttack ? kInAttack | kInAttack2 : 0) | (r.hasMove ? kInMoveKeys : 0);
	const uint64_t hold = r.hasMove ? MoveKeys(r.forward, r.left) : 0;
	bool wroteAngles = false, wroteButtons = false;
	ForEachField(data, size, [&](const WireField &f) {
		switch (f.number) {
		case Field::kForward:
		case Field::kLeft:
			if (r.hasMove) return; // written below
			break;
		case Field::kSubtickMoves:
			// Key presses inside the tick. A new walk direction has its own keys, and a new view has no
			// mouse steps; a jump or a shot keeps the moment it was pressed.
			if (f.type == WireBytes && r.stripAttack) {
				bool shot = false;
				ForEachField(f.data, f.size, [&](const WireField &s) {
					if (s.number == Field::kStepButton) shot = (s.varint & (kInAttack | kInAttack2)) != 0;
				});
				if (shot) return; // a press inside the tick fires as well as a held button does
			}
			if (f.type == WireBytes && (r.hasMove || r.hasAim)) {
				uint64_t button = 0;
				inner.clear();
				ForEachField(f.data, f.size, [&](const WireField &s) {
					if (s.number == Field::kStepButton) button = s.varint;
					if (s.number <= Field::kStepWhen) inner.insert(inner.end(), s.rawBegin, s.rawEnd);
				});
				if (!button || (r.hasMove && (button & kInMoveKeys))) return;
				WriteBytesField(out, f.number, inner.data(), inner.size());
				return;
			}
			break;
		// Replaced below, or client bookkeeping about the player's connection that a bot never had.
		case Field::kLegacyCommandNumber:
		case Field::kClientTick:
		case Field::kWeaponSelect:
		case Field::kPawnHandle:
		case Field::kPredictionOffset:
		case Field::kMoveCrc:
		case Field::kConsumedAngleChanges:
		case Field::kExecutionNotes:
			return;
		case Field::kViewAngles:
			if (ChangesView(r)) {
				WriteTurnedAngles(out, f.number, f.data, f.size, r);
				wroteAngles = true;
				return;
			}
			break;
		case Field::kButtons:
			if (strip || hold) {
				inner.clear();
				uint64_t state = 0;
				ForEachField(f.data, f.size, [&](const WireField &b) {
					if (b.number == Field::kButtonState1 && b.type == WireVarint) state = b.varint;
					else if (b.type == WireVarint) { // pressed and released this tick
						WriteTag(inner, b.number, WireVarint);
						WriteVarint(inner, b.varint & ~strip);
					} else inner.insert(inner.end(), b.rawBegin, b.rawEnd);
				});
				WriteTag(inner, Field::kButtonState1, WireVarint);
				WriteVarint(inner, (state & ~strip) | hold);
				WriteBytesField(out, f.number, inner.data(), inner.size());
				wroteButtons = true;
				return;
			}
			break;
		default: break;
		}
		out.insert(out.end(), f.rawBegin, f.rawEnd);
	});
	// The client leaves out what is zero: a view straight ahead, no keys held.
	if (!wroteAngles && ChangesView(r)) WriteTurnedAngles(out, Field::kViewAngles, nullptr, 0, r);
	if (!wroteButtons && hold) {
		inner.clear();
		WriteTag(inner, Field::kButtonState1, WireVarint);
		WriteVarint(inner, hold);
		WriteBytesField(out, Field::kButtons, inner.data(), inner.size());
	}
	if (r.hasMove) {
		WriteFloatField(out, Field::kForward, r.forward);
		WriteFloatField(out, Field::kLeft, r.left);
	}
	WriteInt32Field(out, Field::kLegacyCommandNumber, r.clientTick);
	WriteInt32Field(out, Field::kClientTick, r.clientTick);
	if (r.pawnHandle) WriteUint32Field(out, Field::kPawnHandle, r.pawnHandle);
	if (r.weaponSelect) WriteInt32Field(out, Field::kWeaponSelect, r.weaponSelect);
}

inline std::vector<uint8_t> RewriteBase(const uint8_t *data, size_t size, const CmdRewrite &r) {
	std::vector<uint8_t> out, inner;
	RewriteBaseInto(data, size, r, out, inner);
	return out;
}

// A recorded command, rewritten for the bot into reusable scratch buffers. Empty out when input is invalid.
inline bool RewriteCmdForBotInto(const uint8_t *data, size_t size, const CmdRewrite &r, CmdScratch &sc) {
	sc.out.clear();
	sc.out.reserve(size + 32);
	const bool ok = ForEachField(data, size, [&](const WireField &f) {
		switch (f.number) {
		case Field::kBase:
			if (f.type == WireBytes) {
				RewriteBaseInto(f.data, f.size, r, sc.base, sc.inner);
				WriteBytesField(sc.out, f.number, sc.base.data(), sc.base.size());
				return;
			}
			break;
		case Field::kInputHistory:
			if (f.type == WireBytes) {
				RewriteHistoryEntryInto(f.data, f.size, r, sc.entry);
				WriteBytesField(sc.out, f.number, sc.entry.data(), sc.entry.size());
				return;
			}
			break;
		case Field::kPredictBodyFx:
		case Field::kPredictHeadFx:
		case Field::kPredictRagdolls:
			return; // the player's client guessing at blood and ragdolls
		default: break;
		}
		sc.out.insert(sc.out.end(), f.rawBegin, f.rawEnd);
	});
	if (!ok) sc.out.clear();
	return !sc.out.empty();
}

// A recorded command, rewritten for the bot that plays it. Empty when the input is not valid.
inline std::vector<uint8_t> RewriteCmdForBot(const uint8_t *data, size_t size, const CmdRewrite &r) {
	CmdScratch sc;
	RewriteCmdForBotInto(data, size, r, sc);
	return std::move(sc.out);
}

// Zero-allocation move command builder reusing scratch buffers.
inline void BuildMoveCmdInto(int32_t clientTick, uint32_t pawnHandle, float pitch, float yaw, float forward, float left,
                             uint64_t held, int32_t weaponSelect, CmdScratch &sc) {
	sc.inner.clear();
	WriteTag(sc.inner, Field::kButtonState1, WireVarint);
	WriteVarint(sc.inner, held | MoveKeys(forward, left));
	sc.base.clear();
	sc.base.reserve(64);
	WriteInt32Field(sc.base, Field::kLegacyCommandNumber, clientTick);
	WriteInt32Field(sc.base, Field::kClientTick, clientTick);
	WriteBytesField(sc.base, Field::kButtons, sc.inner.data(), sc.inner.size());
	const float ang[3] = {pitch, yaw, 0.0f};
	WriteVectorMessage(sc.base, Field::kViewAngles, ang);
	if (forward != 0.0f) WriteFloatField(sc.base, Field::kForward, forward);
	if (left != 0.0f) WriteFloatField(sc.base, Field::kLeft, left);
	if (weaponSelect) WriteInt32Field(sc.base, Field::kWeaponSelect, weaponSelect);
	if (pawnHandle) WriteUint32Field(sc.base, Field::kPawnHandle, pawnHandle);
	sc.out.clear();
	sc.out.reserve(sc.base.size() + 4);
	WriteBytesField(sc.out, Field::kBase, sc.base.data(), sc.base.size());
}

inline void BuildIdleCmdInto(int32_t clientTick, uint32_t pawnHandle, float pitch, float yaw, CmdScratch &sc) {
	BuildMoveCmdInto(clientTick, pawnHandle, pitch, yaw, 0.0f, 0.0f, 0, 0, sc);
}

// A command with no recording behind it: look there, walk that way, hold these buttons.
inline std::vector<uint8_t> BuildMoveCmd(int32_t clientTick, uint32_t pawnHandle, float pitch, float yaw, float forward, float left,
                                         uint64_t held, int32_t weaponSelect = 0) {
	CmdScratch sc;
	BuildMoveCmdInto(clientTick, pawnHandle, pitch, yaw, forward, left, held, weaponSelect, sc);
	return std::move(sc.out);
}

// A bot standing still, looking where it was last told to.
inline std::vector<uint8_t> BuildIdleCmd(int32_t clientTick, uint32_t pawnHandle, float pitch, float yaw) {
	return BuildMoveCmd(clientTick, pawnHandle, pitch, yaw, 0.0f, 0.0f, 0);
}

// -- A take ----------------------------------------------------------------------------------------

constexpr uint16_t kNoName = 0xffff;

struct TickSample {
	float pos[3] = {0, 0, 0};   // where the command left the player
	float vel[3] = {0, 0, 0};
	float pitch = 0, yaw = 0;
	uint16_t activeWeapon = kNoName; // index into Track::names
	uint16_t flags = 0;              // kTickAlive
	uint32_t cmdOffset = 0, cmdSize = 0; // into Track::cmds
};
constexpr uint16_t kTickAlive = 1;
constexpr uint16_t kTickJumped = 2; // the player was moved by something no input explains (setpos, a trigger)

// More than this tick's own speed explains. Horizontally that is the speed either side of the tick,
// with room for subtick timing; vertically it also allows the 18-unit stair step movement snaps up.
inline bool MovedWithoutInput(const float before[3], const float beforeVel[3], const float after[3], const float afterVel[3],
                              float tickRate) {
	const float dt = 1.0f / (tickRate > 0 ? tickRate : 64.0f);
	const float dx = after[0] - before[0], dy = after[1] - before[1], dz = after[2] - before[2];
	const float v0 = std::sqrt(beforeVel[0] * beforeVel[0] + beforeVel[1] * beforeVel[1]);
	const float v1 = std::sqrt(afterVel[0] * afterVel[0] + afterVel[1] * afterVel[1]);
	const float flat = (std::max)(v0, v1) * dt * 1.5f + 4.0f;
	const float rise = (std::max)(std::fabs(beforeVel[2]), std::fabs(afterVel[2])) * dt * 1.5f + 24.0f;
	return dx * dx + dy * dy > flat * flat || std::fabs(dz) > rise;
}

struct InventoryEvent {
	uint32_t tick = 0;
	uint16_t name = kNoName;
	uint8_t added = 1;
};

struct WeaponSwap {
	std::string from, to; // weapon_ak47 -> weapon_m4a1
};

// Who or what a bot looks at or walks after, chosen after the take was recorded.
struct ActorTarget {
	enum class Kind : uint8_t { None = 0, You, Take, Spot };
	Kind kind = Kind::None;
	std::string take;            // Kind::Take: that take's name
	float spot[3] = {0, 0, 0};   // Kind::Spot: a place in the world
};

// The walk was pulled this far aside at this tick (recording space, so it turns with the whole take).
struct PathBend {
	int32_t tick = 0;
	float offset[3] = {0, 0, 0};
};

constexpr float kFollowDistanceMin = 40.f, kFollowDistanceMax = 600.f, kFollowDistanceDefault = 220.f;

struct Track {
	std::string name;
	uint8_t team = 3; // 2 T, 3 CT
	bool enabled = true;
	bool holdFire = false;   // plays everything but never fires
	int32_t delayTicks = 0;  // starts this many ticks into the scene
	int32_t health = 100;
	int32_t armor = 0;
	uint8_t helmet = 0;

	std::vector<std::string> names;        // weapon classes used by this take
	std::vector<uint16_t> startWeapons;    // what it holds on tick 0
	std::vector<InventoryEvent> inventory; // what it picks up, buys, throws or drops after that
	std::vector<TickSample> ticks;
	std::vector<uint8_t> cmds;             // every tick's CSGOUserCmdPB

	// Changes made after the take was recorded: the performance stays, the player changes.
	std::string agentModel;              // characters/models/.../....vmdl; "" keeps the bot's own
	std::vector<WeaponSwap> weaponSwaps;
	bool placedActor = false;            // placed stationary actor (no manual movement recording)
	std::vector<ActorAnim::Cue> animCues; // custom actor animation cues synced to take ticks
	float offsetPos[3] = {0.f, 0.f, 0.f}; // world translation offset from Scene Editor
	float offsetYaw = 0.f;                // world yaw offset (degrees around tick[0]) from Scene Editor
	ActorTarget lookAt;                   // None looks where the recording looked
	ActorTarget follow;                   // You or Take: walks after them instead of along the recording
	float followDistance = kFollowDistanceDefault;
	std::vector<PathBend> bends;          // sorted by tick, one per tick
};

// No end of its own: a bot that follows, or one placed to look at something, acts until the scene stops.
inline bool OpenEnded(const Track &t) {
	return t.follow.kind != ActorTarget::Kind::None || (t.placedActor && t.lookAt.kind != ActorTarget::Kind::None);
}

// How far the walk is pulled aside at a tick. Ends that were not pulled themselves stay put, and the
// ease between two points has no corner, so the bot swings out and back the way a person would.
inline void BendAt(const Track &t, int32_t tick, float out[3]) {
	out[0] = out[1] = out[2] = 0.f;
	if (t.bends.empty() || t.ticks.empty()) return;
	const PathBend first{0, {0, 0, 0}}, last{int32_t(t.ticks.size()) - 1, {0, 0, 0}};
	const PathBend *a = &first, *b = &last;
	for (const PathBend &p : t.bends) {
		if (p.tick <= tick) a = &p;
		else { b = &p; break; }
	}
	if (a->tick >= last.tick) b = a;
	const float span = float(b->tick - a->tick);
	const float x = span > 0.f ? (std::max)(0.f, (std::min)(1.f, float(tick - a->tick) / span)) : 0.f;
	const float w = x * x * (3.f - 2.f * x);
	for (int k = 0; k < 3; ++k) out[k] = a->offset[k] + (b->offset[k] - a->offset[k]) * w;
}

// The tick a pull at `tick` lands on: the point or the end within `merge` ticks, else the tick itself.
// Two points right next to each other would put a jolt in the walk.
inline int32_t BendTickNear(const Track &t, int32_t tick, int32_t merge) {
	const int32_t last = (std::max)(0, int32_t(t.ticks.size()) - 1);
	tick = (std::max)(0, (std::min)(last, tick));
	int32_t found = tick, best = merge + 1;
	for (const PathBend &p : t.bends) {
		const int32_t d = p.tick > tick ? p.tick - tick : tick - p.tick;
		if (d < best) {
			best = d;
			found = p.tick;
		}
	}
	if (best <= merge) return found;
	return tick <= merge ? 0 : tick >= last - merge ? last : tick;
}

// Pulls the walk at `tick` to `offset`, moving a point that is already there. Returns the point's index.
inline int SetBend(Track &t, int32_t tick, const float offset[3], int32_t merge) {
	if (t.ticks.empty()) return -1;
	tick = BendTickNear(t, tick, merge);
	auto at = std::find_if(t.bends.begin(), t.bends.end(), [&](const PathBend &p) { return p.tick >= tick; });
	if (at == t.bends.end() || at->tick != tick) at = t.bends.insert(at, PathBend{tick, {0, 0, 0}});
	std::memcpy(at->offset, offset, sizeof(float) * 3);
	return int(at - t.bends.begin());
}

// A take was renamed or deleted: whoever looked at it or followed it goes along, or lets go.
inline void RetargetTake(std::vector<Track> &tracks, const std::string &from, const std::string &to) {
	for (Track &t : tracks)
		for (ActorTarget *target : {&t.lookAt, &t.follow}) {
			if (target->kind != ActorTarget::Kind::Take || target->take != from) continue;
			if (to.empty()) *target = ActorTarget{};
			else target->take = to;
		}
}

inline bool HasSpatialOffset(const Track &t) {
	return std::fabs(t.offsetPos[0]) > 1e-3f || std::fabs(t.offsetPos[1]) > 1e-3f ||
	       std::fabs(t.offsetPos[2]) > 1e-3f || std::fabs(t.offsetYaw) > 1e-3f;
}

inline void TransformPointYaw(const float inPos[3], const float anchor[3], const float offsetPos[3],
                              float offsetYawDeg, float outPos[3]) {
	const float dx = inPos[0] - anchor[0];
	const float dy = inPos[1] - anchor[1];
	const float rad = offsetYawDeg * 0.017453292519943295f;
	const float cs = std::cos(rad), sn = std::sin(rad);
	outPos[0] = anchor[0] + dx * cs - dy * sn + offsetPos[0];
	outPos[1] = anchor[1] + dx * sn + dy * cs + offsetPos[1];
	outPos[2] = inPos[2] + offsetPos[2];
}

inline void TransformVecYaw(const float inVel[3], float offsetYawDeg, float outVel[3]) {
	const float rad = offsetYawDeg * 0.017453292519943295f;
	const float cs = std::cos(rad), sn = std::sin(rad);
	outVel[0] = inVel[0] * cs - inVel[1] * sn;
	outVel[1] = inVel[0] * sn + inVel[1] * cs;
	outVel[2] = inVel[2];
}

inline void TransformTrackSample(const Track &t, const TickSample &s, float outPos[3], float outVel[3], float &outYaw) {
	const float zero[3] = {0.f, 0.f, 0.f};
	const float *anchor = t.ticks.empty() ? zero : t.ticks[0].pos;
	TransformPointYaw(s.pos, anchor, t.offsetPos, t.offsetYaw, outPos);
	TransformVecYaw(s.vel, t.offsetYaw, outVel);
	outYaw = WrapAngleDeg(s.yaw + t.offsetYaw);
}

// Where the take is at one of its ticks once everything done to it afterwards counts: moved, turned, bent.
inline void TransformTrackTick(const Track &t, int32_t index, float outPos[3], float outVel[3], float &outYaw) {
	TransformTrackSample(t, t.ticks[index], outPos, outVel, outYaw);
	if (t.bends.empty()) return;
	constexpr float kTicksPerSecond = 64.f;
	const int32_t before = (std::max)(0, index - 1), after = (std::min)(int32_t(t.ticks.size()) - 1, index + 1);
	float here[3], a[3], b[3], turned[3];
	BendAt(t, index, here);
	BendAt(t, before, a);
	BendAt(t, after, b);
	TransformVecYaw(here, t.offsetYaw, turned);
	for (int k = 0; k < 3; ++k) outPos[k] += turned[k];
	if (after == before) return;
	const float perSecond = kTicksPerSecond / float(after - before);
	const float slope[3] = {(b[0] - a[0]) * perSecond, (b[1] - a[1]) * perSecond, 0.f};
	TransformVecYaw(slope, t.offsetYaw, turned);
	outVel[0] += turned[0];
	outVel[1] += turned[1];
}

inline uint16_t InternName(std::vector<std::string> &names, const std::string &name) {
	for (size_t i = 0; i < names.size(); ++i)
		if (names[i] == name) return uint16_t(i);
	if (names.size() >= kNoName) return kNoName;
	names.push_back(name);
	return uint16_t(names.size() - 1);
}

inline const std::string &SwappedWeapon(const Track &t, const std::string &recorded) {
	for (const WeaponSwap &s : t.weaponSwaps)
		if (s.from == recorded) return s.to;
	return recorded;
}

// Something placed in the scene. `solid` makes it an obstacle for players and bots alike.
struct SceneObject {
	std::string name;  // unique; becomes the entity's targetname
	std::string model; // models/.../....vmdl
	float pos[3] = {0, 0, 0};
	float ang[3] = {0, 0, 0};
	float scale = 1.0f;
	bool solid = true;
};

struct Scene {
	std::string map;
	float tickRate = 64.0f;
	std::vector<Track> tracks;
	std::vector<SceneObject> objects;
};

// -- The clock ---------------------------------------------------------------------------------------

// The tick a scene is over: its longest enabled take, plus any delay that take starts with.
// A bot with no end of its own does not count; a scene of only those has no length (0).
inline int32_t SceneLengthTicks(const Scene &s) {
	int32_t length = 0;
	for (const Track &t : s.tracks)
		if (t.enabled && !OpenEnded(t)) length = (std::max)(length, t.delayTicks + int32_t(t.ticks.size()));
	return length;
}

enum class FrameKind { BeforeStart, Playing, Finished };

struct TrackFrame {
	FrameKind kind = FrameKind::BeforeStart;
	int32_t index = 0; // Playing: index into Track::ticks
};

inline TrackFrame FrameForSceneTick(const Track &t, int32_t sceneTick) {
	TrackFrame f;
	const int32_t local = sceneTick - t.delayTicks;
	if (local < 0) return f;
	if (local >= int32_t(t.ticks.size())) {
		f.kind = FrameKind::Finished;
		f.index = int32_t(t.ticks.size()) - 1;
		return f;
	}
	f.kind = FrameKind::Playing;
	f.index = local;
	return f;
}

inline float Distance3(const float a[3], const float b[3]) {
	const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
	return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// The game's movement is deterministic, but a bot's start is never perfectly the player's (subtick
// timing, what it is carrying, something moved into the way). A bot this far off its take is put
// back. Zero turns correction off, so placed objects can knock it off the recorded path.
inline bool ShouldCorrectDrift(float distance, float threshold) { return threshold > 0.0f && distance > threshold; }

// Names the next take "Take 3" unless that name is already used.
inline std::string NextTakeName(const std::vector<Track> &tracks) {
	for (int n = int(tracks.size()) + 1;; ++n) {
		const std::string name = "Take " + std::to_string(n);
		bool used = false;
		for (const Track &t : tracks) used = used || t.name == name;
		if (!used) return name;
	}
}

// `wanted`, or "wanted 2" and up when a take other than `self` has it: bots find the take they look at or
// follow by its name.
inline std::string UniqueTakeName(const std::vector<Track> &tracks, const std::string &wanted, int self = -1) {
	std::string name = wanted;
	for (int n = 2;; ++n) {
		bool used = false;
		for (int i = 0; i < int(tracks.size()); ++i) used = used || (i != self && tracks[i].name == name);
		if (!used) return name;
		name = wanted + " " + std::to_string(n);
	}
}

// Keeps what a file name may carry; a take name typed in the panel can hold anything.
// A bot has no SteamID, and Customize keeps its per-player skins by SteamID, so in a demo it could not
// touch a bot's guns. A performer gets one made up from its take's name, the same on every pass and in
// every demo, in a range of account ids Steam does not hand out.
inline uint64_t PerformerSteamId(const std::string &takeName) {
	uint32_t hash = 2166136261u;
	for (const char c : takeName) hash = (hash ^ uint8_t(c)) * 16777619u;
	return 0x01100001FF000000ull | (hash & 0x00FFFFFFu);
}

inline std::string SafeFileName(const std::string &name) {
	std::string out;
	for (char c : name) {
		const unsigned char u = static_cast<unsigned char>(c);
		const bool ok = (u >= '0' && u <= '9') || (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || u == '_' || u == '-' || u == ' ';
		out.push_back(ok ? c : '_');
	}
	while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
	if (out.empty()) out = "scene";
	return out.substr(0, 64);
}

// -- The file ----------------------------------------------------------------------------------------

constexpr uint32_t kSceneMagic = 0x4b545653; // "SVTK"
constexpr uint32_t kSceneVersion = 5;

class ByteWriter {
public:
	std::vector<uint8_t> bytes;
	template <class T> void Pod(const T &v) {
		const size_t at = bytes.size();
		bytes.resize(at + sizeof(T));
		std::memcpy(bytes.data() + at, &v, sizeof(T));
	}
	void Str(const std::string &s) {
		Pod(uint32_t(s.size()));
		bytes.insert(bytes.end(), s.begin(), s.end());
	}
	void Raw(const void *data, size_t size) {
		const uint8_t *p = static_cast<const uint8_t *>(data);
		bytes.insert(bytes.end(), p, p + size);
	}
};

class ByteReader {
public:
	ByteReader(const uint8_t *data, size_t size) : p_(data), end_(data + size) {}
	bool ok = true;
	template <class T> T Pod() {
		T v{};
		if (size_t(end_ - p_) < sizeof(T)) {
			ok = false;
			return v;
		}
		std::memcpy(&v, p_, sizeof(T));
		p_ += sizeof(T);
		return v;
	}
	std::string Str() {
		const uint32_t n = Pod<uint32_t>();
		if (!ok || n > size_t(end_ - p_)) {
			ok = false;
			return {};
		}
		std::string s(reinterpret_cast<const char *>(p_), n);
		p_ += n;
		return s;
	}
	bool Raw(void *out, size_t size) {
		if (size_t(end_ - p_) < size) return ok = false;
		std::memcpy(out, p_, size);
		p_ += size;
		return true;
	}
	size_t Remaining() const { return size_t(end_ - p_); }

private:
	const uint8_t *p_, *end_;
};

inline std::vector<uint8_t> SerializeScene(const Scene &s) {
	ByteWriter w;
	w.Pod(kSceneMagic);
	w.Pod(kSceneVersion);
	w.Str(s.map);
	w.Pod(s.tickRate);
	w.Pod(uint32_t(s.tracks.size()));
	for (const Track &t : s.tracks) {
		w.Str(t.name);
		w.Pod(t.team);
		w.Pod(uint8_t(t.enabled));
		w.Pod(uint8_t(t.holdFire));
		w.Pod(t.delayTicks);
		w.Pod(t.health);
		w.Pod(t.armor);
		w.Pod(t.helmet);
		w.Pod(uint32_t(t.names.size()));
		for (const std::string &n : t.names) w.Str(n);
		w.Pod(uint32_t(t.startWeapons.size()));
		for (uint16_t n : t.startWeapons) w.Pod(n);
		w.Pod(uint32_t(t.inventory.size()));
		for (const InventoryEvent &e : t.inventory) {
			w.Pod(e.tick);
			w.Pod(e.name);
			w.Pod(e.added);
		}
		w.Pod(uint32_t(t.ticks.size()));
		if (!t.ticks.empty()) w.Raw(t.ticks.data(), t.ticks.size() * sizeof(TickSample));
		w.Pod(uint32_t(t.cmds.size()));
		if (!t.cmds.empty()) w.Raw(t.cmds.data(), t.cmds.size());
		w.Str(t.agentModel);
		w.Pod(uint32_t(t.weaponSwaps.size()));
		for (const WeaponSwap &x : t.weaponSwaps) {
			w.Str(x.from);
			w.Str(x.to);
		}
		w.Pod(uint8_t(t.placedActor));
		w.Pod(uint32_t(t.animCues.size()));
		for (const ActorAnim::Cue &c : t.animCues) {
			w.Pod(c.startTick);
			w.Str(c.clip);
			w.Pod(c.speed);
			w.Pod(uint8_t((c.loop ? 1 : 0) | (c.upperBodyOnly ? 2 : 0)));
			w.Pod(c.startTime);
			w.Pod(c.duration);
			w.Pod(c.blendIn);
			w.Pod(c.blendOut);
		}
		w.Raw(t.offsetPos, sizeof(t.offsetPos));
		w.Pod(t.offsetYaw);
		for (const ActorTarget *target : {&t.lookAt, &t.follow}) {
			w.Pod(uint8_t(target->kind));
			w.Str(target->take);
			w.Raw(target->spot, sizeof(target->spot));
		}
		w.Pod(t.followDistance);
		w.Pod(uint32_t(t.bends.size()));
		for (const PathBend &b : t.bends) {
			w.Pod(b.tick);
			w.Raw(b.offset, sizeof(b.offset));
		}
	}
	w.Pod(uint32_t(s.objects.size()));
	for (const SceneObject &o : s.objects) {
		w.Str(o.name);
		w.Str(o.model);
		w.Raw(o.pos, sizeof(o.pos));
		w.Raw(o.ang, sizeof(o.ang));
		w.Pod(o.scale);
		w.Pod(uint8_t(o.solid));
	}
	return std::move(w.bytes);
}

// False on anything but a complete scene this version wrote; `out` is then left as it was.
inline bool ParseScene(const uint8_t *data, size_t size, Scene &out) {
	ByteReader r(data, size);
	if (r.Pod<uint32_t>() != kSceneMagic) return false;
	const uint32_t ver = r.Pod<uint32_t>();
	if (ver < 3 || ver > kSceneVersion) return false; // a recording cannot be made again, so older ones still open
	Scene s;
	s.map = r.Str();
	s.tickRate = r.Pod<float>();
	const uint32_t trackCount = r.Pod<uint32_t>();
	if (!r.ok || trackCount > 256) return false;
	for (uint32_t i = 0; i < trackCount && r.ok; ++i) {
		Track t;
		t.name = r.Str();
		t.team = r.Pod<uint8_t>();
		t.enabled = r.Pod<uint8_t>() != 0;
		t.holdFire = r.Pod<uint8_t>() != 0;
		t.delayTicks = r.Pod<int32_t>();
		t.health = r.Pod<int32_t>();
		t.armor = r.Pod<int32_t>();
		t.helmet = r.Pod<uint8_t>();
		const uint32_t names = r.Pod<uint32_t>();
		if (!r.ok || names > r.Remaining()) return false;
		for (uint32_t n = 0; n < names && r.ok; ++n) t.names.push_back(r.Str());
		const uint32_t startWeapons = r.Pod<uint32_t>();
		if (!r.ok || startWeapons > r.Remaining()) return false;
		for (uint32_t n = 0; n < startWeapons && r.ok; ++n) t.startWeapons.push_back(r.Pod<uint16_t>());
		const uint32_t inventory = r.Pod<uint32_t>();
		if (!r.ok || inventory > r.Remaining()) return false;
		for (uint32_t n = 0; n < inventory && r.ok; ++n) {
			InventoryEvent e;
			e.tick = r.Pod<uint32_t>();
			e.name = r.Pod<uint16_t>();
			e.added = r.Pod<uint8_t>();
			t.inventory.push_back(e);
		}
		const uint32_t ticks = r.Pod<uint32_t>();
		if (!r.ok || ticks > r.Remaining() / sizeof(TickSample)) return false;
		t.ticks.resize(ticks);
		if (ticks && !r.Raw(t.ticks.data(), ticks * sizeof(TickSample))) return false;
		const uint32_t cmds = r.Pod<uint32_t>();
		if (!r.ok || cmds > r.Remaining()) return false;
		t.cmds.resize(cmds);
		if (cmds && !r.Raw(t.cmds.data(), cmds)) return false;
		for (const TickSample &tick : t.ticks)
			if (uint64_t(tick.cmdOffset) + tick.cmdSize > cmds) return false;
		t.agentModel = r.Str();
		const uint32_t swaps = r.Pod<uint32_t>();
		if (!r.ok || swaps > r.Remaining()) return false;
		for (uint32_t n = 0; n < swaps && r.ok; ++n) {
			WeaponSwap x;
			x.from = r.Str();
			x.to = r.Str();
			t.weaponSwaps.push_back(x);
		}
		t.placedActor = r.Pod<uint8_t>() != 0;
		const uint32_t cues = r.Pod<uint32_t>();
		if (!r.ok || cues > 4096) return false;
		for (uint32_t n = 0; n < cues && r.ok; ++n) {
			ActorAnim::Cue c;
			c.startTick = r.Pod<int32_t>();
			c.clip = r.Str();
			c.speed = r.Pod<float>();
			const uint8_t cueFlags = r.Pod<uint8_t>();
			c.loop = (cueFlags & 1) != 0;
			c.upperBodyOnly = (cueFlags & 2) != 0;
			c.startTime = r.Pod<float>();
			c.duration = r.Pod<float>();
			c.blendIn = r.Pod<float>();
			c.blendOut = r.Pod<float>();
			t.animCues.push_back(std::move(c));
		}
		if (ver >= 4) {
			r.Raw(t.offsetPos, sizeof(t.offsetPos));
			t.offsetYaw = r.Pod<float>();
		}
		if (ver >= 5) {
			for (ActorTarget *target : {&t.lookAt, &t.follow}) {
				const uint8_t kind = r.Pod<uint8_t>();
				if (kind > uint8_t(ActorTarget::Kind::Spot)) return false;
				target->kind = ActorTarget::Kind(kind);
				target->take = r.Str();
				r.Raw(target->spot, sizeof(target->spot));
			}
			t.followDistance = r.Pod<float>();
			const uint32_t bends = r.Pod<uint32_t>();
			if (!r.ok || bends > r.Remaining() / 16) return false;
			for (uint32_t n = 0; n < bends && r.ok; ++n) {
				PathBend b;
				b.tick = r.Pod<int32_t>();
				r.Raw(b.offset, sizeof(b.offset));
				if (b.tick < 0 || b.tick >= int32_t(t.ticks.size()) || (!t.bends.empty() && b.tick <= t.bends.back().tick)) return false;
				t.bends.push_back(b);
			}
		}
		s.tracks.push_back(std::move(t));
	}
	const uint32_t objects = r.Pod<uint32_t>();
	if (!r.ok || objects > r.Remaining()) return false;
	for (uint32_t i = 0; i < objects && r.ok; ++i) {
		SceneObject o;
		o.name = r.Str();
		o.model = r.Str();
		r.Raw(o.pos, sizeof(o.pos));
		r.Raw(o.ang, sizeof(o.ang));
		o.scale = r.Pod<float>();
		o.solid = r.Pod<uint8_t>() != 0;
		s.objects.push_back(o);
	}
	if (!r.ok || r.Remaining() != 0) return false;
	out = std::move(s);
	return true;
}

} // namespace Filmmaker::Takes
