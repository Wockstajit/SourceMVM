#include "stdafx.h"

#include "AfxShaders.h"

#include "hlaeFolder.h"
//#include "SourceInterfaces.h"

#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

std::mutex g_ShaderFileCacheMutex;
std::unordered_map<std::wstring, std::shared_ptr<const std::vector<uint8_t>>> g_ShaderFileCache;

bool GetShaderDirectory(std::wstring & outShaderDirectory)
{
	outShaderDirectory.assign(GetHlaeFolderW());

	outShaderDirectory.append(L"resources\\shaders\\");

	return true;
}

std::shared_ptr<const std::vector<uint8_t>> LoadShaderFileBytesCached(const wchar_t * fileName)
{
	if (!fileName || !*fileName)
		return nullptr;

	std::wstring shaderPath;
	if (!GetShaderDirectory(shaderPath))
		return nullptr;
	shaderPath.append(fileName);

	{
		std::lock_guard<std::mutex> lock(g_ShaderFileCacheMutex);
		auto it = g_ShaderFileCache.find(shaderPath);
		if (it != g_ShaderFileCache.end())
			return it->second;
	}

	FILE * file = nullptr;
	if (0 != _wfopen_s(&file, shaderPath.c_str(), L"rb") || !file)
		return nullptr;

	bool bOk = (0 == fseek(file, 0, SEEK_END));
	long rawSize = bOk ? ftell(file) : -1;
	bOk = bOk && rawSize >= 0 && 0 == fseek(file, 0, SEEK_SET);

	auto bytes = std::make_shared<std::vector<uint8_t>>();
	if (bOk)
	{
		const size_t size = static_cast<size_t>(rawSize);
		bytes->resize(size);
		if (size > 0)
			bOk = (size == fread(bytes->data(), 1, size, file));
	}

	fclose(file);

	if (!bOk)
		return nullptr;

	std::lock_guard<std::mutex> lock(g_ShaderFileCacheMutex);
	auto [it, inserted] = g_ShaderFileCache.emplace(std::move(shaderPath), bytes);
	return it->second;
}

int FindAcsIndexInMemory(const uint8_t * data, size_t indexOfs, int indexSize, int combo)
{
	int lowIndex = 0;
	int hiIndex = indexSize - 1;
	while (lowIndex <= hiIndex)
	{
		const int testIndex = lowIndex + ((hiIndex - lowIndex) >> 1);
		int value = 0;
		std::memcpy(&value, data + indexOfs + static_cast<size_t>(testIndex) * (sizeof(int) * 2), sizeof(value));
		if (value == combo)
			return testIndex;
		if (combo < value)
			hiIndex = testIndex - 1;
		else
			lowIndex = testIndex + 1;
	}
	return -1;
}

} // namespace

void * LoadShaderFileInMemory(const wchar_t * fileName, size_t & outSize)
{
	outSize = 0;

	const auto bytes = LoadShaderFileBytesCached(fileName);
	if (!bytes)
		return nullptr;

	const size_t size = bytes->size();
	void * so = malloc(size > 0 ? size : 1);
	if (!so)
		return nullptr;

	if (size > 0)
		std::memcpy(so, bytes->data(), size);

	outSize = size;
	return so;
}

void * LoadFromAcsShaderFileInMemory(const wchar_t * fileName, int combo, size_t & outSize)
{
	outSize = 0;

	const auto bytes = LoadShaderFileBytesCached(fileName);
	if (!bytes)
		return nullptr;

	const uint8_t * data = bytes->data();
	const size_t fileSize = bytes->size();
	constexpr size_t kHeaderSize = sizeof(int) * 2;
	if (fileSize < kHeaderSize)
		return nullptr;

	int version = 0;
	int indexSize = 0;
	std::memcpy(&version, data, sizeof(version));
	std::memcpy(&indexSize, data + sizeof(int), sizeof(indexSize));
	if (version != 0 || indexSize <= 0)
		return nullptr;

	const size_t entryStride = sizeof(int) * 2;
	if (static_cast<size_t>(indexSize) > (fileSize - kHeaderSize) / entryStride)
		return nullptr;

	const int index = FindAcsIndexInMemory(data, kHeaderSize, indexSize, combo);
	if (index < 0)
		return nullptr;

	int comboOfsRaw = 0;
	std::memcpy(&comboOfsRaw, data + kHeaderSize + static_cast<size_t>(index) * entryStride + sizeof(int), sizeof(comboOfsRaw));
	if (comboOfsRaw < 0)
		return nullptr;

	size_t nextComboOfs = fileSize;
	if (index + 1 < indexSize)
	{
		int nextOfsRaw = 0;
		std::memcpy(&nextOfsRaw, data + kHeaderSize + static_cast<size_t>(index + 1) * entryStride + sizeof(int), sizeof(nextOfsRaw));
		if (nextOfsRaw < 0)
			return nullptr;
		nextComboOfs = static_cast<size_t>(nextOfsRaw);
	}

	const size_t comboOfs = static_cast<size_t>(comboOfsRaw);
	if (comboOfs > nextComboOfs || nextComboOfs > fileSize)
		return nullptr;

	const size_t comboSize = nextComboOfs - comboOfs;
	void * so = malloc(comboSize > 0 ? comboSize : 1);
	if (!so)
		return nullptr;

	if (comboSize > 0)
		std::memcpy(so, data + comboOfs, comboSize);

	outSize = comboSize;
	return so;
}
