#include "DemoFolderStore.h"
#include "LinePathStore.h"

#include "../../hlaeFolder.h"

namespace Filmmaker {

std::wstring DemoFolderStore::FilePath() const {
	std::wstring path = GetHlaeRoamingAppDataFolderW();
	if (!path.empty() && path.back() != L'\\' && path.back() != L'/')
		path += L'\\';
	path += L"filmmaker_demo_folders.txt";
	return path;
}

void DemoFolderStore::Load() {
	LoadLinePaths(FilePath(), m_folders);
}

bool DemoFolderStore::Save() const {
	return SaveLinePaths(FilePath(), m_folders);
}

bool DemoFolderStore::Add(const std::wstring& folder) {
	if (folder.empty())
		return false;
	for (const auto& existing : m_folders) {
		if (SamePath(existing, folder))
			return false;
	}
	m_folders.push_back(folder);
	return true;
}

bool DemoFolderStore::Remove(const std::wstring& folder) {
	for (auto it = m_folders.begin(); it != m_folders.end(); ++it) {
		if (SamePath(*it, folder)) {
			m_folders.erase(it);
			return true;
		}
	}
	return false;
}

} // namespace Filmmaker
