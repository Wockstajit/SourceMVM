#define NOMINMAX
#include "DemoCsgoPort.h"

#include "DemoHeaderReader.h"
#include "DemoProjectStore.h"
#include "../Filmmaker.h"
#include "../AltEnvironment/AltEnvironmentMath.h"
#include "../Debug/MvmDebugLog.h"
#include "../Environment/EnvironmentOcclusion.h"
#include "../MapData/MapEntities.h"
#include "../MapData/MapPhysics.h"
#include "../MapData/MapSources.h"
#include "../Platform/JsonBuilder.h"
#include "../Platform/JsonParser.h"
#include "../Platform/LocalImageServer.h"
#include "../Platform/PngWrite.h"
#include "../Platform/TextEncoding.h"
#include "../../../Shared/AfxConsole.h"
#include "../../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <mutex>
#include <sstream>
#include <vector>

namespace Filmmaker {

namespace {

namespace fs = std::filesystem;
using AltEnvironment::Alignment;
using AltEnvironment::AutoAlign;
using AltEnvironment::AutoAlignOptions;
using AltEnvironment::AutoAlignResult;
using AltEnvironment::BuildFloorRaster;
using AltEnvironment::CellFor;
using AltEnvironment::DemoToMap;
using AltEnvironment::FloorRaster;
using AltEnvironment::KeepLayer;
using AltEnvironment::NormalizeYaw;
using AltEnvironment::ShadeFloor;
using AltEnvironment::Vec3;

constexpr double kAlignCell = 16.0;
constexpr int kPreviewMax = 420;
constexpr double kPreviewMinCell = 12.0;

std::string Lower(std::string s) {
	for (char& c : s) c = char(tolower((unsigned char)c));
	return s;
}

std::string StripMapPrefix(const std::string& map) {
	std::string s = Lower(map);
	const size_t u = s.find('_');
	if (u != std::string::npos && u <= 3) s = s.substr(u + 1);
	return s;
}

std::string PrettyMapTitle(const std::string& map) {
	std::string s = StripMapPrefix(map);
	bool up = true;
	for (char& c : s) {
		if (c == '_') { c = ' '; up = true; continue; }
		if (up) c = char(toupper((unsigned char)c));
		up = false;
	}
	return s;
}

std::wstring FindCsgoPortHelper() {
	if (const wchar_t* env = _wgetenv(L"MIRV_FILMMAKER_CSGOPORT")) {
		if (*env && fs::exists(env)) return env;
	}
	HMODULE self = nullptr;
	if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			reinterpret_cast<LPCWSTR>(&FindCsgoPortHelper), &self) && self) {
		wchar_t buf[MAX_PATH] = {};
		if (GetModuleFileNameW(self, buf, MAX_PATH) > 0) {
			fs::path dir = fs::path(buf).parent_path();
			fs::path cand = dir / L"FilmmakerDemoCsgoPort" / L"FilmmakerDemoCsgoPort.exe";
			if (fs::exists(cand)) return cand.wstring();
			cand = dir / L"FilmmakerDemoCsgoPort.exe";
			if (fs::exists(cand)) return cand.wstring();
		}
	}
	return {};
}

std::wstring QuoteArg(const std::wstring& s) {
	std::wstring out = L"\"";
	for (wchar_t c : s) {
		if (c == L'"') out += L"\\\"";
		else out += c;
	}
	out += L"\"";
	return out;
}

bool RunHelperProcess(const std::wstring& exe, const std::wstring& args, std::string& outStdout, DWORD& outExitCode) {
	outStdout.clear();
	outExitCode = 1;

	SECURITY_ATTRIBUTES sa{};
	sa.nLength = sizeof(sa);
	sa.bInheritHandle = TRUE;

	HANDLE rd = nullptr, wr = nullptr;
	if (!CreatePipe(&rd, &wr, &sa, 0)) return false;
	SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

	STARTUPINFOW si{};
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
	si.wShowWindow = SW_HIDE;
	si.hStdOutput = wr;
	si.hStdError = wr;
	si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

	PROCESS_INFORMATION pi{};
	std::wstring cmdLine = QuoteArg(exe) + L" " + args;
	std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
	cmdBuf.push_back(L'\0');

	BOOL ok = CreateProcessW(exe.c_str(), cmdBuf.data(), nullptr, nullptr, TRUE,
		CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, nullptr, nullptr, &si, &pi);
	CloseHandle(wr);
	if (!ok) {
		CloseHandle(rd);
		return false;
	}

	char chunk[4096];
	DWORD got = 0;
	while (ReadFile(rd, chunk, sizeof(chunk), &got, nullptr) && got > 0) {
		outStdout.append(chunk, got);
	}
	CloseHandle(rd);
	WaitForSingleObject(pi.hProcess, INFINITE);
	GetExitCodeProcess(pi.hProcess, &outExitCode);
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return true;
}

struct TargetMapOption {
	std::string map;
	std::string title;
	std::string addon; // empty for official CS2 maps
	bool workshop = false;
	bool recommended = false; // matches original CS:GO map name
};

