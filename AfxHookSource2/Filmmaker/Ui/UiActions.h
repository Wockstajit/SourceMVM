#pragma once

// The write side of the presentation layer. A panel never calls into a feature: it queues the same
// console line the feature already answers to (`mirv_filmmaker camtl select 3`), and the host runs
// the queue on the main thread after the UI frame. So every control is also a scriptable command,
// automation keeps working, and the mockup can log and simulate exactly what the game would get.
//
// Engine-free.

#include <imgui.h>

#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {

// Non-blocking feedback / undoable action receipt (consumed by Shell / CamToastHud).
struct ActionNotice {
	std::string message;
	std::string undoCmd;      // optional console command for 1-click Undo
	bool isError = false;
	float durationSec = 5.0f;
};

class Actions {
public:
	// Queues one console line (printf format). Supports arbitrary length without truncation.
	void Run(const char* fmt, ...) IM_FMTARGS(2);
	// Queues a line as is.
	void RunLine(const std::string& line);

	// Hands the queued lines over and clears the queue.
	std::vector<std::string> Take();
	bool Empty() const { return m_lines.empty(); }

	// Queues a non-blocking user notice / optional Undo receipt.
	void Notify(std::string message, std::string undoCmd = {}, float durationSec = 5.0f, bool isError = false);
	std::vector<ActionNotice> TakeNotices();
	bool HasNotices() const { return !m_notices.empty(); }

private:
	std::vector<std::string> m_lines;
	std::vector<ActionNotice> m_notices;
};

// Engine-free idempotent drag-setter coalescing key (shared by NativeUiHost & tests).
// Returns empty string for action/non-idempotent commands that must never be coalesced.
std::string CoalesceKey(const std::string& line);

} // namespace Ui
} // namespace Filmmaker
