# DXVK HDR and Streamline presentation sample

This standalone Win32 executable reproduces DXVK/Vulkan HDR presentation
behavior with NVIDIA Streamline frame generation. It renders a moving HDR triangle plus
real D32 depth and RG16F motion vectors, so generated frames are intermediate
rather than duplicates.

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
| Vulkan WSI native HDR10 (1000-nit metadata) | RGB10A2 PQ/BT.2020 -> HDR10 WSI | Baseline for the dim result. |
| Vulkan WSI native HDR10 (no metadata) | Same path without `VK_EXT_hdr_metadata` | Isolates static metadata. |
| Vulkan WSI native HDR10 (600-nit metadata) | Same path with content-matched metadata | Tests mastering-luminance scaling. |
| Vulkan WSI native HDR10 (acquired FSE) | Application-controlled FSE with the required Win32 monitor chain | Reproduces the NVIDIA ICD crash. |
| Vulkan WSI HDR10 (forced conversion blit) | PQ -> linear -> PQ in DXVK, then HDR10 WSI | Isolates DXVK pass-through from WSI interpretation. |
| Vulkan WSI scRGB | RGBA16F linear scRGB -> scRGB WSI | Working Vulkan HDR reference. |
| scRGB pre-conversion limitation | HDR scene converted in the app target | Shows that app conversion cannot reach private generated frames. |
| D3D12 Streamline + native DXGI HDR10 | DXVK shared D3D12 images -> Streamline -> DXGI HDR10 | Working production-style path. |
| Vulkan Streamline + native WSI HDR10 | HDR10 app image -> Vulkan Streamline -> HDR10 WSI | FG control that keeps Streamline's swapchain in its supported RGB10/PQ format. |
| Vulkan Streamline HDR10 -> WSI scRGB | HDR10 app image -> DXVK conversion -> Vulkan Streamline -> scRGB WSI | All-Vulkan conversion path; HDR works, but Streamline suppresses FG on its unsupported FP16/scRGB swapchain. |
| Vulkan Streamline HDR10 -> downstream scRGB WSI | HDR10 app image -> Vulkan Streamline -> lower conversion layer -> scRGB WSI | Corrected all-Vulkan path: Streamline generates in supported HDR10 and every resulting present is converted below it. |

## All-Vulkan Streamline/scRGB mode

```powershell
./build.ps1 -SkipDependencies -Run -Mode vulkan-streamline-scrgb
```

The legacy argument is retained for script compatibility, but this is no
longer a dual-swapchain implementation. The actual ordering is:

1. Initialize Streamline for Vulkan before DXVK creates `VkInstance`.
2. Create D3D11 resources through DXVK; these are Vulkan images internally.
3. Render the app backbuffer as RGB10A2 PQ/BT.2020 HDR10.
4. Make DXVK choose `R16G16B16A16_SFLOAT` and
   `VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT` for the WSI surface.
5. DXVK's present blit decodes PQ/BT.2020 to linear Rec.709/scRGB.
6. Present through Streamline's Vulkan hooks; depth and motion are passed as
   the underlying DXVK `VkImage`/`VkImageView` resources.