fs::path WorkshopItemVpk(const fs::path& itemDir) {
	std::error_code ec;
	for (const auto& e : fs::directory_iterator(itemDir, ec)) {
		if (!e.is_regular_file(ec)) continue;
		std::string name = Lower(e.path().filename().u8string());
		if (name.size() > 4 && name.compare(name.size() - 4, 4, ".vpk") == 0)
			return e.path();
	}
	return {};
}

std::string WorkshopItemTitle(const fs::path& itemDir) {
	std::ifstream f(itemDir / "publish_data.txt");
	if (!f.is_open()) return {};
	std::string line;
	while (std::getline(f, line)) {
		size_t k = line.find("\"title\"");
		if (k == std::string::npos) continue;
		size_t q1 = line.find('"', k + 7);
		if (q1 == std::string::npos) continue;
		size_t q2 = line.find('"', q1 + 1);
		if (q2 == std::string::npos) continue;
		return line.substr(q1 + 1, q2 - q1 - 1);
	}
	return {};
}

std::vector<TargetMapOption> ScanTargetMaps(const std::string& csgoMap) {
	std::vector<TargetMapOption> out;
	const fs::path root = MapData::ResolveCs2Root();
	if (root.empty()) return out;

	const std::string core = StripMapPrefix(csgoMap);
	auto isMatch = [&](const std::string& map, const std::string& title) {
		if (core.size() < 3) return false;
		const std::string lm = Lower(map);
		const std::string lt = Lower(title);
		return lm.find(core) != std::string::npos || lt.find(core) != std::string::npos;
	};

	std::error_code ec;
	// Workshop items first (preferred for classic CS:GO map ports like de_cache_d!)
	std::vector<TargetMapOption> workshop;
	const fs::path wsRoot = root.parent_path().parent_path() / "workshop" / "content" / "730";
	for (const auto& item : fs::directory_iterator(wsRoot, ec)) {
		if (!item.is_directory(ec)) continue;
		const fs::path pkg = WorkshopItemVpk(item.path());
		if (pkg.empty()) continue;
		try {
			MapData::Vpk vpk(pkg);
			const std::string id = item.path().filename().u8string();
			const std::string title = WorkshopItemTitle(item.path());
			for (const std::string& entry : vpk.ListAll()) {
				if (entry.rfind("maps/", 0) != 0 || entry.size() < 10 || entry.compare(entry.size() - 4, 4, ".vpk") != 0)
					continue;
				const std::string map = entry.substr(5, entry.size() - 9);
				if (map.find('/') != std::string::npos || !MapData::ValidMapName(map)) continue;
				if (vpk.Size(entry) < (1u << 20)) continue;
				const std::string disp = title.empty() ? PrettyMapTitle(map) : title;
				workshop.push_back({ map, disp, id, true, isMatch(map, disp) });
			}
		} catch (...) {}
	}

	// Official CS2 maps
	std::vector<TargetMapOption> official;
	for (const auto& e : fs::directory_iterator(root / "game" / "csgo" / "maps", ec)) {
		if (!e.is_regular_file(ec)) continue;
		const std::string file = Lower(e.path().filename().u8string());
		if (file.size() < 5 || file.compare(file.size() - 4, 4, ".vpk") != 0) continue;
		const std::string map = file.substr(0, file.size() - 4);
		auto ends = [&](const char* s) { const size_t n = strlen(s); return map.size() > n && map.compare(map.size() - n, n, s) == 0; };
		if (ends("_vanity") || map.rfind("workshop_preview_", 0) == 0 || map.rfind("lobby_", 0) == 0 ||
			map == "graphics_settings" || !MapData::ValidMapName(map))
			continue;
		const std::string disp = PrettyMapTitle(map);
		official.push_back({ map, disp, "", false, isMatch(map, disp) });
	}

	auto cmp = [](const TargetMapOption& a, const TargetMapOption& b) {
		if (a.recommended != b.recommended) return a.recommended > b.recommended;
		if (a.workshop != b.workshop) return a.workshop > b.workshop;
		return Lower(a.title) < Lower(b.title);
	};
	std::sort(workshop.begin(), workshop.end(), cmp);
	std::sort(official.begin(), official.end(), cmp);

	out.reserve(workshop.size() + official.size());
	for (auto& m : workshop) if (m.recommended) out.push_back(m);
	for (auto& m : official) if (m.recommended) out.push_back(m);
	for (auto& m : workshop) if (!m.recommended) out.push_back(m);
	for (auto& m : official) if (!m.recommended) out.push_back(m);
	return out;
}

