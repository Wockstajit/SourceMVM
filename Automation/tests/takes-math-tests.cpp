// Bot takes, engine-free: the command rewrite that turns a player's input into a bot's, the scene
// clock, and the file format. Live behaviour needs a private match; see Docs/features/bot-takes.md.

#include "../../AfxHookSource2/Filmmaker/Takes/TakesMath.h"
#include "../../AfxHookSource2/Filmmaker/Takes/TakesCompanionMath.h"
#include "../../AfxHookSource2/Filmmaker/Takes/TakesRouteMath.h"
#include "../../AfxHookSource2/Filmmaker/Takes/TakesSteerMath.h"

#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace Filmmaker::Takes;

static int g_failures = 0;
#define CHECK(cond)                                                     \
	do {                                                                \
		if (!(cond)) {                                                  \
			std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
			++g_failures;                                               \
		}                                                               \
	} while (0)

static bool Near(float a, float b, float eps = 0.0001f) { return std::fabs(a - b) <= eps; }

// A command as the game's client would send it, with the fields a bot must not inherit.
static std::vector<uint8_t> SampleCmd() {
	std::vector<uint8_t> angles;
	WriteFloatField(angles, 1, -12.5f);
	WriteFloatField(angles, 2, 90.25f);
	WriteFloatField(angles, 3, 0.0f);
	std::vector<uint8_t> buttons;
	WriteTag(buttons, Field::kButtonState1, WireVarint);
	WriteVarint(buttons, kInAttack | (1ull << 3));
	std::vector<uint8_t> base;
	WriteInt32Field(base, Field::kLegacyCommandNumber, 777);
	WriteInt32Field(base, Field::kClientTick, 5000);
	WriteUint32Field(base, Field::kPredictionOffset, 256);
	WriteBytesField(base, Field::kButtons, buttons.data(), buttons.size());
	WriteBytesField(base, Field::kViewAngles, angles.data(), angles.size());
	WriteFloatField(base, Field::kForward, 1.0f);
	WriteFloatField(base, Field::kLeft, -0.5f);
	WriteInt32Field(base, Field::kWeaponSelect, 123456);
	WriteUint32Field(base, Field::kPawnHandle, 999);
	const uint8_t crc[3] = {1, 2, 3};
	WriteBytesField(base, Field::kMoveCrc, crc, 3);
	WriteUint32Field(base, Field::kConsumedAngleChanges, 4);
	// One subtick step (field 18): it must come through untouched.
	std::vector<uint8_t> step;
	WriteTag(step, 1, WireVarint);
	WriteVarint(step, 2);
	WriteFloatField(step, 3, 0.5f);
	WriteBytesField(base, 18, step.data(), step.size());

	std::vector<uint8_t> entry;
	WriteBytesField(entry, 2, angles.data(), angles.size());
	WriteInt32Field(entry, 4, 4999);
	WriteInt32Field(entry, Field::kHistoryTargetEnt, 7);
	const float shoot[3] = {1, 2, 3};
	WriteVectorMessage(entry, Field::kHistoryShootPos, shoot);
	WriteVectorMessage(entry, Field::kHistoryTargetHead, shoot);

	std::vector<uint8_t> cmd;
	WriteBytesField(cmd, Field::kBase, base.data(), base.size());
	WriteBytesField(cmd, Field::kInputHistory, entry.data(), entry.size());
	WriteInt32Field(cmd, 6, 0); // attack1_start_history_index
	WriteTag(cmd, Field::kPredictBodyFx, WireVarint);
	WriteVarint(cmd, 1);
	return cmd;
}

// The field of a message, or empty.
static std::vector<WireField> Find(const uint8_t *data, size_t size, uint32_t number) {
	std::vector<WireField> out;
	ForEachField(data, size, [&](const WireField &f) {
		if (f.number == number) out.push_back(f);
	});
	return out;
}

static void TestVarints() {
	for (uint64_t v : {uint64_t(0), uint64_t(1), uint64_t(127), uint64_t(128), uint64_t(300), uint64_t(0xffffffffu), ~uint64_t(0)}) {
		std::vector<uint8_t> bytes;
		WriteVarint(bytes, v);
		const uint8_t *p = bytes.data();
		uint64_t out = 0;
		CHECK(ReadVarint(p, bytes.data() + bytes.size(), out));
		CHECK(out == v);
		CHECK(p == bytes.data() + bytes.size());
	}
	// Cut short: no terminating byte.
	const uint8_t cut[2] = {0x80, 0x80};
	const uint8_t *p = cut;
	uint64_t out;
	CHECK(!ReadVarint(p, cut + 2, out));
}

static void TestSummary() {
	const std::vector<uint8_t> cmd = SampleCmd();
	const CmdSummary s = SummarizeCmd(cmd.data(), cmd.size());
	CHECK(s.valid);
	CHECK(s.clientTick == 5000);
	CHECK(s.weaponSelect == 123456);
	CHECK(Near(s.pitch, -12.5f));
	CHECK(Near(s.yaw, 90.25f));
	CHECK(Near(s.forward, 1.0f));
	CHECK(Near(s.left, -0.5f));
	CHECK(s.buttons == (kInAttack | (1ull << 3)));
	CHECK(s.subtickMoves == 1);
	CHECK(s.historyEntries == 1);
	const uint8_t junk[3] = {0x0a, 0xff, 0x01};
	CHECK(!SummarizeCmd(junk, 3).valid);
}

