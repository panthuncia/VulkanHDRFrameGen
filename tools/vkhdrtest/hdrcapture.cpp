// HDR desktop capture probe.
//
// GDI/CopyFromScreen returns an SDR-tonemapped grab, which cannot distinguish a
// correct HDR ramp from a clamped one. DXGI Desktop Duplication can hand back the
// composed desktop as R16G16B16A16_FLOAT scRGB instead, where 1.0 == 80 nits, so
// absolute luminance can actually be measured.
//
//   hdrcapture.exe [--rect X Y W H] [--patches N] [--raw]
//
// Prints the measured luminance at N patch centres spread across the rect, which
// is what the VulkanHDRFrameGen / vkhdrtest nit ramp draws.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_5.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstdint>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

float HalfToFloat(uint16_t value)
{
    const uint32_t sign = uint32_t(value & 0x8000u) << 16;
    uint32_t exponent = (value >> 10) & 0x1Fu;
    uint32_t mantissa = value & 0x3FFu;

    if (exponent == 0) {
        if (mantissa == 0) {
            const uint32_t bits = sign;
            float result;
            std::memcpy(&result, &bits, sizeof(result));
            return result;
        }
        // Subnormal: normalise it.
        exponent = 1;
        while ((mantissa & 0x400u) == 0) { mantissa <<= 1; exponent--; }
        mantissa &= 0x3FFu;
    } else if (exponent == 31) {
        const uint32_t bits = sign | 0x7F800000u | (mantissa << 13);
        float result;
        std::memcpy(&result, &bits, sizeof(result));
        return result;
    }

    const uint32_t bits = sign | ((exponent + 112) << 23) | (mantissa << 13);
    float result;
    std::memcpy(&result, &bits, sizeof(result));
    return result;
}

struct Args {
    int x = 0, y = 0, w = 0, h = 0;
    int patches = 12;
    bool haveRect = false;
    int gridW = 0, gridH = 0;   // optional coarse luminance grid, to see what was captured
};

} // namespace

