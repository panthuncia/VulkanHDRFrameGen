# DXVK HDR and Streamline presentation sample

This standalone Win32 executable reproduces DXVK/Vulkan HDR presentation
behavior with NVIDIA Streamline frame generation. It renders a moving HDR triangle plus
real D32 depth and RG16F motion vectors, so generated frames are intermediate
rather than duplicates.

## Root cause of the dim HDR output

**The NVIDIA Windows Vulkan driver matches an application profile on
`VkApplicationInfo::pEngineName == "DXVK"` -- exact and case-sensitive -- and that
profile forces swapchain composition into SDR.** Linear scRGB is then reinterpreted
as sRGB and mapped to the SDR white level, so everything at or above SDR white
clamps and HDR never reaches the display, whatever colour space the swapchain was
created with.

It is not fullscreen-exclusive, not the HDR metadata, not `dxvk.allowFse`, not the
present blit, and not a Vulkan layer. Every swapchain parameter DXVK passes --
`imageUsage`, the `pNext` chain, present mode, format, extent, image count -- is
byte-identical to a native Vulkan app that works.

`tools/vkhdrtest` demonstrates this without DXVK in the picture at all. The two
runs below differ only in the reported engine name:

| `pEngineName` | measured nits for `1 5 20 50 100 203 400 600 1000 2000 4000 10000` |
| --- | --- |
| *(none)*, `dxvk`, `DXVK2`, `vkd3d` | `1 5 20 50 100 203 400 600 1000 2000 4000 10000` |
| **`DXVK`** | **`0.2 0.9 9.2 62.4 180 180 180 180 180 180 180 180`** |

The clamped values are arithmetically exact for linear scRGB decoded as sRGB and
scaled to 180-nit SDR white: 50 nits -> `0.625` -> sRGB-decode `0.3467` -> x180 =
**62.4**.

The DXVK-side fix reports a different engine name when HDR is enabled. With it
applied, **every** path below measures correct -- scRGB and HDR10, windowed and
fullscreen -- and no D3D12 interop, dummy swapchain or fullscreen-exclusive is
required for HDR to work:

| Path | before | after |
| --- | --- | --- |
| Vulkan scRGB, fullscreen | clamped at 180 nits | exact |
| Vulkan scRGB, windowed | clamped at 180 nits | exact |
| Vulkan HDR10, fullscreen | clamped at 180 nits | exact |
| Vulkan HDR10, windowed | blank window | exact |
| Vulkan HDR10 -> scRGB conversion | clamped at 180 nits | exact |
| D3D12 Streamline + DXGI HDR10 | correct | correct |
| Vulkan Streamline + DLSS-G layer | clamped at 180 nits | exact |

Measure with `--nits`, never by eye: the triangle peaks at 600 nits, so "dim" is
ambiguous, and GDI screenshots cannot read HDR at all. See `tools/vkhdrtest`.

## Build and run

Clone recursively, then build from a Visual Studio developer environment with
CMake, the Vulkan SDK, Meson, Ninja, Python, Git, and `curl.exe` available:

```powershell
git clone --recursive git@github.com:panthuncia/VulkanHDRFrameGen.git
cd VulkanHDRFrameGen
./build.ps1
./build.ps1 -SkipDependencies -Run -Mode vulkan-scrgb
```

The build script initializes the pinned submodules, builds the diagnostic DXVK
fork, downloads the checksum-verified official Streamline SDK runtime, and stages the
executable in `build/bin/Release`. Use `-SkipDependencies` for warm rebuilds.
Windows HDR must be enabled; DLSS-G requires supported NVIDIA hardware and a
compatible driver. The ImGui mode selector relaunches the process because
Vulkan Streamline must initialize before DXVK creates its `VkInstance`. Press
**G** to toggle DLSS-G and Escape to exit a fullscreen WSI test.

Dependency provenance is entirely repository-local:

- `external/dxvk` is a pinned DXVK diagnostic-fork submodule containing the
  private interop ABI and isolated HDR/FSE test switches used by this sample.
- `external/streamline` is NVIDIA Streamline 2.12.0 as a pinned source
  submodule and supplies the public headers.
- NVIDIA does not publish DLSS-G plugin source. The build therefore downloads
  the official `streamline-sdk-v2.12.0.zip`, verifies its pinned SHA-256, and
  stages the signed runtime from that archive.
- `external/imgui` is a pinned Dear ImGui submodule used only by the control UI.

No paths, binaries, build scripts, or source files are taken from a Community
Shaders checkout.

## Modes

