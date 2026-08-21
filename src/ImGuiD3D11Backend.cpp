#include "ImGuiD3D11Backend.h"

#include "Log.h"

#include <imgui.h>

namespace
{
	constexpr char kVertexShader[] = R"(
cbuffer vertexBuffer : register(b0) { float4x4 ProjectionMatrix; };
struct VS_INPUT { float2 pos : POSITION; float4 col : COLOR0; float2 uv : TEXCOORD0; };
struct PS_INPUT { float4 pos : SV_POSITION; float4 col : COLOR0; float2 uv : TEXCOORD0; };
PS_INPUT main(VS_INPUT input) {
    PS_INPUT output;
    output.pos = mul(ProjectionMatrix, float4(input.pos.xy, 0.f, 1.f));
    output.col = input.col;
    output.uv = input.uv;
    return output;
})";

	constexpr char kPixelShader[] = R"(
struct PS_INPUT { float4 pos : SV_POSITION; float4 col : COLOR0; float2 uv : TEXCOORD0; };
SamplerState sampler0 : register(s0);
Texture2D texture0 : register(t0);
float3 PqEncode(float3 nits) {
    const float m1 = 2610.0 / 16384.0, m2 = 2523.0 / 32.0;
    const float c1 = 3424.0 / 4096.0, c2 = 2413.0 / 128.0, c3 = 2392.0 / 128.0;
    float3 y = pow(saturate(nits / 10000.0), m1);
    return pow((c1 + c2 * y) / (1.0 + c3 * y), m2);
}
float4 main(PS_INPUT input) : SV_Target {
    float4 color = input.col * texture0.Sample(sampler0, input.uv);
#if OUTPUT_MODE == 1
    float3 linear709 = pow(saturate(color.rgb), 2.2);
    float3 linear2020 = mul(float3x3(
        0.627404, 0.329283, 0.043313,
        0.069097, 0.919540, 0.011362,
        0.016391, 0.088013, 0.895595), linear709);
    return float4(PqEncode(linear2020 * 200.0), color.a);
#elif OUTPUT_MODE == 2
    return float4(pow(saturate(color.rgb), 2.2) * (200.0 / 80.0), color.a);
#else
    return color;
#endif
}
)";
}

bool ImGuiD3D11Backend::Initialize(ID3D11Device* newDevice, ID3D11DeviceContext* newContext,
	DXGI_FORMAT outputFormat)
{
	device = newDevice;
	context = newContext;
	outputMode = outputFormat == DXGI_FORMAT_R10G10B10A2_UNORM ? 1 :
		outputFormat == DXGI_FORMAT_R16G16B16A16_FLOAT ? 2 : 0;
	return CreateDeviceObjects();
}

void ImGuiD3D11Backend::Shutdown()
{
	if (ImGui::GetCurrentContext())
		ImGui::GetIO().Fonts->SetTexID(nullptr);
	*this = {};
}

