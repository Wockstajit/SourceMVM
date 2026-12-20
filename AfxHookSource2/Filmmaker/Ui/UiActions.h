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

class Actions {
public:
	// Queues one console line (printf format).
	void Run(const char* fmt, ...) IM_FMTARGS(2);
	// Queues a line as is.
	void RunLine(const std::string& line);

	// Hands the queued lines over and clears the queue.
	std::vector<std::string> Take();
	bool Empty() const { return m_lines.empty(); }

private:
	std::vector<std::string> m_lines;
};

} // namespace Ui
} // namespace Filmmaker
