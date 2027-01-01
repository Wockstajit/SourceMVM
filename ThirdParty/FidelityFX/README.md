# AMD FidelityFX™ / FSR™ SDK v2.4.0 (FSR Ray Regeneration 1.2.1)

Vendored official headers, license, and AMD-signed DX12 runtime binaries from:
- Repository: `https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK`
- Release Tag: `v2.4.0` (AMD FSR™ SDK 2.4.0, released 2026-10-28)
- Effect: AMD FSR™ Ray Regeneration `1.2.1` (`FFX_DENOISER_VERSION == 0x00402001`)

## Contents

- `api/include/` — Unmodified MIT-licensed AMD FSR™ API C/C++ headers (`ffx_api.h`, `ffx_api_types.h`, `ffx_api_loader.h`, `ffx_api_matrix_helpers.h`, `dx12/ffx_api_dx12.h`, plus `.hpp` helpers).
- `denoisers/include/` — Unmodified MIT-licensed AMD FSR™ Ray Regeneration headers (`ffx_denoiser.h`, `ffx_denoiser.hpp`).
- `signedbin/amd_fidelityfx_loader_dx12.dll` — AMD-signed DX12 FSR API loader (`v2.3.0.4555`, 39,184 B, SHA-256 `E2191D3C0828BE45EB8AFFD4E3EC0378F2293ADC345B772A7170EDCF3B021ECB`).
- `signedbin/amd_fidelityfx_denoiser_dx12.dll` — AMD-signed DX12 FSR Ray Regeneration provider (`v1.2.1.4555`, 8,993,552 B, SHA-256 `4CA5182D5C8A855441E0C82673716E4776F9AFCFADFDB4225D2FC6113B0F853C`).
- `LICENSE.md` — Upstream AMD FidelityFX SDK license & third-party notices.

## Integration Policy (Zero Hard-Link)

SourceMVM **never** links `amd_fidelityfx_loader_dx12.lib`. `RtFsrRrBackend` dynamically loads `amd_fidelityfx_loader_dx12.dll` at runtime via `LoadLibraryW` / `GetProcAddress` (only after passing AMD RX 9000 / RDNA 4+ Windows 11 SM 6.6 gating, or when explicitly probed). Starting with FSR SDK v2.4.0, `amd_fidelityfx_loader_dx12.dll` automatically resolves `amd_fidelityfx_denoiser_dx12.dll` side-by-side next to the loader DLL, making plugin/injected-DLL deployment clean without copying into `cs2.exe`'s directory.