static void TestRewriteKeepsThePerformance() {
	const std::vector<uint8_t> cmd = SampleCmd();
	CmdRewrite r;
	r.clientTick = 42;
	r.pawnHandle = 0x1234;
	r.weaponSelect = 0x5678;
	const std::vector<uint8_t> out = RewriteCmdForBot(cmd.data(), cmd.size(), r);
	CHECK(!out.empty());
	const CmdSummary s = SummarizeCmd(out.data(), out.size());
	CHECK(s.valid);
	// The bot's tick and weapon, the player's input.
	CHECK(s.clientTick == 42);
	CHECK(s.weaponSelect == 0x5678);
	CHECK(Near(s.pitch, -12.5f));
	CHECK(Near(s.yaw, 90.25f));
	CHECK(Near(s.forward, 1.0f));
	CHECK(Near(s.left, -0.5f));
	CHECK(s.buttons == (kInAttack | (1ull << 3)));
	CHECK(s.subtickMoves == 1);
	CHECK(s.historyEntries == 1);

	const auto bases = Find(out.data(), out.size(), Field::kBase);
	CHECK(bases.size() == 1);
	const WireField &base = bases[0];
	CHECK(Find(base.data, base.size, Field::kClientTick).size() == 1);
	CHECK(Find(base.data, base.size, Field::kLegacyCommandNumber).size() == 1);
	CHECK(Find(base.data, base.size, Field::kWeaponSelect).size() == 1);
	CHECK(Find(base.data, base.size, Field::kPawnHandle)[0].varint == 0x1234);
	// Client bookkeeping the bot never had.
	CHECK(Find(base.data, base.size, Field::kMoveCrc).empty());
	CHECK(Find(base.data, base.size, Field::kConsumedAngleChanges).empty());
	CHECK(Find(base.data, base.size, Field::kPredictionOffset).empty());
	CHECK(Find(out.data(), out.size(), Field::kPredictBodyFx).empty());
}

static void TestRewriteHistory() {
	const std::vector<uint8_t> cmd = SampleCmd();
	CmdRewrite r;
	r.hasEye = true;
	r.eye[0] = 10;
	r.eye[1] = 20;
	r.eye[2] = 30;
	const std::vector<uint8_t> out = RewriteCmdForBot(cmd.data(), cmd.size(), r);
	const auto entries = Find(out.data(), out.size(), Field::kInputHistory);
	CHECK(entries.size() == 1);
	const WireField &entry = entries[0];
	CHECK(Find(entry.data, entry.size, Field::kHistoryTargetEnt).empty());
	CHECK(Find(entry.data, entry.size, Field::kHistoryTargetHead).empty());
	CHECK(Find(entry.data, entry.size, 4).size() == 1); // the render tick stays
	const auto shoot = Find(entry.data, entry.size, Field::kHistoryShootPos);
	CHECK(shoot.size() == 1); // replaced, not added to
	const auto x = Find(shoot[0].data, shoot[0].size, 1);
	const auto z = Find(shoot[0].data, shoot[0].size, 3);
	CHECK(Near(FixedToFloat(x[0].fixed32), 10.0f));
	CHECK(Near(FixedToFloat(z[0].fixed32), 30.0f));

	// Without an eye the recorded shoot position stands.
	CmdRewrite keep;
	const std::vector<uint8_t> kept = RewriteCmdForBot(cmd.data(), cmd.size(), keep);
	const auto keptEntry = Find(kept.data(), kept.size(), Field::kInputHistory);
	const auto keptShoot = Find(keptEntry[0].data, keptEntry[0].size, Field::kHistoryShootPos);
	CHECK(Near(FixedToFloat(Find(keptShoot[0].data, keptShoot[0].size, 1)[0].fixed32), 1.0f));
}

static void TestHoldFire() {
	const std::vector<uint8_t> cmd = SampleCmd();
	CmdRewrite r;
	r.stripAttack = true;
	const std::vector<uint8_t> out = RewriteCmdForBot(cmd.data(), cmd.size(), r);
	const CmdSummary s = SummarizeCmd(out.data(), out.size());
	CHECK((s.buttons & kInAttack) == 0);
	CHECK((s.buttons & (1ull << 3)) != 0); // walking forward still walks

	// The shot is also in the other button words and in the presses inside the tick.
	std::vector<uint8_t> buttons, shot, jump, base, whole;
	for (uint32_t word = 1; word <= 3; ++word) {
		WriteTag(buttons, word, WireVarint);
		WriteVarint(buttons, kInAttack | (1ull << 3));
	}
	WriteTag(shot, Field::kStepButton, WireVarint);
	WriteVarint(shot, kInAttack);
	WriteTag(jump, Field::kStepButton, WireVarint);
	WriteVarint(jump, kInJump);
	WriteBytesField(base, Field::kButtons, buttons.data(), buttons.size());
	WriteBytesField(base, Field::kSubtickMoves, shot.data(), shot.size());
	WriteBytesField(base, Field::kSubtickMoves, jump.data(), jump.size());
	WriteBytesField(whole, Field::kBase, base.data(), base.size());
	const std::vector<uint8_t> quiet = RewriteCmdForBot(whole.data(), whole.size(), r);
	const auto quietBase = Find(quiet.data(), quiet.size(), Field::kBase);
	CHECK(quietBase.size() == 1);
	const auto words = Find(quietBase[0].data, quietBase[0].size, Field::kButtons);
	CHECK(words.size() == 1);
	for (uint32_t word = 1; word <= 3; ++word) {
		const auto w = Find(words[0].data, words[0].size, word);
		CHECK(w.size() == 1 && w[0].varint == (1ull << 3));
	}
	const auto steps = Find(quietBase[0].data, quietBase[0].size, Field::kSubtickMoves);
	CHECK(steps.size() == 1 && Find(steps[0].data, steps[0].size, Field::kStepButton)[0].varint == kInJump);
}

static void TestNoSwitchMeansNoWeaponField() {
	const std::vector<uint8_t> cmd = SampleCmd();
	CmdRewrite r;
	const std::vector<uint8_t> out = RewriteCmdForBot(cmd.data(), cmd.size(), r);
	CHECK(SummarizeCmd(out.data(), out.size()).weaponSelect == 0);
}

static void TestBadInputGivesNothing() {
	const uint8_t junk[3] = {0x0a, 0xff, 0x01};
	CHECK(RewriteCmdForBot(junk, 3, CmdRewrite{}).empty());
}

static void TestIdleCmd() {
	const std::vector<uint8_t> idle = BuildIdleCmd(77, 0x99, 5.0f, -170.0f);
	const CmdSummary s = SummarizeCmd(idle.data(), idle.size());
	CHECK(s.valid);
	CHECK(s.clientTick == 77);
	CHECK(s.buttons == 0);
	CHECK(Near(s.pitch, 5.0f));
	CHECK(Near(s.yaw, -170.0f));
	CHECK(s.forward == 0.0f);
}

static Track MakeTrack(const char *name, int ticks, int delay = 0) {
	Track t;
	t.name = name;
	t.delayTicks = delay;
	t.ticks.resize(ticks);
	return t;
}

