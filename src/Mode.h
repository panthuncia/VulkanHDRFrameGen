#pragma once

#include "Common.h"

enum class PresentationMode
{
	Sdr,
	VulkanHdr10,
	VulkanHdr10NoMetadata,
	VulkanHdr10ContentMetadata,
	VulkanHdr10ApplicationFse,
	VulkanHdr10ForcedConversion,
	VulkanScRgb,
	ScRgbPreConversion,
	NativeDxgiHdr10,
	VulkanStreamlineHdr10,
	VulkanStreamlineScRgb,
	VulkanStreamlineHdr10ToScRgb,
};

struct ModeDescription
{
	PresentationMode mode;
	std::wstring_view argument;
	std::wstring_view menuName;
	std::wstring_view shortName;
	std::wstring_view expectation;
	DXGI_FORMAT format;
	DXGI_COLOR_SPACE_TYPE colorSpace;
	bool hdr;
	bool useNativePresenter;
	bool enableFrameGeneration;
	bool allVulkanStreamline;
};

inline constexpr std::array kModes{
	ModeDescription{ PresentationMode::Sdr, L"sdr", L"SDR baseline", L"SDR / Vulkan WSI",
		L"Control case: ordinary SDR presentation.", DXGI_FORMAT_R8G8B8A8_UNORM,
		DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, false, false, false, false },
	ModeDescription{ PresentationMode::VulkanHdr10, L"vulkan-hdr10", L"Vulkan WSI native HDR10 (1000-nit metadata)",
		L"HDR10 / Vulkan WSI", L"Native PQ/BT.2020 with 1000-nit mastering metadata; currently appears dim on NVIDIA Vulkan WSI.",
		DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, true, false, false, false },
	ModeDescription{ PresentationMode::VulkanHdr10NoMetadata, L"vulkan-hdr10-no-metadata", L"Vulkan WSI native HDR10 (no metadata)",
		L"HDR10 / Vulkan WSI / no metadata", L"Same native PQ/BT.2020 pixels, but no HDR static metadata is submitted. Isolates metadata-driven tone mapping.",
		DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, true, false, false, false },
	ModeDescription{ PresentationMode::VulkanHdr10ContentMetadata, L"vulkan-hdr10-content-metadata", L"Vulkan WSI native HDR10 (600-nit metadata)",
		L"HDR10 / Vulkan WSI / 600 nit", L"Native PQ/BT.2020 with metadata matched to this sample's 600-nit peak, testing display tone-map scaling.",
		DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, true, false, false, false },
	ModeDescription{ PresentationMode::VulkanHdr10ApplicationFse, L"vulkan-hdr10-application-fse", L"Vulkan HDR10 application-controlled FSE (driver crash)",
		L"HDR10 / Vulkan WSI / FSE crash", L"Crash diagnostic: NVIDIA access-violates in the surface-format query when application-controlled FSE includes its required Win32 monitor chain.",
		DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, true, false, false, false },
	ModeDescription{ PresentationMode::VulkanHdr10ForcedConversion, L"vulkan-hdr10-forced-conversion", L"Vulkan WSI HDR10 (forced conversion blit)",
		L"HDR10 / Vulkan WSI / conversion", L"Forces DXVK's PQ/BT.2020 to scRGB and back to PQ/BT.2020 present conversion instead of its normal same-space pass-through.",
		DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, true, false, false, false },
	ModeDescription{ PresentationMode::VulkanScRgb, L"vulkan-scrgb", L"Vulkan WSI scRGB (working)", L"scRGB / Vulkan WSI",
		L"Linear scRGB presented through fullscreen-eligible Vulkan WSI; working reference for the native HDR10 comparison.",
		DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709, true, false, false, false },
	ModeDescription{ PresentationMode::ScRgbPreConversion, L"scrgb-preconvert", L"scRGB pre-conversion limitation",
		L"scRGB pre-conversion / no FG", L"Shows the app frame after HDR10-to-scRGB conversion. Generated frames remain unavailable without a virtual swapchain.",
		DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709, true, false, false, false },
	ModeDescription{ PresentationMode::NativeDxgiHdr10, L"native-dxgi-hdr10", L"D3D12 Streamline + native DXGI HDR10 (working)",
		L"HDR10 / D3D12 Streamline / DXGI", L"Working comparison: DXVK rendering, shared D3D12 resources, Streamline DLSS-G, native DXGI presentation.",
		DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, true, true, true, false },
	ModeDescription{ PresentationMode::VulkanStreamlineHdr10, L"vulkan-streamline-hdr10",
		L"Vulkan Streamline + native WSI HDR10 (FG control)",
		L"Vulkan Streamline / HDR10 WSI", L"All-Vulkan control: keeps Streamline's swapchain in its supported RGB10 HDR10 format, without the scRGB conversion.",
		DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020,
		true, false, true, true },
	ModeDescription{ PresentationMode::VulkanStreamlineScRgb, L"vulkan-streamline-scrgb",
		L"Vulkan Streamline HDR10 -> WSI scRGB",
		L"Vulkan Streamline / scRGB WSI", L"All-Vulkan path: HDR10 application pixels are converted to linear scRGB for the effective WSI surface and presented through Vulkan Streamline.",
		DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020,
		true, false, true, true },
	ModeDescription{ PresentationMode::VulkanStreamlineHdr10ToScRgb, L"vulkan-streamline-hdr10-to-scrgb",
		L"Vulkan Streamline HDR10 -> downstream scRGB WSI",
		L"Vulkan Streamline / downstream scRGB", L"Corrected all-Vulkan path: Streamline generates into a virtual HDR10 swapchain, then a lower Vulkan layer converts every present to the real scRGB WSI swapchain.",
		DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020,
		true, false, true, true },
};

