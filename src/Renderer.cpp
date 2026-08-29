#include "Renderer.h"

#include "DxvkRuntime.h"
#include "FrameGenerationSession.h"
#include "Log.h"
#include "StreamlineD3D12.h"

#include <imgui.h>
#include <imgui_impl_win32.h>

namespace
{
	constexpr char kShaderSource[] = R"(
cbuffer FrameConstants : register(b0)
{
    float2 currentOffset;
    float2 previousOffset;
    float2 viewportSize;
    float2 padding;
};

struct VsOutput
{
    float4 position : SV_Position;
    float2 currentNdc : TEXCOORD0;
    float2 previousNdc : TEXCOORD1;
    float3 barycentric : TEXCOORD2;
};

VsOutput VSMain(uint vertexId : SV_VertexID)
{
#if NIT_PATTERN
    // Fullscreen triangle: the validation pattern owns every pixel so the black
    // surround is a true 0-nit reference rather than the usual 2-nit clear.
    VsOutput patternResult;
    float2 uv = float2((vertexId << 1) & 2, vertexId & 2);
    patternResult.position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.5, 1.0);
    patternResult.currentNdc = patternResult.position.xy;
    patternResult.previousNdc = patternResult.position.xy;
    patternResult.barycentric = float3(0.0, 0.0, 0.0);
    return patternResult;
#else
    static const float2 vertices[3] = {
        float2(-0.42, -0.34), float2(0.0, 0.46), float2(0.42, -0.34)
    };
    VsOutput result;
    result.currentNdc = vertices[vertexId] + currentOffset;
    result.previousNdc = vertices[vertexId] + previousOffset;
    result.position = float4(result.currentNdc, 0.5, 1.0);
    result.barycentric = vertexId == 0 ? float3(1, 0, 0) :
        vertexId == 1 ? float3(0, 1, 0) : float3(0, 0, 1);
    return result;
#endif
}

float3 Linear709To2020(float3 value)
{
    return mul(float3x3(
        0.627404, 0.329283, 0.043313,
        0.069097, 0.919540, 0.011362,
        0.016391, 0.088013, 0.895595), value);
}

float3 PqEncode(float3 nits)
{
    const float m1 = 2610.0 / 16384.0;
    const float m2 = 2523.0 / 32.0;
    const float c1 = 3424.0 / 4096.0;
    const float c2 = 2413.0 / 128.0;
    const float c3 = 2392.0 / 128.0;
    float3 y = pow(saturate(nits / 10000.0), m1);
    return pow((c1 + c2 * y) / (1.0 + c3 * y), m2);
}

float3 PqDecode(float3 value)
{
    const float m1 = 2610.0 / 16384.0;
    const float m2 = 2523.0 / 32.0;
    const float c1 = 3424.0 / 4096.0;
    const float c2 = 2413.0 / 128.0;
    const float c3 = 2392.0 / 128.0;
    float3 p = pow(saturate(value), 1.0 / m2);
    return 10000.0 * pow(max(p - c1, 0.0) / max(c2 - c3 * p, 1e-6), 1.0 / m1);
}

struct PsOutput
{
    float4 color : SV_Target0;
    float2 motion : SV_Target1;
};