// Synthesizes a FloorRaster from CS:GO walked feet so AltEnvironment::AutoAlign can match
// a CS:GO demo against any CS2 map without needing the original Source 1 .bsp!
FloorRaster BuildFeetRaster(const std::vector<Vec3>& feet, double cell) {
	FloorRaster r;
	if (feet.empty() || !(cell > 0)) return r;
	double lx = 1e18, ly = 1e18, hx = -1e18, hy = -1e18;
	float lz = 1e9f, hz = -1e9f;
	for (const auto& p : feet) {
		lx = std::min(lx, p.x); hx = std::max(hx, p.x);
		ly = std::min(ly, p.y); hy = std::max(hy, p.y);
		lz = std::min(lz, float(p.z)); hz = std::max(hz, float(p.z));
	}
	const double pad = cell * 2.0;
	r.cell = cell;
	r.minX = std::floor((lx - pad) / cell) * cell;
	r.minY = std::floor((ly - pad) / cell) * cell;
	r.width = std::max(1, int(std::ceil((hx + pad - r.minX) / cell)));
	r.height = std::max(1, int(std::ceil((hy + pad - r.minY) / cell)));
	if (r.width > 1024 || r.height > 1024) return FloorRaster{};
	r.top.assign(size_t(r.width) * size_t(r.height), NAN);
	r.layers.assign(size_t(r.width) * size_t(r.height) * FloorRaster::kLayers, NAN);
	r.lowZ = lz;
	r.highZ = hz;
	for (const auto& p : feet) {
		const int cx = r.CellX(p.x);
		const int cy = r.CellY(p.y);
		// Stamp 3x3 cells (~48 units) around each foot position for robust floor correlation
		for (int dy = -1; dy <= 1; ++dy) {
			for (int dx = -1; dx <= 1; ++dx) {
				const int i = cx + dx, j = cy + dy;
				if (!r.Inside(i, j)) continue;
				const size_t idx = size_t(j) * size_t(r.width) + size_t(i);
				KeepLayer(r.layers.data() + idx * FloorRaster::kLayers, float(p.z));
				r.top[idx] = r.layers[idx * FloorRaster::kLayers];
			}
		}
	}
	return r;
}

struct TargetPicture {
	std::string map;
	std::string addon;
	FloorRaster align;
	FloorRaster view;
	std::string error;
};

std::shared_ptr<TargetPicture> BuildTargetPicture(const std::string& map, const std::string& addon, const std::atomic<bool>* stop) {
	auto pic = std::make_shared<TargetPicture>();
	pic->map = map;
	pic->addon = addon;
	Environment::OcclusionMesh mesh;
	if (!Environment::ReadMapCollision(map, Environment::MapDataFolder(), mesh, pic->error, stop, {}, addon)) {
		return pic;
	}
	const float* xyz = reinterpret_cast<const float*>(mesh.positions.data());
	pic->align = BuildFloorRaster(xyz, mesh.positions.size(), mesh.indices.data(), mesh.indices.size(), kAlignCell);
	const double extent = std::max(double(mesh.high.x - mesh.low.x), double(mesh.high.y - mesh.low.y));
	pic->view = BuildFloorRaster(xyz, mesh.positions.size(), mesh.indices.data(), mesh.indices.size(),
		CellFor(extent, kPreviewMax, kPreviewMinCell));
	if (!pic->align.Valid() || !pic->view.Valid())
		pic->error = "Target map has no walkable floor geometry.";
	return pic;
}

// Renders a single compact composite PNG: target map floor + CS:GO walked player paths
// colored green (on floor), yellow (above/below floor), or red (outside map).
std::string RenderCompositePreviewPng(const TargetPicture& pic, const std::vector<Vec3>& feet, const Alignment& a,
		int& outOnFloor, int& outTotal) {
	outOnFloor = 0;
	outTotal = 0;
	if (!pic.view.Valid()) return {};
	auto px = ShadeFloor(pic.view, { 34, 40, 48, 255 }, { 155, 165, 178, 255 }, { 220, 228, 236, 255 });
	const int w = pic.view.width, h = pic.view.height;
	const size_t step = feet.size() > 8000 ? feet.size() / 8000 : 1;
	for (size_t k = 0; k < feet.size(); k += step) {
		const Vec3 q = DemoToMap(a, feet[k]);
		const int i = pic.view.CellX(q.x);
		const int j = pic.view.CellY(q.y);
		const bool onFloor = pic.align.Valid() && pic.align.FloorNearAt(q.x, q.y, q.z, 96.0, 96.0);
		const bool inside = pic.view.Inside(i, j);
		outTotal++;
		if (onFloor) outOnFloor++;
		if (!inside) continue;
		const uint8_t cr = onFloor ? 74 : (pic.view.Floor(i, j) ? 245 : 239);
		const uint8_t cg = onFloor ? 222 : (pic.view.Floor(i, j) ? 184 : 68);
		const uint8_t cb = onFloor ? 128 : (pic.view.Floor(i, j) ? 64 : 68);
		// Flip Y so north (+Y) is top of image (matching AltEnvironment ShadeFloor)
		const int py = h - 1 - j;
		for (int dy = -1; dy <= 1; ++dy) {
			for (int dx = -1; dx <= 1; ++dx) {
				const int xx = i + dx, yy = py + dy;
				if (xx < 0 || xx >= w || yy < 0 || yy >= h) continue;
				uint8_t* dst = px.data() + (size_t(yy) * size_t(w) + size_t(xx)) * 4;
				dst[0] = uint8_t((int(dst[0]) * 3 + int(cr) * 7) / 10);
				dst[1] = uint8_t((int(dst[1]) * 3 + int(cg) * 7) / 10);
				dst[2] = uint8_t((int(dst[2]) * 3 + int(cb) * 7) / 10);
				dst[3] = 255;
			}
		}
	}
	return EncodePngRgba(w, h, px.data());
}