static void TestClock() {
	Scene scene;
	CHECK(SceneLengthTicks(scene) == 0);
	scene.tracks.push_back(MakeTrack("a", 100));
	scene.tracks.push_back(MakeTrack("b", 50, 80));
	CHECK(SceneLengthTicks(scene) == 130);
	scene.tracks[1].enabled = false;
	CHECK(SceneLengthTicks(scene) == 100);

	const Track &late = scene.tracks[1];
	CHECK(FrameForSceneTick(late, 0).kind == FrameKind::BeforeStart);
	CHECK(FrameForSceneTick(late, 79).kind == FrameKind::BeforeStart);
	TrackFrame f = FrameForSceneTick(late, 80);
	CHECK(f.kind == FrameKind::Playing && f.index == 0);
	f = FrameForSceneTick(late, 129);
	CHECK(f.kind == FrameKind::Playing && f.index == 49);
	f = FrameForSceneTick(late, 130);
	CHECK(f.kind == FrameKind::Finished && f.index == 49);
}

static void TestDrift() {
	const float a[3] = {0, 0, 0}, b[3] = {3, 4, 0};
	CHECK(Near(Distance3(a, b), 5.0f));
	CHECK(ShouldCorrectDrift(30.0f, 24.0f));
	CHECK(!ShouldCorrectDrift(10.0f, 24.0f));
	CHECK(!ShouldCorrectDrift(1000.0f, 0.0f)); // off means off
}

static void TestTeleportDetection() {
	const float still[3] = {0, 0, 0}, run[3] = {250, 0, 0}, fall[3] = {0, 0, -1000};
	const float a[3] = {0, 0, 0};
	// A normal step while running is not a teleport.
	const float step[3] = {3.9f, 0, 0};
	CHECK(!MovedWithoutInput(a, run, step, run, 64));
	// Walking up a stair: the 18-unit snap is ordinary movement.
	const float stair[3] = {3.9f, 0, 18};
	CHECK(!MovedWithoutInput(a, run, stair, run, 64));
	// Falling fast covers a lot of height in a tick.
	const float fell[3] = {0, 0, -16};
	CHECK(!MovedWithoutInput(a, fall, fell, fall, 64));
	// Standing still and arriving 42 units away is not walking, however short the hop.
	const float hop[3] = {30, 30, 0};
	CHECK(MovedWithoutInput(a, still, hop, still, 64));
	const float far[3] = {1000, 0, 0};
	CHECK(MovedWithoutInput(a, run, far, run, 64));
	const float up[3] = {0, 0, 100};
	CHECK(MovedWithoutInput(a, still, up, still, 64));
}

static void TestNames() {
	std::vector<Track> tracks;
	CHECK(NextTakeName(tracks) == "Take 1");
	tracks.push_back(MakeTrack("Take 2", 1));
	CHECK(NextTakeName(tracks) == "Take 3");
	tracks.clear();
	tracks.push_back(MakeTrack("Take 2", 1));
	tracks.push_back(MakeTrack("x", 1));
	CHECK(NextTakeName(tracks) == "Take 3");
	// Renaming a take, or a bot added while a take was recorded: two takes never share a name.
	CHECK(UniqueTakeName(tracks, "y") == "y");
	CHECK(UniqueTakeName(tracks, "x") == "x 2");
	CHECK(UniqueTakeName(tracks, "x", 1) == "x"); // its own name
	tracks.push_back(MakeTrack("x 2", 1));
	CHECK(UniqueTakeName(tracks, "x") == "x 3");
	CHECK(SafeFileName("a/b:c") == "a_b_c");
	CHECK(SafeFileName("../..") == "_____" || !SafeFileName("../..").empty());
	CHECK(SafeFileName("") == "scene");
	CHECK(SafeFileName("trailing ") == "trailing");
}

static void TestPerformerSteamId() {
	CHECK(PerformerSteamId("Take 1") == PerformerSteamId("Take 1"));
	CHECK(PerformerSteamId("Take 1") != PerformerSteamId("Take 2"));
	// Reads as an individual Steam account, so nothing treats it as "no id".
	CHECK((PerformerSteamId("Take 1") >> 32) == 0x01100001ull);
	CHECK(PerformerSteamId("") != 0);
}

static void TestSwaps() {
	Track t;
	t.weaponSwaps.push_back({"weapon_ak47", "weapon_m4a1"});
	CHECK(SwappedWeapon(t, "weapon_ak47") == "weapon_m4a1");
	CHECK(SwappedWeapon(t, "weapon_knife") == "weapon_knife");
}

static void TestInternName() {
	std::vector<std::string> names;
	CHECK(InternName(names, "a") == 0);
	CHECK(InternName(names, "b") == 1);
	CHECK(InternName(names, "a") == 0);
	CHECK(names.size() == 2);
}

static Scene MakeScene() {
	Scene s;
	s.map = "de_dust2";
	Track t = MakeTrack("Entry", 2, 16);
	t.team = 2;
	t.holdFire = true;
	t.armor = 100;
	t.helmet = 1;
	t.names = {"weapon_ak47", "weapon_knife"};
	t.startWeapons = {0, 1};
	t.inventory.push_back({5, 0, 1});
	t.cmds = {1, 2, 3, 4, 5};
	t.ticks[0].cmdSize = 2;
	t.ticks[1].cmdOffset = 2;
	t.ticks[1].cmdSize = 3;
	t.ticks[1].pos[2] = 64.0f;
	t.ticks[1].activeWeapon = 1;
	t.agentModel = "characters/models/tm_phoenix/tm_phoenix.vmdl";
	t.weaponSwaps.push_back({"weapon_ak47", "weapon_m4a1"});
	s.tracks.push_back(t);
	SceneObject o;
	o.name = "mvm_obj_1";
	o.model = "models/props/box.vmdl";
	o.pos[0] = 100;
	o.ang[1] = 45;
	o.scale = 2;
	o.solid = false;
	s.objects.push_back(o);
	return s;
}

