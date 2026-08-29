#pragma once

#include "Common.h"
#include "ImGuiD3D11Backend.h"
#include "Mode.h"

class DxvkRuntime;
class FrameGenerationSession;

class Renderer
{
public:
	Renderer(DxvkRuntime& dxvk, PresentationMode mode);
	~Renderer();

	bool Initialize(uint32_t width, uint32_t height, FrameGenerationSession* streamline);
	void SetStreamline(FrameGenerationSession* session) { streamline = session; }
	// Replaces the moving triangle with neutral patches at known absolute
	// luminances, to verify how far up the PQ range the display actually goes.
	void SetNitPattern(bool enabled) { nitPattern = enabled; }
	// The control panel is drawn with 94% alpha, so anything under it reads at 6%
	// of its real luminance. Measurement runs need it out of the way.
	void SetShowUi(bool enabled) { showUi = enabled; }
	ID3D11Device* Device() const { return device.Get(); }
	bool FinalizePresentation(HWND window);
	bool RenderFrame();
	void ToggleFrameGeneration();
	[[nodiscard]] std::optional<PresentationMode> ConsumeRequestedMode();
	[[nodiscard]] bool ExitRequested() const { return exitRequested; }

	[[nodiscard]] std::wstring WindowStatus() const;
	[[nodiscard]] bool FrameGenerationEnabled() const { return frameGenerationEnabled; }

private:
	struct FrameConstants
	{
		float currentOffset[2];
		float previousOffset[2];
		float viewportSize[2];
		float padding[2];
	};

	bool CreateSwapchain(HWND window);
	bool CreateRenderTargets();
	bool CreatePipeline();
	void DrawControlPanel();
	void LogSignalReadback(float triangleOffset);
	void LogNitPatternReadback();
	sl::Constants BuildStreamlineConstants() const;
	float BackgroundValue() const;

	DxvkRuntime& dxvk;
	PresentationMode mode;
	const ModeDescription& description;
	FrameGenerationSession* streamline = nullptr;
	uint32_t width = 0;
	uint32_t height = 0;
	uint32_t frameId = 0;
	bool frameGenerationEnabled = true;
	bool wsiFifoPresent = false;
	bool signalReadbackLogged = false;
	bool nitPattern = false;
	bool showUi = true;
	std::array<float, 4> signalReadbackValues{};
	bool exitRequested = false;
	std::optional<PresentationMode> requestedMode;
	float previousOffset = 0.0f;
	std::chrono::steady_clock::time_point startTime{};

	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	ComPtr<IDXGIFactory> factory;
	ComPtr<IDXGISwapChain> swapchain;
	ComPtr<IDXGISwapChain3> swapchain3;
	ComPtr<ID3D11Texture2D> backbuffer;
	ComPtr<ID3D11RenderTargetView> backbufferView;
	ComPtr<ID3D11Texture2D> motionVectors;
	ComPtr<ID3D11RenderTargetView> motionVectorsView;
	ComPtr<ID3D11Texture2D> depth;
	ComPtr<ID3D11DepthStencilView> depthView;
	ComPtr<ID3D11VertexShader> vertexShader;
	ComPtr<ID3D11PixelShader> pixelShader;
	ComPtr<ID3D11Buffer> frameConstants;
	ImGuiD3D11Backend imguiBackend;
	bool imguiInitialized = false;
};