std::mutex g_imgMx;
std::string g_previewPng;
std::atomic<unsigned> g_imgVer{ 0 };

void PublishPreviewPng(std::string png) {
	{
		std::lock_guard<std::mutex> lock(g_imgMx);
		g_previewPng = std::move(png);
	}
	++g_imgVer;
	static std::once_flag once;
	std::call_once(once, [] {
		LocalImageServer::Register("csgoport", [](const std::string& name, std::string& body, std::string& type) {
			if (name != "preview.png") return false;
			std::lock_guard<std::mutex> lock(g_imgMx);
			if (g_previewPng.empty()) return false;
			body = g_previewPng;
			type = "image/png";
			return true;
		});
	});
}

struct ProbeResult {
	bool ok = false;
	std::string error;
	std::vector<Vec3> feet;
	FloorRaster raster;
};

ProbeResult RunProbeJob(const std::wstring& demoPath) {
	ProbeResult r;
	const std::wstring exe = FindCsgoPortHelper();
	if (exe.empty()) {
		r.error = "FilmmakerDemoCsgoPort.exe not found";
		return r;
	}
	const std::wstring projDir = DemoProjectStore_EnsureProjectDirectory(ProjectGame::Cs2, demoPath);
	const fs::path probeFile = fs::path(projDir) / L"csgo_probe.json";
	std::error_code ec;
	bool needRun = true;
	if (fs::exists(probeFile, ec) && fs::file_size(probeFile, ec) > 64) {
		const auto srcTime = fs::last_write_time(demoPath, ec);
		const auto dstTime = fs::last_write_time(probeFile, ec);
		if (!ec && dstTime >= srcTime) needRun = false;
	}
	if (needRun) {
		std::wstring args = L"-in " + QuoteArg(demoPath) + L" -probe-paths " + QuoteArg(probeFile.wstring()) + L" -json";
		std::string stdoutStr;
		DWORD exitCode = 1;
		if (!RunHelperProcess(exe, args, stdoutStr, exitCode) || exitCode != 0) {
			r.error = "Failed to scan CS:GO demo paths";
			return r;
		}
	}
	std::ifstream f(probeFile);
	if (!f.is_open()) {
		r.error = "Unable to read CS:GO probe cache";
		return r;
	}
	std::stringstream ss;
	ss << f.rdbuf();
	JsonValue root;
	if (!JsonParse(ss.str(), root)) {
		r.error = "Corrupt CS:GO probe JSON";
		return r;
	}
	if (const JsonValue* arr = root.Find("feet"); arr && arr->type == JsonValue::Type::Array) {
		r.feet.reserve(arr->arr.size());
		for (const auto& pt : arr->arr) {
			if (pt.type == JsonValue::Type::Array && pt.arr.size() >= 3) {
				r.feet.push_back({ pt.arr[0].AsNumber(), pt.arr[1].AsNumber(), pt.arr[2].AsNumber() });
			}
		}
	}
	r.raster = BuildFeetRaster(r.feet, kAlignCell);
	r.ok = !r.feet.empty();
	if (!r.ok) r.error = "No player positions found in CS:GO demo";
	return r;
}

struct ConvertResult {
	bool ok = false;
	std::wstring original;
	std::wstring ported;
	std::string error;
};