| Mode | Signal and presenter | Purpose |
| --- | --- | --- |
| SDR baseline | RGBA8 -> Vulkan WSI SDR | Control. |
| Vulkan WSI native HDR10 (1000-nit metadata) | RGB10A2 PQ/BT.2020 -> HDR10 WSI | Baseline for the formerly dim result. |
| Vulkan WSI native HDR10 (no metadata) | Same path without `VK_EXT_hdr_metadata` | Isolates static metadata. |
| Vulkan WSI native HDR10 (600-nit metadata) | Same path with content-matched metadata | Tests mastering-luminance scaling. |
| Vulkan WSI native HDR10 (acquired FSE) | Application-controlled FSE with the required Win32 monitor chain | Exercises the full `APPLICATION_CONTROLLED` lifecycle. Formerly crashed, in DXVK rather than the ICD. |
| Vulkan WSI HDR10 (forced conversion blit) | PQ -> linear -> PQ in DXVK, then HDR10 WSI | Isolates DXVK pass-through from WSI interpretation. |
| Vulkan WSI scRGB | RGBA16F linear scRGB -> scRGB WSI | Working Vulkan HDR reference. |
| scRGB pre-conversion limitation | HDR scene converted in the app target | Shows that app conversion cannot reach private generated frames. |
| D3D12 Streamline + native DXGI HDR10 | DXVK shared D3D12 images -> Streamline -> DXGI HDR10 | Working production-style path. |
| Vulkan Streamline HDR10 -> downstream scRGB WSI | HDR10 app image -> Vulkan Streamline -> lower conversion layer -> scRGB WSI | Corrected all-Vulkan path: Streamline generates in supported HDR10 and every resulting present is converted below it. |

## Diagnostic flags

These compose with any `--mode`, so a presentation variable can be changed
without also changing the colour space or the window style.

| Flag | Effect |
| --- | --- |
| `--nits` | Replace the triangle with the 12-patch validation ramp: neutral patches at **1, 5, 20, 50, 100, 203, 400, 600, 1000, 2000, 4000, 10000 nits** on a 0-nit surround. The pre-present readback logs the code value written for each patch, so the signal can be confirmed independently of what reaches the display. |
| `--no-ui` | Skip the ImGui overlay. Required for automated measurement: the control panel is drawn at 94% alpha, so patches beneath it read at 6% of their real luminance. |
| `--windowed` | Force an ordinary decorated window instead of the borderless output-covering one, to test whether a path needs fullscreen eligibility at all. |
| `--app-fse` | Force `VK_FULL_SCREEN_EXCLUSIVE_APPLICATION_CONTROLLED_EXT` for any mode, isolating fullscreen-exclusive from the colour space. |
| `--allow-fse` / `--no-allow-fse` | Override `dxvk.allowFse` independently of the window style, which the mode table otherwise couples together. |
| `--bg-magenta` | Paint the window background magenta. If the client area shows magenta, nothing was presented at all -- as opposed to the presented image being wrong. |

Measure the result with `tools/vkhdrtest/hdrcapture.exe`, which reads back
absolute luminance through FP16 desktop duplication. A GDI screenshot cannot
distinguish a correct HDR ramp from one clamped at SDR white, and neither
reliably can the eye -- the triangle peaks at only 600 nits.

## All-Vulkan downstream conversion mode

```powershell
./build.ps1 -SkipDependencies -Run -Mode vulkan-streamline-hdr10-to-scrgb
```

`VK_LAYER_VulkanHDRFrameGen_scRGB` is enabled only for this mode and sits below
`sl.interposer.dll` in the call chain. It performs the following virtualization:

1. Intercepts Streamline's downstream HDR10 swapchain creation.
2. Creates a real `R16G16B16A16_SFLOAT` / `EXTENDED_SRGB_LINEAR` WSI swapchain.
3. Returns an equal-sized set of off-screen RGB10 HDR10 images as the virtual
   swapchain images seen by Streamline.
4. Redirects acquisition to the corresponding real scRGB image while preserving
   the caller's acquire semaphore or fence.
5. Intercepts every Streamline present, including generated frames, waits on its
   render-complete semaphores, and submits a full-screen PQ/BT.2020 to linear
   Rec.709/scRGB conversion.
6. Signals a layer-owned semaphore and presents the real scRGB image through the
   driver, forwarding present metadata and results.

The layer also translates the swapchain handles used by `VK_NV_low_latency2` and
keeps Streamline's private swapchain data locally. Passing either virtual handle
to the NVIDIA ICD caused a deterministic access violation during Streamline's
swapchain initialization.

The mode registers DXVK's DLSS-G swapchain-ownership callback. Without that
registration DXVK attaches an incompatible maintenance present fence to the
Streamline proxy, which leaves the fence unsignaled and hangs the fourth image
acquire. Options and state queries run on DXVK's real present thread, and the
status line/log records submit, present-begin, and present-complete counters,
Streamline status bits, Vulkan present results, and the actual generated-frame
count. Vulkan resource tags are submitted on a synchronized graphics command
buffer rather than with a null command buffer.