PsOutput PSMain(VsOutput input)
{
#if NIT_PATTERN
    // Neutral patches at known absolute luminances on a 0-nit surround. Each
    // patch is deliberately small: a full-field 1000-nit request is pulled down
    // hard by an OLED's automatic brightness limiter, which would mask whether
    // the PQ signal itself survives the presentation path intact.
    PsOutput patternResult;
    NIT_TABLE
    float2 pixel = input.position.xy;
    float cellWidth = viewportSize.x / float(NIT_COUNT);
    int index = clamp(int(pixel.x / cellWidth), 0, NIT_COUNT - 1);
    float2 center = float2((float(index) + 0.5) * cellWidth, viewportSize.y * 0.5);
    float halfExtent = min(cellWidth * 0.35, viewportSize.y * 0.14);
    float2 delta = abs(pixel - center);
    float nits = (delta.x <= halfExtent && delta.y <= halfExtent) ? kNits[index] : 0.0;
#if OUTPUT_MODE == 0
    patternResult.color = float4(pow(saturate(nits / 203.0), 1.0 / 2.2).xxx, 1.0);
#elif OUTPUT_MODE == 1
    patternResult.color = float4(PqEncode(Linear709To2020(float3(1.0, 1.0, 1.0)) * nits), 1.0);
#else
    patternResult.color = float4((nits / 80.0).xxx, 1.0);
#endif
    patternResult.motion = float2(0.0, 0.0);
    return patternResult;
#else
    PsOutput result;
    float3 linearColor = input.barycentric.x * float3(1.0, 0.08, 0.02) +
        input.barycentric.y * float3(0.06, 1.0, 0.08) +
        input.barycentric.z * float3(0.04, 0.12, 1.0);
#if OUTPUT_MODE == 0
    result.color = float4(pow(saturate(linearColor), 1.0 / 2.2), 1.0);
#elif OUTPUT_MODE == 1
    float luminancePulse = 350.0 + 250.0 * input.barycentric.y;
    result.color = float4(PqEncode(Linear709To2020(linearColor) * luminancePulse), 1.0);
#elif OUTPUT_MODE == 2
    // scRGB uses linear Rec.709 values where 1.0 represents 80 nits.
    float luminancePulse = 350.0 + 250.0 * input.barycentric.y;
    result.color = float4(linearColor * (luminancePulse / 80.0), 1.0);
#else
    // Explicitly model the pre-conversion proposal: create the HDR10 signal,
    // decode it, transform BT.2020 back to Rec.709, and write linear scRGB.
    float luminancePulse = 350.0 + 250.0 * input.barycentric.y;
    float3 hdr10 = PqEncode(Linear709To2020(linearColor) * luminancePulse);
    float3 nits2020 = PqDecode(hdr10);
    float3 nits709 = mul(float3x3(
         1.660491, -0.587641, -0.072850,
        -0.124550,  1.132900, -0.008349,
        -0.018151, -0.100579,  1.118730), nits2020);
    result.color = float4(nits709 / 80.0, 1.0);
#endif
    float2 ndcMotion = input.currentNdc - input.previousNdc;
    result.motion = ndcMotion * float2(0.5 * viewportSize.x, -0.5 * viewportSize.y);
    return result;
#endif
}
)";

	// Single source of truth for the validation pattern, expanded into the shader
	// so the HLSL table and the CPU-side readback cannot drift apart.
	inline constexpr std::array kNitLevels{
		1.0f, 5.0f, 20.0f, 50.0f, 100.0f, 203.0f, 400.0f, 600.0f, 1000.0f, 2000.0f, 4000.0f, 10000.0f };

	float PqDecodeToNits(float value)
	{
		constexpr float m1 = 2610.0f / 16384.0f;
		constexpr float m2 = 2523.0f / 32.0f;
		constexpr float c1 = 3424.0f / 4096.0f;
		constexpr float c2 = 2413.0f / 128.0f;
		constexpr float c3 = 2392.0f / 128.0f;
		const float p = std::pow(std::clamp(value, 0.0f, 1.0f), 1.0f / m2);
		return 10000.0f * std::pow(std::max(p - c1, 0.0f) / std::max(c2 - c3 * p, 1e-6f), 1.0f / m1);
	}

	std::string BuildShaderSource(bool nitPattern)
	{
		std::string source = kShaderSource;
		std::string table = "static const float kNits[" + std::to_string(kNitLevels.size()) + "] = {";
		for (size_t i = 0; i < kNitLevels.size(); ++i)
			table += (i ? ", " : "") + std::format("{:.1f}", kNitLevels[i]);
		table += "};";
		const std::string placeholder = "NIT_TABLE";
		if (const size_t position = source.find(placeholder); position != std::string::npos)
			source.replace(position, placeholder.size(), nitPattern ? table : std::string());
		return source;
	}

	ComPtr<ID3DBlob> CompileShader(const char* entry, const char* target, int outputMode,
		bool nitPattern)
	{
		const std::string source = BuildShaderSource(nitPattern);
		const std::string value = std::to_string(outputMode);
		const std::string pattern = nitPattern ? "1" : "0";
		const std::string count = std::to_string(kNitLevels.size());
		D3D_SHADER_MACRO defines[] = {
			{ "OUTPUT_MODE", value.c_str() },
			{ "NIT_PATTERN", pattern.c_str() },
			{ "NIT_COUNT", count.c_str() },
			{ nullptr, nullptr } };
		ComPtr<ID3DBlob> shader;
		ComPtr<ID3DBlob> errors;
		const HRESULT result = D3DCompile(source.data(), source.size(), "Triangle.hlsl",
			defines, nullptr, entry, target, D3DCOMPILE_ENABLE_STRICTNESS, 0,
			shader.GetAddressOf(), errors.GetAddressOf());
		if (FAILED(result)) {
			Log::Error("Shader compilation failed: {}", errors ?
				static_cast<const char*>(errors->GetBufferPointer()) : "unknown error");
			return {};
		}
		return shader;
	}

	void StoreMatrix(sl::float4x4& destination, const DirectX::XMMATRIX& source)
	{
		DirectX::XMFLOAT4X4 matrix;
		DirectX::XMStoreFloat4x4(&matrix, source);
		for (uint32_t row = 0; row < 4; ++row)
			destination.setRow(row, sl::float4(matrix.m[row][0], matrix.m[row][1],
				matrix.m[row][2], matrix.m[row][3]));
	}
}

