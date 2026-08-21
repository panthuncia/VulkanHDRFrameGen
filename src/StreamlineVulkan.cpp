#include "StreamlineVulkan.h"

#include "DxvkRuntime.h"
#include "Log.h"

#include <sl_helpers_vk.h>

namespace
{
	StreamlineVulkan* activeVulkanSession = nullptr;

	void StreamlineLog(sl::LogType type, const char* message)
	{
		if (!message)
			return;
		if (type == sl::LogType::eError)
			Log::Error("[Vulkan Streamline] {}", message);
		else if (type == sl::LogType::eWarn)
			Log::Warn("[Vulkan Streamline] {}", message);
		else
			Log::Info("[Vulkan Streamline] {}", message);
	}

	void ApiError(const sl::APIError& error)
	{
		Log::Error("[Vulkan FG API] result=0x{:08X}", static_cast<uint32_t>(error.hres));
	}
}

StreamlineVulkan::~StreamlineVulkan()
{
	Shutdown();
}

bool StreamlineVulkan::ResolveCoreExports()
{
	const auto resolve = [this](auto& function, const char* name) {
		function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(GetProcAddress(module, name));
		if (!function)
			Log::Error("Missing Vulkan Streamline export {}", name);
		return function != nullptr;
	};
	return resolve(slInit, "slInit") && resolve(slShutdown, "slShutdown") &&
		resolve(slIsFeatureSupported, "slIsFeatureSupported") &&
		resolve(slGetNewFrameToken, "slGetNewFrameToken") &&
		resolve(slSetTagForFrame, "slSetTagForFrame") && resolve(slSetConstants, "slSetConstants") &&
		resolve(slGetFeatureFunction, "slGetFeatureFunction");
}

bool StreamlineVulkan::InitializeBeforeVulkan(const std::filesystem::path& runtimeDirectory)
{
	activeVulkanSession = this;
	module = LoadLibraryExW((runtimeDirectory / L"sl.interposer.dll").c_str(), nullptr,
		LOAD_WITH_ALTERED_SEARCH_PATH);
	if (!module || !ResolveCoreExports())
		return false;

	const std::wstring pluginPath = runtimeDirectory.wstring();
	const wchar_t* paths[] = { pluginPath.c_str() };
	const sl::Feature features[] = { sl::kFeatureDLSS_G, sl::kFeatureReflex, sl::kFeaturePCL };
	sl::Preferences preferences{};
	preferences.renderAPI = sl::RenderAPI::eVulkan;
	preferences.flags = sl::PreferenceFlags::eUseFrameBasedResourceTagging;
	preferences.featuresToLoad = features;
	preferences.numFeaturesToLoad = static_cast<uint32_t>(std::size(features));
	preferences.pathsToPlugins = paths;
	preferences.numPathsToPlugins = 1;
	preferences.engine = sl::EngineType::eCustom;
	preferences.engineVersion = "1.0";
	preferences.projectId = "a0f57b54-1daf-4934-90ae-c4035c19df04";
	preferences.logLevel = sl::LogLevel::eDefault;
	preferences.logMessageCallback = &StreamlineLog;
	const sl::Result result = slInit(preferences, sl::kSDKVersion);
	initialized = result == sl::Result::eOk;
	Log::Info("Vulkan Streamline initialized before DXVK VkInstance creation: result={}",
		static_cast<int>(result));
	return initialized;
}

