#include "UiActions.h"

#include <cstdarg>
#include <cstdio>

namespace Filmmaker {
namespace Ui {

void Actions::Run(const char* fmt, ...) {
	char buf[1024];
	va_list ap;
	va_start(ap, fmt);
	const int n = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (n > 0) m_lines.emplace_back(buf, (size_t)(n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1));
}

void Actions::RunLine(const std::string& line) {
	if (!line.empty()) m_lines.push_back(line);
}

std::vector<std::string> Actions::Take() {
	std::vector<std::string> out;
	out.swap(m_lines);
	return out;
}

} // namespace Ui
} // namespace Filmmaker