Renderer::Renderer(DxvkRuntime& runtime, PresentationMode selectedMode) :
	dxvk(runtime), mode(selectedMode), description(DescribeMode(selectedMode)),
	wsiFifoPresent(UsesFullscreenVulkanWsi(selectedMode))
{
}

Renderer::~Renderer()
{
	if (imguiInitialized) {
		imguiBackend.Shutdown();
		ImGui_ImplWin32_Shutdown();
		ImGui::DestroyContext();
	}
	if (context)
		context->ClearState();
}

bool Renderer::Initialize(uint32_t renderWidth, uint32_t renderHeight,
	FrameGenerationSession* streamlineSession)
{
	width = renderWidth;
	height = renderHeight;
	streamline = streamlineSession;
	startTime = std::chrono::steady_clock::now();
	if (!dxvk.CreateDevice(device, context) || !dxvk.CreateFactory(factory))
		return false;
	// No swapchain or WSI object exists yet. The caller may now bind the Vulkan
	// Streamline session or initialize the isolated native D3D12 owner.
	return true;
}

bool Renderer::FinalizePresentation(HWND window)
{
	if (!CreateSwapchain(window))
		return false;
	IMGUI_CHECKVERSION();
	ImGui::CreateContext();
	ImGui::StyleColorsDark();
	ImGuiStyle& style = ImGui::GetStyle();
	style.WindowRounding = 7.0f;
	style.FrameRounding = 4.0f;
	style.WindowPadding = { 14.0f, 12.0f };
	if (!ImGui_ImplWin32_Init(window) ||
		!imguiBackend.Initialize(device.Get(), context.Get(), description.format))
		return false;
	imguiInitialized = true;
	return true;
}

bool Renderer::CreateSwapchain(HWND window)
{
	DXGI_SWAP_CHAIN_DESC desc{};
	desc.BufferDesc.Width = width;
	desc.BufferDesc.Height = height;
	desc.BufferDesc.Format = description.format;
	desc.SampleDesc.Count = 1;
	desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	desc.BufferCount = 3;
	desc.OutputWindow = window;
	desc.Windowed = TRUE;
	desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
	const HRESULT result = factory->CreateSwapChain(device.Get(), &desc, swapchain.GetAddressOf());
	if (FAILED(result)) {
		Log::Error("DXVK swapchain creation failed (0x{:08X})", static_cast<uint32_t>(result));
		return false;
	}
	if (FAILED(swapchain.As(&swapchain3))) {
		Log::Error("IDXGISwapChain3 unavailable");
		return false;
	}

	UINT support = 0;
	const HRESULT supportResult = swapchain3->CheckColorSpaceSupport(description.colorSpace, &support);
	const HRESULT colorResult = SUCCEEDED(supportResult) &&
		(support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) ?
		swapchain3->SetColorSpace1(description.colorSpace) : E_FAIL;
	Log::Info("Color-space negotiation: space={} support=0x{:X} setResult=0x{:08X}",
		static_cast<uint32_t>(description.colorSpace), support, static_cast<uint32_t>(colorResult));
	if (FAILED(colorResult) && description.hdr)
		Log::Warn("Requested HDR color space is unavailable; results are not representative");
	if (description.colorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) {
		if (OmitsHdrMetadata(mode)) {
			Log::Info("HDR10 metadata deliberately omitted for diagnostic mode");
			return CreateRenderTargets() && CreatePipeline();
		}
		ComPtr<IDXGISwapChain4> swapchain4;
		if (SUCCEEDED(swapchain.As(&swapchain4))) {
			DXGI_HDR_METADATA_HDR10 metadata{};
			metadata.RedPrimary[0] = 35400;
			metadata.RedPrimary[1] = 14600;
			metadata.GreenPrimary[0] = 8500;
			metadata.GreenPrimary[1] = 39850;
			metadata.BluePrimary[0] = 6550;
			metadata.BluePrimary[1] = 2300;
			metadata.WhitePoint[0] = 15635;
			metadata.WhitePoint[1] = 16450;
			// DXGI uses whole nits for MaxMasteringLuminance (only the minimum
			// luminance field uses 0.0001-nit units).
			const bool contentMatchedMetadata = UsesContentMatchedHdrMetadata(mode);
			metadata.MaxMasteringLuminance = contentMatchedMetadata ? 600 : 1000;
			metadata.MinMasteringLuminance = 50;
			metadata.MaxContentLightLevel = contentMatchedMetadata ? 600 : 1000;
			metadata.MaxFrameAverageLightLevel = contentMatchedMetadata ? 200 : 400;
			const HRESULT metadataResult = swapchain4->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10,
				sizeof(metadata), &metadata);
			Log::Info("HDR10 metadata result=0x{:08X}, mastering={} nits, MaxCLL={} nits, MaxFALL={} nits",
				static_cast<uint32_t>(metadataResult), metadata.MaxMasteringLuminance,
				metadata.MaxContentLightLevel, metadata.MaxFrameAverageLightLevel);
		}
	}
	return CreateRenderTargets() && CreatePipeline();
}