std::string BuildMapSceneConfig(MapData::MapSources& sources) {
	const auto entities = MapData::ReadMapEntities(*sources.package);
	const auto skybox = MapData::FindSkyboxWorld(entities);
	const auto writeVector = [](const std::array<float, 3>& values) {
		return "[" + MapData::JsonNumber(values[0]) + "," + MapData::JsonNumber(values[1]) + "," + MapData::JsonNumber(values[2]) + "]";
	};
	const auto writeColor = [&](const std::array<float, 3>& values) {
		return writeVector({
			static_cast<float>(std::lround(std::clamp(values[0], 0.0f, 255.0f))),
			static_cast<float>(std::lround(std::clamp(values[1], 0.0f, 255.0f))),
			static_cast<float>(std::lround(std::clamp(values[2], 0.0f, 255.0f)))
		});
	};
	std::ostringstream json;
	json << "{\"World\":\"" << MapData::JsonEscape(skybox) << "\"";
	const auto writeSurface = [&](const char* key, const std::vector<MapData::MapEntity>& group) {
		for (const auto& entity : group) {
			if (entity.String("classname") != "env_sky" || entity.Integer("startdisabled", 0)) continue;
			const auto material = entity.String("skyname");
			if (material.empty()) continue;
			json << ",\"" << key << "\":{\"Material\":\"" << MapData::JsonEscape(material) << "\""
				<< ",\"Brightness\":" << MapData::JsonNumber(entity.Float("brightnessscale", 1.0f))
				<< ",\"Tint\":" << writeColor(entity.Vector("tint_color", {255, 255, 255}))
				<< ",\"Origin\":" << writeVector(entity.Vector("origin")) << "}";
			break;
		}
	};
	writeSurface("Surface", entities);
	if (!skybox.empty()) {
		const auto package = MapData::OpenReferencedPackage(sources, skybox + ".vpk");
		if (!package) throw MapData::MapDataError("Missing authored skybox package: " + skybox);
		const auto skyEntities = MapData::ReadMapEntities(*package);
		writeSurface("SkyboxSurface", skyEntities);
		for (const auto& camera : skyEntities) {
			if (camera.String("classname") != "sky_camera") continue;
			json << ",\"Camera\":{\"Origin\":" << writeVector(camera.Vector("origin"))
				<< ",\"Scale\":" << camera.Integer("scale", 16)
				<< ",\"FogEnabled\":" << (camera.Integer("fogenable", 0) ? "true" : "false")
				<< ",\"FogColor\":" << writeColor(camera.Vector("fogcolor", {255, 255, 255}))
				<< ",\"FogEnd\":" << MapData::JsonNumber(camera.Float("fogend", 0.0f))
				<< ",\"FogDensity\":" << MapData::JsonNumber(camera.Float("fogmaxdensity", 1.0f)) << "}";
			break;
		}
	}
	json << ",\"Brushes\":[";
	bool firstBrush = true;
	for (const auto& entity : entities) {
		if (entity.String("classname") != "func_brush" || entity.Integer("startdisabled", 0)) continue;
		if (fs::path(entity.resource).filename() != "default_ents.vents_c") continue;
		const auto model = entity.String("model");
		const auto renderMode = entity.Integer("rendermode", 0);
		if (fs::path(model).extension() != ".vmdl" || renderMode == 10) continue;
		if (!firstBrush) json << ',';
		firstBrush = false;
		json << "{\"Model\":\"" << MapData::JsonEscape(model) << "\""
			<< ",\"Origin\":" << writeVector(entity.Vector("origin"))
			<< ",\"Angles\":" << writeVector(entity.Vector("angles"))
			<< ",\"Color\":" << writeColor(entity.Vector("rendercolor", {255, 255, 255}))
			<< ",\"Alpha\":" << std::clamp(entity.Integer("renderamt", 255), 0, 255)
			<< ",\"RenderMode\":" << std::max(0, renderMode) << '}';
	}
	json << ']';
	json << "}";
	return json.str();
}

ConvertResult RunConvertJob(std::wstring original, std::string map, std::string addon, Alignment align) {
	ConvertResult r;
	r.original = original;
	const std::wstring exe = FindCsgoPortHelper();
	if (exe.empty()) {
		r.error = "FilmmakerDemoCsgoPort.exe not found";
		return r;
	}
	const std::wstring projDir = DemoProjectStore_EnsureProjectDirectory(ProjectGame::Cs2, original);
	std::error_code ec;
	auto smokePath = fs::path(original);
	const auto smokeSuffix = "." + map + (addon.empty() ? "" : "." + addon) + ".native-smoke.dem";
	smokePath.replace_extension(Utf8ToWide(smokeSuffix));
	const bool hasSmokeCapture = fs::is_regular_file(smokePath, ec);

	char tag[160];
	snprintf(tag, sizeof(tag), "csgo_port_%s_%s_%d_%d_%d_%d%s.dem",
		map.c_str(), addon.empty() ? "official" : addon.c_str(),
		int(std::lround(align.x)), int(std::lround(align.y)), int(std::lround(align.z)), int(std::lround(align.yaw)),
		hasSmokeCapture ? "_smoke" : "");
	const fs::path outPath = fs::path(projDir) / Utf8ToWide(tag);

	if (fs::exists(outPath, ec) && fs::file_size(outPath, ec) > 65536) {
		const auto srcTime = fs::last_write_time(original, ec);
		const auto dstTime = !ec ? fs::last_write_time(outPath, ec) : fs::file_time_type::min();
		const auto helperTime = !ec ? fs::last_write_time(exe, ec) : fs::file_time_type::max();
		const auto smokeTime = !ec && hasSmokeCapture ? fs::last_write_time(smokePath, ec) : fs::file_time_type::min();
		if (!ec && dstTime >= srcTime && dstTime >= helperTime && dstTime >= smokeTime) {
			r.ok = true;
			r.ported = outPath.wstring();
			return r;
		}
	}

	const fs::path cs2Root = MapData::ResolveCs2Root();
	auto scenePath = outPath;
	scenePath.replace_extension(L".map-scene.json");
	auto collisionPath = outPath;
	collisionPath.replace_extension(L".map-collision");
	bool hasCollision = false;
	try {
		auto sources = MapData::OpenMapSources(cs2Root, map, addon);
		const auto sceneConfig = BuildMapSceneConfig(sources);
		std::ofstream scene(scenePath, std::ios::binary | std::ios::trunc);
		scene << sceneConfig;
		scene.close();
		if (!scene) throw MapData::MapDataError("Could not write target map metadata");
		try {
			const auto raw = MapData::SerializeOcclusion(MapData::BuildOcclusionMesh(*sources.package, map));
			std::ofstream collision(collisionPath, std::ios::binary | std::ios::trunc);
			collision.write(reinterpret_cast<const char*>(raw.data()), raw.size());
			collision.close();
			hasCollision = static_cast<bool>(collision);
		} catch (const std::exception& e) {
			MvmDebugLog_LinefAlways("csgoport", "no map collision for blood decals: %s", e.what());
		}
	} catch (const std::exception& e) {
		r.error = e.what();
		return r;
	}

	std::wostringstream args;
	args << L"-in " << QuoteArg(original)
		 << L" -out " << QuoteArg(outPath.wstring())
		 << L" -map " << QuoteArg(Utf8ToWide(map))
		 << L" -json";
	if (!addon.empty()) args << L" -addon " << QuoteArg(Utf8ToWide(addon));
	args << L" -map-scene-file " << QuoteArg(scenePath.wstring());
	if (hasCollision) args << L" -map-collision " << QuoteArg(collisionPath.wstring());
	if (hasSmokeCapture) args << L" -native-smoke-demo " << QuoteArg(smokePath.wstring());
	if (!cs2Root.empty()) args << L" -cs2-dir " << QuoteArg(cs2Root.wstring());
	char num[128];
	snprintf(num, sizeof(num), " -ox %.2f -oy %.2f -oz %.2f -oyaw %.2f", align.x, align.y, align.z, align.yaw);
	args << Utf8ToWide(num);

	std::string stdoutStr;
	DWORD exitCode = 1;
	const bool helperRan = RunHelperProcess(exe, args.str(), stdoutStr, exitCode);
	fs::remove(collisionPath, ec);
	if (!helperRan || exitCode != 0 || !fs::exists(outPath, ec)) {
		r.error = stdoutStr.empty() ? "CS:GO demo conversion failed" : stdoutStr.substr(0, 200);
		return r;
	}
	r.ok = true;
	r.ported = outPath.wstring();
	return r;
}