bool StreamlineVulkan::BindDxvkDevice(ID3D11Device* device)
{
	if (!initialized || !device || FAILED(device->QueryInterface(IID_PPV_ARGS(interop.GetAddressOf())))) {
		Log::Error("DXVK Vulkan interop device unavailable");
		return false;
	}
	interop->GetVulkanHandles(&instance, &physicalDevice, &vkDevice);
	interop->GetSubmissionQueue(&submissionQueue, &submissionQueueFamily);
	if (!instance || !physicalDevice || !vkDevice)
		return false;
	auto getDeviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
		GetProcAddress(GetModuleHandleW(L"sl.interposer.dll"), "vkGetDeviceProcAddr"));
	if (!getDeviceProcAddr)
		return false;
	createImageView = reinterpret_cast<PFN_vkCreateImageView>(getDeviceProcAddr(vkDevice, "vkCreateImageView"));
	destroyImageView = reinterpret_cast<PFN_vkDestroyImageView>(getDeviceProcAddr(vkDevice, "vkDestroyImageView"));
	VkCommandPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
	poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	poolInfo.queueFamilyIndex = submissionQueueFamily;
	if (vkCreateCommandPool(vkDevice, &poolInfo, nullptr, &tagCommandPool) != VK_SUCCESS)
		return false;
	VkCommandBufferAllocateInfo allocateInfo{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
	allocateInfo.commandPool = tagCommandPool;
	allocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	allocateInfo.commandBufferCount = 1;
	if (vkAllocateCommandBuffers(vkDevice, &allocateInfo, &tagCommandBuffer) != VK_SUCCESS)
		return false;
	VkFenceCreateInfo fenceInfo{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
	if (vkCreateFence(vkDevice, &fenceInfo, nullptr, &tagFence) != VK_SUCCESS)
		return false;

	sl::AdapterInfo adapter{};
	adapter.vkPhysicalDevice = physicalDevice;
	const bool featureSupported = slIsFeatureSupported(sl::kFeatureDLSS_G, adapter) == sl::Result::eOk;
	const auto bind = [this](const char* name, void*& function) {
		function = nullptr;
		return slGetFeatureFunction(sl::kFeatureDLSS_G, name, function) == sl::Result::eOk && function;
	};
	bool functions = featureSupported;
	functions &= bind("slDLSSGSetOptions", reinterpret_cast<void*&>(slDLSSGSetOptions));
	functions &= bind("slDLSSGGetState", reinterpret_cast<void*&>(slDLSSGGetState));
	void* reflexFunction = nullptr;
	functions &= slGetFeatureFunction(sl::kFeatureReflex, "slReflexSetOptions", reflexFunction) == sl::Result::eOk && reflexFunction;
	slReflexSetOptions = reinterpret_cast<PFun_slReflexSetOptions*>(reflexFunction);
	void* reflexSleepFunction = nullptr;
	void* externalPacingFunction = nullptr;
	functions &= slGetFeatureFunction(sl::kFeatureReflex, "slReflexSleep", reflexSleepFunction) == sl::Result::eOk && reflexSleepFunction;
	(void)slGetFeatureFunction(sl::kFeatureReflex, "slReflexSetExternalPacing", externalPacingFunction);
	slReflexSleep = reinterpret_cast<PFun_slReflexSleep*>(reflexSleepFunction);
	slReflexSetExternalPacing = reinterpret_cast<decltype(slReflexSetExternalPacing)>(externalPacingFunction);
	(void)slGetFeatureFunction(sl::kFeaturePCL, "slPCLSetMarker",
		reinterpret_cast<void*&>(slPCLSetMarker));
	deviceBound = functions && createImageView && destroyImageView;
	if (deviceBound && !dxvk.RegisterFrameGenerationCallbacks(&QueryFrameGenerationOwner,
		&PresentBegin, &PresentCompleted)) {
		Log::Error("DXVK frame-generation ownership/present callback ABI unavailable");
		deviceBound = false;
	}
	if (deviceBound)
		dxvk.SetSynchronousPresent(true);
	if (deviceBound && SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(lowLatency.GetAddressOf()))) &&
		lowLatency->SupportsLowLatency()) {
		(void)lowLatency->SetLatencySleepMode(TRUE, FALSE, 0);
		if (slReflexSetExternalPacing)
			(void)slReflexSetExternalPacing(true);
		Log::Info("DXVK VK_NV_low_latency2 pacing bound to Vulkan Streamline");
	}
	supported.store(deviceBound, std::memory_order_release);
	Log::Info("DXVK Vulkan device bound directly to Streamline; ownership and present callbacks {}",
		deviceBound ? "ready" : "unavailable");
	return deviceBound;
}

