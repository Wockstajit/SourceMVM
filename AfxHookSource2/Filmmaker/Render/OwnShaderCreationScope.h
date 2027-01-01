#pragma once
namespace Filmmaker::Render {
inline thread_local int g_ownShaderCreationDepth = 0;
struct ScopedOwnShaderCreation {
    ScopedOwnShaderCreation() noexcept { ++g_ownShaderCreationDepth; }
    ~ScopedOwnShaderCreation() noexcept { --g_ownShaderCreationDepth; }
    ScopedOwnShaderCreation(const ScopedOwnShaderCreation &) = delete;
    ScopedOwnShaderCreation &operator=(const ScopedOwnShaderCreation &) = delete;
};
inline bool IsOwnShaderCreationActive() noexcept { return g_ownShaderCreationDepth > 0; }
} // namespace Filmmaker::Render