static void TestSceneRoundTrip() {
	const Scene in = MakeScene();
	const std::vector<uint8_t> bytes = SerializeScene(in);
	Scene out;
	CHECK(ParseScene(bytes.data(), bytes.size(), out));
	CHECK(out.map == "de_dust2");
	CHECK(out.tracks.size() == 1);
	const Track &t = out.tracks[0];
	CHECK(t.name == "Entry");
	CHECK(t.team == 2);
	CHECK(t.holdFire);
	CHECK(t.delayTicks == 16);
	CHECK(t.armor == 100 && t.helmet == 1);
	CHECK(t.names.size() == 2 && t.names[1] == "weapon_knife");
	CHECK(t.startWeapons.size() == 2);
	CHECK(t.inventory.size() == 1 && t.inventory[0].tick == 5);
	CHECK(t.ticks.size() == 2);
	CHECK(t.ticks[1].cmdOffset == 2 && t.ticks[1].cmdSize == 3);
	CHECK(Near(t.ticks[1].pos[2], 64.0f));
	CHECK(t.ticks[1].activeWeapon == 1);
	CHECK(t.cmds.size() == 5);
	CHECK(t.agentModel == in.tracks[0].agentModel);
	CHECK(t.weaponSwaps.size() == 1 && t.weaponSwaps[0].to == "weapon_m4a1");
	CHECK(out.objects.size() == 1);
	CHECK(out.objects[0].name == "mvm_obj_1" && !out.objects[0].solid);
	CHECK(Near(out.objects[0].ang[1], 45.0f));
}

static void TestSpatialTransformAndYawRewrite() {
	Track t = MakeTrack("Mover", 3, 0);
	t.ticks[0].pos[0] = 100.f; t.ticks[0].pos[1] = 200.f; t.ticks[0].pos[2] = 10.f; t.ticks[0].yaw = 0.f;
	t.ticks[1].pos[0] = 120.f; t.ticks[1].pos[1] = 200.f; t.ticks[1].pos[2] = 25.f;
	t.ticks[1].vel[0] = 64.f; t.ticks[1].vel[1] = 0.f; t.ticks[1].vel[2] = 12.f; t.ticks[1].yaw = 45.f;
	CHECK(!HasSpatialOffset(t));

	t.offsetPos[0] = 10.f; t.offsetPos[1] = -20.f; t.offsetPos[2] = 5.f;
	t.offsetYaw = 90.f;
	CHECK(HasSpatialOffset(t));

	float p[3], v[3], y = 0.f;
	TransformTrackSample(t, t.ticks[0], p, v, y);
	CHECK(Near(p[0], 110.f, 0.01f) && Near(p[1], 180.f, 0.01f) && Near(p[2], 15.f, 0.01f) && Near(y, 90.f, 0.01f));

	TransformTrackSample(t, t.ticks[1], p, v, y);
	// +20 along X around anchor rotated +90 deg becomes +20 along Y, plus offset (10, -20, 5)
	CHECK(Near(p[0], 110.f, 0.01f) && Near(p[1], 200.f, 0.01f) && Near(p[2], 30.f, 0.01f));
	CHECK(Near(v[0], 0.f, 0.01f) && Near(v[1], 64.f, 0.01f) && Near(v[2], 12.f, 0.01f));
	CHECK(Near(y, 135.f, 0.01f));

	// Verify RewriteCmdForBot applies yawOffset cleanly while keeping pitch/roll/buttons.
	const std::vector<uint8_t> cmd = SampleCmd(); // yaw = 90.25f, pitch = -12.5f
	CmdRewrite r;
	r.clientTick = 10;
	r.yawOffset = 100.0f; // 190.25 -> wrapped -169.75
	const std::vector<uint8_t> out = RewriteCmdForBot(cmd.data(), cmd.size(), r);
	const CmdSummary s = SummarizeCmd(out.data(), out.size());
	CHECK(s.valid);
	CHECK(Near(s.pitch, -12.5f, 0.01f));
	CHECK(Near(s.yaw, -169.75f, 0.01f));

	// SVTK v4 offset persistence round-trip
	Scene sc;
	sc.map = "de_mirage";
	sc.tracks.push_back(t);
	const std::vector<uint8_t> encoded = SerializeScene(sc);
	Scene decoded;
	CHECK(ParseScene(encoded.data(), encoded.size(), decoded));
	CHECK(decoded.tracks.size() == 1);
	CHECK(Near(decoded.tracks[0].offsetPos[0], 10.f) && Near(decoded.tracks[0].offsetPos[1], -20.f) &&
	      Near(decoded.tracks[0].offsetPos[2], 5.f) && Near(decoded.tracks[0].offsetYaw, 90.f));
}

// The view angles of a command's first history entry: where its shots go.
static float HistoryYaw(const std::vector<uint8_t> &cmd) {
	float yaw = 1000.f;
	for (const WireField &entry : Find(cmd.data(), cmd.size(), Field::kInputHistory))
		for (const WireField &angles : Find(entry.data, entry.size, Field::kHistoryViewAngles))
			for (const WireField &a : Find(angles.data, angles.size, 2)) yaw = FixedToFloat(a.fixed32);
	return yaw;
}

static void TestAimAndMoveRewrite() {
	const std::vector<uint8_t> cmd = SampleCmd(); // yaw 90.25, forward 1, left -0.5, attack held, one jump step
	CmdRewrite turned;
	turned.yawOffset = 100.f;
	std::vector<uint8_t> out = RewriteCmdForBot(cmd.data(), cmd.size(), turned);
	CHECK(Near(HistoryYaw(out), -169.75f, 0.01f)); // a turned take shoots where it was turned to

	CmdRewrite r;
	r.hasAim = true;
	r.aimPitch = 20.f;
	r.aimYaw = -45.f;
	r.hasMove = true;
	r.forward = 0.f;
	r.left = -1.f;
	out = RewriteCmdForBot(cmd.data(), cmd.size(), r);
	const CmdSummary s = SummarizeCmd(out.data(), out.size());
	CHECK(s.valid && Near(s.pitch, 20.f) && Near(s.yaw, -45.f) && Near(HistoryYaw(out), -45.f));
	CHECK(Near(s.forward, 0.f) && Near(s.left, -1.f));
	CHECK(s.buttons == (kInAttack | kInMoveRight)); // the shot stays, W became D
	CHECK(s.subtickMoves == 1);                      // the jump keeps its moment
	r.stripAttack = true;
	out = RewriteCmdForBot(cmd.data(), cmd.size(), r);
	CHECK(SummarizeCmd(out.data(), out.size()).buttons == kInMoveRight);

	// A client leaves zero fields out; the bot still has to look and walk.
	std::vector<uint8_t> bare;
	WriteBytesField(bare, Field::kBase, nullptr, 0);
	out = RewriteCmdForBot(bare.data(), bare.size(), r);
	const CmdSummary b = SummarizeCmd(out.data(), out.size());
	CHECK(Near(b.yaw, -45.f) && Near(b.left, -1.f) && b.buttons == kInMoveRight);

	const std::vector<uint8_t> built = BuildMoveCmd(9, 5, 1.f, 2.f, 1.f, 0.f, kInDuck, 77);
	const CmdSummary m = SummarizeCmd(built.data(), built.size());
	CHECK(m.buttons == (kInDuck | kInForward) && Near(m.forward, 1.f) && m.weaponSelect == 77 && m.clientTick == 9);
}