struct State {
	bool open = false;
	std::wstring demoPath;
	std::string fileName;
	std::string csgoMap;
	int durationSeconds = 0;

	std::vector<TargetMapOption> maps;
	bool mapsScanned = false;
	bool hasMatchingPort = false;
	int selectedIndex = -1;

	Alignment align;
	int fitPercent = -1; // -1 = not measured yet
	bool autoAligned = false;

	std::string status = "Ready";
	std::string error;
	bool probing = false;
	bool loadingMap = false;
	bool aligning = false;
	bool converting = false;

	std::vector<Vec3> feet;
	FloorRaster feetRaster;
	std::shared_ptr<TargetPicture> targetPic;
	std::atomic<bool> cancelPic{ false };

	std::future<std::vector<TargetMapOption>> mapsJob;
	std::future<ProbeResult> probeJob;
	std::future<std::shared_ptr<TargetPicture>> picJob;
	std::future<AutoAlignResult> alignJob;
	std::future<ConvertResult> convertJob;

	std::atomic<uint64_t> version{ 1 };
};

State& S() {
	static State s;
	return s;
}

void Bump() {
	S().version.fetch_add(1, std::memory_order_relaxed);
}

void RefreshPreviewLocked() {
	auto& s = S();
	if (!s.targetPic || !s.targetPic->view.Valid()) return;
	int onFloor = 0, total = 0;
	std::string png = RenderCompositePreviewPng(*s.targetPic, s.feet, s.align, onFloor, total);
	if (!png.empty()) PublishPreviewPng(std::move(png));
	if (total > 0) s.fitPercent = int(std::lround(100.0 * double(onFloor) / double(total)));
	else s.fitPercent = -1;
}

void StartTargetPicture(int idx) {
	auto& s = S();
	if (idx < 0 || idx >= int(s.maps.size())) return;
	s.selectedIndex = idx;
	s.align = Alignment{};
	s.fitPercent = -1;
	s.autoAligned = false;
	s.error.clear();
	s.targetPic.reset();
	s.loadingMap = true;
	s.status = "Loading map floor...";
	s.cancelPic.store(false);
	const std::string map = s.maps[idx].map;
	const std::string addon = s.maps[idx].addon;
	s.picJob = std::async(std::launch::async, [map, addon, &stop = s.cancelPic]() {
		return BuildTargetPicture(map, addon, &stop);
	});
	Bump();
}

void StartAutoAlign() {
	auto& s = S();
	if (s.aligning || !s.targetPic || !s.targetPic->align.Valid() || !s.feetRaster.Valid()) return;
	s.aligning = true;
	s.error.clear();
	s.status = "Running Auto Map Alignment...";
	FloorRaster demoR = s.feetRaster;
	FloorRaster targetR = s.targetPic->align;
	std::vector<Vec3> feet = s.feet;
	s.alignJob = std::async(std::launch::async, [demoR = std::move(demoR), targetR = std::move(targetR), feet = std::move(feet)]() {
		AutoAlignOptions opts;
		opts.minAccept = 0.25;
		return AutoAlign(demoR, targetR, feet, opts);
	});
	Bump();
}