The conversion occurs before the Streamline-interposed `vkQueuePresentKHR`.
Streamline therefore owns a real FP16/scRGB Vulkan swapchain. [NVIDIA's DLSS-G
programming guide](external/streamline/docs/ProgrammingGuideDLSS_G.md#110-dlss-g-and-hdr)
explicitly says that FP16/scRGB is unsupported, and the
observed `numFramesActuallyPresented` remains 1. `numFramesToGenerateMax = 5`
only describes hardware capability; it does not mean any frames were generated.
The sample does not attempt to recover proprietary generated images afterward.
There is no D3D12 device or queue, shared texture, or DXGI swapchain in this
mode. `DXVK_HDR10_VIA_SCRGB=1` gates the behavior, leaving native HDR10 intact.

For FG and correct scRGB output to coexist, conversion must happen *after*
Streamline generates into a supported HDR10 proxy swapchain. The current DXVK
present blit is above Streamline's Vulkan hooks, so changing its destination
also changes the swapchain format Streamline owns. A true HDR10 -> Streamline
FG -> scRGB WSI path therefore needs a downstream Vulkan presentation layer
that exposes HDR10 to Streamline but creates and converts into a separate scRGB
driver swapchain beneath it. The following mode implements that layer.

## Corrected downstream conversion mode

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
Presenter: Selecting scRGB WSI for HDR10-to-scRGB Vulkan Streamline mode
Format: VK_FORMAT_R16G16B16A16_SFLOAT
Color space: VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT
```

## Native DXGI comparison

The known-good native-DXGI mode remains deliberately separate. It creates the
DXVK device, initializes one D3D12 Streamline owner, registers the bundled DXVK
native-presenter callbacks, and exposes shared D3D12 HDR10 images to Streamline
and DXGI. It is not used by the all-Vulkan mode.

## NVIDIA Vulkan HDR result matrix

Observed on an NVIDIA GeForce RTX 5070 Laptop GPU, Vulkan driver `610.88.0`, a
2560x1600 HDR display, and Windows HDR enabled:

| Test | Effective surface | Observed result |
| --- | --- | --- |
| Vulkan scRGB | `R16G16B16A16_SFLOAT` / `EXTENDED_SRGB_LINEAR` | Correct HDR. |
| Vulkan HDR10, 1000-nit metadata | `A2B10G10R10_UNORM_PACK32` / `HDR10_ST2084` | Real image, uniformly very dim/low-contrast. |
| Vulkan HDR10, no metadata | Same HDR10 surface | Visually identical. |
| Vulkan HDR10, 600-nit metadata | Same HDR10 surface | Visually identical. |
| Vulkan HDR10, forced PQ-linear-PQ conversion | Same HDR10 surface | Responsive; compare physical brightness with pass-through. |
| D3D12 Streamline/native DXGI HDR10 | RGB10A2 / PQ BT.2020 | Correct HDR and FG. |
| Vulkan Streamline/native HDR10 WSI | RGB10A2 / PQ BT.2020 | FG active: `numFramesActuallyPresented=2` from frame 2 through a 480-present A/B run; HDR remains dim because of the separate NVIDIA WSI HDR10 issue. |
| Vulkan Streamline HDR10 -> scRGB WSI | FP16 / extended-linear scRGB | Correct HDR, but no FG: `numFramesActuallyPresented=1` throughout the otherwise-identical run. |
| Vulkan Streamline HDR10 -> downstream scRGB WSI | Virtual RGB10/PQ over real FP16/extended-linear scRGB | Correct HDR signal path and active FG: `numFramesActuallyPresented=2`; the lower layer receives and converts roughly two driver presents per app present. |
| Application-controlled Vulkan FSE | No swapchain reached | NVIDIA ICD access violation `0xC0000005` in the first surface-format query. |

The triangle-centroid readback is approximately PQ `(0.558, 0.564, 0.556)`,
representing the intended hundreds-of-nits signal. Omitting or changing static
metadata has no visible effect, making a metadata-unit error unlikely. DXVK's
normal same-space HDR10 blit is pass-through; the forced-conversion mode does
PQ/BT.2020 -> linear scRGB/Rec.709 -> PQ/BT.2020 for comparison.

The native-HDR10 versus scRGB Streamline A/B also rules out missing Reflex as
the cause of the latter's missing generated frames. Both modes use the same
`slReflexSleep`, `slReflexSetOptions`, PCL markers, frame tokens, constants,
resource tags, and DXVK `VK_NV_low_latency2` bridge. Streamline logs a warning
that its generic Vulkan `setAsyncFrameMarker` entry point is not implemented,
then delegates to its NVIDIA Vulkan low-latency backend. The HDR10 control still
sustains 2x presentation with that same warning.

Vulkan HDR modes use a per-monitor-DPI-aware borderless window covering the
physical output and set `dxvk.allowFse=True`. This is required for the working
NVIDIA scRGB path and is isolated from native DXGI.

### Application-controlled FSE crash

```powershell
./build.ps1 -SkipDependencies -Run -Mode vulkan-hdr10-application-fse
```

This diagnostic requests `VK_FULL_SCREEN_EXCLUSIVE_APPLICATION_CONTROLLED_EXT`
and chains `VkSurfaceFullScreenExclusiveWin32InfoEXT` containing the HWND's
`HMONITOR`, as required. On the tested driver the process access-violates inside
the NVIDIA ICD during the first `vkGetPhysicalDeviceSurfaceFormats2KHR`.
Swapchain creation and `vkAcquireFullScreenExclusiveModeEXT` are never reached.
The process exits with `0xC0000005`; all other modes stay responsive. The crash
plumbing is gated by `DXVK_APPLICATION_CONTROLLED_FSE=1`.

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
./build.ps1 -SkipDependencies -Run -Mode vulkan-streamline-hdr10
./build.ps1 -SkipDependencies -Run -Mode vulkan-streamline-scrgb
./build.ps1 -SkipDependencies -Run -Mode vulkan-streamline-hdr10-to-scrgb
```