static void TestLooking() {
	const float eye[3] = {0, 0, 64};
	const float left[3] = {0, 100, 64}, below[3] = {100, 0, -36};
	float pitch = 0.f, yaw = 0.f;
	AnglesTo(eye, left, pitch, yaw);
	CHECK(Near(yaw, 90.f, 0.01f) && Near(pitch, 0.f, 0.01f));
	AnglesTo(eye, below, pitch, yaw);
	CHECK(Near(yaw, 0.f, 0.01f) && Near(pitch, 45.f, 0.01f)); // down is positive

	AimState s;
	TurnTo(s, 0.f, 170.f, 1.f / 64.f);
	CHECK(Near(s.yaw, 170.f)); // starts where it is told
	float travelled = 0.f, fastest = 0.f;
	for (int i = 0; i < 64; ++i) {
		const float was = s.yaw;
		TurnTo(s, 0.f, -170.f, 1.f / 64.f);
		const float step = WrapAngleDeg(s.yaw - was);
		travelled += step;
		fastest = (std::max)(fastest, std::fabs(step));
	}
	CHECK(Near(travelled, 20.f, 0.2f)); // the short way round, not 340 back
	CHECK(fastest < kAimMaxSpeed / 64.f + 0.1f);

	float f = 1.f, l = 0.f;
	TurnPush(0.f, 90.f, f, l); // looks left while walking on: that is now D
	CHECK(Near(f, 0.f, 0.001f) && Near(l, -1.f, 0.001f));
	PushToward(0.f, 5.f, 90.f, 1.f, f, l);
	CHECK(Near(f, 1.f, 0.001f) && Near(l, 0.f, 0.001f));
}

// A straight run along x at 200 units a second.
static Track RunTrack(int ticks) {
	Track t = MakeTrack("Runner", ticks);
	for (int i = 0; i < ticks; ++i) {
		t.ticks[i].pos[0] = float(i) * 200.f / 64.f;
		t.ticks[i].vel[0] = 200.f;
	}
	return t;
}

// The game's ground movement, roughly: friction, then acceleration toward the pushed direction.
struct Walker {
	float pos[3] = {0, 0, 0}, vel[2] = {0, 0};
	float Speed() const { return Length2(vel[0], vel[1]); }
	void Tick(float x, float y, float amount) {
		const float dt = 1.f / 64.f, speed = Speed();
		if (speed > 0.1f) {
			const float keep = (std::max)(0.f, speed - (std::max)(80.f, speed) * 5.2f * dt) / speed;
			vel[0] *= keep;
			vel[1] *= keep;
		}
		const float len = Length2(x, y);
		if (len > 1e-4f && amount > 0.f) {
			const float wish = 250.f * amount, add = wish - (vel[0] * x + vel[1] * y) / len;
			const float push = (std::max)(0.f, (std::min)(add, 5.5f * wish * dt)); // a weak push loses to friction
			vel[0] += x / len * push;
			vel[1] += y / len * push;
		}
		pos[0] += vel[0] * dt;
		pos[1] += vel[1] * dt;
	}
};

static void TestBends() {
	Track t = RunTrack(257);
	const float aside[3] = {0, 100, 0};
	CHECK(SetBend(t, 128, aside, 12) == 0);
	float o[3];
	BendAt(t, 0, o);
	CHECK(Near(o[1], 0.f));
	BendAt(t, 128, o);
	CHECK(Near(o[1], 100.f));
	BendAt(t, 256, o);
	CHECK(Near(o[1], 0.f));
	const float more[3] = {0, 60, 0};
	CHECK(SetBend(t, 134, more, 12) == 0 && t.bends.size() == 1 && Near(t.bends[0].offset[1], 60.f)); // moved, not doubled
	CHECK(SetBend(t, 250, aside, 12) == 1 && t.bends[1].tick == 256); // near the end is the end
	BendAt(t, 256, o);
	CHECK(Near(o[1], 100.f));

	// Turned with the whole take: pulled to the runner's left, which is now -x.
	t.offsetYaw = 90.f;
	float p[3], v[3], yaw;
	TransformTrackTick(t, 256, p, v, yaw);
	CHECK(Near(p[0], -100.f, 0.01f) && Near(p[1], 800.f, 0.01f));

	t = RunTrack(257);
	SetBend(t, 128, aside, 12);
	CHECK(BendTurn(t, 64) > 15.f && BendTurn(t, 192) < -15.f && Near(BendTurn(t, 128), 0.f, 1.f));
	CHECK(FastestOnPath(t, 64.f) > 210.f && FastestOnPath(t, 64.f) < 250.f);
	CHECK(Near(FastestOnPath(RunTrack(257), 64.f), 200.f, 0.5f));

	// The bot walks it with its own legs and stays on it.
	Walker w;
	w.vel[0] = 200.f;
	float furthest = 0.f;
	for (int i = 0; i < 257; ++i) {
		TransformTrackTick(t, i, p, v, yaw);
		furthest = (std::max)(furthest, Distance3(w.pos, p));
		const Steer s = SteerAlong(w.pos, p, v, 250.f);
		w.Tick(s.x, s.y, s.amount);
	}
	CHECK(furthest < 16.f);

	// Left behind (something stood in the way), it walks the rest once the path has stopped, and then
	// stands still instead of shuffling.
	for (const float behind : {20.f, 60.f, 160.f}) {
		Walker late;
		const float end[3] = {behind, 0, 0}, still[3] = {0, 0, 0};
		for (int i = 0; i < 192; ++i) {
			const Steer s = SteerAlong(late.pos, end, still, 225.f);
			late.Tick(s.x, s.y, s.amount);
		}
		CHECK(Distance3(late.pos, end) < 8.f && late.Speed() < 1.f);
	}
}