bool StreamlineVulkan::WrapResource(ID3D11Resource* resource, WrappedImage& wrapped)
{
	ComPtr<IDXGIVkInteropSurface> surface;
	if (!resource || FAILED(resource->QueryInterface(IID_PPV_ARGS(surface.GetAddressOf()))))
		return false;
	VkImage image = VK_NULL_HANDLE;
	VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
	VkImageCreateInfo info{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
	if (FAILED(surface->GetVulkanImageInfo(&image, &layout, &info)))
		return false;
	if (wrapped.resource.Get() == resource && wrapped.view) {
		wrapped.layout = layout;
		wrapped.slResource.state = static_cast<uint32_t>(layout);
		return true;
	}
	DestroyWrapped(wrapped);
	wrapped.image = image;
	wrapped.layout = layout;
	wrapped.info = info;
	VkImageViewCreateInfo viewInfo{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
	viewInfo.image = wrapped.image;
	viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
	viewInfo.format = wrapped.info.format;
	viewInfo.subresourceRange.aspectMask = wrapped.info.format == VK_FORMAT_D32_SFLOAT ?
		VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
	viewInfo.subresourceRange.levelCount = 1;
	viewInfo.subresourceRange.layerCount = 1;
	if (createImageView(vkDevice, &viewInfo, nullptr, &wrapped.view) != VK_SUCCESS)
		return false;
	wrapped.resource = resource;
	wrapped.subresource.aspectMask = viewInfo.subresourceRange.aspectMask;
	wrapped.subresource.levelCount = 1;
	wrapped.subresource.layerCount = 1;
	wrapped.slResource = sl::Resource{ sl::ResourceType::eTex2d, wrapped.image, nullptr,
		wrapped.view, static_cast<uint32_t>(wrapped.layout) };
	wrapped.slResource.width = wrapped.info.extent.width;
	wrapped.slResource.height = wrapped.info.extent.height;
	wrapped.slResource.nativeFormat = static_cast<uint32_t>(wrapped.info.format);
	wrapped.slResource.mipLevels = wrapped.info.mipLevels;
	wrapped.slResource.arrayLayers = wrapped.info.arrayLayers;
	wrapped.slResource.usage = static_cast<uint32_t>(wrapped.info.usage);
	wrapped.slResource.flags = static_cast<uint32_t>(wrapped.info.flags);
	wrapped.slResource.next = &wrapped.subresource;
	Log::Info("Vulkan FG resource wrapped: image=0x{:X} format={} layout={} usage=0x{:X}",
		reinterpret_cast<uint64_t>(wrapped.image), static_cast<uint32_t>(wrapped.info.format),
		static_cast<uint32_t>(wrapped.layout), static_cast<uint32_t>(wrapped.info.usage));
	return true;
}

void StreamlineVulkan::BeginFrame(uint32_t frameId)
{
	sl::FrameToken* token = nullptr;
	if (!deviceBound || slGetNewFrameToken(token, &frameId) != sl::Result::eOk || !token)
		return;
	if (lowLatency)
		(void)lowLatency->LatencySleep();
	(void)slReflexSleep(*token);
	if (slPCLSetMarker)
		(void)slPCLSetMarker(sl::PCLMarker::eSimulationStart, *token);
	if (lowLatency)
		(void)lowLatency->SetLatencyMarker(frameId, static_cast<uint32_t>(sl::PCLMarker::eSimulationStart));
}

sl::Result StreamlineVulkan::SubmitTags(sl::FrameToken& token, const sl::ResourceTag* tags, uint32_t count)
{
	interop->FlushRenderingCommands();
	interop->LockSubmissionQueue();
	const auto releaseQueue = [this] { interop->ReleaseSubmissionQueue(); };
	if (vkResetFences(vkDevice, 1, &tagFence) != VK_SUCCESS ||
		vkResetCommandPool(vkDevice, tagCommandPool, 0) != VK_SUCCESS) {
		releaseQueue();
		return sl::Result::eErrorIO;
	}
	VkCommandBufferBeginInfo beginInfo{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
	beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	if (vkBeginCommandBuffer(tagCommandBuffer, &beginInfo) != VK_SUCCESS) {
		releaseQueue();
		return sl::Result::eErrorIO;
	}
	const sl::Result result = slSetTagForFrame(token, viewport, tags, count, tagCommandBuffer);
	if (vkEndCommandBuffer(tagCommandBuffer) != VK_SUCCESS) {
		releaseQueue();
		return sl::Result::eErrorIO;
	}
	VkSubmitInfo submitInfo{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
	submitInfo.commandBufferCount = 1;
	submitInfo.pCommandBuffers = &tagCommandBuffer;
	const VkResult submitResult = vkQueueSubmit(submissionQueue, 1, &submitInfo, tagFence);
	const VkResult waitResult = submitResult == VK_SUCCESS ?
		vkWaitForFences(vkDevice, 1, &tagFence, VK_TRUE, 5'000'000'000ull) : submitResult;
	releaseQueue();
	if (submitResult != VK_SUCCESS || waitResult != VK_SUCCESS) {
		Log::Error("Vulkan FG tag submission failed: submit={} wait={}",
			static_cast<int>(submitResult), static_cast<int>(waitResult));
		return sl::Result::eErrorIO;
	}
	return result;
}

bool StreamlineVulkan::SubmitFrame(const sl::Constants& constants, ID3D11Resource* depth,
	ID3D11Resource* motionVectors, uint32_t width, uint32_t height, uint32_t frameId)
{
	if (!deviceBound || !WrapResource(depth, wrappedDepth) || !WrapResource(motionVectors, wrappedMotion))
		return false;
	sl::FrameToken* renderToken = nullptr;
	if (slGetNewFrameToken(renderToken, &frameId) != sl::Result::eOk || !renderToken)
		return false;
	const sl::Result renderConstantsResult = slSetConstants(constants, *renderToken, viewport);
	sl::Extent renderExtent{ 0, 0, width, height };
	sl::ResourceTag renderTags[] = {
		{ &wrappedDepth.slResource, sl::kBufferTypeDepth, sl::ResourceLifecycle::eValidUntilPresent, &renderExtent },
		{ &wrappedMotion.slResource, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eValidUntilPresent, &renderExtent },
	};
	const sl::Result renderTagResult = SubmitTags(*renderToken, renderTags,
		static_cast<uint32_t>(std::size(renderTags)));
	if (slPCLSetMarker) {
		(void)slPCLSetMarker(sl::PCLMarker::eSimulationEnd, *renderToken);
		(void)slPCLSetMarker(sl::PCLMarker::eRenderSubmitStart, *renderToken);
		(void)slPCLSetMarker(sl::PCLMarker::eRenderSubmitEnd, *renderToken);
	}
	{
		std::lock_guard lock(frameMutex);
		pendingConstants = constants;
		pendingWidth = width;
		pendingHeight = height;
		applicationFrameId = frameId;
		framePending = true;
	}
	{
		std::lock_guard lock(optionsMutex);
		const bool wantEnabled = enabled.load(std::memory_order_acquire);
		if (!optionsPending && (requestedEnabled != wantEnabled || requestedWidth != width || requestedHeight != height))
			optionsPending = true;
		if (optionsPending) {
			requestedEnabled = wantEnabled;
			requestedWidth = width;
			requestedHeight = height;
			pendingOptions = {};
			pendingOptions.mode = wantEnabled ? sl::DLSSGMode::eOn : sl::DLSSGMode::eOff;
			pendingOptions.numFramesToGenerate = 1;
			// Streamline expects the number of application back buffers, not the
			// enlarged image count of its Vulkan proxy. Match the known-good native
			// presenter integration.
			pendingOptions.numBackBuffers = 2;
			pendingOptions.mvecDepthWidth = width;
			pendingOptions.mvecDepthHeight = height;
			pendingOptions.colorWidth = width;
			pendingOptions.colorHeight = height;
			// Streamline consumes the HDR10 proxy images. In the downstream-layer
			// mode only the driver-facing swapchain is FP16/scRGB.
			pendingOptions.colorBufferFormat = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
			pendingOptions.depthBufferFormat = wrappedDepth.slResource.nativeFormat;
			pendingOptions.mvecBufferFormat = wrappedMotion.slResource.nativeFormat;
			pendingOptions.onErrorCallback = &ApiError;
		}
	}
	const uint64_t submit = submittedFrames.fetch_add(1, std::memory_order_relaxed) + 1;
	if (submit <= 8 || submit % 120 == 0)
		Log::Info("[Vulkan FG telemetry] submit={} appFrame={} tid={}", submit, frameId, GetCurrentThreadId());
	return renderConstantsResult == sl::Result::eOk && renderTagResult == sl::Result::eOk;
}

void StreamlineVulkan::SetEnabled(bool value)
{
	enabled.store(value, std::memory_order_release);
	std::lock_guard lock(optionsMutex);
	optionsPending = true;
}

uint32_t StreamlineVulkan::QueryFrameGenerationOwner(VkSwapchainKHR)
{
	return activeVulkanSession && activeVulkanSession->deviceBound ? CS_DXVK_FRAME_GEN_DLSS_G : CS_DXVK_FRAME_GEN_NONE;
}

void StreamlineVulkan::PresentBegin(const CsDxvkPresentCallbackInfo* info)
{
	if (activeVulkanSession && info)
		activeVulkanSession->OnPresentBegin(*info);
}

void StreamlineVulkan::PresentCompleted(const CsDxvkPresentCallbackInfo* info)
{
	if (activeVulkanSession && info)
		activeVulkanSession->OnPresentCompleted(*info);
}

void StreamlineVulkan::OnPresentBegin(const CsDxvkPresentCallbackInfo& info)
{
	const uint64_t count = begunPresents.fetch_add(1, std::memory_order_relaxed) + 1;
	uint32_t tokenFrameId = 0;
	sl::FrameToken* token = nullptr;
	sl::Result tokenResult = sl::Result::eErrorMissingInputParameter;
	sl::Result constantsResult = sl::Result::eErrorMissingInputParameter;
	sl::Result tagResult = sl::Result::eErrorMissingInputParameter;
	uint32_t taggedApplicationFrame = 0;
	{
		std::lock_guard lock(frameMutex);
		if (framePending) {
			taggedApplicationFrame = applicationFrameId;
			tokenFrameId = applicationFrameId;
			tokenResult = slGetNewFrameToken(token, &tokenFrameId);
			if (tokenResult == sl::Result::eOk && token) {
			constantsResult = slSetConstants(pendingConstants, *token, viewport);
			sl::Extent extent{ 0, 0, pendingWidth, pendingHeight };
			sl::ResourceTag tags[] = {
				{ &wrappedDepth.slResource, sl::kBufferTypeDepth, sl::ResourceLifecycle::eValidUntilPresent, &extent },
				{ &wrappedMotion.slResource, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eValidUntilPresent, &extent },
			};
			tagResult = sl::Result::eOk;
			}
			framePending = false;
		}
	}
	activeMarkerFrameId.store(taggedApplicationFrame, std::memory_order_release);
	sl::Result optionResult = sl::Result::eOk;
	sl::ReflexOptions reflexOptions{};
	reflexOptions.mode = enabled.load(std::memory_order_acquire) ? sl::ReflexMode::eLowLatency : sl::ReflexMode::eOff;
	const sl::Result reflexResult = slReflexSetOptions(reflexOptions);
	{
		std::lock_guard lock(optionsMutex);
		// Reassert options for every real present, matching NVIDIA's integration
		// pattern. The first callback can precede completion of DLSS-G's lazy
		// swapchain initialization, so a one-shot successful call is insufficient.
		sl::DLSSGOptions appliedOptions = pendingOptions;
		// Establish the proxy swapchain with FG disabled, then make the On
		// transition against a fully initialized Vulkan present context.
		if (count == 1)
			appliedOptions.mode = sl::DLSSGMode::eOff;
		optionResult = slDLSSGSetOptions(viewport, appliedOptions);
		if (optionResult == sl::Result::eOk)
			optionsPending = false;
	}
	if (slPCLSetMarker && token) {
		(void)slPCLSetMarker(sl::PCLMarker::eSimulationStart, *token);
		(void)slPCLSetMarker(sl::PCLMarker::eSimulationEnd, *token);
		(void)slPCLSetMarker(sl::PCLMarker::eRenderSubmitStart, *token);
		(void)slPCLSetMarker(sl::PCLMarker::eRenderSubmitEnd, *token);
		(void)slPCLSetMarker(sl::PCLMarker::ePresentStart, *token);
	}
	if (lowLatency && taggedApplicationFrame) {
		for (const auto marker : { sl::PCLMarker::eSimulationStart, sl::PCLMarker::eSimulationEnd,
			sl::PCLMarker::eRenderSubmitStart, sl::PCLMarker::eRenderSubmitEnd, sl::PCLMarker::ePresentStart })
			(void)lowLatency->SetLatencyMarker(taggedApplicationFrame, static_cast<uint32_t>(marker));
	}
	if (count <= 8 || count % 120 == 0)
		Log::Info("[Vulkan FG telemetry] begin={} dxvkFrame={} appFrame={} image={} queue=0x{:X} token={} constants={} tags={} reflex={} options={} mode={} tid={}",
			count, info.frameId, taggedApplicationFrame, info.imageIndex, info.queue,
			static_cast<int>(tokenResult), static_cast<int>(constantsResult),
			static_cast<int>(tagResult), static_cast<int>(reflexResult),
			static_cast<int>(optionResult), enabled.load() ? 1u : 0u, GetCurrentThreadId());
}

void StreamlineVulkan::OnPresentCompleted(const CsDxvkPresentCallbackInfo& info)
{
	const uint64_t count = completedPresents.fetch_add(1, std::memory_order_relaxed) + 1;
	uint32_t markerFrameId = activeMarkerFrameId.exchange(0, std::memory_order_acq_rel);
	sl::FrameToken* token = nullptr;
	if (markerFrameId && slPCLSetMarker && slGetNewFrameToken(token, &markerFrameId) == sl::Result::eOk && token)
		(void)slPCLSetMarker(sl::PCLMarker::ePresentEnd, *token);
	if (lowLatency && markerFrameId)
		(void)lowLatency->SetLatencyMarker(markerFrameId, static_cast<uint32_t>(sl::PCLMarker::ePresentEnd));
	sl::DLSSGState state{};
	const sl::Result stateResult = slDLSSGGetState(viewport, state, nullptr);
	if (stateResult == sl::Result::eOk) {
		dlssgStatusBits.store(static_cast<uint32_t>(state.status), std::memory_order_release);
		framesPresented.store(std::max(1u, state.numFramesActuallyPresented), std::memory_order_release);
		maxGeneratedFrames.store(state.numFramesToGenerateMax, std::memory_order_release);
	}
	lastPresentResult.store(info.presentResult, std::memory_order_release);
	if (count <= 8 || count % 120 == 0 || info.presentResult < 0)
		Log::Info("[Vulkan FG telemetry] complete={} dxvkFrame={} result={} stateCall={} dlssgStatus=0x{:X} presented={} max={} waitGen={} tid={}",
			count, info.frameId, info.presentResult, static_cast<int>(stateResult),
			static_cast<uint32_t>(state.status), state.numFramesActuallyPresented, state.numFramesToGenerateMax,
			info.presentWaitGeneration, GetCurrentThreadId());
}

void StreamlineVulkan::DestroyWrapped(WrappedImage& wrapped)
{
	if (wrapped.view && destroyImageView && vkDevice)
		destroyImageView(vkDevice, wrapped.view, nullptr);
	wrapped = {};
}

std::string StreamlineVulkan::StatusText() const
{
	return std::format("Vulkan DLSS-G {} | presented {} | capability max {} | status 0x{:X} | VkPresent {} | submit/begin/end {}/{}/{}",
		enabled.load() ? "enabled" : "disabled", FramesPresented(), MaxGeneratedFrames(),
		dlssgStatusBits.load(), lastPresentResult.load(), submittedFrames.load(),
		begunPresents.load(), completedPresents.load());
}

void StreamlineVulkan::Shutdown()
{
	if (activeVulkanSession == this) {
		dxvk.RegisterFrameGenerationCallbacks(nullptr, nullptr, nullptr);
		dxvk.SetSynchronousPresent(false);
		activeVulkanSession = nullptr;
	}
	DestroyWrapped(wrappedDepth);
	DestroyWrapped(wrappedMotion);
	if (tagFence)
		vkDestroyFence(vkDevice, tagFence, nullptr);
	if (tagCommandPool)
		vkDestroyCommandPool(vkDevice, tagCommandPool, nullptr);
	tagFence = VK_NULL_HANDLE;
	tagCommandPool = VK_NULL_HANDLE;
	tagCommandBuffer = VK_NULL_HANDLE;
	lowLatency.Reset();
	interop.Reset();
	if (initialized && slShutdown)
		(void)slShutdown();
	initialized = false;
	if (module)
		FreeLibrary(module);
	module = nullptr;
}
