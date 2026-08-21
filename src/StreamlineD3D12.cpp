#include "StreamlineD3D12.h"

#include "DxvkRuntime.h"
#include "Log.h"

namespace
{
	StreamlineD3D12* activeSession = nullptr;

	void StreamlineLog(sl::LogType type, const char* message)
	{
		if (!message)
			return;
		if (type == sl::LogType::eError)
			Log::Error("[Streamline] {}", message);
		else if (type == sl::LogType::eWarn)
			Log::Warn("[Streamline] {}", message);
		else
			Log::Info("[Streamline] {}", message);
	}

	void ApiError(const sl::APIError& error)
	{
		Log::Error("[Streamline] present API error 0x{:08X}", static_cast<uint32_t>(error.hres));
	}
}

StreamlineD3D12::StreamlineD3D12(DxvkRuntime& runtime) : dxvk(runtime)
{
	activeSession = this;
	inputsProcessedEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
}

StreamlineD3D12::~StreamlineD3D12()
{
	Shutdown();
}

bool StreamlineD3D12::Initialize(const std::filesystem::path& runtimeDirectory)
{
	if (initialized)
		return true;
	module = LoadLibraryExW((runtimeDirectory / L"sl.interposer.dll").c_str(), nullptr,
		LOAD_WITH_ALTERED_SEARCH_PATH);
	if (!module) {
		Log::Error("Streamline interposer unavailable in '{}' (Win32 error {})",
			runtimeDirectory.string(), GetLastError());
		return false;
	}

	const auto resolve = [this](auto& function, const char* name) {
		function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(GetProcAddress(module, name));
		if (!function)
			Log::Error("Missing Streamline export {}", name);
		return function != nullptr;
	};
	const bool core = resolve(slInit, "slInit") && resolve(slShutdown, "slShutdown") &&
		resolve(slIsFeatureSupported, "slIsFeatureSupported") &&
		resolve(slGetNewFrameToken, "slGetNewFrameToken") &&
		resolve(slSetTagForFrame, "slSetTagForFrame") && resolve(slSetConstants, "slSetConstants") &&
		resolve(slGetFeatureFunction, "slGetFeatureFunction") &&
		resolve(slUpgradeInterface, "slUpgradeInterface") && resolve(slSetD3DDevice, "slSetD3DDevice");
	if (!core)
		return false;

	const std::wstring pluginPath = runtimeDirectory.wstring();
	const wchar_t* paths[] = { pluginPath.c_str() };
	sl::Feature features[] = { sl::kFeatureDLSS, sl::kFeatureDLSS_G, sl::kFeatureReflex, sl::kFeaturePCL };
	sl::Preferences preferences{};
	preferences.renderAPI = sl::RenderAPI::eD3D12;
	preferences.flags = sl::PreferenceFlags::eUseManualHooking |
		sl::PreferenceFlags::eUseFrameBasedResourceTagging;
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
	if (result != sl::Result::eOk) {
		Log::Error("slInit failed ({})", static_cast<int>(result));
		return false;
	}
	initialized = true;

	CsDxvkDlssgPresenterWorkaroundApi api{};
	api.size = sizeof(api);
	api.version = CS_DXVK_API_VERSION;
	api.upgradeObject = &UpgradeObject;
	api.presentBegin = &PresentBegin;
	api.presentEnd = &PresentEnd;
	api.evaluateDlss = nullptr;
	if (!dxvk.ConfigureNativePresenter(&api)) {
		Log::Error("DXVK native-presenter callback ABI is unavailable");
		return false;
	}
	Log::Info("Initialized isolated D3D12 Streamline owner after DXVK device creation");
	return true;
}

bool StreamlineD3D12::SubmitFrame(const sl::Constants& constants, ID3D11Resource* depth,
	ID3D11Resource* motionVectors, uint32_t frameWidth, uint32_t frameHeight, uint32_t frameId)
{
	if (!initialized || !depth || !motionVectors)
		return false;
	std::lock_guard lock(mutex);
	pendingConstants = constants;
	pendingFrameId = frameId;
	width = frameWidth;
	height = frameHeight;
	haveFrame = dxvk.SetFrameGenerationResources(depth, motionVectors, nullptr);
	return haveFrame;
}

void StreamlineD3D12::SetEnabled(bool value)
{
	enabled.store(value, std::memory_order_release);
}