static void TestFollow() {
	// The leader runs along x, turns the corner and runs along y, then stops.
	FollowState s;
	Walker bot;
	bot.pos[0] = -150.f;
	float leader[3] = {0, 0, 0}, wall = 1e9f;
	int moves = 0;
	const auto Run = [&](float vx, float vy, int ticks) {
		for (int i = 0; i < ticks; ++i) {
			leader[0] += vx / 64.f;
			leader[1] += vy / 64.f;
			const float vel[3] = {vx, vy, 0};
			const FollowStep f = Follow(s, bot.pos, bot.Speed(), leader, vel, false, 120.f, 250.f);
			CHECK(!f.lost);
			moves += f.amount > 0.f;
			bot.Tick(f.x, f.y, f.amount);
			if (bot.pos[1] > 60.f) wall = (std::min)(wall, bot.pos[0]); // past the corner: it did not cut across
		}
	};
	Run(220.f, 0.f, 256);
	Run(0.f, 220.f, 256);
	CHECK(wall > 880.f - 45.f);
	Run(0.f, 0.f, 256);
	const float gap = Distance3(bot.pos, leader);
	CHECK(gap > 85.f && gap < 165.f);
	moves = 0;
	Run(0.f, 0.f, 128);
	CHECK(moves == 0 && bot.Speed() < 1.f); // stands still behind someone standing still

	// A jump is repeated where it was made, not at once.
	const float up[3] = {220.f, 0.f, 290.f}, flat[3] = {220.f, 0.f, 0.f};
	int jumped = 0, after = 0;
	leader[2] = 0.f;
	FollowStep f = Follow(s, bot.pos, 0.f, leader, up, false, 120.f, 250.f);
	CHECK(!f.jump);
	const float from = leader[0];
	const float fromY = leader[1];
	for (int i = 0; i < 128; ++i) {
		leader[0] += 220.f / 64.f;
		f = Follow(s, bot.pos, bot.Speed(), leader, i < 20 ? up : flat, false, 120.f, 250.f);
		bot.Tick(f.x, f.y, f.amount);
		if (f.jump) {
			++jumped;
			after = i;
			CHECK(Length2(bot.pos[0] - from, bot.pos[1] - fromY) < 40.f);
		}
	}
	CHECK(jumped == 1 && after > 10);

	// The leader is teleported: the bot waits for them to walk clear, then joins where they landed.
	leader[0] += 3000.f;
	f = Follow(s, bot.pos, 0.f, leader, flat, false, 120.f, 250.f);
	CHECK(!f.lost && f.amount == 0.f);
	const float landed = leader[0];
	bool rejoined = false;
	for (int i = 0; i < 64 && !rejoined; ++i) {
		leader[0] += 220.f / 64.f;
		f = Follow(s, bot.pos, 0.f, leader, flat, false, 120.f, 250.f);
		rejoined = f.lost;
	}
	CHECK(rejoined && Near(f.rejoin[0], landed) && leader[0] - landed >= 120.f);

	// The leader comes running at it: with the way clear it lets them pass and falls in behind. Behind a
	// wall it keeps to the way they went.
	for (const bool clear : {true, false}) {
		FollowState meet;
		Walker other;
		other.pos[0] = 600.f;
		other.pos[1] = 40.f;
		float at[3] = {0, 0, 0}, furthestBack = 600.f, passed = 0.f, stepBack = 0.f;
		for (int i = 0; i < 320; ++i) {
			at[0] += 220.f / 64.f;
			f = Follow(meet, other.pos, other.Speed(), at, flat, false, 120.f, 250.f, clear);
			other.Tick(f.x, f.y, f.amount);
			if (at[0] > other.pos[0]) passed = (std::max)(passed, other.pos[0]);
			if (passed > 0.f) stepBack = (std::max)(stepBack, passed - other.pos[0]);
			furthestBack = (std::min)(furthestBack, other.pos[0]);
		}
		CHECK(clear ? furthestBack > 200.f && stepBack < 12.f : furthestBack < 60.f);
		CHECK(!clear || Distance3(other.pos, at) < 260.f);
	}
}

static void TestDirectedTracks() {
	Scene s = MakeScene();
	Track follower = MakeTrack("Follower", 640);
	follower.placedActor = true;
	follower.follow.kind = ActorTarget::Kind::Take;
	follower.follow.take = "Entry";
	follower.lookAt.kind = ActorTarget::Kind::Spot;
	follower.lookAt.spot[1] = 12.f;
	follower.followDistance = 200.f;
	const float aside[3] = {1, 2, 3};
	SetBend(follower, 300, aside, 12);
	CHECK(OpenEnded(follower) && !OpenEnded(s.tracks[0]));
	const int32_t length = SceneLengthTicks(s);
	s.tracks.push_back(follower);
	CHECK(SceneLengthTicks(s) == length); // the recorded takes decide when the scene is over

	const std::vector<uint8_t> bytes = SerializeScene(s);
	Scene out;
	CHECK(ParseScene(bytes.data(), bytes.size(), out) && out.tracks.size() == 2);
	const Track &t = out.tracks[1];
	CHECK(t.follow.kind == ActorTarget::Kind::Take && t.follow.take == "Entry" && Near(t.followDistance, 200.f));
	CHECK(t.lookAt.kind == ActorTarget::Kind::Spot && Near(t.lookAt.spot[1], 12.f));
	CHECK(t.bends.size() == 1 && t.bends[0].tick == 300 && Near(t.bends[0].offset[2], 3.f));

	RetargetTake(s.tracks, "Entry", "Lead");
	CHECK(s.tracks[1].follow.take == "Lead");
	RetargetTake(s.tracks, "Lead", "");
	CHECK(s.tracks[1].follow.kind == ActorTarget::Kind::None);
}

static void TestSceneRejectsDamage() {
	const std::vector<uint8_t> good = SerializeScene(MakeScene());
	Scene kept;
	kept.map = "untouched";
	// Every cut-off file is refused, and a refused load changes nothing.
	for (size_t n = 0; n < good.size(); ++n) CHECK(!ParseScene(good.data(), n, kept));
	CHECK(kept.map == "untouched");
	std::vector<uint8_t> extra = good;
	extra.push_back(0);
	CHECK(!ParseScene(extra.data(), extra.size(), kept));
	std::vector<uint8_t> magic = good;
	magic[0] ^= 0xff;
	CHECK(!ParseScene(magic.data(), magic.size(), kept));
	std::vector<uint8_t> version = good;
	version[4] = 99;
	CHECK(!ParseScene(version.data(), version.size(), kept));
	// A tick pointing past the commands would have the bot read past the buffer.
	Scene bad = MakeScene();
	bad.tracks[0].ticks[1].cmdSize = 1000;
	const std::vector<uint8_t> badBytes = SerializeScene(bad);
	CHECK(!ParseScene(badBytes.data(), badBytes.size(), kept));
}

