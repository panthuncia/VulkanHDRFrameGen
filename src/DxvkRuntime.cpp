#include "DxvkRuntime.h"

#include "Log.h"

DxvkRuntime::~DxvkRuntime()
{
	if (d3d11Module)
		FreeLibrary(d3d11Module);
	if (dxgiModule)
		FreeLibrary(dxgiModule);
}

bool DxvkRuntime::Load(const std::filesystem::path& directory)
{
	runtimeDirectory = directory;
	SetEnvironmentVariableW(L"DXVK_HDR", L"1");

	dxgiModule = LoadLibraryExW((directory / L"dxvk_dxgi.dll").c_str(), nullptr,
		LOAD_WITH_ALTERED_SEARCH_PATH);
	d3d11Module = LoadLibraryExW((directory / L"dxvk_d3d11.dll").c_str(), nullptr,
		LOAD_WITH_ALTERED_SEARCH_PATH);
	if (!dxgiModule || !d3d11Module) {
		Log::Error("Could not load the pinned DXVK fork from '{}' (Win32 error {})",
			directory.string(), GetLastError());
		return false;
	}

	createDeviceAndSwapChain = Resolve<decltype(createDeviceAndSwapChain)>(d3d11Module,
		"D3D11CreateDeviceAndSwapChain");
	createFactory = Resolve<decltype(createFactory)>(dxgiModule, "CreateDXGIFactory");
	getApiVersion = Resolve<PFN_csDxvkGetApiVersion>(d3d11Module, "dxvkGetCsApiVersion");
	configureNativePresenter = Resolve<PFN_csDxvkConfigureDlssgPresenterWorkaround>(d3d11Module,
		"dxvkConfigureDlssgPresenterWorkaround");
	setFrameGenerationResources = Resolve<PFN_csDxvkSetDlssgPresenterResources>(d3d11Module,
		"dxvkSetDlssgPresenterResources");
	setSynchronousPresent = Resolve<PFN_csDxvkSetSyncPresent>(d3d11Module, "dxvkSetSyncPresent");
	setFrameGenOwnershipQuery = Resolve<PFN_csDxvkSetFrameGenOwnershipQuery>(d3d11Module,
		"dxvkSetFrameGenOwnershipQuery");
	setPresentBeginCallback = Resolve<PFN_csDxvkSetPresentCallback>(d3d11Module,
		"dxvkSetPresentBeginCallback");
	setPresentCompletedCallback = Resolve<PFN_csDxvkSetPresentCallback>(d3d11Module,
		"dxvkSetPresentCompletedCallback");

	if (!createDeviceAndSwapChain || !createFactory || !getApiVersion ||
		getApiVersion() != CS_DXVK_API_VERSION) {
		Log::Error("DXVK private ABI validation failed (reported version {})",
			getApiVersion ? getApiVersion() : 0u);
		return false;
	}
	Log::Info("Loaded bundled DXVK diagnostic fork (private API version {})", getApiVersion());
	return true;
}

bool DxvkRuntime::CreateDevice(ComPtr<ID3D11Device>& device,
	ComPtr<ID3D11DeviceContext>& context) const
{
	D3D_FEATURE_LEVEL featureLevel{};
	const D3D_FEATURE_LEVEL requested[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
	const HRESULT result = createDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
		D3D11_CREATE_DEVICE_BGRA_SUPPORT, requested, static_cast<UINT>(std::size(requested)),
		D3D11_SDK_VERSION, nullptr, nullptr, device.GetAddressOf(), &featureLevel, context.GetAddressOf());
	if (FAILED(result)) {
		Log::Error("DXVK D3D11 device creation failed (0x{:08X})", static_cast<uint32_t>(result));
		return false;
	}
	Log::Info("Created D3D11 device through DXVK at feature level 0x{:04X}",
		static_cast<uint32_t>(featureLevel));
	return true;
}

bool DxvkRuntime::CreateFactory(ComPtr<IDXGIFactory>& factory) const
{
	const HRESULT result = createFactory(__uuidof(IDXGIFactory),
		reinterpret_cast<void**>(factory.GetAddressOf()));
	if (FAILED(result))
		Log::Error("DXVK factory creation failed (0x{:08X})", static_cast<uint32_t>(result));
	return SUCCEEDED(result);
}

bool DxvkRuntime::ConfigureNativePresenter(const CsDxvkDlssgPresenterWorkaroundApi* api) const
{
	if (!configureNativePresenter)
		return false;
	configureNativePresenter(api);
	return true;
}

bool DxvkRuntime::SetFrameGenerationResources(ID3D11Resource* depth,
	ID3D11Resource* motionVectors, ID3D11Resource* hudlessColor) const
{
	if (!setFrameGenerationResources)
		return false;
	setFrameGenerationResources(depth, motionVectors, hudlessColor);
	return true;
}

bool DxvkRuntime::RegisterFrameGenerationCallbacks(PFN_csDxvkFrameGenOwnershipQuery ownership,
	PFN_csDxvkPresentCallback begin, PFN_csDxvkPresentCallback completed) const
{
	if (!setFrameGenOwnershipQuery || !setPresentBeginCallback || !setPresentCompletedCallback)
		return false;
	setFrameGenOwnershipQuery(ownership);
	setPresentBeginCallback(begin);
	setPresentCompletedCallback(completed);
	return true;
}

void DxvkRuntime::SetSynchronousPresent(bool enabled) const
{
	if (setSynchronousPresent)
		setSynchronousPresent(enabled ? 1u : 0u);
}

bool DxvkRuntime::HasNativePresenterApi() const
{
	return configureNativePresenter && setFrameGenerationResources;
}