inline const ModeDescription& DescribeMode(PresentationMode mode)
{
	for (const auto& description : kModes)
		if (description.mode == mode)
			return description;
	return kModes.front();
}

inline PresentationMode ParseMode(std::wstring_view argument)
{
	// Preserve the original experiment's command line for existing scripts.
	if (argument == L"dual-swapchain-scrgb")
		return PresentationMode::VulkanStreamlineScRgb;
	for (const auto& description : kModes)
		if (description.argument == argument)
			return description.mode;
	return PresentationMode::Sdr;
}

inline bool UsesFullscreenVulkanWsi(PresentationMode mode)
{
	switch (mode) {
	case PresentationMode::VulkanHdr10:
	case PresentationMode::VulkanHdr10NoMetadata:
	case PresentationMode::VulkanHdr10ContentMetadata:
	case PresentationMode::VulkanHdr10ApplicationFse:
	case PresentationMode::VulkanHdr10ForcedConversion:
	case PresentationMode::VulkanScRgb:
	case PresentationMode::ScRgbPreConversion:
	case PresentationMode::VulkanStreamlineHdr10:
	case PresentationMode::VulkanStreamlineScRgb:
	case PresentationMode::VulkanStreamlineHdr10ToScRgb:
		return true;
	default:
		return false;
	}
}

inline bool UsesVulkanStreamline(PresentationMode mode)
{
	return mode == PresentationMode::VulkanStreamlineHdr10 ||
		mode == PresentationMode::VulkanStreamlineScRgb ||
		mode == PresentationMode::VulkanStreamlineHdr10ToScRgb;
}

inline bool UsesDownstreamScRgbLayer(PresentationMode mode)
{
	return mode == PresentationMode::VulkanStreamlineHdr10ToScRgb;
}

inline bool OmitsHdrMetadata(PresentationMode mode)
{
	return mode == PresentationMode::VulkanHdr10NoMetadata;
}

inline bool UsesContentMatchedHdrMetadata(PresentationMode mode)
{
	return mode == PresentationMode::VulkanHdr10ContentMetadata;
}

inline bool UsesApplicationControlledFse(PresentationMode mode)
{
	return mode == PresentationMode::VulkanHdr10ApplicationFse;
}

inline bool ForcesHdr10PresentConversion(PresentationMode mode)
{
	return mode == PresentationMode::VulkanHdr10ForcedConversion;
}
