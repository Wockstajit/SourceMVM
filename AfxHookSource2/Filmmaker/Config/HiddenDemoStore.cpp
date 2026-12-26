#include "HiddenDemoStore.h"
#include "LinePathStore.h"

#include "../../hlaeFolder.h"

#include <algorithm>

namespace Filmmaker {

namespace {

// True when `path` sits under `folder` at any depth. Compares on a normalised form so
// mixed separators and a trailing slash on the folder all behave.
bool IsUnder(const std::wstring& path, const std::wstring& folder) {
	const std::wstring p = LinePathKey(path);
	const std::wstring f = LinePathKey(folder);
	if (f.empty() || p.size() <= f.size())
		return false;
	if (p.compare(0, f.size(), f) != 0)
		return false;
	return p[f.size()] == L'\\'; // a real child, not just a shared prefix
}

} // namespace

std::wstring HiddenDemoStore::FilePath() const {
	std::wstring path = GetHlaeRoamingAppDataFolderW();
	if (!path.empty() && path.back() != L'\\' && path.back() != L'/')
		path += L'\\';
	path += L"filmmaker_hidden_demos.txt";
	return path;
}

void HiddenDemoStore::Load() {
	LoadLinePaths(FilePath(), m_paths);
	m_keys.clear();
	m_keys.reserve(m_paths.size());
	for (const auto& p : m_paths)
		m_keys.insert(LinePathKey(p));
}

bool HiddenDemoStore::Save() const {
	return SaveLinePaths(FilePath(), m_paths);
}

bool HiddenDemoStore::Contains(const std::wstring& path) const {
	if (m_keys.empty() || path.empty())
		return false;
	return m_keys.find(LinePathKey(path)) != m_keys.end();
}

bool HiddenDemoStore::Add(const std::wstring& path) {
	if (path.empty())
		return false;
	const std::wstring key = LinePathKey(path);
	if (!m_keys.insert(key).second)
		return false;
	m_paths.push_back(path);
	return true;
}

bool HiddenDemoStore::Remove(const std::wstring& path) {
	const std::wstring key = LinePathKey(path);
	if (m_keys.erase(key) == 0)
		return false;
	for (auto it = m_paths.begin(); it != m_paths.end(); ++it) {
		if (LinePathKey(*it) == key) {
			m_paths.erase(it);
			return true;
		}
	}
	return true;
}

size_t HiddenDemoStore::RemoveUnder(const std::wstring& folder) {
	const size_t before = m_paths.size();
	m_paths.erase(
		std::remove_if(m_paths.begin(), m_paths.end(),
			[&](const std::wstring& p) {
				if (IsUnder(p, folder) || SamePath(p, folder)) {
					m_keys.erase(LinePathKey(p));
					return true;
				}
				return false;
			}),
		m_paths.end());
	return before - m_paths.size();
}

size_t HiddenDemoStore::Clear() {
	const size_t n = m_paths.size();
	m_paths.clear();
	m_keys.clear();
	return n;
}

} // namespace Filmmaker