template <class T> bool Ready(const std::future<T>& f) {
	return f.valid() && f.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
}

} // namespace

void DemoCsgoPort_Open(const std::wstring& demoPath) {
	auto& s = S();
	DemoHeaderInfo hdr = ReadDemoHeader(demoPath);
	s.open = true;
	s.demoPath = demoPath;
	s.fileName = WideToUtf8(fs::path(demoPath).filename().wstring());
	s.csgoMap = hdr.map.empty() ? "unknown" : hdr.map;
	s.durationSeconds = hdr.durationSeconds;
	s.maps.clear();
	s.mapsScanned = false;
	s.hasMatchingPort = false;
	s.selectedIndex = -1;
	s.align = Alignment{};
	s.fitPercent = -1;
	s.autoAligned = false;
	s.error.clear();
	s.feet.clear();
	s.feetRaster = FloorRaster{};
	s.targetPic.reset();
	s.probing = true;
	s.loadingMap = false;
	s.aligning = false;
	s.converting = false;
	s.status = "Scanning installed maps & CS:GO player paths...";

	const std::string csgoMap = s.csgoMap;
	s.mapsJob = std::async(std::launch::async, [csgoMap]() { return ScanTargetMaps(csgoMap); });
	s.probeJob = std::async(std::launch::async, [demoPath]() { return RunProbeJob(demoPath); });
	Bump();
	MvmDebugLog_LinefAlways("csgoport", "opened modal for %s (map=%s)", s.fileName.c_str(), s.csgoMap.c_str());
}

void DemoCsgoPort_Close() {
	auto& s = S();
	if (!s.open) return;
	s.open = false;
	s.cancelPic.store(true);
	Bump();
}

bool DemoCsgoPort_IsOpen() {
	return S().open;
}

uint64_t DemoCsgoPort_Version() {
	return S().version.load(std::memory_order_relaxed);
}

std::string DemoCsgoPort_BuildJson() {
	const auto& s = S();
	JsonBuilder j;
	j.BeginObject();
	j.BoolField("open", s.open);
	j.StringField("fileName", s.fileName);
	j.StringField("csgoMap", s.csgoMap);
	j.IntField("duration", s.durationSeconds);
	j.BoolField("mapsScanned", s.mapsScanned);
	j.BoolField("hasMatchingPort", s.hasMatchingPort);
	j.IntField("selectedIndex", s.selectedIndex);
	j.BoolField("probing", s.probing);
	j.BoolField("loadingMap", s.loadingMap);
	j.BoolField("aligning", s.aligning);
	j.BoolField("converting", s.converting);
	j.BoolField("autoAligned", s.autoAligned);
	j.IntField("fitPercent", s.fitPercent);
	j.StringField("status", s.status);
	j.StringField("error", s.error);
	j.DoubleField("ox", s.align.x);
	j.DoubleField("oy", s.align.y);
	j.DoubleField("oz", s.align.z);
	j.DoubleField("oyaw", s.align.yaw);
	const unsigned iv = g_imgVer.load();
	if (iv > 0) {
		const std::string base = LocalImageServer::Url("csgoport");
		j.StringField("previewUrl", base.empty() ? "" : (base + "/preview.png?v=" + std::to_string(iv)));
	} else {
		j.StringField("previewUrl", "");
	}
	j.Key("maps");
	j.BeginArray();
	for (size_t i = 0; i < s.maps.size(); ++i) {
		const auto& m = s.maps[i];
		j.BeginObject();
		j.IntField("index", int64_t(i));
		j.StringField("map", m.map);
		j.StringField("title", m.title);
		j.StringField("addon", m.addon);
		j.BoolField("workshop", m.workshop);
		j.BoolField("recommended", m.recommended);
		j.EndObject();
	}
	j.EndArray();
	j.EndObject();
	return j.Str();
}