bool Renderer::CreateRenderTargets()
{
	if (FAILED(swapchain->GetBuffer(0, IID_PPV_ARGS(backbuffer.GetAddressOf()))) ||
		FAILED(device->CreateRenderTargetView(backbuffer.Get(), nullptr, backbufferView.GetAddressOf())))
		return false;

	D3D11_TEXTURE2D_DESC motionDesc{};
	motionDesc.Width = width;
	motionDesc.Height = height;
	motionDesc.MipLevels = 1;
	motionDesc.ArraySize = 1;
	motionDesc.Format = DXGI_FORMAT_R16G16_FLOAT;
	motionDesc.SampleDesc.Count = 1;
	motionDesc.Usage = D3D11_USAGE_DEFAULT;
	motionDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
	if (FAILED(device->CreateTexture2D(&motionDesc, nullptr, motionVectors.GetAddressOf())) ||
		FAILED(device->CreateRenderTargetView(motionVectors.Get(), nullptr, motionVectorsView.GetAddressOf())))
		return false;

	D3D11_TEXTURE2D_DESC depthDesc{};
	depthDesc.Width = width;
	depthDesc.Height = height;
	depthDesc.MipLevels = 1;
	depthDesc.ArraySize = 1;
	depthDesc.Format = DXGI_FORMAT_R32_TYPELESS;
	depthDesc.SampleDesc.Count = 1;
	depthDesc.Usage = D3D11_USAGE_DEFAULT;
	depthDesc.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
	D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
	dsvDesc.Format = DXGI_FORMAT_D32_FLOAT;
	dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
	if (FAILED(device->CreateTexture2D(&depthDesc, nullptr, depth.GetAddressOf())) ||
		FAILED(device->CreateDepthStencilView(depth.Get(), &dsvDesc, depthView.GetAddressOf())))
		return false;
	return true;
}

bool Renderer::CreatePipeline()
{
	const int outputMode = mode == PresentationMode::Sdr ? 0 :
		mode == PresentationMode::ScRgbPreConversion ? 3 :
		(description.format == DXGI_FORMAT_R10G10B10A2_UNORM ? 1 : 2);
	const ComPtr<ID3DBlob> vs = CompileShader("VSMain", "vs_5_0", outputMode, nitPattern);
	const ComPtr<ID3DBlob> ps = CompileShader("PSMain", "ps_5_0", outputMode, nitPattern);
	if (!vs || !ps)
		return false;
	if (FAILED(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr,
		vertexShader.GetAddressOf())) ||
		FAILED(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr,
			pixelShader.GetAddressOf())))
		return false;

	D3D11_BUFFER_DESC constantDesc{};
	constantDesc.ByteWidth = sizeof(FrameConstants);
	constantDesc.Usage = D3D11_USAGE_DYNAMIC;
	constantDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	constantDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	return SUCCEEDED(device->CreateBuffer(&constantDesc, nullptr, frameConstants.GetAddressOf()));
}

