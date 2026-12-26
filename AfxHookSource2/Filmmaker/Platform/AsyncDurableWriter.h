#pragma once

// Coalescing asynchronous durable file writer for preference, organizer, and autosave files.
//
// Preserves full WriteFileAtomic(..., /*durable=*/true) power-fail durability (temp file +
// FlushFileBuffers + MOVEFILE_WRITE_THROUGH) while moving all blocking storage syncs off the
// game's main and render threads. Multiple writes targeting the same path while the worker is busy
// coalesce so only the newest payload hits disk.
//
// Header-only so every hook and the standalone native tests share it without build changes.
// Uses an immortal heap-allocated state struct so a hard DLL unload or a Flush timeout on a wedged
// disk can never destroy synchronization primitives still referenced by the worker thread.

#include "AtomicFile.h"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

namespace Filmmaker {

namespace AsyncDurableWriterDetail {

struct Job {
	std::wstring path;
	std::string bytes;
	bool createParentDirs = true;
	std::function<void(DWORD)> onComplete;
	std::function<bool()> customTask; // false: failed, try again
	uint64_t firstGen = 0; // earliest enqueued generation represented by this pending write
	int failures = 0;      // tries that failed; the next one waits a moment first
};

struct State {
	std::mutex mutex;
	std::condition_variable cvWork;
	std::condition_variable cvDone;
	std::deque<std::wstring> order;
	std::unordered_map<std::wstring, Job> pending;
	bool started = false;
	bool stopping = false;
	bool busy = false;
	uint64_t enqueuedGen = 0;
	uint64_t inFlightFirstGen = 0;
	std::thread worker;

	static constexpr int kMaxRetries = 40;

	bool AllDoneUpToLocked(uint64_t target) const {
		if (busy && inFlightFirstGen <= target) return false;
		for (const auto& kv : pending) {
			if (kv.second.firstGen <= target) return false;
		}
		return true;
	}

	static void WorkerMain(State* self) {
		for (;;) {
			Job job;
			{
				std::unique_lock<std::mutex> lock(self->mutex);
				self->cvWork.wait(lock, [self] {
					return !self->order.empty() || self->stopping;
				});
				if (self->order.empty()) {
					if (self->stopping) return;
					continue;
				}
				std::wstring key = std::move(self->order.front());
				self->order.pop_front();
				auto it = self->pending.find(key);
				if (it == self->pending.end()) continue;
				job = std::move(it->second);
				self->pending.erase(it);
				self->busy = true;
				self->inFlightFirstGen = job.firstGen;
			}

			// The caller already counts this as saved, so a failed write (a virus scanner or backup
			// tool holding the file) goes to the back of the queue and is tried again until it lands
			// or a newer payload replaces it. Other files are written in between.
			if (job.failures) std::this_thread::sleep_for(std::chrono::milliseconds(50));
			DWORD err = ERROR_SUCCESS;
			if (job.customTask) {
				if (!job.customTask()) err = ERROR_WRITE_FAULT;
			} else {
				if (job.createParentDirs) {
					std::error_code ec;
					const std::filesystem::path p(job.path);
					if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
				}
				err = WriteFileAtomic(job.path, job.bytes, /*durable=*/true);
			}
			if (err != ERROR_SUCCESS && job.failures < kMaxRetries) {
				std::lock_guard<std::mutex> lock(self->mutex);
				self->busy = false;
				self->inFlightFirstGen = 0;
				auto newer = self->pending.find(job.path);
				if (newer != self->pending.end()) {
					newer->second.firstGen = job.firstGen;
				} else {
					++job.failures;
					self->order.push_back(job.path);
					std::wstring key = job.path;
					self->pending.emplace(std::move(key), std::move(job));
				}
				continue;
			}
			if (job.onComplete) job.onComplete(err);

			{
				std::lock_guard<std::mutex> lock(self->mutex);
				self->busy = false;
				self->inFlightFirstGen = 0;
			}
			self->cvDone.notify_all();
		}
	}

