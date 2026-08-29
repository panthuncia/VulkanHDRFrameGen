// Minimal native Vulkan HDR-output test.
//
// Deliberately contains no DXVK, D3D11 or DXGI: it talks straight to the Vulkan
// WSI so that a dim result cannot be blamed on a translation layer. It draws the
// same 12-patch nit ramp as VulkanHDRFrameGen, into a real HDR swapchain, in
// either an ordinary decorated window or a borderless window covering the output.
//
//   vkhdrtest.exe [--colorspace scrgb|hdr10] [--fullscreen] [--fse]
//
// Escape quits.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define VK_USE_PLATFORM_WIN32_KHR

#include <windows.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace {

constexpr wchar_t kWindowClass[] = L"VkHdrTestWindow";
bool g_quit = false;

#define VK_CHECK(expr)                                                         \
    do {                                                                       \
        VkResult vkCheckResult = (expr);                                       \
        if (vkCheckResult != VK_SUCCESS) {                                     \
            std::printf("FAILED %s -> %d\n", #expr, int(vkCheckResult));       \
            return false;                                                      \
        }                                                                      \
    } while (0)

const char* ColorSpaceName(VkColorSpaceKHR space)
{
    switch (space) {
    case VK_COLOR_SPACE_SRGB_NONLINEAR_KHR:          return "SRGB_NONLINEAR";
    case VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT:    return "EXTENDED_SRGB_LINEAR (scRGB)";
    case VK_COLOR_SPACE_EXTENDED_SRGB_NONLINEAR_EXT: return "EXTENDED_SRGB_NONLINEAR";
    case VK_COLOR_SPACE_HDR10_ST2084_EXT:            return "HDR10_ST2084";
    case VK_COLOR_SPACE_HDR10_HLG_EXT:               return "HDR10_HLG";
    case VK_COLOR_SPACE_DISPLAY_P3_NONLINEAR_EXT:    return "DISPLAY_P3_NONLINEAR";
    case VK_COLOR_SPACE_BT2020_LINEAR_EXT:           return "BT2020_LINEAR";
    case VK_COLOR_SPACE_PASS_THROUGH_EXT:            return "PASS_THROUGH";
    default:                                         return "other";
    }
}

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (message == WM_CLOSE || message == WM_DESTROY ||
        (message == WM_KEYDOWN && wParam == VK_ESCAPE)) {
        g_quit = true;
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

std::vector<char> ReadFile(const std::string& path)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file)
        return {};
    const std::streamsize size = file.tellg();
    file.seekg(0);
    std::vector<char> data(static_cast<size_t>(size));
    file.read(data.data(), size);
    return data;
}

struct Options {
    VkColorSpaceKHR colorSpace = VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT;
    int  shaderMode = 0;   // 0 = scRGB, 1 = PQ
    bool fullscreen = false;
    bool applicationFse = false;
    // Individually reproducible pieces of how DXVK builds its swapchain, so the
    // one that costs windowed HDR can be identified by bisection.
    bool transferDst = false;    // imageUsage |= TRANSFER_DST
    bool maintenance1 = false;   // chain VkSwapchainPresentModesCreateInfoKHR
    bool lowLatency = false;     // chain VkSwapchainLatencyCreateInfoNV
    bool chainFseDisallowed = false;
    // Instance-level traits copied from DXVK, to test whether the ICD keys HDR
    // eligibility off anything other than the swapchain parameters.
    bool engineDxvk = false;        // pEngineName "DXVK" + apiVersion 1.3
    bool engineNameOnly = false;    // only pEngineName "DXVK"
    bool api13 = false;             // only apiVersion 1.3
    std::string engineName;         // arbitrary pEngineName, to characterise the driver profile
    bool surfaceMaintenance1 = false;
    bool hideWindowUntilSwapchain = false;  // DXVK's windowed path creates the swapchain first
};

struct PushConstants {
    float extent[2];
    int32_t mode;
};