bool ImGuiD3D11Backend::CreateDeviceObjects()
{
	ComPtr<ID3DBlob> vertexBlob;
	ComPtr<ID3DBlob> pixelBlob;
	ComPtr<ID3DBlob> errors;
	if (FAILED(D3DCompile(kVertexShader, sizeof(kVertexShader) - 1, nullptr, nullptr, nullptr,
		"main", "vs_4_0", 0, 0, vertexBlob.GetAddressOf(), errors.GetAddressOf()))) {
		Log::Error("ImGui vertex shader compilation failed");
		return false;
	}
	const std::string outputModeValue = std::to_string(outputMode);
	D3D_SHADER_MACRO pixelDefines[] = { { "OUTPUT_MODE", outputModeValue.c_str() }, { nullptr, nullptr } };
	if (FAILED(D3DCompile(kPixelShader, sizeof(kPixelShader) - 1, nullptr, pixelDefines, nullptr,
		"main", "ps_4_0", 0, 0, pixelBlob.GetAddressOf(), errors.ReleaseAndGetAddressOf()))) {
		Log::Error("ImGui pixel shader compilation failed");
		return false;
	}
	if (FAILED(device->CreateVertexShader(vertexBlob->GetBufferPointer(), vertexBlob->GetBufferSize(),
		nullptr, vertexShader.GetAddressOf())) ||
		FAILED(device->CreatePixelShader(pixelBlob->GetBufferPointer(), pixelBlob->GetBufferSize(),
			nullptr, pixelShader.GetAddressOf())))
		return false;

	D3D11_INPUT_ELEMENT_DESC elements[] = {
		{ "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, static_cast<UINT>(offsetof(ImDrawVert, pos)), D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, static_cast<UINT>(offsetof(ImDrawVert, uv)), D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, static_cast<UINT>(offsetof(ImDrawVert, col)), D3D11_INPUT_PER_VERTEX_DATA, 0 },
	};
	if (FAILED(device->CreateInputLayout(elements, static_cast<UINT>(std::size(elements)),
		vertexBlob->GetBufferPointer(), vertexBlob->GetBufferSize(), inputLayout.GetAddressOf())))
		return false;
	D3D11_BUFFER_DESC constants{};
	constants.ByteWidth = 64;
	constants.Usage = D3D11_USAGE_DYNAMIC;
	constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	constants.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	if (FAILED(device->CreateBuffer(&constants, nullptr, vertexConstants.GetAddressOf())))
		return false;

	unsigned char* pixels = nullptr;
	int fontWidth = 0;
	int fontHeight = 0;
	ImGui::GetIO().Fonts->GetTexDataAsRGBA32(&pixels, &fontWidth, &fontHeight);
	D3D11_TEXTURE2D_DESC textureDesc{};
	textureDesc.Width = static_cast<UINT>(fontWidth);
	textureDesc.Height = static_cast<UINT>(fontHeight);
	textureDesc.MipLevels = 1;
	textureDesc.ArraySize = 1;
	textureDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	textureDesc.SampleDesc.Count = 1;
	textureDesc.Usage = D3D11_USAGE_IMMUTABLE;
	textureDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	D3D11_SUBRESOURCE_DATA textureData{ pixels, static_cast<UINT>(fontWidth * 4), 0 };
	ComPtr<ID3D11Texture2D> texture;
	if (FAILED(device->CreateTexture2D(&textureDesc, &textureData, texture.GetAddressOf())) ||
		FAILED(device->CreateShaderResourceView(texture.Get(), nullptr, fontTexture.GetAddressOf())))
		return false;
	ImGui::GetIO().Fonts->SetTexID(fontTexture.Get());

	D3D11_SAMPLER_DESC sampler{};
	sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
	sampler.ComparisonFunc = D3D11_COMPARISON_ALWAYS;
	sampler.MinLOD = 0;
	sampler.MaxLOD = D3D11_FLOAT32_MAX;
	if (FAILED(device->CreateSamplerState(&sampler, fontSampler.GetAddressOf())))
		return false;

	D3D11_BLEND_DESC blend{};
	blend.RenderTarget[0].BlendEnable = TRUE;
	blend.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
	blend.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
	blend.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
	blend.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
	blend.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
	blend.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
	blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
	if (FAILED(device->CreateBlendState(&blend, blendState.GetAddressOf())))
		return false;

	D3D11_RASTERIZER_DESC rasterizer{};
	rasterizer.FillMode = D3D11_FILL_SOLID;
	rasterizer.CullMode = D3D11_CULL_NONE;
	rasterizer.ScissorEnable = TRUE;
	rasterizer.DepthClipEnable = TRUE;
	if (FAILED(device->CreateRasterizerState(&rasterizer, rasterizerState.GetAddressOf())))
		return false;

	D3D11_DEPTH_STENCIL_DESC depth{};
	depth.DepthEnable = FALSE;
	depth.StencilEnable = FALSE;
	return SUCCEEDED(device->CreateDepthStencilState(&depth, depthStencilState.GetAddressOf()));
}

void ImGuiD3D11Backend::SetupRenderState(ImDrawData* drawData)
{
	D3D11_VIEWPORT viewport{};
	viewport.Width = drawData->DisplaySize.x;
	viewport.Height = drawData->DisplaySize.y;
	viewport.MaxDepth = 1.0f;
	context->RSSetViewports(1, &viewport);
	const UINT stride = sizeof(ImDrawVert);
	const UINT offset = 0;
	ID3D11Buffer* vertexBuffers[] = { vertexBuffer.Get() };
	context->IASetInputLayout(inputLayout.Get());
	context->IASetVertexBuffers(0, 1, vertexBuffers, &stride, &offset);
	context->IASetIndexBuffer(indexBuffer.Get(), sizeof(ImDrawIdx) == 2 ?
		DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT, 0);
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	context->VSSetShader(vertexShader.Get(), nullptr, 0);
	ID3D11Buffer* constants[] = { vertexConstants.Get() };
	context->VSSetConstantBuffers(0, 1, constants);
	context->PSSetShader(pixelShader.Get(), nullptr, 0);
	ID3D11SamplerState* samplers[] = { fontSampler.Get() };
	context->PSSetSamplers(0, 1, samplers);
	const float blendFactor[4]{};
	context->OMSetBlendState(blendState.Get(), blendFactor, 0xffffffff);
	context->OMSetDepthStencilState(depthStencilState.Get(), 0);
	context->RSSetState(rasterizerState.Get());
}

void ImGuiD3D11Backend::Render(ImDrawData* drawData)
{
	if (!drawData || drawData->TotalVtxCount <= 0)
		return;
	if (!vertexBuffer || vertexBufferSize < drawData->TotalVtxCount) {
		vertexBufferSize = drawData->TotalVtxCount + 5000;
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = vertexBufferSize * sizeof(ImDrawVert);
		desc.Usage = D3D11_USAGE_DYNAMIC;
		desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		vertexBuffer.Reset();
		if (FAILED(device->CreateBuffer(&desc, nullptr, vertexBuffer.GetAddressOf())))
			return;
	}
	if (!indexBuffer || indexBufferSize < drawData->TotalIdxCount) {
		indexBufferSize = drawData->TotalIdxCount + 10000;
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = indexBufferSize * sizeof(ImDrawIdx);
		desc.Usage = D3D11_USAGE_DYNAMIC;
		desc.BindFlags = D3D11_BIND_INDEX_BUFFER;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		indexBuffer.Reset();
		if (FAILED(device->CreateBuffer(&desc, nullptr, indexBuffer.GetAddressOf())))
			return;
	}

	D3D11_MAPPED_SUBRESOURCE vertexMap{};
	D3D11_MAPPED_SUBRESOURCE indexMap{};
	if (FAILED(context->Map(vertexBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &vertexMap)) ||
		FAILED(context->Map(indexBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &indexMap)))
		return;
	auto* vertices = static_cast<ImDrawVert*>(vertexMap.pData);
	auto* indices = static_cast<ImDrawIdx*>(indexMap.pData);
	for (int listIndex = 0; listIndex < drawData->CmdListsCount; ++listIndex) {
		const ImDrawList* list = drawData->CmdLists[listIndex];
		std::memcpy(vertices, list->VtxBuffer.Data, list->VtxBuffer.Size * sizeof(ImDrawVert));
		std::memcpy(indices, list->IdxBuffer.Data, list->IdxBuffer.Size * sizeof(ImDrawIdx));
		vertices += list->VtxBuffer.Size;
		indices += list->IdxBuffer.Size;
	}
	context->Unmap(vertexBuffer.Get(), 0);
	context->Unmap(indexBuffer.Get(), 0);

	const float left = drawData->DisplayPos.x;
	const float right = drawData->DisplayPos.x + drawData->DisplaySize.x;
	const float top = drawData->DisplayPos.y;
	const float bottom = drawData->DisplayPos.y + drawData->DisplaySize.y;
	const float projection[4][4] = {
		{ 2.0f / (right - left), 0, 0, 0 },
		{ 0, 2.0f / (top - bottom), 0, 0 },
		{ 0, 0, 0.5f, 0 },
		{ (right + left) / (left - right), (top + bottom) / (bottom - top), 0.5f, 1 },
	};
	D3D11_MAPPED_SUBRESOURCE constants{};
	if (SUCCEEDED(context->Map(vertexConstants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &constants))) {
		std::memcpy(constants.pData, projection, sizeof(projection));
		context->Unmap(vertexConstants.Get(), 0);
	}
	SetupRenderState(drawData);

	int globalVertexOffset = 0;
	int globalIndexOffset = 0;
	const ImVec2 clipOffset = drawData->DisplayPos;
	for (int listIndex = 0; listIndex < drawData->CmdListsCount; ++listIndex) {
		const ImDrawList* list = drawData->CmdLists[listIndex];
		for (const ImDrawCmd& command : list->CmdBuffer) {
			if (command.UserCallback) {
				if (command.UserCallback == ImDrawCallback_ResetRenderState)
					SetupRenderState(drawData);
				else
					command.UserCallback(list, &command);
				continue;
			}
			const D3D11_RECT clipRect{
				static_cast<LONG>(command.ClipRect.x - clipOffset.x),
				static_cast<LONG>(command.ClipRect.y - clipOffset.y),
				static_cast<LONG>(command.ClipRect.z - clipOffset.x),
				static_cast<LONG>(command.ClipRect.w - clipOffset.y) };
			context->RSSetScissorRects(1, &clipRect);
			ID3D11ShaderResourceView* texture = reinterpret_cast<ID3D11ShaderResourceView*>(
				static_cast<uintptr_t>(command.GetTexID()));
			context->PSSetShaderResources(0, 1, &texture);
			context->DrawIndexed(command.ElemCount, command.IdxOffset + globalIndexOffset,
				command.VtxOffset + globalVertexOffset);
		}
		globalIndexOffset += list->IdxBuffer.Size;
		globalVertexOffset += list->VtxBuffer.Size;
	}
}
