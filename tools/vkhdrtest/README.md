# Native Vulkan HDR reference and measurement tools

Two small standalone programs. Neither links DXVK, D3D11 or DXGI for rendering,
so a result from `vkhdrtest` cannot be blamed on a translation layer.

```powershell
./build.ps1            # build both
./build.ps1 -Run       # build, then demonstrate the NVIDIA engine-name profile
```

## `vkhdrtest.exe` — native Vulkan HDR reference

Draws the same 12-patch nit ramp as the main sample's `--nits` mode into a real
Vulkan swapchain: neutral patches at **1, 5, 20, 50, 100, 203, 400, 600, 1000,
2000, 4000 and 10000 nits** on a 0-nit surround. Patches are deliberately small,
because a full-field 1000-nit request is pulled down hard by an OLED's automatic
brightness limiter, which would mask whether the signal survived the path.

| Option | Effect |
| --- | --- |
| `--colorspace scrgb\|hdr10` | `EXTENDED_SRGB_LINEAR` (default) or `HDR10_ST2084` |
| `--fullscreen` | borderless window covering the output (default: ordinary window) |
| `--fse` | request `APPLICATION_CONTROLLED` fullscreen-exclusive and acquire it |
| `--engine <name>` | report an arbitrary `VkApplicationInfo::pEngineName` |
| `--transfer-dst`, `--maintenance1`, `--lowlatency`, `--dxvk-like` | add DXVK's swapchain traits individually or together |
| `--fse-disallowed` | chain `VkSurfaceFullScreenExclusiveInfoEXT` with `DISALLOWED` |

It also prints every `(format, colorSpace)` pair the surface supports, which is
useful on its own when checking whether a driver exposes HDR at all.

## `hdrcapture.exe` — absolute luminance readback

Captures the composed desktop through DXGI Desktop Duplication as
`R16G16B16A16_FLOAT` scRGB, where `1.0 == 80 nits`, and prints the measured
luminance at each patch centre.

```powershell
./hdrcapture.exe --rect 100 100 1280 720   # sample a window's client area
./hdrcapture.exe --grid 60 12              # coarse luminance map of the capture
```

This exists because **GDI screenshots cannot measure HDR** — `CopyFromScreen`
returns an SDR tonemap that cannot distinguish a correct ramp from a clamped
one. Judging HDR by eye is worse still; both produced repeated wrong conclusions
before these numbers were available.

Two things that silently corrupt a measurement:

- **Occlusion.** Duplication captures whatever is on top, so force the window
  topmost before sampling or you measure the terminal in front of it.
- **The sample's ImGui panel** is drawn at 94% alpha, so patches beneath it read
  at 6% of their real luminance. Run the sample with `--no-ui` when measuring.

The lowest one or two patches are unreliable in the duplication surface; patches
from 100 nits upward read exactly, which is the range where clamping shows.

## Reproducing the NVIDIA engine-name profile

Everything below is identical except the reported engine name:

```powershell
./vkhdrtest.exe --colorspace scrgb --fullscreen                  # correct
./vkhdrtest.exe --colorspace scrgb --fullscreen --engine DXVK    # clamped to SDR
```

Measured on driver 610.88, RTX 4080, Windows HDR enabled:

| `pEngineName` | measured nits |
| --- | --- |
| *(none)*, `dxvk`, `DXVK2`, `vkd3d`, `MyEngine` | `1 5 20 50 100 203 400 600 1000 2000 4000 10000` |
| `DXVK` | `0.2 0.9 9.2 62.4 180 180 180 180 180 180 180 180` |

The clamped values are exactly linear scRGB decoded as if it were sRGB and
scaled to 180-nit SDR white: 50 nits → `0.625` → `0.3467` → ×180 = **62.4**.