bool Renderer::RenderFrame()
{
	// CreateSwapchain is deferred until after the caller has initialized
	// Streamline. Store the HWND in the swapchain through a one-time factory
	// creation performed from main via the helper message below.
	if (!swapchain)
		return false;
	if (streamline)
		streamline->BeginFrame(frameId + 1);
	// Skip the ImGui frame entirely rather than submitting an empty one. Running
	// NewFrame/Render with no window submitted intermittently faults inside
	// ImFontAtlasUpdateDrawListsSharedData on the pinned ImGui 1.93 WIP, whose
	// dynamic font atlas this sample's legacy custom backend does not opt into.
	if (showUi) {
		ImGui_ImplWin32_NewFrame();
		ImGui::NewFrame();
		DrawControlPanel();
	}

	const float seconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - startTime).count();
	const float currentOffset = std::sin(seconds * 1.25f) * 0.38f;
	FrameConstants constants{ { currentOffset, 0.0f }, { previousOffset, 0.0f },
		{ static_cast<float>(width), static_cast<float>(height) }, {} };
	previousOffset = currentOffset;
	D3D11_MAPPED_SUBRESOURCE mapped{};
	if (FAILED(context->Map(frameConstants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
		return false;
	std::memcpy(mapped.pData, &constants, sizeof(constants));
	context->Unmap(frameConstants.Get(), 0);

	const float background = BackgroundValue();
	const float clearColor[] = { background, background, background, 1.0f };
	const float clearMotion[] = { 0, 0, 0, 0 };
	context->ClearRenderTargetView(backbufferView.Get(), clearColor);
	context->ClearRenderTargetView(motionVectorsView.Get(), clearMotion);
	context->ClearDepthStencilView(depthView.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
	ID3D11RenderTargetView* targets[] = { backbufferView.Get(), motionVectorsView.Get() };
	context->OMSetRenderTargets(static_cast<UINT>(std::size(targets)), targets, depthView.Get());
	// ImGui is rendered last and deliberately enables scissoring, alpha blending,
	// and a UI-specific input layout. Explicitly restore the complete fixed-function
	// state for the scene rather than allowing that state to leak into the next
	// frame and clip the triangle to the control panel's final clip rectangle.
	context->IASetInputLayout(nullptr);
	ID3D11Buffer* noVertexBuffer = nullptr;
	const UINT noStride = 0;
	const UINT noOffset = 0;
	context->IASetVertexBuffers(0, 1, &noVertexBuffer, &noStride, &noOffset);
	D3D11_VIEWPORT viewport{ 0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1 };
	context->RSSetViewports(1, &viewport);
	context->RSSetState(nullptr);
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	context->OMSetBlendState(nullptr, nullptr, 0xffffffff);
	context->OMSetDepthStencilState(nullptr, 0);
	context->VSSetShader(vertexShader.Get(), nullptr, 0);
	context->PSSetShader(pixelShader.Get(), nullptr, 0);
	ID3D11Buffer* buffers[] = { frameConstants.Get() };
	context->VSSetConstantBuffers(0, 1, buffers);
	// PSMain reads viewportSize too, both to scale NDC motion into pixel units and
	// to lay out the nit validation pattern. Without this bind it sampled an unset
	// constant buffer as zero, which silently reduced every motion vector to (0, 0).
	context->PSSetConstantBuffers(0, 1, buffers);
	context->Draw(3, 0);
	if (!signalReadbackLogged && frameId >= 120 && description.hdr) {
		if (nitPattern)
			LogNitPatternReadback();
		else
			LogSignalReadback(currentOffset);
	}

	if (showUi) {
		ImGui::Render();
		ID3D11RenderTargetView* uiTarget = backbufferView.Get();
		context->OMSetRenderTargets(1, &uiTarget, nullptr);
		imguiBackend.Render(ImGui::GetDrawData());
	}

	++frameId;
	if (streamline) {
		streamline->SetEnabled(frameGenerationEnabled);
		(void)streamline->SubmitFrame(BuildStreamlineConstants(), depth.Get(), motionVectors.Get(),
			width, height, frameId);
	}
	const HRESULT presentResult = swapchain->Present(wsiFifoPresent ? 1u : 0u, 0);
	if (FAILED(presentResult)) {
		Log::Error("Present failed (0x{:08X})", static_cast<uint32_t>(presentResult));
		return false;
	}
	return true;
}

void Renderer::LogSignalReadback(float triangleOffset)
{
	signalReadbackLogged = true;
	D3D11_TEXTURE2D_DESC sourceDesc{};
	backbuffer->GetDesc(&sourceDesc);
	D3D11_TEXTURE2D_DESC stagingDesc = sourceDesc;
	stagingDesc.Usage = D3D11_USAGE_STAGING;
	stagingDesc.BindFlags = 0;
	stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	stagingDesc.MiscFlags = 0;
	ComPtr<ID3D11Texture2D> staging;
	if (FAILED(device->CreateTexture2D(&stagingDesc, nullptr, staging.GetAddressOf()))) {
		Log::Warn("Could not create the HDR diagnostic readback texture");
		return;
	}
	context->CopyResource(staging.Get(), backbuffer.Get());
	D3D11_MAPPED_SUBRESOURCE mapped{};
	if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
		Log::Warn("Could not map the HDR diagnostic readback texture");
		return;
	}

	// Sample the triangle centroid. Its expected shader result is approximately
	// (1.99, 2.17, 2.06), i.e. valid linear scRGB values around 160-173 nits.
	const float centroidNdcY = (-0.34f + 0.46f - 0.34f) / 3.0f;
	const uint32_t x = std::clamp(static_cast<uint32_t>(
		(triangleOffset + 1.0f) * 0.5f * static_cast<float>(width)), 0u, width - 1u);
	const uint32_t y = std::clamp(static_cast<uint32_t>(
		(1.0f - centroidNdcY) * 0.5f * static_cast<float>(height)), 0u, height - 1u);
	const std::byte* row = static_cast<const std::byte*>(mapped.pData) +
		static_cast<size_t>(y) * mapped.RowPitch;
	std::array<float, 4> values{};
	if (sourceDesc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
		const auto* pixel = reinterpret_cast<const uint16_t*>(row) + static_cast<size_t>(x) * 4u;
		values = {
			DirectX::PackedVector::XMConvertHalfToFloat(pixel[0]),
			DirectX::PackedVector::XMConvertHalfToFloat(pixel[1]),
			DirectX::PackedVector::XMConvertHalfToFloat(pixel[2]),
			DirectX::PackedVector::XMConvertHalfToFloat(pixel[3]),
		};
		signalReadbackValues = values;
	} else if (sourceDesc.Format == DXGI_FORMAT_R10G10B10A2_UNORM) {
		const uint32_t pixel = reinterpret_cast<const uint32_t*>(row)[x];
		values = {
			static_cast<float>(pixel & 0x3ffu) / 1023.0f,
			static_cast<float>((pixel >> 10u) & 0x3ffu) / 1023.0f,
			static_cast<float>((pixel >> 20u) & 0x3ffu) / 1023.0f,
			static_cast<float>((pixel >> 30u) & 0x3u) / 3.0f,
		};
	}
	context->Unmap(staging.Get(), 0);
	if (sourceDesc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
		Log::Info("scRGB D3D11 readback at triangle centroid ({}, {}): ({:.4f}, {:.4f}, {:.4f}, {:.4f}); RGB nits=({:.1f}, {:.1f}, {:.1f})",
			x, y, values[0], values[1], values[2], values[3],
			values[0] * 80.0f, values[1] * 80.0f, values[2] * 80.0f);
	} else {
		Log::Info("HDR10 D3D11 readback at triangle centroid ({}, {}): PQ=({:.4f}, {:.4f}, {:.4f}, {:.4f})",
			x, y, values[0], values[1], values[2], values[3]);
	}
}

void Renderer::LogNitPatternReadback()
{
	signalReadbackLogged = true;
	D3D11_TEXTURE2D_DESC sourceDesc{};
	backbuffer->GetDesc(&sourceDesc);
	D3D11_TEXTURE2D_DESC stagingDesc = sourceDesc;
	stagingDesc.Usage = D3D11_USAGE_STAGING;
	stagingDesc.BindFlags = 0;
	stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	stagingDesc.MiscFlags = 0;
	ComPtr<ID3D11Texture2D> staging;
	if (FAILED(device->CreateTexture2D(&stagingDesc, nullptr, staging.GetAddressOf()))) {
		Log::Warn("Could not create the nit-pattern readback texture");
		return;
	}
	context->CopyResource(staging.Get(), backbuffer.Get());
	D3D11_MAPPED_SUBRESOURCE mapped{};
	if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
		Log::Warn("Could not map the nit-pattern readback texture");
		return;
	}

	Log::Info("Nit validation pattern readback ({} patches, backbuffer {}x{}):",
		kNitLevels.size(), width, height);
	const float cellWidth = static_cast<float>(width) / static_cast<float>(kNitLevels.size());
	const uint32_t y = height / 2u;
	const std::byte* row = static_cast<const std::byte*>(mapped.pData) +
		static_cast<size_t>(y) * mapped.RowPitch;
	for (size_t i = 0; i < kNitLevels.size(); ++i) {
		const uint32_t x = std::clamp(static_cast<uint32_t>(
			(static_cast<float>(i) + 0.5f) * cellWidth), 0u, width - 1u);
		if (sourceDesc.Format == DXGI_FORMAT_R10G10B10A2_UNORM) {
			const uint32_t pixel = reinterpret_cast<const uint32_t*>(row)[x];
			const float encoded = static_cast<float>(pixel & 0x3ffu) / 1023.0f;
			Log::Info("  requested {:>7.0f} nits -> PQ {:.4f} -> decodes to {:>7.1f} nits",
				kNitLevels[i], encoded, PqDecodeToNits(encoded));
		} else if (sourceDesc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
			const auto* pixel = reinterpret_cast<const uint16_t*>(row) + static_cast<size_t>(x) * 4u;
			const float value = DirectX::PackedVector::XMConvertHalfToFloat(pixel[0]);
			Log::Info("  requested {:>7.0f} nits -> scRGB {:.4f} -> {:>7.1f} nits",
				kNitLevels[i], value, value * 80.0f);
		}
	}
	context->Unmap(staging.Get(), 0);
}

std::optional<PresentationMode> Renderer::ConsumeRequestedMode()
{
	return std::exchange(requestedMode, std::nullopt);
}

void Renderer::DrawControlPanel()
{
	ImGui::SetNextWindowPos({ 20.0f, 20.0f }, ImGuiCond_Once);
	ImGui::SetNextWindowSize({ 455.0f, 0.0f }, ImGuiCond_Once);
	ImGui::SetNextWindowBgAlpha(0.94f);
	if (!ImGui::Begin("DXVK HDR / Streamline presentation lab", nullptr,
		ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize)) {
		ImGui::End();
		return;
	}

	const char* currentName = "Unknown";
	const auto narrow = [](std::wstring_view text) {
		if (text.empty())
			return std::string{};
		const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
			nullptr, 0, nullptr, nullptr);
		std::string result(static_cast<size_t>(size), '\0');
		WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
			result.data(), size, nullptr, nullptr);
		return result;
	};
	const std::string currentNameStorage = narrow(description.menuName);
	currentName = currentNameStorage.c_str();
	if (ImGui::BeginCombo("Presentation path", currentName)) {
		for (const auto& candidate : kModes) {
			const std::string name = narrow(candidate.menuName);
			const bool selected = candidate.mode == mode;
			if (ImGui::Selectable(name.c_str(), selected) && !selected)
				requestedMode = candidate.mode;
			if (selected)
				ImGui::SetItemDefaultFocus();
		}
		ImGui::EndCombo();
	}

	ImGui::Separator();
	const float applicationFps = ImGui::GetIO().Framerate;
	const uint32_t presentedFrames = streamline ? streamline->FramesPresented() : 1u;
	const float outputFps = applicationFps * static_cast<float>(presentedFrames);
	ImGui::Text("Application FPS       %7.1f", applicationFps);
	ImGui::Text("Presented multiplier  %7ux", presentedFrames);
	ImGui::Text("Estimated output FPS  %7.1f", outputFps);
	ImGui::Text("Frame ID               %7u", frameId);

	ImGui::Separator();
	ImGui::TextUnformatted("Frame generation");
	if (streamline) {
		const bool supported = streamline->IsSupported();
		const bool actuallyGenerating = supported && frameGenerationEnabled && presentedFrames > 1;
		ImGui::Text("Support: %s", supported ? "available" : "waiting / unavailable");
		if (ImGui::Checkbox("Request DLSS-G", &frameGenerationEnabled))
			streamline->SetEnabled(frameGenerationEnabled);
		const ImVec4 stateColor = actuallyGenerating ? ImVec4(0.25f, 1.0f, 0.35f, 1.0f) :
			ImVec4(1.0f, 0.65f, 0.2f, 1.0f);
		ImGui::TextColored(stateColor, "Actual state: %s",
			actuallyGenerating ? "GENERATING AND PRESENTING" :
			frameGenerationEnabled ? "REQUESTED, NOT PRESENTING" : "OFF");
		ImGui::Text("Maximum supported generated frames: %u", streamline->MaxGeneratedFrames());
		if (mode == PresentationMode::VulkanStreamlineHdr10ToScRgb) {
			ImGui::Separator();
			ImGui::TextColored({ 0.25f, 1.0f, 0.35f, 1.0f }, "DOWNSTREAM HDR10 -> scRGB LAYER");
			ImGui::TextWrapped("DXVK -> Streamline HDR10 proxy -> generated/real HDR10 presents -> lower Vulkan conversion layer -> real scRGB WSI");
		}
	} else {
		ImGui::TextDisabled("DLSS-G is intentionally unavailable in this path.");
		if (mode == PresentationMode::ScRgbPreConversion)
			ImGui::TextWrapped("Only the application frame has been converted. Streamline's generated frames are private to its Present path.");
	}

	ImGui::Separator();
	ImGui::TextUnformatted("Active pipeline");
	ImGui::Text("Renderer: D3D11 through bundled DXVK fork");
	ImGui::Text("Presenter: %s", description.allVulkanStreamline ?
		"Streamline-interposed Vulkan WSI" : description.useNativePresenter ?
		"native D3D12 / DXGI" : "DXVK Vulkan WSI");
	ImGui::Text("Surface: %s", description.allVulkanStreamline ?
		"HDR10 app image -> RGBA16F linear scRGB WSI" : description.format == DXGI_FORMAT_R10G10B10A2_UNORM ?
		"RGB10A2 + PQ / BT.2020" : description.format == DXGI_FORMAT_R16G16B16A16_FLOAT ?
		"RGBA16F linear scRGB" : "RGBA8 SDR");
	if (ForcesHdr10PresentConversion(mode))
		ImGui::TextColored({ 1.0f, 0.75f, 0.2f, 1.0f },
			"A/B override: PQ -> scRGB -> PQ present conversion");
	if (UsesApplicationControlledFse(mode))
		ImGui::TextColored({ 1.0f, 0.3f, 0.3f, 1.0f },
			"Expected NVIDIA ICD crash before this panel is rendered");
	if (!description.useNativePresenter) {
		ImGui::Checkbox("Use FIFO / VSync presentation", &wsiFifoPresent);
		ImGui::TextDisabled("HDR WSI defaults to FIFO on the composited path; immediate mode remains available for comparison.");
	}
	if (description.format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
		if (signalReadbackValues[3] > 0.0f) {
			ImGui::Text("Pre-present D3D11 readback: %.3f, %.3f, %.3f (%.0f, %.0f, %.0f nits)",
				signalReadbackValues[0], signalReadbackValues[1], signalReadbackValues[2],
				signalReadbackValues[0] * 80.0f, signalReadbackValues[1] * 80.0f,
				signalReadbackValues[2] * 80.0f);
			ImGui::TextColored({ 0.3f, 1.0f, 0.4f, 1.0f }, "Application scRGB signal: VALID");
		} else {
			ImGui::TextDisabled("Waiting for the one-time scRGB readback...");
		}
	}
	if (description.format == DXGI_FORMAT_R10G10B10A2_UNORM && signalReadbackValues[3] > 0.0f)
		ImGui::Text("Pre-present D3D11 readback (PQ): %.4f, %.4f, %.4f",
			signalReadbackValues[0], signalReadbackValues[1], signalReadbackValues[2]);
	const std::string expectation = narrow(description.expectation);
	ImGui::TextWrapped("%s", expectation.c_str());

	ImGui::Separator();
	if (ImGui::Button("Exit"))
		exitRequested = true;
	ImGui::SameLine();
	ImGui::TextDisabled("Mode changes relaunch in a clean process");
	ImGui::End();
}