std::string StreamlineD3D12::StatusText() const
{
	if (!initialized)
		return "Streamline not initialized";
	if (!supported.load(std::memory_order_acquire))
		return "DLSS-G waiting for/unsupported on presenter device";
	return std::format("DLSS-G {} | presented {} frame(s) | max generated {}",
		enabled.load(std::memory_order_acquire) ? "enabled" : "disabled",
		framesPresented.load(std::memory_order_acquire),
		maxGeneratedFrames.load(std::memory_order_acquire));
}

void StreamlineD3D12::UpgradeObject(uint32_t type, void** object)
{
	if (activeSession)
		activeSession->OnUpgradeObject(type, object);
}

void StreamlineD3D12::PresentBegin(const CsDxvkDlssgPresentInfo* info)
{
	if (activeSession && info && info->size >= sizeof(*info) && info->version == CS_DXVK_API_VERSION)
		activeSession->OnPresentBegin(*info);
}

void StreamlineD3D12::PresentEnd(int32_t result)
{
	if (activeSession)
		activeSession->OnPresentEnd(result);
}

void StreamlineD3D12::OnUpgradeObject(uint32_t type, void** object)
{
	if (!initialized || !object || !*object)
		return;
	if (type == CS_DXVK_DLSSG_OBJECT_DEVICE) {
		const sl::Result result = slSetD3DDevice(*object);
		Log::Info("slSetD3DDevice returned {}", static_cast<int>(result));
		if (result != sl::Result::eOk)
			return;
	}
	const sl::Result upgradeResult = slUpgradeInterface(object);
	Log::Info("slUpgradeInterface(type={}) returned {}", type, static_cast<int>(upgradeResult));
	if (type != CS_DXVK_DLSSG_OBJECT_DEVICE)
		return;

	auto* device = static_cast<ID3D12Device*>(*object);
	LUID luid = device->GetAdapterLuid();
	sl::AdapterInfo adapter{};
	adapter.deviceLUID = reinterpret_cast<uint8_t*>(&luid);
	adapter.deviceLUIDSizeInBytes = sizeof(luid);
	const bool featureSupported = slIsFeatureSupported(sl::kFeatureDLSS_G, adapter) == sl::Result::eOk;

	const auto bind = [this](sl::Feature feature, const char* name, void*& function) {
		function = nullptr;
		return slGetFeatureFunction(feature, name, function) == sl::Result::eOk && function;
	};
	bool bound = featureSupported;
	bound &= bind(sl::kFeatureDLSS_G, "slDLSSGSetOptions", reinterpret_cast<void*&>(slDLSSGSetOptions));
	bound &= bind(sl::kFeatureDLSS_G, "slDLSSGGetState", reinterpret_cast<void*&>(slDLSSGGetState));
	bound &= bind(sl::kFeatureReflex, "slReflexSetOptions", reinterpret_cast<void*&>(slReflexSetOptions));
	bound &= bind(sl::kFeaturePCL, "slPCLSetMarker", reinterpret_cast<void*&>(slPCLSetMarker));
	functionsBound = bound;
	supported.store(bound, std::memory_order_release);
	Log::Info("D3D12 presenter device bound; DLSS-G functions {}", bound ? "ready" : "unavailable");
}