bool Run(const Options& options)
{
    // ---------------------------------------------------------------- window
    const HINSTANCE instanceHandle = GetModuleHandleW(nullptr);
    WNDCLASSEXW windowClass{ sizeof(windowClass) };
    windowClass.lpfnWndProc = &WindowProc;
    windowClass.hInstance = instanceHandle;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    windowClass.lpszClassName = kWindowClass;
    RegisterClassExW(&windowClass);

    int x = CW_USEDEFAULT, y = CW_USEDEFAULT, width = 1280, height = 720;
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    if (options.fullscreen) {
        MONITORINFO monitorInfo{ sizeof(monitorInfo) };
        GetMonitorInfoW(MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY), &monitorInfo);
        x = monitorInfo.rcMonitor.left;
        y = monitorInfo.rcMonitor.top;
        width = monitorInfo.rcMonitor.right - monitorInfo.rcMonitor.left;
        height = monitorInfo.rcMonitor.bottom - monitorInfo.rcMonitor.top;
        style = WS_POPUP;
    } else {
        RECT rect{ 0, 0, width, height };
        AdjustWindowRect(&rect, style, FALSE);
        width = rect.right - rect.left;
        height = rect.bottom - rect.top;
    }

    HWND window = CreateWindowExW(0, kWindowClass, L"Native Vulkan HDR output test",
        style, x, y, width, height, nullptr, nullptr, instanceHandle, nullptr);
    if (!window) {
        std::printf("CreateWindowExW failed\n");
        return false;
    }
    if (!options.hideWindowUntilSwapchain) {
        ShowWindow(window, SW_SHOW);
        UpdateWindow(window);
        SetForegroundWindow(window);
    }

    // -------------------------------------------------------------- instance
    std::vector<const char*> instanceExtensions{
        VK_KHR_SURFACE_EXTENSION_NAME,
        VK_KHR_WIN32_SURFACE_EXTENSION_NAME,
        VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME,
        VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME,
    };
    if (options.surfaceMaintenance1)
        instanceExtensions.push_back("VK_KHR_surface_maintenance1");

    VkApplicationInfo applicationInfo{ VK_STRUCTURE_TYPE_APPLICATION_INFO };
    applicationInfo.pApplicationName = "vkhdrtest";
    applicationInfo.apiVersion = VK_API_VERSION_1_1;
    if (options.engineDxvk || options.engineNameOnly) {
        applicationInfo.pEngineName = "DXVK";
        applicationInfo.engineVersion = VK_MAKE_API_VERSION(0, 3, 0, 0);
    }
    if (!options.engineName.empty()) {
        applicationInfo.pEngineName = options.engineName.c_str();
        applicationInfo.engineVersion = VK_MAKE_API_VERSION(0, 3, 0, 0);
    }
    if (options.engineDxvk || options.api13)
        applicationInfo.apiVersion = VK_API_VERSION_1_3;
    std::printf("instance: pEngineName=%s apiVersion=%u.%u\n",
        applicationInfo.pEngineName ? applicationInfo.pEngineName : "(null)",
        VK_API_VERSION_MAJOR(applicationInfo.apiVersion),
        VK_API_VERSION_MINOR(applicationInfo.apiVersion));

    VkInstanceCreateInfo instanceInfo{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    instanceInfo.pApplicationInfo = &applicationInfo;
    instanceInfo.enabledExtensionCount = uint32_t(instanceExtensions.size());
    instanceInfo.ppEnabledExtensionNames = instanceExtensions.data();

    VkInstance vkInstance = VK_NULL_HANDLE;
    VK_CHECK(vkCreateInstance(&instanceInfo, nullptr, &vkInstance));

    VkWin32SurfaceCreateInfoKHR surfaceInfo{ VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR };
    surfaceInfo.hinstance = instanceHandle;
    surfaceInfo.hwnd = window;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VK_CHECK(vkCreateWin32SurfaceKHR(vkInstance, &surfaceInfo, nullptr, &surface));

    // --------------------------------------------------------- physical device
    uint32_t deviceCount = 0;
    vkEnumeratePhysicalDevices(vkInstance, &deviceCount, nullptr);
    std::vector<VkPhysicalDevice> devices(deviceCount);
    vkEnumeratePhysicalDevices(vkInstance, &deviceCount, devices.data());

    VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
    uint32_t queueFamily = 0;
    for (VkPhysicalDevice candidate : devices) {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(candidate, &properties);
        uint32_t familyCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(candidate, &familyCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(familyCount);
        vkGetPhysicalDeviceQueueFamilyProperties(candidate, &familyCount, families.data());
        for (uint32_t i = 0; i < familyCount; i++) {
            VkBool32 presentSupported = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(candidate, i, surface, &presentSupported);
            if ((families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && presentSupported) {
                if (physicalDevice == VK_NULL_HANDLE ||
                    properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
                    physicalDevice = candidate;
                    queueFamily = i;
                }
                break;
            }
        }
    }
    if (!physicalDevice) {
        std::printf("No Vulkan device can present to this surface\n");
        return false;
    }
    VkPhysicalDeviceProperties chosenProperties{};
    vkGetPhysicalDeviceProperties(physicalDevice, &chosenProperties);
    std::printf("Device : %s\n", chosenProperties.deviceName);

    // ------------------------------------------------- surface format listing
    uint32_t formatCount = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice, surface, &formatCount, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(formatCount);
    vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice, surface, &formatCount, formats.data());
    std::printf("Supported surface formats (%u):\n", formatCount);
    for (const VkSurfaceFormatKHR& format : formats)
        std::printf("   format=%-4d colorSpace=%-6d  %s\n",
            int(format.format), int(format.colorSpace), ColorSpaceName(format.colorSpace));

    VkSurfaceFormatKHR chosen{};
    bool found = false;
    for (const VkSurfaceFormatKHR& format : formats) {
        if (format.colorSpace != options.colorSpace)
            continue;
        const bool wanted = options.shaderMode == 1
            ? (format.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 ||
               format.format == VK_FORMAT_A2R10G10B10_UNORM_PACK32)
            : (format.format == VK_FORMAT_R16G16B16A16_SFLOAT);
        if (wanted) { chosen = format; found = true; break; }
        if (!found) { chosen = format; found = true; }
    }
    if (!found) {
        std::printf("Requested color space %s is NOT supported on this surface\n",
            ColorSpaceName(options.colorSpace));
        return false;
    }
    std::printf(">> Using format=%d colorSpace=%d (%s)\n",
        int(chosen.format), int(chosen.colorSpace), ColorSpaceName(chosen.colorSpace));

    // ------------------------------------------------------------------ device
    std::vector<const char*> deviceExtensions{
        VK_KHR_SWAPCHAIN_EXTENSION_NAME,
        VK_EXT_FULL_SCREEN_EXCLUSIVE_EXTENSION_NAME,
    };
    if (options.maintenance1)
        deviceExtensions.push_back(VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
    if (options.lowLatency)
        deviceExtensions.push_back(VK_NV_LOW_LATENCY_2_EXTENSION_NAME);

    VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR maintenanceFeatures{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR };
    maintenanceFeatures.swapchainMaintenance1 = VK_TRUE;
    const float queuePriority = 1.0f;
    VkDeviceQueueCreateInfo queueInfo{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    queueInfo.queueFamilyIndex = queueFamily;
    queueInfo.queueCount = 1;
    queueInfo.pQueuePriorities = &queuePriority;

    VkDeviceCreateInfo deviceInfo{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    deviceInfo.queueCreateInfoCount = 1;
    deviceInfo.pQueueCreateInfos = &queueInfo;
    deviceInfo.enabledExtensionCount = uint32_t(deviceExtensions.size());
    deviceInfo.ppEnabledExtensionNames = deviceExtensions.data();
    if (options.maintenance1)
        deviceInfo.pNext = &maintenanceFeatures;

    VkDevice device = VK_NULL_HANDLE;
    VK_CHECK(vkCreateDevice(physicalDevice, &deviceInfo, nullptr, &device));
    VkQueue queue = VK_NULL_HANDLE;
    vkGetDeviceQueue(device, queueFamily, 0, &queue);

    // --------------------------------------------------------------- swapchain
    VkSurfaceCapabilitiesKHR capabilities{};
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physicalDevice, surface, &capabilities);
    VkExtent2D extent = capabilities.currentExtent;
    if (extent.width == UINT32_MAX)
        extent = { uint32_t(width), uint32_t(height) };

    VkSurfaceFullScreenExclusiveWin32InfoEXT fseWin32{
        VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_WIN32_INFO_EXT };
    fseWin32.hmonitor = MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY);
    VkSurfaceFullScreenExclusiveInfoEXT fseInfo{
        VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT };
    fseInfo.fullScreenExclusive = VK_FULL_SCREEN_EXCLUSIVE_APPLICATION_CONTROLLED_EXT;
    fseInfo.pNext = &fseWin32;

    VkSwapchainCreateInfoKHR swapchainInfo{ VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
    swapchainInfo.surface = surface;
    swapchainInfo.minImageCount = std::max(capabilities.minImageCount, 3u);
    swapchainInfo.imageFormat = chosen.format;
    swapchainInfo.imageColorSpace = chosen.colorSpace;
    swapchainInfo.imageExtent = extent;
    swapchainInfo.imageArrayLayers = 1;
    swapchainInfo.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    swapchainInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    swapchainInfo.preTransform = capabilities.currentTransform;
    swapchainInfo.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    swapchainInfo.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    swapchainInfo.clipped = VK_TRUE;

    // DXVK always requests TRANSFER_DST because it blits into the swapchain image.
    if (options.transferDst)
        swapchainInfo.imageUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;

    if (options.applicationFse)
        swapchainInfo.pNext = &fseInfo;

    // DXVK chains an explicit DISALLOWED when FSE is not opted into; its own
    // comments say this pushes the NVIDIA ICD onto the compositor copy path.
    VkSurfaceFullScreenExclusiveInfoEXT fseDisallowed{
        VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT };
    fseDisallowed.fullScreenExclusive = VK_FULL_SCREEN_EXCLUSIVE_DISALLOWED_EXT;
    if (options.chainFseDisallowed) {
        fseDisallowed.pNext = const_cast<void*>(swapchainInfo.pNext);
        swapchainInfo.pNext = &fseDisallowed;
    }

    const VkPresentModeKHR compatibleModes[] = { VK_PRESENT_MODE_FIFO_KHR };
    VkSwapchainPresentModesCreateInfoKHR presentModesInfo{
        VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODES_CREATE_INFO_KHR };
    presentModesInfo.presentModeCount = 1;
    presentModesInfo.pPresentModes = compatibleModes;
    if (options.maintenance1) {
        presentModesInfo.pNext = const_cast<void*>(swapchainInfo.pNext);
        swapchainInfo.pNext = &presentModesInfo;
    }

    VkSwapchainLatencyCreateInfoNV latencyInfo{
        VK_STRUCTURE_TYPE_SWAPCHAIN_LATENCY_CREATE_INFO_NV };
    latencyInfo.latencyModeEnable = VK_FALSE;
    if (options.lowLatency) {
        latencyInfo.pNext = const_cast<void*>(swapchainInfo.pNext);
        swapchainInfo.pNext = &latencyInfo;
    }

    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VK_CHECK(vkCreateSwapchainKHR(device, &swapchainInfo, nullptr, &swapchain));
    std::printf(">> Swapchain %ux%u created\n", extent.width, extent.height);

    if (options.applicationFse) {
        auto acquireFse = reinterpret_cast<PFN_vkAcquireFullScreenExclusiveModeEXT>(
            vkGetDeviceProcAddr(device, "vkAcquireFullScreenExclusiveModeEXT"));
        const VkResult fseResult = acquireFse ? acquireFse(device, swapchain) : VK_ERROR_UNKNOWN;
        std::printf(">> vkAcquireFullScreenExclusiveModeEXT -> %d%s\n",
            int(fseResult), fseResult == VK_SUCCESS ? " (SUCCESS)" : "");
    }

    uint32_t imageCount = 0;
    vkGetSwapchainImagesKHR(device, swapchain, &imageCount, nullptr);
    std::vector<VkImage> images(imageCount);
    vkGetSwapchainImagesKHR(device, swapchain, &imageCount, images.data());

    // -------------------------------------------------------------- pipeline
    VkAttachmentDescription attachment{};
    attachment.format = chosen.format;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    VkAttachmentReference colorReference{ 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colorReference;

    VkSubpassDependency dependency{};
    dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
    dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

    VkRenderPassCreateInfo renderPassInfo{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
    renderPassInfo.attachmentCount = 1;
    renderPassInfo.pAttachments = &attachment;
    renderPassInfo.subpassCount = 1;
    renderPassInfo.pSubpasses = &subpass;
    renderPassInfo.dependencyCount = 1;
    renderPassInfo.pDependencies = &dependency;
    VkRenderPass renderPass = VK_NULL_HANDLE;
    VK_CHECK(vkCreateRenderPass(device, &renderPassInfo, nullptr, &renderPass));

    std::vector<VkImageView> views(imageCount);
    std::vector<VkFramebuffer> framebuffers(imageCount);
    for (uint32_t i = 0; i < imageCount; i++) {
        VkImageViewCreateInfo viewInfo{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        viewInfo.image = images[i];
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = chosen.format;
        viewInfo.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        VK_CHECK(vkCreateImageView(device, &viewInfo, nullptr, &views[i]));

        VkFramebufferCreateInfo framebufferInfo{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
        framebufferInfo.renderPass = renderPass;
        framebufferInfo.attachmentCount = 1;
        framebufferInfo.pAttachments = &views[i];
        framebufferInfo.width = extent.width;
        framebufferInfo.height = extent.height;
        framebufferInfo.layers = 1;
        VK_CHECK(vkCreateFramebuffer(device, &framebufferInfo, nullptr, &framebuffers[i]));
    }

    std::string directory;
    {
        std::vector<char> buffer(1024);
        GetModuleFileNameA(nullptr, buffer.data(), DWORD(buffer.size()));
        directory.assign(buffer.data());
        directory.resize(directory.find_last_of('\\') + 1);
    }
    const std::vector<char> vertexCode = ReadFile(directory + "ramp.vert.spv");
    const std::vector<char> fragmentCode = ReadFile(directory + "ramp.frag.spv");
    if (vertexCode.empty() || fragmentCode.empty()) {
        std::printf("Could not read ramp.vert.spv / ramp.frag.spv next to the executable\n");
        return false;
    }

    auto createModule = [&](const std::vector<char>& code) {
        VkShaderModuleCreateInfo moduleInfo{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
        moduleInfo.codeSize = code.size();
        moduleInfo.pCode = reinterpret_cast<const uint32_t*>(code.data());
        VkShaderModule module = VK_NULL_HANDLE;
        vkCreateShaderModule(device, &moduleInfo, nullptr, &module);
        return module;
    };
    VkShaderModule vertexModule = createModule(vertexCode);
    VkShaderModule fragmentModule = createModule(fragmentCode);

    VkPushConstantRange pushRange{ VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PushConstants) };
    VkPipelineLayoutCreateInfo layoutInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &pushRange;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    VK_CHECK(vkCreatePipelineLayout(device, &layoutInfo, nullptr, &pipelineLayout));

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertexModule;
    stages[0].pName = "main";
    stages[1] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragmentModule;
    stages[1].pName = "main";

    VkPipelineVertexInputStateCreateInfo vertexInput{
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo inputAssembly{
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkViewport viewport{ 0.0f, 0.0f, float(extent.width), float(extent.height), 0.0f, 1.0f };
    VkRect2D scissor{ { 0, 0 }, extent };
    VkPipelineViewportStateCreateInfo viewportState{
        VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    viewportState.viewportCount = 1;
    viewportState.pViewports = &viewport;
    viewportState.scissorCount = 1;
    viewportState.pScissors = &scissor;

    VkPipelineRasterizationStateCreateInfo rasterization{
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rasterization.polygonMode = VK_POLYGON_MODE_FILL;
    rasterization.cullMode = VK_CULL_MODE_NONE;
    rasterization.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rasterization.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo multisample{
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState blendAttachment{};
    blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                     VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo colorBlend{
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    colorBlend.attachmentCount = 1;
    colorBlend.pAttachments = &blendAttachment;

    VkGraphicsPipelineCreateInfo pipelineInfo{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    pipelineInfo.stageCount = 2;
    pipelineInfo.pStages = stages;
    pipelineInfo.pVertexInputState = &vertexInput;
    pipelineInfo.pInputAssemblyState = &inputAssembly;
    pipelineInfo.pViewportState = &viewportState;
    pipelineInfo.pRasterizationState = &rasterization;
    pipelineInfo.pMultisampleState = &multisample;
    pipelineInfo.pColorBlendState = &colorBlend;
    pipelineInfo.layout = pipelineLayout;
    pipelineInfo.renderPass = renderPass;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VK_CHECK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &pipeline));

    // -------------------------------------------------------------- commands
    VkCommandPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    poolInfo.queueFamilyIndex = queueFamily;
    VkCommandPool commandPool = VK_NULL_HANDLE;
    VK_CHECK(vkCreateCommandPool(device, &poolInfo, nullptr, &commandPool));

    std::vector<VkCommandBuffer> commandBuffers(imageCount);
    VkCommandBufferAllocateInfo allocateInfo{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    allocateInfo.commandPool = commandPool;
    allocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocateInfo.commandBufferCount = imageCount;
    VK_CHECK(vkAllocateCommandBuffers(device, &allocateInfo, commandBuffers.data()));

    PushConstants push{ { float(extent.width), float(extent.height) }, options.shaderMode };
    const VkClearValue clearValue{};   // 0 nits / black in every color space here

    for (uint32_t i = 0; i < imageCount; i++) {
        VkCommandBufferBeginInfo beginInfo{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        VK_CHECK(vkBeginCommandBuffer(commandBuffers[i], &beginInfo));
        VkRenderPassBeginInfo passBegin{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
        passBegin.renderPass = renderPass;
        passBegin.framebuffer = framebuffers[i];
        passBegin.renderArea = scissor;
        passBegin.clearValueCount = 1;
        passBegin.pClearValues = &clearValue;
        vkCmdBeginRenderPass(commandBuffers[i], &passBegin, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(commandBuffers[i], VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        vkCmdPushConstants(commandBuffers[i], pipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT,
            0, sizeof(push), &push);
        vkCmdDraw(commandBuffers[i], 3, 1, 0, 0);
        vkCmdEndRenderPass(commandBuffers[i]);
        VK_CHECK(vkEndCommandBuffer(commandBuffers[i]));
    }

    VkSemaphoreCreateInfo semaphoreInfo{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    VkFenceCreateInfo fenceInfo{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    std::vector<VkSemaphore> acquireSemaphores(imageCount), releaseSemaphores(imageCount);
    std::vector<VkFence> fences(imageCount);
    for (uint32_t i = 0; i < imageCount; i++) {
        VK_CHECK(vkCreateSemaphore(device, &semaphoreInfo, nullptr, &acquireSemaphores[i]));
        VK_CHECK(vkCreateSemaphore(device, &semaphoreInfo, nullptr, &releaseSemaphores[i]));
        VK_CHECK(vkCreateFence(device, &fenceInfo, nullptr, &fences[i]));
    }

    if (options.hideWindowUntilSwapchain) {
        ShowWindow(window, SW_SHOW);
        UpdateWindow(window);
        SetForegroundWindow(window);
    }

    std::printf(">> Rendering. Escape or close the window to quit.\n");
    std::fflush(stdout);

    uint32_t frame = 0;
    while (!g_quit) {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (g_quit)
            break;

        const uint32_t slot = frame % imageCount;
        vkWaitForFences(device, 1, &fences[slot], VK_TRUE, UINT64_MAX);

        uint32_t imageIndex = 0;
        const VkResult acquireResult = vkAcquireNextImageKHR(device, swapchain, UINT64_MAX,
            acquireSemaphores[slot], VK_NULL_HANDLE, &imageIndex);
        if (acquireResult == VK_ERROR_OUT_OF_DATE_KHR || acquireResult == VK_SUBOPTIMAL_KHR) {
            std::printf("acquire returned %d\n", int(acquireResult));
            continue;
        }
        vkResetFences(device, 1, &fences[slot]);

        const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo submitInfo{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
        submitInfo.waitSemaphoreCount = 1;
        submitInfo.pWaitSemaphores = &acquireSemaphores[slot];
        submitInfo.pWaitDstStageMask = &waitStage;
        submitInfo.commandBufferCount = 1;
        submitInfo.pCommandBuffers = &commandBuffers[imageIndex];
        submitInfo.signalSemaphoreCount = 1;
        submitInfo.pSignalSemaphores = &releaseSemaphores[slot];
        vkQueueSubmit(queue, 1, &submitInfo, fences[slot]);

        VkPresentInfoKHR presentInfo{ VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
        presentInfo.waitSemaphoreCount = 1;
        presentInfo.pWaitSemaphores = &releaseSemaphores[slot];
        presentInfo.swapchainCount = 1;
        presentInfo.pSwapchains = &swapchain;
        presentInfo.pImageIndices = &imageIndex;
        vkQueuePresentKHR(queue, &presentInfo);
        frame++;
    }

    vkDeviceWaitIdle(device);
    return true;
}

} // namespace

int main(int argc, char** argv)
{
    Options options;
    for (int i = 1; i < argc; i++) {
        const std::string argument = argv[i];
        if (argument == "--colorspace" && i + 1 < argc) {
            const std::string value = argv[++i];
            if (value == "hdr10") {
                options.colorSpace = VK_COLOR_SPACE_HDR10_ST2084_EXT;
                options.shaderMode = 1;
            } else {
                options.colorSpace = VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT;
                options.shaderMode = 0;
            }
        } else if (argument == "--fullscreen") {
            options.fullscreen = true;
        } else if (argument == "--fse") {
            options.applicationFse = true;
            options.fullscreen = true;
        } else if (argument == "--transfer-dst") {
            options.transferDst = true;
        } else if (argument == "--maintenance1") {
            options.maintenance1 = true;
        } else if (argument == "--lowlatency") {
            options.lowLatency = true;
        } else if (argument == "--fse-disallowed") {
            options.chainFseDisallowed = true;
        } else if (argument == "--engine-dxvk") {
            options.engineDxvk = true;
        } else if (argument == "--engine-name") {
            options.engineNameOnly = true;
        } else if (argument == "--engine" && i + 1 < argc) {
            options.engineName = argv[++i];
        } else if (argument == "--api13") {
            options.api13 = true;
        } else if (argument == "--surface-maint1") {
            options.surfaceMaintenance1 = true;
        } else if (argument == "--late-show") {
            options.hideWindowUntilSwapchain = true;
        } else if (argument == "--dxvk-instance") {
            options.engineDxvk = true;
            options.surfaceMaintenance1 = true;
        } else if (argument == "--dxvk-like") {
            options.transferDst = true;
            options.maintenance1 = true;
            options.lowLatency = true;
        }
    }
    std::printf("=== native Vulkan HDR output test ===\n");
    std::printf("Requested color space : %s\n", ColorSpaceName(options.colorSpace));
    std::printf("Window                : %s\n",
        options.fullscreen ? "borderless covering output" : "ordinary decorated window");
    std::printf("Application FSE       : %s\n", options.applicationFse ? "yes" : "no");
    std::printf("DXVK-like extras      : transferDst=%d maintenance1=%d lowLatency=%d fseDisallowed=%d\n",
        int(options.transferDst), int(options.maintenance1),
        int(options.lowLatency), int(options.chainFseDisallowed));
    return Run(options) ? 0 : 1;
}
