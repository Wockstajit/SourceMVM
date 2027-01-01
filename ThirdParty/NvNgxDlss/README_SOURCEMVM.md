# NVIDIA NGX / DLSS Ray Reconstruction SDK (v310.9.16)

- **Source**: Official public [NVIDIA/DLSS](https://github.com/NVIDIA/DLSS) repository, tag `v310.9.16` (commit `9981c6350dc58c0ce21f024fd65e31e851c31689`).
- **Contents**:
  - `include/` — Official NVIDIA NGX + DLSS-RR (`NVSDK_NGX_Feature_RayReconstruction`) C/C++ headers.
  - `bin/rel/nvngx_dlssd.dll` — Official NVIDIA-signed release DLSS Ray Reconstruction feature library (`v310.9.16.0`, Authenticode-verified `NVIDIA Corporation`).
    Git-ignored: NVIDIA's license allows shipping it inside the application, not sharing it on its own. In a fresh clone,
    copy it here from the release tag above. Without it the build still works and the renderer uses SVGF.
  - `LICENSE.txt` — Original NVIDIA SDK license.

## Architecture Note (Why Direct NGX Instead of Streamline)

SourceMVM (`AfxHookSource2.dll`) is injected into DX11 `cs2.exe` and owns a private DXR 1.1 `ID3D12Device5` (`RtDxrContext`) that exchanges textures with CS2's DX11 device via `SHARED_NTHANDLE` + `ID3D11Fence`/`ID3D12Fence`.

- **NVIDIA Streamline (`sl.interposer.dll`)** hooks DXGI factory/swapchain/device creation, which risks interposer conflicts with `cs2.exe`'s DX11 swapchain, Steam Overlay, and capture hooks.
- **Direct NGX (`RtDlssRrBackend`)** dynamically loads the driver's `_nvngx.dll` via `LoadLibraryW` + `GetProcAddress` (resolved from `D3DKMTQueryAdapterInfo` / registry `NGXCore` keys) and invokes `NVSDK_NGX_D3D12_*` directly on SourceMVM's private `ID3D12Device5` with **zero `.lib` links, zero link-time DLL imports, and zero DXGI/swapchain hooks**.
- At runtime, `RtDlssRrBackend` supplies `NVSDK_NGX_PathListInfo` searching the module directory (`AfxHookSource2.dll`), `<moduleDir>/dlss`, `<moduleDir>/ThirdParty/NvNgxDlss/bin/rel`, caller-supplied search paths, and the NVIDIA driver store's `ngx-builtins` directory. On AMD/Intel GPUs or when NGX/`nvngx_dlssd.dll` is unavailable, initialization cleanly returns unavailable with zero crashes or leaks.
