#pragma once

#include "Common.h"
#include "FrameGenerationSession.h"

class DxvkRuntime;
// Isolated native-presenter Streamline owner. It deliberately initializes after
// DXVK's Vulkan device and before the D3D11 swapchain.
class StreamlineD3D12 : public FrameGenerationSession
{
public:
	explicit StreamlineD3D12(DxvkRuntime& dxvk);
	~StreamlineD3D12();
	StreamlineD3D12(const StreamlineD3D12&) = delete;
	StreamlineD3D12& operator=(const StreamlineD3D12&) = delete;

	bool Initialize(const std::filesystem::path& runtimeDirectory);
	bool SubmitFrame(const sl::Constants& constants, ID3D11Resource* depth,
		ID3D11Resource* motionVectors, uint32_t width, uint32_t height, uint32_t frameId);
	void SetEnabled(bool enabled);

	[[nodiscard]] bool IsSupported() const { return supported.load(std::memory_order_acquire); }
	[[nodiscard]] uint32_t FramesPresented() const { return framesPresented.load(std::memory_order_acquire); }
	[[nodiscard]] uint32_t MaxGeneratedFrames() const { return maxGeneratedFrames.load(std::memory_order_acquire); }
	[[nodiscard]] std::string StatusText() const;

private:
	static void UpgradeObject(uint32_t type, void** object);
	static void PresentBegin(const CsDxvkDlssgPresentInfo* info);
	static void PresentEnd(int32_t result);

	void OnUpgradeObject(uint32_t type, void** object);
	void OnPresentBegin(const CsDxvkDlssgPresentInfo& info);
	void OnPresentEnd(int32_t result);
	void Shutdown();

	DxvkRuntime& dxvk;
	HMODULE module = nullptr;
	PFun_slInit* slInit = nullptr;
	PFun_slShutdown* slShutdown = nullptr;
	PFun_slIsFeatureSupported* slIsFeatureSupported = nullptr;
	PFun_slGetNewFrameToken* slGetNewFrameToken = nullptr;
	PFun_slSetTagForFrame* slSetTagForFrame = nullptr;
	PFun_slSetConstants* slSetConstants = nullptr;
	PFun_slGetFeatureFunction* slGetFeatureFunction = nullptr;
	PFun_slUpgradeInterface* slUpgradeInterface = nullptr;
	PFun_slSetD3DDevice* slSetD3DDevice = nullptr;
	PFun_slDLSSGSetOptions* slDLSSGSetOptions = nullptr;
	PFun_slDLSSGGetState* slDLSSGGetState = nullptr;
	PFun_slReflexSetOptions* slReflexSetOptions = nullptr;
	PFun_slPCLSetMarker* slPCLSetMarker = nullptr;

	mutable std::mutex mutex;
	sl::Constants pendingConstants{};
	uint32_t pendingFrameId = 0;
	uint32_t width = 0;
	uint32_t height = 0;
	sl::FrameToken* frameToken = nullptr;
	sl::ViewportHandle viewport{ 0 };
	std::atomic<bool> enabled{ false };
	std::atomic<bool> supported{ false };
	std::atomic<uint32_t> framesPresented{ 1 };
	std::atomic<uint32_t> maxGeneratedFrames{ 0 };
	bool initialized = false;
	bool functionsBound = false;
	bool haveFrame = false;
	bool activePresentTracked = false;
	bool activePresentEnabled = false;
	HANDLE inputsProcessedEvent = nullptr;
};
