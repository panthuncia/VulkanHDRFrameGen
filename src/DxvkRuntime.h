#pragma once

#include "Common.h"

class DxvkRuntime
{
public:
	~DxvkRuntime();
	DxvkRuntime(const DxvkRuntime&) = delete;
	DxvkRuntime& operator=(const DxvkRuntime&) = delete;
	DxvkRuntime() = default;

	bool Load(const std::filesystem::path& runtimeDirectory);
	bool CreateDevice(ComPtr<ID3D11Device>& device, ComPtr<ID3D11DeviceContext>& context) const;
	bool CreateFactory(ComPtr<IDXGIFactory>& factory) const;

	bool ConfigureNativePresenter(const CsDxvkDlssgPresenterWorkaroundApi* api) const;
	bool SetFrameGenerationResources(ID3D11Resource* depth, ID3D11Resource* motionVectors,
		ID3D11Resource* hudlessColor) const;
	bool RegisterFrameGenerationCallbacks(PFN_csDxvkFrameGenOwnershipQuery ownership,
		PFN_csDxvkPresentCallback begin, PFN_csDxvkPresentCallback completed) const;
	void SetSynchronousPresent(bool enabled) const;

	[[nodiscard]] bool HasNativePresenterApi() const;
	[[nodiscard]] const std::filesystem::path& RuntimeDirectory() const { return runtimeDirectory; }

private:
	template <class T>
	static T Resolve(HMODULE module, const char* name)
	{
		return reinterpret_cast<T>(GetProcAddress(module, name));
	}

	std::filesystem::path runtimeDirectory;
	HMODULE dxgiModule = nullptr;
	HMODULE d3d11Module = nullptr;
	decltype(&D3D11CreateDeviceAndSwapChain) createDeviceAndSwapChain = nullptr;
	decltype(&CreateDXGIFactory) createFactory = nullptr;
	PFN_csDxvkGetApiVersion getApiVersion = nullptr;
	PFN_csDxvkConfigureDlssgPresenterWorkaround configureNativePresenter = nullptr;
	PFN_csDxvkSetDlssgPresenterResources setFrameGenerationResources = nullptr;
	PFN_csDxvkSetSyncPresent setSynchronousPresent = nullptr;
	PFN_csDxvkSetFrameGenOwnershipQuery setFrameGenOwnershipQuery = nullptr;
	PFN_csDxvkSetPresentCallback setPresentBeginCallback = nullptr;
	PFN_csDxvkSetPresentCallback setPresentCompletedCallback = nullptr;
};
