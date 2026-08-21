#pragma once

#include "FrameGenerationSession.h"

class DxvkRuntime;
struct IDXGIVkInteropDevice;

MIDL_INTERFACE("5546cf8c-77e7-4341-b05d-8d4d5000e77d")
IDXGIVkInteropSurface : public IUnknown
{
	virtual HRESULT STDMETHODCALLTYPE GetDevice(IDXGIVkInteropDevice** device) = 0;
	virtual HRESULT STDMETHODCALLTYPE GetVulkanImageInfo(VkImage* image,
		VkImageLayout* layout, VkImageCreateInfo* info) = 0;
};

MIDL_INTERFACE("e2ef5fa5-dc21-4af7-90c4-f67ef6a09323")
IDXGIVkInteropDevice : public IUnknown
{
	virtual void STDMETHODCALLTYPE GetVulkanHandles(VkInstance* instance,
		VkPhysicalDevice* physicalDevice, VkDevice* device) = 0;
	virtual void STDMETHODCALLTYPE GetSubmissionQueue(VkQueue* queue, uint32_t* family) = 0;
	virtual void STDMETHODCALLTYPE TransitionSurfaceLayout(IDXGIVkInteropSurface* surface,
		const VkImageSubresourceRange* subresources, VkImageLayout oldLayout,
		VkImageLayout newLayout) = 0;
	virtual void STDMETHODCALLTYPE FlushRenderingCommands() = 0;
	virtual void STDMETHODCALLTYPE LockSubmissionQueue() = 0;
	virtual void STDMETHODCALLTYPE ReleaseSubmissionQueue() = 0;
};

MIDL_INTERFACE("f3112584-41f9-348d-a59b-00b7e1d285d6")
ID3DLowLatencyDevice : public IUnknown
{
	virtual BOOL STDMETHODCALLTYPE SupportsLowLatency() = 0;
	virtual HRESULT STDMETHODCALLTYPE LatencySleep() = 0;
	virtual HRESULT STDMETHODCALLTYPE SetLatencySleepMode(BOOL enabled, BOOL boost, UINT32 minimumIntervalUs) = 0;
	virtual HRESULT STDMETHODCALLTYPE SetLatencyMarker(UINT64 frameId, UINT32 markerType) = 0;
};

// Minimal Vulkan Streamline owner for the all-Vulkan HDR10-to-scRGB mode.
// It must be initialized before DXVK creates VkInstance so DXVK loads Vulkan
// through sl.interposer.dll. D3D11 resources are only API facades for DXVK's
// native VkImages; no D3D12 device, queue, swapchain, or shared texture exists.
class StreamlineVulkan final : public FrameGenerationSession
{
public:
	explicit StreamlineVulkan(DxvkRuntime& dxvk) : dxvk(dxvk) {}
	~StreamlineVulkan() override;
	bool InitializeBeforeVulkan(const std::filesystem::path& runtimeDirectory);
	bool BindDxvkDevice(ID3D11Device* device);
	void BeginFrame(uint32_t frameId) override;

	bool SubmitFrame(const sl::Constants& constants, ID3D11Resource* depth,
		ID3D11Resource* motionVectors, uint32_t width, uint32_t height, uint32_t frameId) override;
	void SetEnabled(bool value) override;
	[[nodiscard]] std::string StatusText() const override;
	[[nodiscard]] bool IsSupported() const override { return supported.load(std::memory_order_acquire); }
	[[nodiscard]] uint32_t FramesPresented() const override { return framesPresented.load(std::memory_order_acquire); }
	[[nodiscard]] uint32_t MaxGeneratedFrames() const override { return maxGeneratedFrames.load(std::memory_order_acquire); }

private:
	struct WrappedImage
	{
		ComPtr<ID3D11Resource> resource;
		VkImage image = VK_NULL_HANDLE;
		VkImageView view = VK_NULL_HANDLE;
		VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
		VkImageCreateInfo info{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
		sl::SubresourceRange subresource{};
		sl::Resource slResource{};
	};

	bool ResolveCoreExports();
	static uint32_t QueryFrameGenerationOwner(VkSwapchainKHR swapchain);
	static void PresentBegin(const CsDxvkPresentCallbackInfo* info);
	static void PresentCompleted(const CsDxvkPresentCallbackInfo* info);
	void OnPresentBegin(const CsDxvkPresentCallbackInfo& info);
	void OnPresentCompleted(const CsDxvkPresentCallbackInfo& info);
	bool WrapResource(ID3D11Resource* resource, WrappedImage& wrapped);
	sl::Result SubmitTags(sl::FrameToken& token, const sl::ResourceTag* tags, uint32_t count);
	void DestroyWrapped(WrappedImage& wrapped);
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
	PFun_slDLSSGSetOptions* slDLSSGSetOptions = nullptr;
	PFun_slDLSSGGetState* slDLSSGGetState = nullptr;
	PFun_slReflexSetOptions* slReflexSetOptions = nullptr;
	PFun_slReflexSleep* slReflexSleep = nullptr;
	sl::Result (*slReflexSetExternalPacing)(bool) = nullptr;
	PFun_slPCLSetMarker* slPCLSetMarker = nullptr;
	ComPtr<IDXGIVkInteropDevice> interop;
	ComPtr<ID3DLowLatencyDevice> lowLatency;
	VkInstance instance = VK_NULL_HANDLE;
	VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
	VkDevice vkDevice = VK_NULL_HANDLE;
	VkQueue submissionQueue = VK_NULL_HANDLE;
	uint32_t submissionQueueFamily = 0;
	VkCommandPool tagCommandPool = VK_NULL_HANDLE;
	VkCommandBuffer tagCommandBuffer = VK_NULL_HANDLE;
	VkFence tagFence = VK_NULL_HANDLE;
	PFN_vkCreateImageView createImageView = nullptr;
	PFN_vkDestroyImageView destroyImageView = nullptr;
	WrappedImage wrappedDepth;
	WrappedImage wrappedMotion;
	// Keep frame generation on its own viewport handle, separate from any future
	// upscaling experiment on viewport 0.
	sl::ViewportHandle viewport{ 1 };
	std::atomic<bool> enabled{ true };
	std::atomic<bool> supported{ false };
	std::atomic<uint32_t> framesPresented{ 1 };
	std::atomic<uint32_t> maxGeneratedFrames{ 0 };
	std::atomic<uint32_t> dlssgStatusBits{ 0 };
	std::atomic<int32_t> lastPresentResult{ VK_SUCCESS };
	std::mutex optionsMutex;
	sl::DLSSGOptions pendingOptions{};
	bool optionsPending = false;
	bool requestedEnabled = true;
	uint32_t requestedWidth = 0;
	uint32_t requestedHeight = 0;
	std::mutex frameMutex;
	sl::Constants pendingConstants{};
	uint32_t pendingWidth = 0;
	uint32_t pendingHeight = 0;
	uint32_t applicationFrameId = 0;
	bool framePending = false;
	std::atomic<uint64_t> submittedFrames{ 0 };
	std::atomic<uint64_t> begunPresents{ 0 };
	std::atomic<uint64_t> completedPresents{ 0 };
	std::atomic<uint32_t> activeMarkerFrameId{ 0 };
	bool initialized = false;
	bool deviceBound = false;
};