Expected log evidence:

```text
Vulkan Streamline initialized before DXVK VkInstance creation
[HDR10->scRGB layer] created HDR10 virtual swapchain over FP16/scRGB WSI
[Vulkan FG telemetry] ... presented=2 ...
[HDR10->scRGB layer] converted/presented frame ... result=0
```

## Native DXGI comparison

The known-good native-DXGI mode remains deliberately separate. It creates the
DXVK device, initializes one D3D12 Streamline owner, registers the bundled DXVK
native-presenter callbacks, and exposes shared D3D12 HDR10 images to Streamline
and DXGI. It is not used by the all-Vulkan mode.

## NVIDIA Vulkan HDR result matrix

Observed on an NVIDIA GeForce RTX 4080, Vulkan driver `610.88.0`, a 3440x1440 HDR
display, and Windows HDR enabled. Luminances are measured with `--nits` and read
back through FP16 desktop duplication (`tools/vkhdrtest/hdrcapture.exe`), not
judged visually.

| Test | Effective surface | Before the engine-name fix | After |
| --- | --- | --- | --- |
| Vulkan scRGB | `R16G16B16A16_SFLOAT` / `EXTENDED_SRGB_LINEAR` | Clamped at the 180-nit SDR white level | Exact |
| Vulkan HDR10 | `A2B10G10R10_UNORM_PACK32` / `HDR10_ST2084` | Clamped at 180 nits | Exact |
| Vulkan HDR10, windowed | Same HDR10 surface | Nothing presented (blank window) | Exact |
| Vulkan HDR10, no metadata | Same HDR10 surface | Identical to above -- metadata is irrelevant | Exact |
| Vulkan HDR10 -> scRGB conversion | Virtual RGB10/PQ over real FP16 scRGB | Clamped at 180 nits | Exact |
| D3D12 Streamline / native DXGI HDR10 | RGB10A2 / PQ BT.2020 | Correct -- DXGI never consults the profile | Correct |
| Application-controlled Vulkan FSE | HDR10 | Crashed before reaching Vulkan (see below) | Acquires `VK_SUCCESS`, exact |

Static HDR metadata makes no difference in any of these, which is consistent with
the failure happening in composition rather than in tone mapping.

### Application-controlled FSE crash

```powershell
./build.ps1 -SkipDependencies -Run -Mode vulkan-hdr10-application-fse
```

This diagnostic requests `VK_FULL_SCREEN_EXCLUSIVE_APPLICATION_CONTROLLED_EXT`
and chains `VkSurfaceFullScreenExclusiveWin32InfoEXT` containing the HWND's
`HMONITOR`, as required. The crash plumbing is gated by
`DXVK_APPLICATION_CONTROLLED_FSE=1`.

**This was previously attributed to the NVIDIA ICD. It is not an ICD bug.** Under
a debugger the fault is a null dereference inside DXVK, before any Vulkan call is
reached:

```text
dxvk_d3d11!dxvk::wsi::getWindowMonitor+0xa   (rcx = NULL)
dxvk_d3d11!dxvk::D3D11SwapChain::CreatePresenter+0x64
dxvk_d3d11!dxvk::D3D11SwapChain::D3D11SwapChain+0x31a
```

`dxvk::wsi::` keeps its driver pointer in a file-local static in
`wsi_platform.cpp`. `wsi_lib` is a static library linked separately into
`dxvk_dxgi.dll` and `dxvk_d3d11.dll`, so each DLL owns a private copy, and only
`DxvkInstance` -- which lives in the DXGI module -- ever calls `wsi::init()`. The
`CreatePresenter()` call site was the only `dxvk::wsi::` use in the entire d3d11
module, so it always dereferenced a null driver.

With that fixed, `vkAcquireFullScreenExclusiveModeEXT` returns `VK_SUCCESS` and
the mode renders correctly. Fullscreen-exclusive turned out to be irrelevant to
the dim-HDR problem either way.

Logs are written beside the executable. Do not infer HDR brightness from a GDI
screenshot; physical display observation is authoritative.

## Direct reproductions

```powershell
./build.ps1 -SkipDependencies -Run -Mode vulkan-scrgb
./build.ps1 -SkipDependencies -Run -Mode vulkan-hdr10
./build.ps1 -SkipDependencies -Run -Mode vulkan-hdr10-no-metadata
./build.ps1 -SkipDependencies -Run -Mode vulkan-hdr10-content-metadata
./build.ps1 -SkipDependencies -Run -Mode vulkan-hdr10-forced-conversion
./build.ps1 -SkipDependencies -Run -Mode vulkan-hdr10-application-fse
./build.ps1 -SkipDependencies -Run -Mode native-dxgi-hdr10
./build.ps1 -SkipDependencies -Run -Mode vulkan-streamline-hdr10-to-scrgb
```