constexpr float kDt = 1.f / 64.f;

static void TestCompanionSpots() {
	// Three bots behind one leader stand well apart, off to the sides, and none of them right behind.
	float spots[3][3];
	for (int i = 0; i < 3; ++i) {
		CompanionState c;
		SeedCompanion(c, uint32_t(i + 1) * 7919u);
		c.hasHeading = true; // the leader goes along x
		SpotAround(c, i, 220.f, 0, spots[i]);
		CHECK(Length2(spots[i][0], spots[i][1]) > 170.f);
		CHECK(std::fabs(spots[i][1]) > 80.f);
	}
	CHECK(Distance3(spots[0], spots[1]) > 200.f && Distance3(spots[0], spots[2]) > 80.f);

	// A leader who only looks around does not send the bots around them.
	CompanionState c;
	SeedCompanion(c, 3);
	const float still[3] = {0, 0, 0}, running[3] = {0, 220.f, 0};
	UpdateHeading(c, still, 10.f, kDt);
	for (int i = 0; i < 64; ++i) UpdateHeading(c, still, float(i * 5), kDt);
	CHECK(Near(c.heading, 10.f));
	for (int i = 0; i < 256; ++i) UpdateHeading(c, running, 0.f, kDt);
	CHECK(std::fabs(c.heading - 90.f) < 3.f);

	// It walks to its place, stops there, and stays put for small steps of the leader.
	Walker bot;
	float spot[3] = {400.f, 0.f, 0.f};
	int first = -1;
	for (int i = 0; i < 320; ++i) {
		const FollowStep f = WalkToSpot(c, bot.pos, bot.Speed(), spot, still, 225.f);
		if (first < 0 && f.amount > 0.f) first = i;
		bot.Tick(f.x, f.y, f.amount);
	}
	CHECK(first >= 5 && first <= 30); // sets off after a moment
	CHECK(Distance3(bot.pos, spot) < 45.f && bot.Speed() < 1.f);
	spot[0] += 30.f;
	int moves = 0;
	for (int i = 0; i < 64; ++i) moves += WalkToSpot(c, bot.pos, bot.Speed(), spot, still, 225.f).amount > 0.f;
	CHECK(moves == 0);

	// Something it cannot walk through: it takes the leader's trail instead of leaning on it.
	spot[0] += 600.f;
	for (int i = 0; i < 100; ++i) WalkToSpot(c, bot.pos, 0.f, spot, still, 225.f);
	CHECK(c.trailTicks > 0);
}

static void TestCompanionFight() {
	const float eye[3] = {0, 0, 64.f}, ahead[3] = {600.f, 0, 60.f}, behind[3] = {-600.f, 0, 60.f}, close[3] = {-200.f, 0, 60.f};
	CHECK(Notices(eye, 0.f, ahead) && !Notices(eye, 0.f, behind) && Notices(eye, 0.f, close));
	const float inWay[3] = {300.f, 10.f, 60.f}, past[3] = {700.f, 0, 60.f}, aside[3] = {300.f, 90.f, 60.f};
	CHECK(StandsInLine(eye, ahead, inWay, 34.f) && !StandsInLine(eye, ahead, past, 34.f) && !StandsInLine(eye, ahead, aside, 34.f));
	CHECK(IsGun("weapon_ak47") && !IsGun("weapon_knife_t") && !IsGun("weapon_c4") && !IsGun("weapon_molotov"));
	CHECK(IsAutomatic("weapon_ak47") && !IsAutomatic("weapon_awp") && !IsAutomatic("weapon_deagle"));

	const auto Run = [](CompanionState &c, FightInput in, int ticks, int &fired, int &bursts, int &firstShot) {
		fired = bursts = 0;
		firstShot = -1;
		bool was = false;
		for (int i = 0; i < ticks; ++i) {
			const FightStep f = Fight(c, in);
			if (f.fire && firstShot < 0) firstShot = i;
			bursts += f.fire && !was;
			fired += f.fire;
			was = f.fire;
			CHECK(!(f.fire && f.strafe)); // stands still to shoot
		}
	};
	int fired = 0, bursts = 0, firstShot = 0;
	FightInput in;
	in.distance = 700.f;
	in.aimError = 0.5f;
	in.clip = 30;
	in.gun = in.automatic = true;
	for (uint32_t seed = 1; seed < 20; ++seed) {
		CompanionState c;
		SeedCompanion(c, seed);
		c.target = 5;
		c.sees = c.lineFree = true;
		Run(c, in, 640, fired, bursts, firstShot);
		CHECK(firstShot >= 12 && firstShot <= 40);          // a person's reaction, not the same tick
		CHECK(bursts >= 8 && fired > 100 && fired < 450);   // bursts with pauses
		CHECK(std::fabs(c.errorSide) < 12.f);
		c.lineFree = false; // the player steps into the line
		Run(c, in, 128, fired, bursts, firstShot);
		CHECK(fired == 0);
		CHECK(Fight(c, in).strafe != 0); // and it steps aside for a clear shot
		c.lineFree = true;
		c.sees = false; // behind a wall: no shots, and forgotten after a while
		Run(c, in, 128, fired, bursts, firstShot);
		CHECK(fired == 0 && c.target == 0);
	}
	{
		CompanionState c;
		SeedCompanion(c, 9);
		c.target = 5;
		c.sees = c.lineFree = true;
		in.automatic = false; // every shot is its own press
		Run(c, in, 640, fired, bursts, firstShot);
		CHECK(bursts > 8 && fired == bursts);
		in.aimError = 40.f; // still turning
		Run(c, in, 128, fired, bursts, firstShot);
		CHECK(fired == 0);
	}
	// An empty gun is reloaded, and one with nothing left at all is refilled.
	CompanionState c;
	SeedCompanion(c, 4);
	in.clip = 30;
	Fight(c, in);
	in.clip = 0;
	bool reloads = false, refills = false;
	for (int i = 0; i < 400; ++i) {
		const FightStep f = Fight(c, in);
		reloads = reloads || f.reload;
		if (f.refill && !refills) CHECK(i > 256);
		refills = refills || f.refill;
		CHECK(!f.fire);
	}
	CHECK(reloads && refills && c.biggestClip == 30);
}

