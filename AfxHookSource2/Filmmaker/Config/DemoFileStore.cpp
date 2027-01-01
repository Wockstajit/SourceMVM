#include "DemoFileStore.h"
#include "LinePathStore.h"

#include "../../hlaeFolder.h"

namespace Filmmaker {

std::wstring DemoFileStore::FilePath() const {
	std::wstring path = GetHlaeRoamingAppDataFolderW();
	if (!path.empty() && path.back() != L'\\' && path.back() != L'/')
		path += L'\\';
	path += L"filmmaker_demo_files.txt";
	return path;
}

void DemoFileStore::Load() {
	LoadLinePaths(FilePath(), m_files);
}

bool DemoFileStore::Save() const {
	return SaveLinePaths(FilePath(), m_files);
}

bool DemoFileStore::Rename(const std::wstring& oldPath, const std::wstring& newPath) {
	if (oldPath.empty() || newPath.empty())
		return false;
	bool moved = false;
	for (auto& f : m_files) {
		if (SamePath(f, oldPath)) {
			f = newPath;
			moved = true;
		}
	}
	return moved;
}

bool DemoFileStore::Add(const std::wstring& path) {
	if (path.empty())
		return false;
	for (const auto& existing : m_files) {
		if (SamePath(existing, path))
			return false;
	}
	m_files.push_back(path);
	return true;
}

} // namespace Filmmaker
