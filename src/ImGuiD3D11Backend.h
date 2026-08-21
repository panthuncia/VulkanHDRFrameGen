#pragma once

#include "Common.h"

struct ImDrawData;

class ImGuiD3D11Backend
{
public:
	bool Initialize(ID3D11Device* device, ID3D11DeviceContext* context, DXGI_FORMAT outputFormat);
	void Shutdown();
	void Render(ImDrawData* drawData);

private:
	bool CreateDeviceObjects();
	void SetupRenderState(ImDrawData* drawData);

	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	ComPtr<ID3D11Buffer> vertexBuffer;
	ComPtr<ID3D11Buffer> indexBuffer;
	ComPtr<ID3D11Buffer> vertexConstants;
	ComPtr<ID3D11VertexShader> vertexShader;
	ComPtr<ID3D11InputLayout> inputLayout;
	ComPtr<ID3D11PixelShader> pixelShader;
	ComPtr<ID3D11SamplerState> fontSampler;
	ComPtr<ID3D11ShaderResourceView> fontTexture;
	ComPtr<ID3D11RasterizerState> rasterizerState;
	ComPtr<ID3D11BlendState> blendState;
	ComPtr<ID3D11DepthStencilState> depthStencilState;
	int vertexBufferSize = 5000;
	int indexBufferSize = 10000;
	int outputMode = 0;
};