static void TestCompanionLook() {
	CompanionState c;
	SeedCompanion(c, 11);
	float pitch = 0.f, yaw = 0.f, turned = 0.f, widest = 0.f;
	for (int i = 0; i < 64 * 30; ++i) {
		const float before = yaw;
		LookAround(c, false, 0.f, 90.f, kDt, pitch, yaw);
		turned = (std::max)(turned, std::fabs(WrapAngleDeg(yaw - before)));
		if (i > 128) widest = (std::max)(widest, std::fabs(WrapAngleDeg(yaw - 90.f)));
	}
	CHECK(turned < 2.1f);                    // no snapping
	CHECK(widest > 20.f && widest < 76.f);   // looks around, over its own side
	CHECK(std::fabs(pitch) <= 5.1f);
}

static void TestRoutes() {
	// A block of 256 unit tiles around a closed middle, and a tile off on its own: two ways around.
	std::vector<float> positions;
	std::vector<uint32_t> indices;
	const auto Tile = [&](float x, float y, float z) {
		const uint32_t first = uint32_t(positions.size() / 3);
		for (const auto &c : {std::pair{0.f, 0.f}, {256.f, 0.f}, {256.f, 256.f}, {0.f, 256.f}}) positions.insert(positions.end(), {x + c.first, y + c.second, z});
		for (uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) indices.push_back(first + i);
	};
	for (int x = 0; x < 10; ++x)
		for (int y = 0; y < 8; ++y)
			if (x == 0 || x == 9 || y == 0 || y == 7) Tile(x * 256.f, y * 256.f, y == 0 ? 10.f : 0.f); // a step up on one side
	Tile(1000.f, 700.f, 400.f);
	const RouteMesh m = BuildRouteMesh(positions.data(), positions.size() / 3, indices.data(), indices.size());
	CHECK(m.centers.size() == indices.size() / 3);
	int pieces = 0;
	for (int p : m.piece) pieces = (std::max)(pieces, p + 1);
	CHECK(pieces == 2);
	CHECK(m.StraightWalk({100, 100, 10}, {2400, 100, 10}) && !m.StraightWalk({100, 100, 10}, {2400, 1900, 0}));

	const RoutePoint start{128, 900, 0}, goal{2430, 900, 0};
	const int goalAt = m.FindNear(goal);
	Route first = FindOwnRoute(m, start, goal, goalAt, {}, 1);
	Route second = FindOwnRoute(m, start, goal, goalAt, {&first}, 1);
	CHECK(!first.points.empty() && !second.points.empty());
	CHECK(RouteApart(second, first) > 0.6f); // the other way around the block
	CHECK(FindOwnRoute(m, start, {1100, 800, 400}, m.FindNear({1100, 800, 400}), {}, 1).points.empty()); // no way up there

	// A bot walks it without leaving the floor and arrives.
	Walker bot;
	bot.pos[0] = start.x;
	bot.pos[1] = start.y;
	RoutePoint next;
	int ticks = 0;
	bool offFloor = false;
	for (; ticks < 64 * 40 && NextOnRoute(m, second, {bot.pos[0], bot.pos[1], bot.pos[2]}, next); ++ticks) {
		bot.Tick(next.x - bot.pos[0], next.y - bot.pos[1], 1.f);
		offFloor = offFloor || m.Find(bot.pos[0], bot.pos[1], 0.f, 40.f) < 0;
	}
	CHECK(ticks < 64 * 40 && !offFloor);
	CHECK(Length2(bot.pos[0] - goal.x, bot.pos[1] - goal.y) < 40.f);

	RoutePoint ahead;
	int aheadAt = -1;
	Route direct;
	CHECK(GuessDestination(m, {300, 128, 10}, 0.f, 1600.f, ahead, aheadAt, direct) && ahead.x > 1500.f && ahead.y < 300.f);
	CHECK(!GuessDestination(m, {1100, 800, 400}, 0.f, 1600.f, ahead, aheadAt, direct)); // nowhere to go
	// The way round the block is some 1800 units off: only a bot that may spread that far takes it.
	const RoutePoint corner{300, 128, 10};
	const Route other = FindOwnRoute(m, start, goal, goalAt, {}, 1), wide = FindOwnRoute(m, start, goal, goalAt, {&other}, 1, 2.4f, &other, 3000.f);
	const Route tight = FindOwnRoute(m, start, goal, goalAt, {&other}, 1, 2.4f, &other, 600.f);
	CHECK(RouteApart(wide, other) > 0.6f && RouteApart(tight, other) < 0.6f);
	for (uint32_t seed = 1; seed < 30; ++seed) {
		const Route side = PlanSideTrip(m, corner, corner, 0.f, {}, seed, 700.f);
		if (side.points.empty()) continue;
		CHECK(side.points.back().y > 128.f + 240.f && side.points.back().y < 128.f + 760.f);
	}
	CHECK(PlanDetour(m, corner, corner, 0.f, {}, 1, 0.f).points.empty()); // stays near
	CHECK(BuildRouteMesh(nullptr, 0, nullptr, 0).Empty());
}

int main() {
	TestRoutes();
	TestCompanionSpots();
	TestCompanionFight();
	TestCompanionLook();
	TestVarints();
	TestSummary();
	TestRewriteKeepsThePerformance();
	TestRewriteHistory();
	TestHoldFire();
	TestNoSwitchMeansNoWeaponField();
	TestBadInputGivesNothing();
	TestIdleCmd();
	TestClock();
	TestDrift();
	TestTeleportDetection();
	TestNames();
	TestSwaps();
	TestPerformerSteamId();
	TestInternName();
	TestSceneRoundTrip();
	TestSceneRejectsDamage();
	TestSpatialTransformAndYawRewrite();
	TestAimAndMoveRewrite();
	TestLooking();
	TestBends();
	TestFollow();
	TestDirectedTracks();
	if (g_failures) {
		std::printf("takes-math-tests: %d failure(s)\n", g_failures);
		return EXIT_FAILURE;
	}
	std::printf("takes-math-tests: all passed\n");
	return EXIT_SUCCESS;
}
