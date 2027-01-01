#pragma once
#include "../Platform/AppDataPath.h"
#include <windows.h>
#include <process.h>
#include <malloc.h>
#include <string>
#include <stdexcept>
#include <d3dcompiler.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>
#include <cstdint>
#include <cstring>
#include <atomic>
namespace Filmmaker::Environment {
// CS2's tools mode (`-tools`, the launcher's Dev mode) verifies every DLL loaded into the process,
// and a System32 d3dcompiler_47.dll stops it on a modal "File verification failure. File in wrong
// directory" -- the game sits frozen behind the dialog a few seconds after launch, which reached us
// as "CS2 hung" reports. In tools mode the compiler is the one CS2 ships next to cs2.exe.
inline bool EnvironmentShaderToolsMode() {
    const wchar_t *line = GetCommandLineW();
    for (const wchar_t *p = line ? wcsstr(line, L"-tools") : nullptr; p; p = wcsstr(p + 1, L"-tools")) {
        const bool startOk = p == line || p[-1] == L' ' || p[-1] == L'\t' || p[-1] == L'"';
        const wchar_t end = p[6];
        if (startOk && (end == 0 || end == L' ' || end == L'\t' || end == L'"'))
            return true;
    }
    return false;
}
// Outside tools mode a basename load can reuse CS2's already loaded, older compiler even with
// LOAD_LIBRARY_SEARCH_SYSTEM32. Resolve the full path so tests and the hook
// use the same compiler without replacing any game DLL.
inline HMODULE EnvironmentShaderCompiler() {
    static HMODULE module = []() -> HMODULE {
        if (EnvironmentShaderToolsMode()) {
            wchar_t exe[MAX_PATH];
            const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
            if (!n || n >= MAX_PATH)
                return nullptr;
            std::wstring path(exe, n);
            const size_t slash = path.find_last_of(L"\\/");
            if (slash == std::wstring::npos)
                return nullptr;
            path.resize(slash + 1);
            path += L"d3dcompiler_47.dll";
            return LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        }
        wchar_t directory[MAX_PATH];
        UINT length = GetSystemDirectoryW(directory, MAX_PATH);
        if (!length || length >= MAX_PATH)
            return nullptr;
        std::wstring path(directory, length);
        path += L"\\d3dcompiler_47.dll";
        return LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    }();
    return module;
}
// Cache only compiler inputs and bytecode. Read during device/feature initialization,
// never during ordinary frame submission. Exact input comparison protects hash collisions.
// SM5 DXBC is portable bytecode across d3dcompiler_47.dll builds, Windows versions, and CS2's
// -tools DLL, so the key hashes an explicit format version instead of compiler PE headers.
inline constexpr uint32_t kEnvironmentShaderCacheFormatVersion = 2u;
inline uint64_t EnvironmentShaderHash(const void *data, size_t size) {
    uint64_t hash = 14695981039346656037ull;
    const auto *bytes = static_cast<const unsigned char *>(data);
    for (size_t i = 0; i < size; ++i) {
        hash ^= bytes[i];
        hash *= 1099511628211ull;
    }
    return hash;
}
inline std::string EnvironmentShaderKey(const void *source,size_t size,const char *name,
                                       const D3D_SHADER_MACRO *macros,const char *entry,
                                       const char *profile,UINT flags,HMODULE = nullptr) {
    std::string key;
    auto append = [&](const void *data, size_t length) {
        key.append(reinterpret_cast<const char *>(&length), sizeof(length));
        key.append(static_cast<const char *>(data), length);
    };
    append(source, size);
    append(name, strlen(name));
    append(entry, strlen(entry));
    append(profile, strlen(profile));
    append(&flags, sizeof(flags));
    const uint32_t formatVersion = kEnvironmentShaderCacheFormatVersion;
    append(&formatVersion, sizeof(formatVersion));
    if (macros)
        for (auto m = macros; m->Name; ++m) {
            append(m->Name, strlen(m->Name));
            const char *value = m->Definition ? m->Definition : "";
            append(value, strlen(value));
        }
    return key;
}
inline std::string EnvironmentShaderFilename(const std::string& key) {
    std::ostringstream filename;
    filename << std::hex << EnvironmentShaderHash(key.data(),key.size()) << ".cso";
    return filename.str();
}
struct EnvironmentShaderCachePaths {
    std::filesystem::path writable,bundled,sharedCache;
};
// Lightweight in-process ID3DBlob so cache and bundle hits never have to load d3dcompiler_47.dll
// (which also keeps CS2 -tools mode clear of DLL verification on cached launches).
class EnvironmentShaderMemoryBlob final : public ID3DBlob {
    std::atomic<ULONG> refs_{1};
    std::vector<char> bytes_;
public:
    explicit EnvironmentShaderMemoryBlob(std::vector<char> &&bytes) : bytes_(std::move(bytes)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D10Blob)) {
            *ppv = static_cast<ID3DBlob *>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return refs_.fetch_add(1, std::memory_order_relaxed) + 1; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG left = refs_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (left == 0) delete this;
        return left;
    }
    LPVOID STDMETHODCALLTYPE GetBufferPointer() override { return bytes_.empty() ? nullptr : bytes_.data(); }
    SIZE_T STDMETHODCALLTYPE GetBufferSize() override { return bytes_.size(); }
};
inline EnvironmentShaderCachePaths DefaultEnvironmentShaderCachePaths() {
    EnvironmentShaderCachePaths paths;
    wchar_t location[32768];
    DWORD length=0;
    const std::wstring shared=SharedCacheAppDataW();
    if(!shared.empty())
        paths.writable=std::filesystem::path(shared)/L"HLAE"/L"source_mvm"/L"shader-cache";
    HMODULE owner=nullptr;
    if(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCWSTR>(&DefaultEnvironmentShaderCachePaths),&owner)){
        length=GetModuleFileNameW(owner,location,32768);
        if(length&&length<32768)paths.bundled=std::filesystem::path(location).parent_path()/L"environment-shaders";
    }
    return paths;
}
// The compiler recurses as deep as a program's longest chain of expressions. On an ordinary
// one-megabyte thread stack the largest programs ran out of it inside D3DCompile and took CS2 down
// with them (2026-12-26). Every compile runs on a thread of its own with this much stack reserved
// (reserved, not committed: a small program costs a few pages), at the caller's priority.
constexpr unsigned EnvironmentShaderStackBytes = 256u << 20;
inline thread_local bool g_EnvironmentShaderOnDeepStack = false;
inline HRESULT CompileOnCurrentDeepStack(pD3DCompile compile, const void *source, size_t size, const char *name,
                                         const D3D_SHADER_MACRO *macros, const char *entry, const char *profile,
                                         UINT flags, ID3DBlob **code, ID3DBlob **errors) {
    // Some programs send the compiler round for ever (see WeatherCoverFull), and no stack is
    // enough for those. The compile ends there, and the program counts as not compiled.
    __try {
        return compile(source, size, name, macros, nullptr, entry, profile, flags, 0, code, errors);
    } __except (GetExceptionCode() == EXCEPTION_STACK_OVERFLOW || GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION
                    ? EXCEPTION_EXECUTE_HANDLER
                    : EXCEPTION_CONTINUE_SEARCH) {
        if (GetExceptionCode() == EXCEPTION_STACK_OVERFLOW) {
            // Re-arm the stack guard page so reused deep-stack worker threads survive subsequent compiles.
            if (!_resetstkoflw())
                g_EnvironmentShaderOnDeepStack = false;
        }
        return E_FAIL;
    }
}
inline HRESULT CompileOnDeepStack(pD3DCompile compile, const void *source, size_t size, const char *name,
                                  const D3D_SHADER_MACRO *macros, const char *entry, const char *profile,
                                  UINT flags, ID3DBlob **code, ID3DBlob **errors) {
    if (g_EnvironmentShaderOnDeepStack)
        return CompileOnCurrentDeepStack(compile, source, size, name, macros, entry, profile, flags, code, errors);
    struct Job {
        pD3DCompile compile;
        const void *source;
        size_t size;
        const char *name;
        const D3D_SHADER_MACRO *macros;
        const char *entry, *profile;
        UINT flags;
        ID3DBlob **code, **errors;
        HRESULT result;
    } job{compile, source, size, name, macros, entry, profile, flags, code, errors, E_FAIL};
    const auto thread = reinterpret_cast<HANDLE>(_beginthreadex(
        nullptr, EnvironmentShaderStackBytes,
        [](void *data) -> unsigned {
            auto &j = *static_cast<Job *>(data);
            g_EnvironmentShaderOnDeepStack = true;
            j.result = CompileOnCurrentDeepStack(j.compile, j.source, j.size, j.name, j.macros, j.entry, j.profile,
                                                 j.flags, j.code, j.errors);
            g_EnvironmentShaderOnDeepStack = false;
            return 0;
        },
        &job, STACK_SIZE_PARAM_IS_A_RESERVATION | CREATE_SUSPENDED, nullptr));
    // Without the thread the program is not compiled: a missing effect, never a lost game.
    if (!thread)
        return E_OUTOFMEMORY;
    SetThreadPriority(thread, GetThreadPriority(GetCurrentThread()));
    ResumeThread(thread);
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    return job.result;
}
inline bool MaterializeCachedShaderFile(const std::filesystem::path &src, const std::filesystem::path &dst) {
    if (src.empty() || dst.empty() || src == dst) return false;
    try {
        std::filesystem::create_directories(dst.parent_path());
        auto temporary = dst;
        temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetCurrentThreadId()) + L".tmp";
        DeleteFileW(temporary.c_str());
        if (CreateHardLinkW(temporary.c_str(), src.c_str(), nullptr) ||
            CopyFileW(src.c_str(), temporary.c_str(), FALSE)) {
            if (MoveFileExW(temporary.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
            DeleteFileW(temporary.c_str());
        }
    } catch (...) {}
    return false;
}
inline HRESULT CompileEnvironmentShader(const void *source, size_t size, const char *name,
                                        const D3D_SHADER_MACRO *macros, const char *entry,
                                        const char *profile, UINT flags, ID3DBlob **code, ID3DBlob **errors,
                                        bool *cacheHit = nullptr,
                                        const EnvironmentShaderCachePaths *cachePaths = nullptr,
                                        bool *bundledHit = nullptr) {
    if(cacheHit)*cacheHit=false;
    if(bundledHit)*bundledHit=false;
    if(code)*code=nullptr;
    if(errors)*errors=nullptr;
    if(!code||!source||!name||!entry||!profile||size>1024*1024)return E_INVALIDARG;
    const auto key=EnvironmentShaderKey(source,size,name,macros,entry,profile,flags);
    const auto filename=EnvironmentShaderFilename(key);
    EnvironmentShaderCachePaths paths;
    try {paths=cachePaths?*cachePaths:DefaultEnvironmentShaderCachePaths();}catch(...){}
    struct Header {
        uint64_t magic, inputSize, codeSize, checksum;
    };
    constexpr uint64_t magic = 0x324f53434d564dull;
    auto read=[&](const std::filesystem::path& folder,bool bundled,bool materializeToWritable){
        if(folder.empty())return false;
        try {
            const auto filePath = folder / filename;
            std::ifstream in(filePath, std::ios::binary);
            Header h{};
            in.read(reinterpret_cast<char *>(&h), sizeof(h));
            if (in && h.magic == magic && h.inputSize == key.size() && h.codeSize > 0 &&
                h.codeSize <= 16 * 1024 * 1024) {
                std::string stored(key.size(), '\0');
                in.read(stored.data(), stored.size());
                if (in && stored == key) {
                    std::vector<char> bytes(static_cast<size_t>(h.codeSize));
                    in.read(bytes.data(), bytes.size());
                    if (in && in.peek() == std::char_traits<char>::eof() &&
                        EnvironmentShaderHash(bytes.data(), bytes.size()) == h.checksum) {
                        in.close();
                        if (materializeToWritable && !paths.writable.empty() && paths.writable != folder)
                            MaterializeCachedShaderFile(filePath, paths.writable / filename);
                        *code = new EnvironmentShaderMemoryBlob(std::move(bytes));
                        if (cacheHit)
                            *cacheHit = true;
                        if(bundledHit)*bundledHit=bundled;
                        return true;
                    }
                }
            }
        }catch(...){}
        return false;
    };
    // Packaged bytecode uses the same exact-input and checksum validation as the
    // writable cache. Missing, stale or corrupt bundles still compile normally.
    if(read(paths.writable,false,false)||read(paths.bundled,true,false)||read(paths.sharedCache,false,true))return S_OK;
    HMODULE module=EnvironmentShaderCompiler();
    auto compile=module?reinterpret_cast<pD3DCompile>(GetProcAddress(module,"D3DCompile")):nullptr;
    if(!compile)return E_NOINTERFACE;
    HRESULT hr = CompileOnDeepStack(compile, source, size, name, macros, entry, profile, flags, code, errors);
    if (SUCCEEDED(hr) && *code && (!paths.writable.empty() || !paths.sharedCache.empty())) {
        std::filesystem::path temporary;
        try {
            const auto primaryFolder = !paths.writable.empty() ? paths.writable : paths.sharedCache;
            std::filesystem::create_directories(primaryFolder);
            const auto path=primaryFolder/filename;
            Header h{magic, key.size(), (*code)->GetBufferSize(),
                     EnvironmentShaderHash((*code)->GetBufferPointer(), (*code)->GetBufferSize())};
            temporary = path;
            temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetCurrentThreadId()) + L".tmp";
            {
                std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
                out.write(reinterpret_cast<const char *>(&h), sizeof(h));
                out.write(key.data(), key.size());
                out.write(static_cast<const char *>((*code)->GetBufferPointer()), h.codeSize);
                out.close();
                if (!out)
                    throw std::runtime_error("Shader cache write failed");
            }
            if (MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                temporary.clear();
                if (!paths.sharedCache.empty() && paths.sharedCache != primaryFolder)
                    MaterializeCachedShaderFile(path, paths.sharedCache / filename);
            } else {
                DeleteFileW(temporary.c_str());
                temporary.clear();
            }
        } catch (...) {
            if (!temporary.empty())
                DeleteFileW(temporary.c_str());
        }
    }
    return hr;
}
} // namespace Filmmaker::Environment