void StreamlineD3D12::OnPresentBegin(const CsDxvkDlssgPresentInfo& info)
{
	std::lock_guard lock(mutex);
	activePresentTracked = false;
	if (!functionsBound || !haveFrame || !info.commandList || !info.depth || !info.motionVectors ||
		!width || !height)
		return;

	const uint32_t frameId = pendingFrameId;
	if (slGetNewFrameToken(frameToken, &frameId) != sl::Result::eOk || !frameToken)
		return;
	activePresentTracked = true;

	const sl::Result constantsResult = slSetConstants(pendingConstants, *frameToken, viewport);
	sl::Extent extent{ 0, 0, width, height };
	sl::Resource depth{ sl::ResourceType::eTex2d, info.depth, D3D12_RESOURCE_STATE_COMMON };
	sl::Resource motion{ sl::ResourceType::eTex2d, info.motionVectors, D3D12_RESOURCE_STATE_COMMON };
	sl::ResourceTag tags[] = {
		{ &depth, sl::kBufferTypeDepth, sl::ResourceLifecycle::eValidUntilPresent, &extent },
		{ &motion, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eValidUntilPresent, &extent },
	};
	const sl::Result tagResult = slSetTagForFrame(*frameToken, viewport, tags,
		static_cast<uint32_t>(std::size(tags)), info.commandList);

	const bool enableNow = enabled.load(std::memory_order_acquire);
	activePresentEnabled = enableNow;
	sl::ReflexOptions reflex{};
	reflex.mode = enableNow ? sl::ReflexMode::eLowLatency : sl::ReflexMode::eOff;
	const sl::Result reflexResult = slReflexSetOptions(reflex);

	sl::DLSSGOptions options{};
	options.mode = enableNow ? sl::DLSSGMode::eOn : sl::DLSSGMode::eOff;
	options.numFramesToGenerate = 1;
	options.numBackBuffers = 2;
	options.mvecDepthWidth = width;
	options.mvecDepthHeight = height;
	options.colorWidth = width;
	options.colorHeight = height;
	options.colorBufferFormat = DXGI_FORMAT_R10G10B10A2_UNORM;
	options.depthBufferFormat = static_cast<ID3D12Resource*>(info.depth)->GetDesc().Format;
	options.mvecBufferFormat = static_cast<ID3D12Resource*>(info.motionVectors)->GetDesc().Format;
	options.onErrorCallback = &ApiError;
	const sl::Result optionsResult = slDLSSGSetOptions(viewport, options);

	if (enableNow) {
		constexpr sl::PCLMarker markers[] = { sl::PCLMarker::eSimulationStart,
			sl::PCLMarker::eSimulationEnd, sl::PCLMarker::eRenderSubmitStart,
			sl::PCLMarker::eRenderSubmitEnd };
		for (const auto marker : markers)
			(void)slPCLSetMarker(marker, *frameToken);
	}
	(void)slPCLSetMarker(sl::PCLMarker::ePresentStart, *frameToken);

	static bool logged = false;
	if (!logged) {
		logged = true;
		Log::Info("First DLSS-G transaction: constants={} tags={} reflex={} options={} depth={} mvec={}",
			static_cast<int>(constantsResult), static_cast<int>(tagResult),
			static_cast<int>(reflexResult), static_cast<int>(optionsResult),
			static_cast<uint32_t>(options.depthBufferFormat),
			static_cast<uint32_t>(options.mvecBufferFormat));
	}
}

void StreamlineD3D12::OnPresentEnd(int32_t)
{
	std::lock_guard lock(mutex);
	if (!functionsBound || !frameToken || !activePresentTracked)
		return;
	activePresentTracked = false;
	(void)slPCLSetMarker(sl::PCLMarker::ePresentEnd, *frameToken);
	sl::DLSSGState state{};
	const sl::Result result = slDLSSGGetState(viewport, state, nullptr);
	if (result != sl::Result::eOk)
		return;

	framesPresented.store(std::max(1u, state.numFramesActuallyPresented), std::memory_order_release);
	if (state.numFramesToGenerateMax)
		maxGeneratedFrames.store(state.numFramesToGenerateMax, std::memory_order_release);

	if (activePresentEnabled && state.inputsProcessingCompletionFence &&
		state.lastPresentInputsProcessingCompletionFenceValue && inputsProcessedEvent) {
		auto* fence = static_cast<ID3D12Fence*>(state.inputsProcessingCompletionFence);
		const uint64_t value = state.lastPresentInputsProcessingCompletionFenceValue;
		if (fence->GetCompletedValue() < value) {
			const HRESULT fenceResult = fence->SetEventOnCompletion(value, inputsProcessedEvent);
			const DWORD waitResult = SUCCEEDED(fenceResult) ?
				WaitForSingleObject(inputsProcessedEvent, 10000u) : WAIT_FAILED;
			if (waitResult != WAIT_OBJECT_0) {
				enabled.store(false, std::memory_order_release);
				Log::Error("Streamline input-completion wait failed; DLSS-G disabled");
			}
		}
	}

	static uint32_t lastFrames = UINT32_MAX;
	if (lastFrames != state.numFramesActuallyPresented) {
		lastFrames = state.numFramesActuallyPresented;
		Log::Info("DLSS-G status={} framesPresented={} maxGenerated={}",
			static_cast<uint32_t>(state.status), state.numFramesActuallyPresented,
			state.numFramesToGenerateMax);
	}
}

void StreamlineD3D12::Shutdown()
{
	if (activeSession == this)
		activeSession = nullptr;
	(void)dxvk.SetFrameGenerationResources(nullptr, nullptr, nullptr);
	(void)dxvk.ConfigureNativePresenter(nullptr);
	if (initialized && slShutdown)
		(void)slShutdown();
	initialized = false;
	if (module) {
		FreeLibrary(module);
		module = nullptr;
	}
	if (inputsProcessedEvent) {
		CloseHandle(inputsProcessedEvent);
		inputsProcessedEvent = nullptr;
	}
}