bool DemoCsgoPort_HandleCommand(const std::string& line) {
	if (line.rfind("csgoport ", 0) != 0 && line != "csgoport") return false;
	auto& s = S();
	const std::string arg = line.size() > 9 ? line.substr(9) : "";
	if (arg == "close" || arg == "cancel") {
		DemoCsgoPort_Close();
		return true;
	}
	if (arg.rfind("pick ", 0) == 0) {
		int idx = std::atoi(arg.c_str() + 5);
		if (idx >= 0 && idx < int(s.maps.size()) && !s.converting) {
			StartTargetPicture(idx);
		}
		return true;
	}
	if (arg == "align") {
		StartAutoAlign();
		return true;
	}
	if (arg == "reset") {
		s.align = Alignment{};
		s.autoAligned = false;
		RefreshPreviewLocked();
		s.status = "Alignment reset to 0, 0, 0.";
		Bump();
		return true;
	}
	if (arg.rfind("nudge ", 0) == 0) {
		double dx = 0, dy = 0, dz = 0, dyaw = 0;
		if (sscanf(arg.c_str() + 6, "%lf %lf %lf %lf", &dx, &dy, &dz, &dyaw) >= 1) {
			s.align.x += dx;
			s.align.y += dy;
			s.align.z += dz;
			s.align.yaw = NormalizeYaw(s.align.yaw + dyaw);
			RefreshPreviewLocked();
			Bump();
		}
		return true;
	}
	if (arg == "launch") {
		if (s.converting || s.selectedIndex < 0 || s.selectedIndex >= int(s.maps.size())) return true;
		s.converting = true;
		s.error.clear();
		s.status = "Converting CS:GO demo to CS2...";
		const auto& m = s.maps[s.selectedIndex];
		s.convertJob = std::async(std::launch::async, [orig = s.demoPath, map = m.map, addon = m.addon, al = s.align]() {
			return RunConvertJob(orig, map, addon, al);
		});
		Bump();
		return true;
	}
	return true;
}

void DemoCsgoPort_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* /*cmd*/) {
	if (argc < 3) {
		advancedfx::Message("Usage: mirv_filmmaker csgoport <open <path> | pick <idx> | align | reset | launch | close>\n");
		return;
	}
	std::string sub = args->ArgV(2);
	if (0 == _stricmp(sub.c_str(), "open") && argc >= 4) {
		DemoCsgoPort_Open(Utf8ToWide(args->ArgV(3)));
		return;
	}
	std::string line = "csgoport " + sub;
	for (int i = 3; i < argc; ++i) {
		line += " ";
		line += args->ArgV(i);
	}
	DemoCsgoPort_HandleCommand(line);
}

void DemoCsgoPort_Tick() {
	auto& s = S();
	if (Ready(s.mapsJob)) {
		s.maps = s.mapsJob.get();
		s.mapsScanned = true;
		s.hasMatchingPort = std::any_of(s.maps.begin(), s.maps.end(), [](const TargetMapOption& m) {
			return m.workshop && m.recommended;
		});
		if (!s.maps.empty() && s.selectedIndex < 0) {
			StartTargetPicture(0);
		} else {
			if (!s.probing) s.status = "Ready";
			Bump();
		}
	}
	if (Ready(s.probeJob)) {
		ProbeResult pr = s.probeJob.get();
		s.probing = false;
		if (pr.ok) {
			s.feet = std::move(pr.feet);
			s.feetRaster = std::move(pr.raster);
			RefreshPreviewLocked();
			if (s.targetPic && s.targetPic->align.Valid() && !s.autoAligned) {
				StartAutoAlign();
			} else {
				s.status = "Ready";
				Bump();
			}
		} else {
			s.error = pr.error;
			s.status = "Path probe failed (you can still port with 0 offset).";
			Bump();
		}
	}
	if (Ready(s.picJob)) {
		s.targetPic = s.picJob.get();
		s.loadingMap = false;
		if (s.targetPic && s.targetPic->error.empty()) {
			RefreshPreviewLocked();
			if (s.feetRaster.Valid()) {
				StartAutoAlign();
			} else {
				s.status = s.probing ? "Scanning CS:GO player paths..." : "Ready";
				Bump();
			}
		} else {
			s.error = s.targetPic ? s.targetPic->error : "Failed to load map geometry";
			s.status = "Map preview unavailable (you can still port).";
			Bump();
		}
	}
	if (Ready(s.alignJob)) {
		AutoAlignResult ar = s.alignJob.get();
		s.aligning = false;
		s.autoAligned = true;
		if (ar.ok) {
			s.align = ar.alignment;
			RefreshPreviewLocked();
			s.status = ar.identity
				? "Auto Align: coordinates already match!"
				: "Auto Align matched target map geometry.";
		} else {
			RefreshPreviewLocked();
			s.status = "Auto Align: different map layout (adjust or launch as-is).";
		}
		Bump();
	}
	if (Ready(s.convertJob)) {
		ConvertResult cr = s.convertJob.get();
		s.converting = false;
		if (cr.ok) {
			s.open = false;
			s.status = "Ported! Starting playback...";
			Bump();
			MvmDebugLog_LinefAlways("csgoport", "ported %s -> %s", WideToUtf8(cr.original).c_str(), WideToUtf8(cr.ported).c_str());
			PlayResolvedDemo(cr.original, cr.ported);
		} else {
			s.error = cr.error;
			s.status = "Conversion failed.";
			Bump();
		}
	}
}

void DemoCsgoPort_Shutdown() {
	auto& s = S();
	s.open = false;
	s.cancelPic.store(true);
	if (s.mapsJob.valid()) s.mapsJob.wait();
	if (s.probeJob.valid()) s.probeJob.wait();
	if (s.picJob.valid()) s.picJob.wait();
	if (s.alignJob.valid()) s.alignJob.wait();
	if (s.convertJob.valid()) s.convertJob.wait();
}

} // namespace Filmmaker
