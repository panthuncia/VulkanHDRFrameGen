#include "HdrPresentLayer.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

extern "C" PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance, const char*);
extern "C" PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice, const char*);

namespace {
struct ImageSlot {
	VkImage hdrImage = VK_NULL_HANDLE;
	VkDeviceMemory hdrMemory = VK_NULL_HANDLE;
	VkImageView hdrView = VK_NULL_HANDLE;
	VkImageView outputView = VK_NULL_HANDLE;
	VkFramebuffer framebuffer = VK_NULL_HANDLE;
	VkDescriptorSet descriptor = VK_NULL_HANDLE;
	VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
	VkSemaphore conversionDone = VK_NULL_HANDLE;
};

struct VirtualSwapchain {
	VkSwapchainKHR real = VK_NULL_HANDLE;
	VkExtent2D extent{};
	VkFormat inputFormat = VK_FORMAT_UNDEFINED;
	VkFormat outputFormat = VK_FORMAT_UNDEFINED;
	std::vector<VkImage> outputImages;
	std::vector<ImageSlot> slots;
	uint64_t presents = 0;
};

PFN_vkGetInstanceProcAddr nextGipa = nullptr;
PFN_vkGetDeviceProcAddr nextGdpa = nullptr;
VkInstance instance = VK_NULL_HANDLE;
VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
VkDevice device = VK_NULL_HANDLE;
uint32_t graphicsQueueFamily = 0;
VkPhysicalDeviceMemoryProperties memoryProperties{};
PFN_vkSetDeviceLoaderData setDeviceLoaderData = nullptr;

PFN_vkDestroyDevice fpDestroyDevice = nullptr;
PFN_vkCreateSwapchainKHR fpCreateSwapchain = nullptr;
PFN_vkDestroySwapchainKHR fpDestroySwapchain = nullptr;
PFN_vkGetSwapchainImagesKHR fpGetSwapchainImages = nullptr;
PFN_vkAcquireNextImageKHR fpAcquireNextImage = nullptr;
PFN_vkAcquireNextImage2KHR fpAcquireNextImage2 = nullptr;
PFN_vkQueuePresentKHR fpQueuePresent = nullptr;
PFN_vkQueueSubmit fpQueueSubmit = nullptr;
PFN_vkDeviceWaitIdle fpDeviceWaitIdle = nullptr;
PFN_vkCreateImage fpCreateImage = nullptr;
PFN_vkDestroyImage fpDestroyImage = nullptr;
PFN_vkGetImageMemoryRequirements fpGetImageMemoryRequirements = nullptr;
PFN_vkAllocateMemory fpAllocateMemory = nullptr;
PFN_vkFreeMemory fpFreeMemory = nullptr;
PFN_vkBindImageMemory fpBindImageMemory = nullptr;
PFN_vkCreateImageView fpCreateImageView = nullptr;
PFN_vkDestroyImageView fpDestroyImageView = nullptr;
PFN_vkCreateRenderPass fpCreateRenderPass = nullptr;
PFN_vkDestroyRenderPass fpDestroyRenderPass = nullptr;
PFN_vkCreateFramebuffer fpCreateFramebuffer = nullptr;
PFN_vkDestroyFramebuffer fpDestroyFramebuffer = nullptr;
PFN_vkCreateShaderModule fpCreateShaderModule = nullptr;
PFN_vkDestroyShaderModule fpDestroyShaderModule = nullptr;
PFN_vkCreateDescriptorSetLayout fpCreateDescriptorSetLayout = nullptr;
PFN_vkDestroyDescriptorSetLayout fpDestroyDescriptorSetLayout = nullptr;
PFN_vkCreatePipelineLayout fpCreatePipelineLayout = nullptr;
PFN_vkDestroyPipelineLayout fpDestroyPipelineLayout = nullptr;
PFN_vkCreateGraphicsPipelines fpCreateGraphicsPipelines = nullptr;
PFN_vkDestroyPipeline fpDestroyPipeline = nullptr;
PFN_vkCreateSampler fpCreateSampler = nullptr;
PFN_vkDestroySampler fpDestroySampler = nullptr;
PFN_vkCreateDescriptorPool fpCreateDescriptorPool = nullptr;
PFN_vkDestroyDescriptorPool fpDestroyDescriptorPool = nullptr;
PFN_vkAllocateDescriptorSets fpAllocateDescriptorSets = nullptr;
PFN_vkUpdateDescriptorSets fpUpdateDescriptorSets = nullptr;
PFN_vkCreateCommandPool fpCreateCommandPool = nullptr;
PFN_vkDestroyCommandPool fpDestroyCommandPool = nullptr;
PFN_vkAllocateCommandBuffers fpAllocateCommandBuffers = nullptr;
PFN_vkBeginCommandBuffer fpBeginCommandBuffer = nullptr;
PFN_vkEndCommandBuffer fpEndCommandBuffer = nullptr;
PFN_vkCmdPipelineBarrier fpCmdPipelineBarrier = nullptr;
PFN_vkCmdBeginRenderPass fpCmdBeginRenderPass = nullptr;
PFN_vkCmdEndRenderPass fpCmdEndRenderPass = nullptr;
PFN_vkCmdBindPipeline fpCmdBindPipeline = nullptr;
PFN_vkCmdBindDescriptorSets fpCmdBindDescriptorSets = nullptr;
PFN_vkCmdDraw fpCmdDraw = nullptr;
PFN_vkCreateSemaphore fpCreateSemaphore = nullptr;
PFN_vkDestroySemaphore fpDestroySemaphore = nullptr;
PFN_vkSetPrivateData fpSetPrivateData = nullptr;
PFN_vkGetPrivateData fpGetPrivateData = nullptr;
PFN_vkSetLatencySleepModeNV fpSetLatencySleepModeNV = nullptr;
PFN_vkLatencySleepNV fpLatencySleepNV = nullptr;
PFN_vkSetLatencyMarkerNV fpSetLatencyMarkerNV = nullptr;
PFN_vkGetLatencyTimingsNV fpGetLatencyTimingsNV = nullptr;

VkRenderPass renderPass = VK_NULL_HANDLE;
VkDescriptorSetLayout descriptorLayout = VK_NULL_HANDLE;
VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
VkPipeline pipeline = VK_NULL_HANDLE;
VkSampler sampler = VK_NULL_HANDLE;
VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
VkCommandPool commandPool = VK_NULL_HANDLE;
std::unordered_map<VkSwapchainKHR, VirtualSwapchain*> swapchains;
std::unordered_map<VkPrivateDataSlot, uint64_t> virtualSwapchainPrivateData;
std::mutex mutex;

VkSwapchainKHR RealSwapchain(VkSwapchainKHR swapchain)
{
	std::lock_guard lock(mutex);
	if (auto it = swapchains.find(swapchain); it != swapchains.end())
		return it->second->real;
	return swapchain;
}

std::filesystem::path ModuleDirectory()
{
	wchar_t path[MAX_PATH]{};
	HMODULE module = nullptr;
	GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
		GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
		reinterpret_cast<LPCWSTR>(&ModuleDirectory), &module);
	GetModuleFileNameW(module, path, MAX_PATH);
	return std::filesystem::path(path).parent_path();
}