int main(int argc, char** argv)
{
    Args args;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--rect" && i + 4 < argc) {
            args.x = std::atoi(argv[i + 1]); args.y = std::atoi(argv[i + 2]);
            args.w = std::atoi(argv[i + 3]); args.h = std::atoi(argv[i + 4]);
            i += 4; args.haveRect = true;
        } else if (a == "--patches" && i + 1 < argc) {
            args.patches = std::atoi(argv[++i]);
        } else if (a == "--grid" && i + 2 < argc) {
            args.gridW = std::atoi(argv[i + 1]);
            args.gridH = std::atoi(argv[i + 2]);
            i += 2;
        }
    }

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL level{};
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
            nullptr, 0, D3D11_SDK_VERSION, &device, &level, &context))) {
        std::printf("ERROR: D3D11CreateDevice failed\n");
        return 1;
    }

    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIOutput> output;
    if (FAILED(device.As(&dxgiDevice)) || FAILED(dxgiDevice->GetAdapter(&adapter)) ||
        FAILED(adapter->EnumOutputs(0, &output))) {
        std::printf("ERROR: could not enumerate output 0\n");
        return 1;
    }

    ComPtr<IDXGIOutput5> output5;
    if (FAILED(output.As(&output5))) {
        std::printf("ERROR: IDXGIOutput5 unavailable (needs Windows 10 1803+)\n");
        return 1;
    }

    // Ask for FP16 first; that is the only way to read back real HDR luminance.
    const DXGI_FORMAT formats[] = {
        DXGI_FORMAT_R16G16B16A16_FLOAT,
        DXGI_FORMAT_B8G8R8A8_UNORM,
    };

    ComPtr<IDXGIOutputDuplication> duplication;
    HRESULT hr = output5->DuplicateOutput1(device.Get(), 0,
        UINT(std::size(formats)), formats, &duplication);
    if (FAILED(hr)) {
        std::printf("ERROR: DuplicateOutput1 failed (0x%08X)\n", unsigned(hr));
        return 1;
    }

    // Drain frames for a while and keep the most recent one that actually carries a
    // present, so we never measure a stale desktop image from before the app drew.
    ComPtr<ID3D11Texture2D> frame;
    D3D11_TEXTURE2D_DESC desc{};
    ComPtr<ID3D11Texture2D> keep;
    int presented = 0;
    for (int attempt = 0; attempt < 400; attempt++) {
        DXGI_OUTDUPL_FRAME_INFO info{};
        ComPtr<IDXGIResource> resource;
        hr = duplication->AcquireNextFrame(200, &info, &resource);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT)
            continue;
        if (FAILED(hr)) {
            std::printf("ERROR: AcquireNextFrame failed (0x%08X)\n", unsigned(hr));
            return 1;
        }
        if (info.LastPresentTime.QuadPart != 0) {
            ComPtr<ID3D11Texture2D> texture;
            if (SUCCEEDED(resource.As(&texture))) {
                if (!keep) {
                    texture->GetDesc(&desc);
                    D3D11_TEXTURE2D_DESC copyDesc = desc;
                    copyDesc.Usage = D3D11_USAGE_DEFAULT;
                    copyDesc.BindFlags = 0;
                    copyDesc.MiscFlags = 0;
                    copyDesc.CPUAccessFlags = 0;
                    device->CreateTexture2D(&copyDesc, nullptr, &keep);
                }
                if (keep)
                    context->CopyResource(keep.Get(), texture.Get());
                presented++;
            }
        }
        duplication->ReleaseFrame();
        if (presented >= 8)
            break;
    }
    frame = keep;
    if (!frame) {
        std::printf("ERROR: no desktop frame captured (presented=%d)\n", presented);
        return 1;
    }
    frame->GetDesc(&desc);

    D3D11_TEXTURE2D_DESC stagingDesc = desc;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.BindFlags = 0;
    stagingDesc.MiscFlags = 0;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device->CreateTexture2D(&stagingDesc, nullptr, &staging))) {
        std::printf("ERROR: staging texture creation failed\n");
        return 1;
    }
    context->CopyResource(staging.Get(), frame.Get());

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
        std::printf("ERROR: map failed\n");
        return 1;
    }

    const bool isFloat = desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    std::printf("captured %ux%u  format=%d (%s)\n", desc.Width, desc.Height,
        int(desc.Format), isFloat ? "R16G16B16A16_FLOAT scRGB" : "8-bit UNORM (NOT HDR)");

    if (!args.haveRect) { args.x = 0; args.y = 0; args.w = int(desc.Width); args.h = int(desc.Height); }

    auto sampleNits = [&](int px, int py) -> float {
        px = std::clamp(px, 0, int(desc.Width) - 1);
        py = std::clamp(py, 0, int(desc.Height) - 1);
        const auto* row = static_cast<const uint8_t*>(mapped.pData) + size_t(py) * mapped.RowPitch;
        if (isFloat) {
            const auto* px16 = reinterpret_cast<const uint16_t*>(row) + size_t(px) * 4;
            const float r = HalfToFloat(px16[0]);
            const float g = HalfToFloat(px16[1]);
            const float b = HalfToFloat(px16[2]);
            // scRGB: 1.0 == 80 nits, Rec.709 luminance weights.
            return (0.2126f * r + 0.7152f * g + 0.0722f * b) * 80.0f;
        }
        const auto* px8 = row + size_t(px) * 4;
        const float b = px8[0] / 255.0f, g = px8[1] / 255.0f, r = px8[2] / 255.0f;
        return (0.2126f * r + 0.7152f * g + 0.0722f * b) * 80.0f;
    };

    std::printf("sampling rect %d,%d %dx%d across %d patches\n",
        args.x, args.y, args.w, args.h, args.patches);
    std::printf("PATCHES");
    const int cy = args.y + args.h / 2;
    for (int i = 0; i < args.patches; i++) {
        const int cx = args.x + int((i + 0.5) * args.w / args.patches);
        std::printf(" %.1f", sampleNits(cx, cy));
    }
    std::printf("\n");

    if (args.gridW > 0 && args.gridH > 0) {
        std::printf("luminance grid over the sampled rect (nits):\n");
        for (int gy = 0; gy < args.gridH; gy++) {
            const int py = args.y + int((gy + 0.5) * args.h / args.gridH);
            std::printf("  ");
            for (int gx = 0; gx < args.gridW; gx++) {
                const int px = args.x + int((gx + 0.5) * args.w / args.gridW);
                const float nits = sampleNits(px, py);
                // Compact magnitude glyphs so structure is readable at a glance.
                const char* glyph = nits < 1.0f ? "." : nits < 10.0f ? ":"
                    : nits < 60.0f ? "-" : nits < 150.0f ? "+"
                    : nits < 400.0f ? "*" : nits < 1200.0f ? "#" : "@";
                std::printf("%s", glyph);
            }
            std::printf("\n");
        }
        std::printf("  legend: '.'<1  ':'<10  '-'<60  '+'<150  '*'<400  '#'<1200  '@'>=1200 nits\n");
    }

    context->Unmap(staging.Get(), 0);
    duplication->ReleaseFrame();
    return 0;
}
