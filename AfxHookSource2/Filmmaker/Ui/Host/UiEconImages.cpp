#include "UiEconImages.h"

#include "UiRenderDx11.h"

#include "../UiDraw.h"

#include "../../Debug/MvmDebugLog.h"
#include "../../MapData/MapSources.h"
#include "../../MapData/MapTextures.h"

#include <condition_variable>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

namespace Filmmaker {
namespace Ui {

namespace {

// Wide enough for a tile at 2560 x 1440 with the UI at its largest; ~190 KB each at most.
constexpr int kMaxWidth = 240;
constexpr size_t kKeep = 400;
// Ids past the ones other host code registers (UiDraw.h: kTexFirstImage and up).
constexpr uint64_t kFirstId = kTexFirstImage + 0x10000;

struct Entry {
	uint64_t id = 0;
	int w = 0, h = 0;
	bool ready = false, failed = false;
	uint64_t lastUse = 0;
};

// Never freed: the worker may still run while the process exits.
struct State {
	std::mutex mutex;
	std::condition_variable wake;
	std::unordered_map<std::string, Entry> entries;
	std::deque<std::string> queue;
	uint64_t nextId = kFirstId;
	uint64_t clock = 0;
	uint32_t deviceEpoch = 0;
	bool started = false;
};
State& S() {
	static State* s = new State();
	return *s;
}

void Worker() {
	State& s = S();
	std::unique_ptr<MapData::Vpk> pak;
	std::filesystem::path looseRoot;
	bool opened = false;
	for (;;) {
		std::string key;
		uint64_t id = 0;
		{
			std::unique_lock<std::mutex> lk(s.mutex);
			s.wake.wait(lk, [&] { return !s.queue.empty(); });
			// LIFO: decode thumbnails most recently requested (currently scrolled into view) first.
			key = std::move(s.queue.back());
			s.queue.pop_back();
			const auto it = s.entries.find(key);
			if (it == s.entries.end()) continue; // dropped before its turn
			id = it->second.id;
		}
		if (!opened) {
			opened = true;
			try {
				const auto root = MapData::ResolveCs2Root();
				if (!root.empty()) {
					pak = std::make_unique<MapData::Vpk>(MapData::EconPackagePath(root));
					looseRoot = root / "game" / "csgo";
				}
				MvmDebugLog_LinefAlways("nativeui.thumbs", "econ package %s", pak ? "open" : "not found (no CS2 root)");
			} catch (const std::exception& e) {
				MvmDebugLog_LinefAlways("nativeui.thumbs", "econ package failed: %s", e.what());
			}
		}
		const bool agent = key.rfind("agent:", 0) == 0, sky = key.rfind("sky:", 0) == 0;
		MapData::Image img;
		bool ok = false;
		if (pak) {
			try {
				if (sky) {
					// A sky's material and texture: CS2's own in pak01, a custom one loose under game/csgo.
					const auto read = [&](const std::string& path, std::vector<uint8_t>& bytes) {
						if (pak->Read(path, bytes)) return true;
						std::ifstream f(looseRoot / std::filesystem::u8path(path), std::ios::binary);
						if (!f) return false;
						bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
						return !bytes.empty();
					};
					ok = MapData::ReadSkyThumbnail(read, key.substr(4), kMaxWidth, img);
				} else ok = MapData::ReadEconImage(*pak, agent ? key.substr(6) : key, agent, kMaxWidth, img);
			} catch (const std::exception& e) {
				MvmDebugLog_Linef("nativeui.thumbs", "%s: %s", key.c_str(), e.what());
			}
		}
		if (ok) RendererRef().SetImage(id, img.rgba.data(), img.width, img.height);
		std::lock_guard<std::mutex> lk(s.mutex);
		const auto it = s.entries.find(key);
		if (it == s.entries.end() || it->second.id != id) {
			if (ok) RendererRef().SetImage(id, nullptr, 0, 0); // dropped while it was read
			continue;
		}
		it->second.ready = ok;
		it->second.failed = !ok;
		it->second.w = img.width;
		it->second.h = img.height;
	}
}

// Past kKeep, drops the least recently drawn pictures (not the ones still waiting to be read).
void Trim(State& s) {
	while (s.entries.size() > kKeep) {
		auto oldest = s.entries.end();
		for (auto it = s.entries.begin(); it != s.entries.end(); ++it)
			if ((it->second.ready || it->second.failed) && (oldest == s.entries.end() || it->second.lastUse < oldest->second.lastUse)) oldest = it;
		if (oldest == s.entries.end()) return;
		if (oldest->second.ready) RendererRef().SetImage(oldest->second.id, nullptr, 0, 0);
		s.entries.erase(oldest);
	}
}

ImageInfo Request(const char* key) {
	if (!key || !*key || std::strcmp(key, "agent:") == 0) return {}; // an item without a picture
	State& s = S();
	const uint32_t epoch = RendererRef().DeviceEpoch();
	std::lock_guard<std::mutex> lk(s.mutex);
	if (epoch != s.deviceEpoch) {
		// D3D11 device reset cleared GPU SRVs; re-decode visible thumbnails on demand.
		s.deviceEpoch = epoch;
		s.entries.clear();
		s.queue.clear();
	}
	auto it = s.entries.find(key);
	if (it == s.entries.end()) {
		Entry e;
		e.id = s.nextId++;
		e.lastUse = ++s.clock;
		it = s.entries.emplace(key, e).first;
		s.queue.emplace_back(key);
		if (!s.started) {
			s.started = true;
			std::thread(Worker).detach();
		}
		s.wake.notify_one();
		Trim(s);
		return {};
	}
	it->second.lastUse = ++s.clock;
	if (!it->second.ready) return {};
	return { it->second.id, it->second.w, it->second.h };
}

} // namespace

void EconImages_Install() {
	static bool installed = false;
	if (installed) return;
	installed = true;
	SetImageSource(&Request);
}

} // namespace Ui
} // namespace Filmmaker