void Renderer::ToggleFrameGeneration()
{
	if (!streamline)
		return;
	frameGenerationEnabled = !frameGenerationEnabled;
	streamline->SetEnabled(frameGenerationEnabled);
	Log::Info("DLSS-G toggled {}", frameGenerationEnabled ? "on" : "off");
}

std::wstring Renderer::WindowStatus() const
{
	std::string streamlineStatus = streamline ? streamline->StatusText() :
		(mode == PresentationMode::ScRgbPreConversion ?
			"No generated-frame callback: a second swapchain would be required" : "Frame generation inactive");
	return std::format(L"DXVK HDR/Streamline Sample — {} — {}",
		description.shortName, std::wstring(streamlineStatus.begin(), streamlineStatus.end()));
}

sl::Constants Renderer::BuildStreamlineConstants() const
{
	sl::Constants constants{};
	const float aspect = static_cast<float>(width) / static_cast<float>(height);
	const auto projection = DirectX::XMMatrixPerspectiveFovLH(DirectX::XMConvertToRadians(60.0f), aspect, 0.1f, 100.0f);
	StoreMatrix(constants.cameraViewToClip, projection);
	StoreMatrix(constants.clipToCameraView, DirectX::XMMatrixInverse(nullptr, projection));
	StoreMatrix(constants.clipToPrevClip, DirectX::XMMatrixIdentity());
	StoreMatrix(constants.prevClipToClip, DirectX::XMMatrixIdentity());
	StoreMatrix(constants.clipToLensClip, DirectX::XMMatrixIdentity());
	constants.jitterOffset = { 0.0f, 0.0f };
	constants.mvecScale = { 1.0f / width, 1.0f / height };
	constants.cameraPinholeOffset = { 0.0f, 0.0f };
	constants.cameraPos = { 0.0f, 0.0f, 0.0f };
	constants.cameraUp = { 0.0f, 1.0f, 0.0f };
	constants.cameraRight = { 1.0f, 0.0f, 0.0f };
	constants.cameraFwd = { 0.0f, 0.0f, 1.0f };
	constants.cameraNear = 0.1f;
	constants.cameraFar = 100.0f;
	constants.cameraFOV = DirectX::XMConvertToRadians(60.0f);
	constants.cameraAspectRatio = aspect;
	constants.depthInverted = sl::Boolean::eFalse;
	constants.cameraMotionIncluded = sl::Boolean::eTrue;
	constants.motionVectors3D = sl::Boolean::eFalse;
	constants.reset = frameId < 2 ? sl::Boolean::eTrue : sl::Boolean::eFalse;
	constants.orthographicProjection = sl::Boolean::eFalse;
	constants.motionVectorsDilated = sl::Boolean::eFalse;
	constants.motionVectorsJittered = sl::Boolean::eFalse;
	return constants;
}

float Renderer::BackgroundValue() const
{
	if (mode == PresentationMode::Sdr)
		return 0.025f;
	if (description.format == DXGI_FORMAT_R16G16B16A16_FLOAT)
		return 2.0f / 80.0f;
	// ST.2084 code value for 2 nits, calculated once to avoid CPU/HLSL drift.
	constexpr float m1 = 2610.0f / 16384.0f;
	constexpr float m2 = 2523.0f / 32.0f;
	constexpr float c1 = 3424.0f / 4096.0f;
	constexpr float c2 = 2413.0f / 128.0f;
	constexpr float c3 = 2392.0f / 128.0f;
	const float y = std::pow(2.0f / 10000.0f, m1);
	return std::pow((c1 + c2 * y) / (1.0f + c3 * y), m2);
}