	void EnsureStartedLocked() {
		if (started) return;
		started = true;
		stopping = false;
		worker = std::thread(WorkerMain, this);
	}
};

inline State& GetState() {
	// Immortal on purpose: matches RenderTargetProbe's lifetime rule so DLL_PROCESS_DETACH or a
	// bounded shutdown timeout can never leave the worker touching destroyed globals.
	static State* s_state = new State();
	return *s_state;
}

} // namespace AsyncDurableWriterDetail

// Enqueues a durable atomic write (FlushFileBuffers + MOVEFILE_WRITE_THROUGH) on the single
// background writer thread. Repeated calls for the same `path` coalesce in-place before dispatch.
inline void AsyncDurableWriter_Enqueue(
	std::wstring path,
	std::string bytes,
	bool createParentDirs = true,
	std::function<void(DWORD)> onComplete = {}) {
	if (path.empty()) return;
	auto& s = AsyncDurableWriterDetail::GetState();
	{
		std::lock_guard<std::mutex> lock(s.mutex);
		s.EnsureStartedLocked();
		const uint64_t gen = ++s.enqueuedGen;
		auto it = s.pending.find(path);
		if (it != s.pending.end()) {
			it->second.bytes = std::move(bytes);
			it->second.createParentDirs = createParentDirs;
			it->second.onComplete = std::move(onComplete);
			it->second.customTask = {};
			// Keep it->second.firstGen so any Flush() waiting on the earlier write still waits.
		} else {
			s.order.push_back(path);
			AsyncDurableWriterDetail::Job job;
			job.path = path;
			job.bytes = std::move(bytes);
			job.createParentDirs = createParentDirs;
			job.onComplete = std::move(onComplete);
			job.firstGen = gen;
			s.pending.emplace(std::move(path), std::move(job));
		}
	}
	s.cvWork.notify_one();
}

// Enqueues a coalesced custom durable persistence task keyed by `key` (e.g., an autosave that
// maintains a `.bak` recovery copy alongside the primary file). A task that returns false is tried
// again like a failed write, until it succeeds, a newer task replaces it, or the tries run out.
inline void AsyncDurableWriter_EnqueueRetry(std::wstring key, std::function<bool()> task) {
	if (key.empty() || !task) return;
	auto& s = AsyncDurableWriterDetail::GetState();
	{
		std::lock_guard<std::mutex> lock(s.mutex);
		s.EnsureStartedLocked();
		const uint64_t gen = ++s.enqueuedGen;
		auto it = s.pending.find(key);
		if (it != s.pending.end()) {
			it->second.bytes.clear();
			it->second.onComplete = {};
			it->second.customTask = std::move(task);
		} else {
			s.order.push_back(key);
			AsyncDurableWriterDetail::Job job;
			job.path = key;
			job.customTask = std::move(task);
			job.firstGen = gen;
			s.pending.emplace(std::move(key), std::move(job));
		}
	}
	s.cvWork.notify_one();
}

// The same for a task that runs once and has no failure to report.
inline void AsyncDurableWriter_EnqueueCustom(std::wstring key, std::function<void()> task) {
	if (!task) return;
	AsyncDurableWriter_EnqueueRetry(std::move(key), [task = std::move(task)] { task(); return true; });
}

// Waits up to `timeoutMs` (default 500 ms) for all queued and in-flight writes to complete.
// Returns true if the queue drained completely within the timeout.
inline bool AsyncDurableWriter_Flush(unsigned timeoutMs = 500) {
	auto& s = AsyncDurableWriterDetail::GetState();
	std::unique_lock<std::mutex> lock(s.mutex);
	if (!s.started) return true;
	const uint64_t target = s.enqueuedGen;
	auto done = [&s, target] { return s.AllDoneUpToLocked(target); };
	if (done()) return true;
	return s.cvDone.wait_for(lock, std::chrono::milliseconds(timeoutMs), done);
}

// Drains queued writes up to `timeoutMs`, stops the worker thread, and joins if it finishes within
// the budget (otherwise leaves the immortal worker detached without blocking process exit).
inline void AsyncDurableWriter_Shutdown(unsigned timeoutMs = 500) {
	auto& s = AsyncDurableWriterDetail::GetState();
	std::thread toJoin;
	bool drained = false;
	{
		std::unique_lock<std::mutex> lock(s.mutex);
		if (!s.started || !s.worker.joinable()) return;
		const uint64_t target = s.enqueuedGen;
		drained = s.cvDone.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&s, target] {
			return s.AllDoneUpToLocked(target);
		});
		if (drained) {
			s.stopping = true;
			toJoin = std::move(s.worker);
		}
	}
	if (drained) {
		s.cvWork.notify_all();
		if (toJoin.joinable()) toJoin.join();
		std::lock_guard<std::mutex> lock(s.mutex);
		s.started = false;
		s.stopping = false;
		if (!s.order.empty()) s.EnsureStartedLocked();
	}
}

} // namespace Filmmaker