void Log(const std::string& message)
{
	static std::mutex logMutex;
	std::lock_guard lock(logMutex);
	const std::string line = "[HDR10->scRGB layer] " + message + "\n";
	OutputDebugStringA(line.c_str());
	std::ofstream file(ModuleDirectory() / "VulkanHDRPresentLayer.log", std::ios::app);
	file << line;
}

template <typename T>
void LoadDevice(T& target, const char* name)
{
	target = reinterpret_cast<T>(nextGdpa(device, name));
}

uint32_t FindMemoryType(uint32_t bits)
{
	for (uint32_t i = 0; i < memoryProperties.memoryTypeCount; ++i)
		if ((bits & (1u << i)) &&
			(memoryProperties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
			return i;
	return UINT32_MAX;
}

std::vector<uint32_t> ReadSpirv(const wchar_t* name)
{
	std::ifstream file(ModuleDirectory() / name, std::ios::binary | std::ios::ate);
	if (!file)
		return {};
	const auto size = static_cast<size_t>(file.tellg());
	std::vector<uint32_t> code((size + 3) / 4);
	file.seekg(0);
	file.read(reinterpret_cast<char*>(code.data()), size);
	return code;
}

VkResult CreateSharedPipeline(VkFormat outputFormat, uint32_t)
{
	if (pipeline)
		return VK_SUCCESS;
	VkAttachmentDescription attachment{};
	attachment.format = outputFormat;
	attachment.samples = VK_SAMPLE_COUNT_1_BIT;
	attachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	attachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	VkAttachmentReference color{ 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
	VkSubpassDescription subpass{};
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1;
	subpass.pColorAttachments = &color;
	VkRenderPassCreateInfo rp{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
	rp.attachmentCount = 1; rp.pAttachments = &attachment;
	rp.subpassCount = 1; rp.pSubpasses = &subpass;
	if (auto r = fpCreateRenderPass(device, &rp, nullptr, &renderPass); r != VK_SUCCESS) return r;

	VkDescriptorSetLayoutBinding binding{};
	binding.binding = 0;
	binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	binding.descriptorCount = 1;
	binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	VkDescriptorSetLayoutCreateInfo dl{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
	dl.bindingCount = 1; dl.pBindings = &binding;
	if (auto r = fpCreateDescriptorSetLayout(device, &dl, nullptr, &descriptorLayout); r != VK_SUCCESS) return r;
	VkPipelineLayoutCreateInfo pl{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	pl.setLayoutCount = 1; pl.pSetLayouts = &descriptorLayout;
	if (auto r = fpCreatePipelineLayout(device, &pl, nullptr, &pipelineLayout); r != VK_SUCCESS) return r;

	auto vert = ReadSpirv(L"fullscreen.vert.spv");
	auto frag = ReadSpirv(L"hdr10_to_scrgb.frag.spv");
	if (vert.empty() || frag.empty()) return VK_ERROR_INITIALIZATION_FAILED;
	auto makeShader = [](const std::vector<uint32_t>& code, VkShaderModule* module) {
		VkShaderModuleCreateInfo ci{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
		ci.codeSize = code.size() * sizeof(uint32_t); ci.pCode = code.data();
		return fpCreateShaderModule(device, &ci, nullptr, module);
	};
	VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
	if (makeShader(vert, &vs) != VK_SUCCESS || makeShader(frag, &fs) != VK_SUCCESS)
		return VK_ERROR_INITIALIZATION_FAILED;
	VkPipelineShaderStageCreateInfo stages[2]{};
	stages[0] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
		VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr };
	stages[1] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
		VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr };
	VkPipelineVertexInputStateCreateInfo vi{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
	VkPipelineInputAssemblyStateCreateInfo ia{ VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
	ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	VkPipelineViewportStateCreateInfo vp{ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
	vp.viewportCount = 1; vp.scissorCount = 1;
	VkPipelineRasterizationStateCreateInfo rs{ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
	rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.lineWidth = 1.0f;
	VkPipelineMultisampleStateCreateInfo ms{ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
	ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
	VkPipelineColorBlendAttachmentState blend{}; blend.colorWriteMask = 0xf;
	VkPipelineColorBlendStateCreateInfo cb{ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
	cb.attachmentCount = 1; cb.pAttachments = &blend;
	VkDynamicState dynamics[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
	VkPipelineDynamicStateCreateInfo dy{ VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
	dy.dynamicStateCount = 2; dy.pDynamicStates = dynamics;
	VkGraphicsPipelineCreateInfo gp{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
	gp.stageCount = 2; gp.pStages = stages; gp.pVertexInputState = &vi;
	gp.pInputAssemblyState = &ia; gp.pViewportState = &vp; gp.pRasterizationState = &rs;
	gp.pMultisampleState = &ms; gp.pColorBlendState = &cb; gp.pDynamicState = &dy;
	gp.layout = pipelineLayout; gp.renderPass = renderPass;
	const VkResult result = fpCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &gp, nullptr, &pipeline);
	fpDestroyShaderModule(device, vs, nullptr); fpDestroyShaderModule(device, fs, nullptr);
	if (result != VK_SUCCESS) return result;
	VkSamplerCreateInfo si{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
	si.magFilter = VK_FILTER_NEAREST; si.minFilter = VK_FILTER_NEAREST;
	si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	si.maxLod = 1.0f;
	if (auto r = fpCreateSampler(device, &si, nullptr, &sampler); r != VK_SUCCESS) return r;
	constexpr uint32_t descriptorCapacity = 64;
	VkDescriptorPoolSize ps{ VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, descriptorCapacity };
	VkDescriptorPoolCreateInfo dp{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
	dp.maxSets = descriptorCapacity; dp.poolSizeCount = 1; dp.pPoolSizes = &ps;
	if (auto r = fpCreateDescriptorPool(device, &dp, nullptr, &descriptorPool); r != VK_SUCCESS) return r;
	VkCommandPoolCreateInfo cp{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
	cp.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; cp.queueFamilyIndex = graphicsQueueFamily;
	return fpCreateCommandPool(device, &cp, nullptr, &commandPool);
}

void DestroyVirtual(VirtualSwapchain* chain)
{
	if (!chain) return;
	Log("DestroyVirtual: per-image resources");
	for (auto& slot : chain->slots) {
		if (slot.conversionDone) fpDestroySemaphore(device, slot.conversionDone, nullptr);
		if (slot.framebuffer) fpDestroyFramebuffer(device, slot.framebuffer, nullptr);
		if (slot.outputView) fpDestroyImageView(device, slot.outputView, nullptr);
		if (slot.hdrView) fpDestroyImageView(device, slot.hdrView, nullptr);
		if (slot.hdrImage) fpDestroyImage(device, slot.hdrImage, nullptr);
		if (slot.hdrMemory) fpFreeMemory(device, slot.hdrMemory, nullptr);
	}
	if (chain->real) fpDestroySwapchain(device, chain->real, nullptr);
	Log("DestroyVirtual: real swapchain destroyed");
	delete chain;
}

VkResult CreateSlotResources(VirtualSwapchain& chain)
{
	const uint32_t count = static_cast<uint32_t>(chain.outputImages.size());
	chain.slots.resize(count);
	std::vector<VkDescriptorSetLayout> layouts(count, descriptorLayout);
	VkDescriptorSetAllocateInfo ds{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
	ds.descriptorPool = descriptorPool; ds.descriptorSetCount = count; ds.pSetLayouts = layouts.data();
	std::vector<VkDescriptorSet> sets(count);
	if (auto r = fpAllocateDescriptorSets(device, &ds, sets.data()); r != VK_SUCCESS) return r;
	VkCommandBufferAllocateInfo ca{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
	ca.commandPool = commandPool; ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ca.commandBufferCount = count;
	std::vector<VkCommandBuffer> commands(count);
	if (auto r = fpAllocateCommandBuffers(device, &ca, commands.data()); r != VK_SUCCESS) return r;
	if (setDeviceLoaderData)
		for (VkCommandBuffer command : commands)
			if (auto r = setDeviceLoaderData(device, command); r != VK_SUCCESS) return r;
	for (uint32_t i = 0; i < count; ++i) {
		auto& slot = chain.slots[i]; slot.descriptor = sets[i]; slot.commandBuffer = commands[i];
		VkImageCreateInfo image{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
		image.imageType = VK_IMAGE_TYPE_2D; image.format = chain.inputFormat;
		image.extent = { chain.extent.width, chain.extent.height, 1 };
		image.mipLevels = 1; image.arrayLayers = 1; image.samples = VK_SAMPLE_COUNT_1_BIT;
		image.tiling = VK_IMAGE_TILING_OPTIMAL;
		image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
			VK_IMAGE_USAGE_TRANSFER_DST_BIT; image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		if (auto r = fpCreateImage(device, &image, nullptr, &slot.hdrImage); r != VK_SUCCESS) return r;
		VkMemoryRequirements req{}; fpGetImageMemoryRequirements(device, slot.hdrImage, &req);
		const uint32_t type = FindMemoryType(req.memoryTypeBits); if (type == UINT32_MAX) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
		VkMemoryAllocateInfo ma{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO }; ma.allocationSize = req.size; ma.memoryTypeIndex = type;
		if (auto r = fpAllocateMemory(device, &ma, nullptr, &slot.hdrMemory); r != VK_SUCCESS) return r;
		if (auto r = fpBindImageMemory(device, slot.hdrImage, slot.hdrMemory, 0); r != VK_SUCCESS) return r;
		auto makeView = [&](VkImage target, VkFormat format, VkImageView* view) {
			VkImageViewCreateInfo v{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO }; v.image = target;
			v.viewType = VK_IMAGE_VIEW_TYPE_2D; v.format = format;
			v.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; v.subresourceRange.levelCount = 1; v.subresourceRange.layerCount = 1;
			return fpCreateImageView(device, &v, nullptr, view);
		};
		if (makeView(slot.hdrImage, chain.inputFormat, &slot.hdrView) != VK_SUCCESS ||
			makeView(chain.outputImages[i], chain.outputFormat, &slot.outputView) != VK_SUCCESS) return VK_ERROR_INITIALIZATION_FAILED;
		VkFramebufferCreateInfo fb{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO }; fb.renderPass = renderPass;
		fb.attachmentCount = 1; fb.pAttachments = &slot.outputView; fb.width = chain.extent.width; fb.height = chain.extent.height; fb.layers = 1;
		if (auto r = fpCreateFramebuffer(device, &fb, nullptr, &slot.framebuffer); r != VK_SUCCESS) return r;
		VkSemaphoreCreateInfo sem{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
		if (auto r = fpCreateSemaphore(device, &sem, nullptr, &slot.conversionDone); r != VK_SUCCESS) return r;
		VkDescriptorImageInfo di{ sampler, slot.hdrView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
		VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET }; write.dstSet = slot.descriptor;
		write.descriptorCount = 1; write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; write.pImageInfo = &di;
		fpUpdateDescriptorSets(device, 1, &write, 0, nullptr);

		VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
		begin.flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
		if (fpBeginCommandBuffer(slot.commandBuffer, &begin) != VK_SUCCESS) return VK_ERROR_INITIALIZATION_FAILED;
		VkImageMemoryBarrier toRead{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
		toRead.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT; toRead.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		toRead.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR; toRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		toRead.srcQueueFamilyIndex = toRead.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		toRead.image = slot.hdrImage; toRead.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		toRead.subresourceRange.levelCount = 1; toRead.subresourceRange.layerCount = 1;
		fpCmdPipelineBarrier(slot.commandBuffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
			VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &toRead);
		VkRenderPassBeginInfo rpb{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO }; rpb.renderPass = renderPass;
		rpb.framebuffer = slot.framebuffer; rpb.renderArea.extent = chain.extent;
		fpCmdBeginRenderPass(slot.commandBuffer, &rpb, VK_SUBPASS_CONTENTS_INLINE);
		VkViewport viewport{ 0, 0, static_cast<float>(chain.extent.width), static_cast<float>(chain.extent.height), 0, 1 };
		VkRect2D scissor{ {}, chain.extent };
		auto fpSetViewport = reinterpret_cast<PFN_vkCmdSetViewport>(nextGdpa(device, "vkCmdSetViewport"));
		auto fpSetScissor = reinterpret_cast<PFN_vkCmdSetScissor>(nextGdpa(device, "vkCmdSetScissor"));
		fpSetViewport(slot.commandBuffer, 0, 1, &viewport); fpSetScissor(slot.commandBuffer, 0, 1, &scissor);
		fpCmdBindPipeline(slot.commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
		fpCmdBindDescriptorSets(slot.commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0, 1, &slot.descriptor, 0, nullptr);
		fpCmdDraw(slot.commandBuffer, 3, 1, 0, 0); fpCmdEndRenderPass(slot.commandBuffer);
		VkImageMemoryBarrier toPresent = toRead; toPresent.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
		toPresent.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT; toPresent.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		toPresent.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
		fpCmdPipelineBarrier(slot.commandBuffer, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
			VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &toPresent);
		if (fpEndCommandBuffer(slot.commandBuffer) != VK_SUCCESS) return VK_ERROR_INITIALIZATION_FAILED;
	}
	return VK_SUCCESS;
}

VkResult VKAPI_CALL LayerCreateSwapchainKHR(VkDevice targetDevice, const VkSwapchainCreateInfoKHR* info,
	const VkAllocationCallbacks*, VkSwapchainKHR* out)
{
	Log("vkCreateSwapchainKHR entry: device=" + std::to_string(reinterpret_cast<uintptr_t>(targetDevice)) +
		", globalDevice=" + std::to_string(reinterpret_cast<uintptr_t>(device)) +
		", next=" + std::to_string(reinterpret_cast<uintptr_t>(fpCreateSwapchain)) +
		", format=" + std::to_string(info ? info->imageFormat : 0) +
		", colorSpace=" + std::to_string(info ? info->imageColorSpace : 0));
	if (!info || info->imageColorSpace != VK_COLOR_SPACE_HDR10_ST2084_EXT)
		return fpCreateSwapchain(device, info, nullptr, out);
	auto chain = new VirtualSwapchain;
	chain->extent = info->imageExtent; chain->inputFormat = info->imageFormat;
	chain->outputFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
	VkSwapchainCreateInfoKHR real = *info;
	real.imageFormat = chain->outputFormat;
	real.imageColorSpace = VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT;
	real.imageUsage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	if (info->oldSwapchain) {
		std::lock_guard lock(mutex);
		if (auto it = swapchains.find(info->oldSwapchain); it != swapchains.end()) real.oldSwapchain = it->second->real;
	}
	VkResult result = fpCreateSwapchain(device, &real, nullptr, &chain->real);
	Log("driver scRGB swapchain create returned " + std::to_string(result));
	if (result != VK_SUCCESS) { delete chain; return result; }
	uint32_t count = 0;
	result = fpGetSwapchainImages(device, chain->real, &count, nullptr);
	Log("driver scRGB image count query returned " + std::to_string(result) + ", count=" + std::to_string(count));
	if (result != VK_SUCCESS) { DestroyVirtual(chain); return result; }
	chain->outputImages.resize(count);
	result = fpGetSwapchainImages(device, chain->real, &count, chain->outputImages.data());
	Log("driver scRGB image fetch returned " + std::to_string(result));
	if (result == VK_SUCCESS) {
		result = CreateSharedPipeline(chain->outputFormat, count);
		Log("conversion pipeline creation returned " + std::to_string(result));
	}
	if (result == VK_SUCCESS) {
		result = CreateSlotResources(*chain);
		Log("virtual HDR10 image creation returned " + std::to_string(result));
	}
	if (result != VK_SUCCESS) {
		DestroyVirtual(chain); return result;
	}
	*out = reinterpret_cast<VkSwapchainKHR>(chain);
	{
		std::lock_guard lock(mutex); swapchains[*out] = chain;
	}
	Log("created HDR10 virtual swapchain over FP16/scRGB WSI: " + std::to_string(chain->extent.width) + "x" + std::to_string(chain->extent.height) + ", images=" + std::to_string(count));
	return VK_SUCCESS;
}

void VKAPI_CALL LayerDestroySwapchainKHR(VkDevice, VkSwapchainKHR swapchain, const VkAllocationCallbacks*)
{
	Log("vkDestroySwapchainKHR entry");
	{
		std::lock_guard lock(mutex);
		if (swapchains.contains(swapchain)) {
			// Streamline owns asynchronous present workers. Its destroy hook can
			// return before every internal use of the downstream swapchain has
			// stopped, so retain the virtual and real objects until device teardown.
			Log("deferred virtual swapchain destruction until vkDestroyDevice");
			return;
		}
	}
	fpDestroySwapchain(device, swapchain, nullptr);
	Log("forwarded non-virtual swapchain destruction");
}

VkResult VKAPI_CALL LayerGetSwapchainImagesKHR(VkDevice, VkSwapchainKHR swapchain, uint32_t* count, VkImage* images)
{
	std::lock_guard lock(mutex); auto it = swapchains.find(swapchain);
	if (it == swapchains.end()) return fpGetSwapchainImages(device, swapchain, count, images);
	const uint32_t available = static_cast<uint32_t>(it->second->slots.size());
	if (!images) { *count = available; return VK_SUCCESS; }
	const uint32_t written = std::min(*count, available);
	for (uint32_t i = 0; i < written; ++i) images[i] = it->second->slots[i].hdrImage;
	*count = written; return written < available ? VK_INCOMPLETE : VK_SUCCESS;
}

VkResult VKAPI_CALL LayerAcquireNextImageKHR(VkDevice, VkSwapchainKHR swapchain, uint64_t timeout,
	VkSemaphore semaphore, VkFence fence, uint32_t* index)
{
	std::lock_guard lock(mutex); auto it = swapchains.find(swapchain);
	return fpAcquireNextImage(device, it == swapchains.end() ? swapchain : it->second->real,
		timeout, semaphore, fence, index);
}

VkResult VKAPI_CALL LayerAcquireNextImage2KHR(VkDevice, const VkAcquireNextImageInfoKHR* info, uint32_t* index)
{
	VkAcquireNextImageInfoKHR real = *info;
	{
		std::lock_guard lock(mutex); auto it = swapchains.find(info->swapchain);
		if (it != swapchains.end()) real.swapchain = it->second->real;
	}
	return fpAcquireNextImage2(device, &real, index);
}

VkResult VKAPI_CALL LayerQueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* info)
{
	if (!info || info->swapchainCount != 1) return fpQueuePresent(queue, info);
	VirtualSwapchain* chain = nullptr;
	{
		std::lock_guard lock(mutex); auto it = swapchains.find(info->pSwapchains[0]);
		if (it != swapchains.end()) chain = it->second;
	}
	if (!chain) return fpQueuePresent(queue, info);
	const uint32_t index = info->pImageIndices[0];
	if (index >= chain->slots.size()) return VK_ERROR_OUT_OF_DATE_KHR;
	auto& slot = chain->slots[index];
	std::vector<VkPipelineStageFlags> stages(info->waitSemaphoreCount, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
	VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
	submit.waitSemaphoreCount = info->waitSemaphoreCount; submit.pWaitSemaphores = info->pWaitSemaphores;
	submit.pWaitDstStageMask = stages.data(); submit.commandBufferCount = 1; submit.pCommandBuffers = &slot.commandBuffer;
	submit.signalSemaphoreCount = 1; submit.pSignalSemaphores = &slot.conversionDone;
	VkResult result = fpQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE);
	if (result != VK_SUCCESS) return result;
	VkSwapchainKHR real = chain->real;
	VkPresentInfoKHR present{ VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
	present.pNext = info->pNext; present.waitSemaphoreCount = 1; present.pWaitSemaphores = &slot.conversionDone;
	present.swapchainCount = 1; present.pSwapchains = &real; present.pImageIndices = &index; present.pResults = info->pResults;
	result = fpQueuePresent(queue, &present);
	++chain->presents;
	if (chain->presents <= 8 || chain->presents % 120 == 0)
		Log("converted/presented frame " + std::to_string(chain->presents) + ", image=" + std::to_string(index) + ", result=" + std::to_string(result));
	return result;
}

VkResult VKAPI_CALL LayerSetPrivateData(VkDevice target, VkObjectType type, uint64_t object,
	VkPrivateDataSlot slot, uint64_t data)
{
	if (type == VK_OBJECT_TYPE_SWAPCHAIN_KHR) {
		std::lock_guard lock(mutex);
		if (swapchains.contains(reinterpret_cast<VkSwapchainKHR>(object))) {
			virtualSwapchainPrivateData[slot] = data;
			return VK_SUCCESS;
		}
	}
	return fpSetPrivateData(target, type, object, slot, data);
}

void VKAPI_CALL LayerGetPrivateData(VkDevice target, VkObjectType type, uint64_t object,
	VkPrivateDataSlot slot, uint64_t* data)
{
	if (type == VK_OBJECT_TYPE_SWAPCHAIN_KHR) {
		std::lock_guard lock(mutex);
		if (swapchains.contains(reinterpret_cast<VkSwapchainKHR>(object))) {
			*data = virtualSwapchainPrivateData[slot];
			return;
		}
	}
	fpGetPrivateData(target, type, object, slot, data);
}

VkResult VKAPI_CALL LayerSetLatencySleepModeNV(VkDevice target, VkSwapchainKHR swapchain,
	const VkLatencySleepModeInfoNV* info)
{
	Log("vkSetLatencySleepModeNV");
	return fpSetLatencySleepModeNV(target, RealSwapchain(swapchain), info);
}

VkResult VKAPI_CALL LayerLatencySleepNV(VkDevice target, VkSwapchainKHR swapchain,
	const VkLatencySleepInfoNV* info)
{
	return fpLatencySleepNV(target, RealSwapchain(swapchain), info);
}

void VKAPI_CALL LayerSetLatencyMarkerNV(VkDevice target, VkSwapchainKHR swapchain,
	const VkSetLatencyMarkerInfoNV* info)
{
	fpSetLatencyMarkerNV(target, RealSwapchain(swapchain), info);
}

void VKAPI_CALL LayerGetLatencyTimingsNV(VkDevice target, VkSwapchainKHR swapchain,
	VkGetLatencyMarkerInfoNV* info)
{
	fpGetLatencyTimingsNV(target, RealSwapchain(swapchain), info);
}

void DestroyShared()
{
	if (!device) return;
	Log("DestroyShared: waiting for device idle");
	fpDeviceWaitIdle(device);
	Log("DestroyShared: destroying retained swapchains");
	for (auto& [_, chain] : swapchains) DestroyVirtual(chain);
	swapchains.clear();
	Log("DestroyShared: destroying shared conversion resources");
	if (commandPool) fpDestroyCommandPool(device, commandPool, nullptr);
	if (descriptorPool) fpDestroyDescriptorPool(device, descriptorPool, nullptr);
	if (sampler) fpDestroySampler(device, sampler, nullptr);
	if (pipeline) fpDestroyPipeline(device, pipeline, nullptr);
	if (pipelineLayout) fpDestroyPipelineLayout(device, pipelineLayout, nullptr);
	if (descriptorLayout) fpDestroyDescriptorSetLayout(device, descriptorLayout, nullptr);
	if (renderPass) fpDestroyRenderPass(device, renderPass, nullptr);
	Log("DestroyShared: complete");
}

void VKAPI_CALL LayerDestroyDevice(VkDevice target, const VkAllocationCallbacks* allocator)
{
	Log("vkDestroyDevice entry");
	DestroyShared();
	Log("vkDestroyDevice forwarding");
	fpDestroyDevice(target, allocator); device = VK_NULL_HANDLE;
}

VkResult VKAPI_CALL LayerCreateInstance(const VkInstanceCreateInfo* info,
	const VkAllocationCallbacks* allocator, VkInstance* out)
{
	auto chain = reinterpret_cast<VkLayerInstanceCreateInfo*>(const_cast<void*>(info->pNext));
	while (chain && !(chain->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO && chain->function == VK_LAYER_LINK_INFO))
		chain = reinterpret_cast<VkLayerInstanceCreateInfo*>(const_cast<void*>(chain->pNext));
	if (!chain) return VK_ERROR_INITIALIZATION_FAILED;
	auto link = chain->u.pLayerInfo; nextGipa = link->pfnNextGetInstanceProcAddr;
	chain->u.pLayerInfo = link->pNext;
	auto create = reinterpret_cast<PFN_vkCreateInstance>(nextGipa(nullptr, "vkCreateInstance"));
	const VkResult result = create(info, allocator, out);
	if (result == VK_SUCCESS) instance = *out;
	return result;
}

VkResult VKAPI_CALL LayerCreateDevice(VkPhysicalDevice gpu, const VkDeviceCreateInfo* info,
	const VkAllocationCallbacks* allocator, VkDevice* out)
{
	auto chain = reinterpret_cast<VkLayerDeviceCreateInfo*>(const_cast<void*>(info->pNext));
	for (auto data = chain; data; data = reinterpret_cast<VkLayerDeviceCreateInfo*>(const_cast<void*>(data->pNext)))
		if (data->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO && data->function == VK_LOADER_DATA_CALLBACK)
			setDeviceLoaderData = data->u.pfnSetDeviceLoaderData;
	while (chain && !(chain->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO && chain->function == VK_LAYER_LINK_INFO))
		chain = reinterpret_cast<VkLayerDeviceCreateInfo*>(const_cast<void*>(chain->pNext));
	if (!chain) return VK_ERROR_INITIALIZATION_FAILED;
	auto link = chain->u.pLayerInfo; nextGipa = link->pfnNextGetInstanceProcAddr; nextGdpa = link->pfnNextGetDeviceProcAddr;
	chain->u.pLayerInfo = link->pNext;
	auto create = reinterpret_cast<PFN_vkCreateDevice>(nextGipa(instance, "vkCreateDevice"));
	const VkResult result = create(gpu, info, allocator, out); if (result != VK_SUCCESS) return result;
	device = *out; physicalDevice = gpu;
	for (uint32_t i = 0; i < info->queueCreateInfoCount; ++i)
		if (info->pQueueCreateInfos[i].queueCount) { graphicsQueueFamily = info->pQueueCreateInfos[i].queueFamilyIndex; break; }
	auto getMemory = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(nextGipa(instance, "vkGetPhysicalDeviceMemoryProperties"));
	getMemory(gpu, &memoryProperties);
#define LOAD(name) LoadDevice(fp##name, "vk" #name)
	LOAD(DestroyDevice);
	LoadDevice(fpCreateSwapchain, "vkCreateSwapchainKHR");
	LoadDevice(fpDestroySwapchain, "vkDestroySwapchainKHR");
	LoadDevice(fpGetSwapchainImages, "vkGetSwapchainImagesKHR");
	LoadDevice(fpAcquireNextImage, "vkAcquireNextImageKHR");
	LoadDevice(fpAcquireNextImage2, "vkAcquireNextImage2KHR");
	LoadDevice(fpQueuePresent, "vkQueuePresentKHR");
	LOAD(QueueSubmit); LOAD(DeviceWaitIdle);
	LOAD(CreateImage); LOAD(DestroyImage); LOAD(GetImageMemoryRequirements); LOAD(AllocateMemory); LOAD(FreeMemory); LOAD(BindImageMemory);
	LOAD(CreateImageView); LOAD(DestroyImageView); LOAD(CreateRenderPass); LOAD(DestroyRenderPass); LOAD(CreateFramebuffer); LOAD(DestroyFramebuffer);
	LOAD(CreateShaderModule); LOAD(DestroyShaderModule); LOAD(CreateDescriptorSetLayout); LOAD(DestroyDescriptorSetLayout);
	LOAD(CreatePipelineLayout); LOAD(DestroyPipelineLayout); LOAD(CreateGraphicsPipelines); LOAD(DestroyPipeline);
	LOAD(CreateSampler); LOAD(DestroySampler); LOAD(CreateDescriptorPool); LOAD(DestroyDescriptorPool); LOAD(AllocateDescriptorSets); LOAD(UpdateDescriptorSets);
	LOAD(CreateCommandPool); LOAD(DestroyCommandPool); LOAD(AllocateCommandBuffers); LOAD(BeginCommandBuffer); LOAD(EndCommandBuffer);
	LOAD(CmdPipelineBarrier); LOAD(CmdBeginRenderPass); LOAD(CmdEndRenderPass); LOAD(CmdBindPipeline); LOAD(CmdBindDescriptorSets); LOAD(CmdDraw);
	LOAD(CreateSemaphore); LOAD(DestroySemaphore);
	LOAD(SetPrivateData); LOAD(GetPrivateData);
	LOAD(SetLatencySleepModeNV); LOAD(LatencySleepNV); LOAD(SetLatencyMarkerNV); LOAD(GetLatencyTimingsNV);
#undef LOAD
	Log("device initialized below Streamline: device=" + std::to_string(reinterpret_cast<uintptr_t>(device)) +
		", createSwapchain=" + std::to_string(reinterpret_cast<uintptr_t>(fpCreateSwapchain)));
	return VK_SUCCESS;
}
}

extern "C" {
VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* version)
{
	if (!version) return VK_ERROR_INITIALIZATION_FAILED;
	version->loaderLayerInterfaceVersion = std::min(version->loaderLayerInterfaceVersion, 2u);
	version->pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
	version->pfnGetDeviceProcAddr = vkGetDeviceProcAddr;
	version->pfnGetPhysicalDeviceProcAddr = nullptr;
	return VK_SUCCESS;
}

PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance target, const char* name)
{
	if (!name) return nullptr;
#define MATCH(fn) if (!std::strcmp(name, "vk" #fn)) return reinterpret_cast<PFN_vkVoidFunction>(Layer##fn)
	MATCH(CreateInstance); MATCH(CreateDevice); MATCH(DestroyDevice); MATCH(CreateSwapchainKHR); MATCH(DestroySwapchainKHR);
	MATCH(GetSwapchainImagesKHR); MATCH(AcquireNextImageKHR); MATCH(AcquireNextImage2KHR); MATCH(QueuePresentKHR);
	MATCH(SetPrivateData); MATCH(GetPrivateData);
	MATCH(SetLatencySleepModeNV); MATCH(LatencySleepNV); MATCH(SetLatencyMarkerNV); MATCH(GetLatencyTimingsNV);
#undef MATCH
	if (!std::strcmp(name, "vkGetInstanceProcAddr")) return reinterpret_cast<PFN_vkVoidFunction>(vkGetInstanceProcAddr);
	if (!std::strcmp(name, "vkGetDeviceProcAddr")) return reinterpret_cast<PFN_vkVoidFunction>(vkGetDeviceProcAddr);
	return nextGipa ? nextGipa(target, name) : nullptr;
}

PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice target, const char* name)
{
	if (!name) return nullptr;
#define MATCH(fn) if (!std::strcmp(name, "vk" #fn)) return reinterpret_cast<PFN_vkVoidFunction>(Layer##fn)
	MATCH(DestroyDevice); MATCH(CreateSwapchainKHR); MATCH(DestroySwapchainKHR); MATCH(GetSwapchainImagesKHR);
	MATCH(AcquireNextImageKHR); MATCH(AcquireNextImage2KHR); MATCH(QueuePresentKHR);
	MATCH(SetPrivateData); MATCH(GetPrivateData);
	MATCH(SetLatencySleepModeNV); MATCH(LatencySleepNV); MATCH(SetLatencyMarkerNV); MATCH(GetLatencyTimingsNV);
#undef MATCH
	if (!std::strcmp(name, "vkGetDeviceProcAddr")) return reinterpret_cast<PFN_vkVoidFunction>(vkGetDeviceProcAddr);
	return nextGdpa ? nextGdpa(target, name) : nullptr;
}
}
