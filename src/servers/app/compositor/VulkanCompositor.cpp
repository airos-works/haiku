/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#include "VulkanCompositor.h"

#include <algorithm>
#include <dlfcn.h>
#include <string.h>

#if defined(__x86_64__)
#	include <immintrin.h>
#endif

#ifdef __HAIKU__
#	include <unistd.h>
#	include "IntelScanout.h"
#endif

#include "Blend.inc"
#include "BitmapCopy.inc"


// The beginning of the source buffer holds this frame's small coverage
// tables and shadow rectangles. The remaining space caches window contents.
static const uint32_t kTableWords = 65536;
static const uint32_t kMaxEntries = 512;
static const uint32_t kMaxWords = 32 * 1024 * 1024;
// A workspace slide can sample both desktops. On three 4K displays a
// single desktop is already 95 MiB. Grow only on demand, up to 256 MiB.
static const uint32_t kMaxSourceWords = 2 * kMaxWords;
static_assert(sizeof(VulkanCompositor::Draw) == 116, "Blend.comp push constants");


VulkanCompositor::VulkanCompositor()
{
}


VulkanCompositor::~VulkanCompositor()
{
	// A stalled driver must never hold up the desktop or see freed memory.
	// Quarantine this single context if the worker could not confirm completion.
	if (fPending)
		return;
	if (fDevice != VK_NULL_HANDLE && fAPI.DestroyDevice != NULL) {
		if (fFence)
			fAPI.DestroyFence(fDevice, fFence, NULL);
		if (fCommandPool)
			fAPI.DestroyCommandPool(fDevice, fCommandPool, NULL);
		if (fBitmapPipeline)
			fAPI.DestroyPipeline(fDevice, fBitmapPipeline, NULL);
		if (fPipeline)
			fAPI.DestroyPipeline(fDevice, fPipeline, NULL);
		if (fPipelineLayout)
			fAPI.DestroyPipelineLayout(fDevice, fPipelineLayout, NULL);
		if (fPool)
			fAPI.DestroyDescriptorPool(fDevice, fPool, NULL);
		if (fLayout)
			fAPI.DestroyDescriptorSetLayout(fDevice, fLayout, NULL);
		for (Shared& shared : fShared)
			_Release(shared);
		_Free(fSource);
		_Free(fOutput);
		_Free(fLocalSource);
		_Free(fLocalOutput);
		_Free(fScanout);
		fAPI.DestroyDevice(fDevice, NULL);
	}
	if (fInstance && fInstanceAPI.DestroyInstance)
		fInstanceAPI.DestroyInstance(fInstance, NULL);
	if (fLibrary)
		dlclose(fLibrary);
}


bool
VulkanCompositor::_Check(VkResult result)
{
	if (result == VK_ERROR_DEVICE_LOST)
		fDeviceLost = true;
	if (result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY)
		fOutOfMemory = true;
	if (result != VK_SUCCESS)
		fFailed = true;
	return !fFailed;
}


// Unsupported external memory only disables the optional import. Device
// loss during import also invalidates the commands being recorded.
bool
VulkanCompositor::_CheckImport(VkResult result)
{
	return result == VK_ERROR_DEVICE_LOST ? _Check(result) : result == VK_SUCCESS;
}


bool
VulkanCompositor::_OpenDevice(bool allowSoftware)
{
	PFN_vkGetInstanceProcAddr get = NULL;
#if defined(__HAIKU__) && defined(__aarch64__)
	// Pi images ship Mesa's v3dv ICD without a loader or WSI. The same
	// compute pipeline can use its coherent buffers and the display flush.
	if (access("/dev/graphics/v3d/0", F_OK) == 0) {
		fLibrary = dlopen("libvulkan_broadcom.so", RTLD_NOW | RTLD_LOCAL);
		if (fLibrary) {
			get = (PFN_vkGetInstanceProcAddr)dlsym(fLibrary, "vk_icdGetInstanceProcAddr");
			if (!get)
				dlclose(fLibrary);
		}
	}
#endif
	if (!get) {
		fLibrary = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
		if (!fLibrary)
			fLibrary = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
		if (!fLibrary)
			return false;
		get = (PFN_vkGetInstanceProcAddr)dlsym(fLibrary, "vkGetInstanceProcAddr");
	}
	if (!get)
		return false;
	auto create = (PFN_vkCreateInstance)get(NULL, "vkCreateInstance");
	VkInstanceCreateInfo instance = {};
	instance.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	VkApplicationInfo app = {};
	app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	auto version = (PFN_vkEnumerateInstanceVersion)get(NULL, "vkEnumerateInstanceVersion");
	uint32_t api = 0;
	if (version && version(&api) == VK_SUCCESS && api >= VK_API_VERSION_1_1) {
		app.apiVersion = VK_API_VERSION_1_1;
		instance.pApplicationInfo = &app;
	}
	if (!create || !_Check(create(&instance, NULL, &fInstance)))
		return false;

#define LOAD(name) \
	fInstanceAPI.name = (PFN_vk##name)get(fInstance, "vk" #name); \
	if (!fInstanceAPI.name) return false;
	VULKAN_INSTANCE_FUNCTIONS(LOAD)
#undef LOAD

	uint32_t count = 0;
	if (!_Check(fInstanceAPI.EnumeratePhysicalDevices(fInstance, &count, NULL))
		|| count == 0)
		return false;
	std::vector<VkPhysicalDevice> devices(count);
	if (!_Check(fInstanceAPI.EnumeratePhysicalDevices(fInstance, &count, devices.data())))
		return false;
	for (VkPhysicalDevice device : devices) {
		fInstanceAPI.GetPhysicalDeviceProperties(device, &fProperties);
		if (!allowSoftware && fProperties.deviceType != VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU
			&& fProperties.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU
			&& fProperties.deviceType != VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU)
			continue;
		uint32_t families = 0;
		fInstanceAPI.GetPhysicalDeviceQueueFamilyProperties(device, &families, NULL);
		std::vector<VkQueueFamilyProperties> queues(families);
		fInstanceAPI.GetPhysicalDeviceQueueFamilyProperties(device, &families, queues.data());
		for (uint32_t i = 0; i < families; i++) {
			if ((queues[i].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0) {
				fPhysical = device;
				fFamily = i;
				break;
			}
		}
		if (fPhysical)
			break;
	}
	if (!fPhysical)
		return false;
	fInstanceAPI.GetPhysicalDeviceMemoryProperties(fPhysical, &fMemory);
	fDiscrete = fProperties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;

	float priority = 1;
	VkDeviceQueueCreateInfo q = {};
	q.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	q.queueFamilyIndex = fFamily;
	q.queueCount = 1;
	q.pQueuePriorities = &priority;
	VkDeviceCreateInfo info = {};
	info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	info.queueCreateInfoCount = 1;
	info.pQueueCreateInfos = &q;
#ifdef __HAIKU__
	// The Haiku RADV build imports the linear KMS scanout on its own
	// render node. A second card would make the display match ambiguous.
	fUseAMD = fProperties.vendorID == 0x1002 && strstr(Name(), "RADV")
		&& access("/dev/dri/renderD129", F_OK) != 0;
	const char* extension = VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
	if (instance.pApplicationInfo && _SupportsHostMemory(
			(PFN_vkGetPhysicalDeviceProperties2)get(fInstance, "vkGetPhysicalDeviceProperties2"))) {
		info.enabledExtensionCount = 1;
		info.ppEnabledExtensionNames = &extension;
		// Failure to enable an optional import must not cost us buffered Vulkan.
		if (fInstanceAPI.CreateDevice(fPhysical, &info, NULL, &fDevice) == VK_SUCCESS) {
			fHostMemory = true;
			fUseIntel = !fUseAMD;
		}
		info.enabledExtensionCount = 0;
		info.ppEnabledExtensionNames = NULL;
	}
#endif
	if (!fHostMemory && !_Check(fInstanceAPI.CreateDevice(fPhysical, &info, NULL, &fDevice)))
		return false;

#define LOAD(name) \
	fAPI.name = (PFN_vk##name)fInstanceAPI.GetDeviceProcAddr(fDevice, "vk" #name); \
	if (!fAPI.name) return false;
	VULKAN_DEVICE_FUNCTIONS(LOAD)
#undef LOAD
	fAPI.GetDeviceQueue(fDevice, fFamily, 0, &fQueue);
	return true;
}


bool
VulkanCompositor::_CreatePipeline()
{
	VkDescriptorSetLayoutBinding bindings[3] = {};
	for (int i = 0; i < 3; i++) {
		bindings[i].binding = i;
		bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		bindings[i].descriptorCount = 1;
		bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	}
	VkDescriptorSetLayoutCreateInfo layout = {};
	layout.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	layout.bindingCount = 3;
	layout.pBindings = bindings;
	if (!_Check(fAPI.CreateDescriptorSetLayout(fDevice, &layout, NULL, &fLayout)))
		return false;
	uint32_t sets = fHostMemory ? 1 + kMaxShared : 1;
	VkDescriptorPoolSize size = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3 * sets};
	VkDescriptorPoolCreateInfo pool = {};
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.maxSets = sets;
	pool.poolSizeCount = 1;
	pool.pPoolSizes = &size;
	if (!_Check(fAPI.CreateDescriptorPool(fDevice, &pool, NULL, &fPool)))
		return false;
	VkDescriptorSetAllocateInfo set = {};
	set.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	set.descriptorPool = fPool;
	VkDescriptorSetLayout layouts[1 + kMaxShared];
	std::fill_n(layouts, sets, fLayout);
	set.descriptorSetCount = sets;
	set.pSetLayouts = layouts;
	if (!_Check(fAPI.AllocateDescriptorSets(fDevice, &set, fSets)))
		return false;

	VkPushConstantRange range = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Draw)};
	VkPipelineLayoutCreateInfo pl = {};
	pl.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	pl.setLayoutCount = pl.pushConstantRangeCount = 1;
	pl.pSetLayouts = &fLayout;
	pl.pPushConstantRanges = &range;
	if (!_Check(fAPI.CreatePipelineLayout(fDevice, &pl, NULL, &fPipelineLayout)))
		return false;

	VkShaderModuleCreateInfo module = {};
	module.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	module.codeSize = sizeof(kBlendShader);
	module.pCode = kBlendShader;
	VkComputePipelineCreateInfo pipeline = {};
	pipeline.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	pipeline.layout = fPipelineLayout;
	pipeline.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	pipeline.stage.pName = "main";
	if (!_Check(fAPI.CreateShaderModule(fDevice, &module, NULL, &pipeline.stage.module)))
		return false;
	VkResult result = fAPI.CreateComputePipelines(fDevice, VK_NULL_HANDLE, 1,
		&pipeline, NULL, &fPipeline);
	fAPI.DestroyShaderModule(fDevice, pipeline.stage.module, NULL);
	if (!_Check(result))
		return false;
	if (fHostMemory) {
		module.codeSize = sizeof(kBitmapCopyShader);
		module.pCode = kBitmapCopyShader;
		if (_CheckImport(fAPI.CreateShaderModule(fDevice, &module, NULL, &pipeline.stage.module))) {
			_CheckImport(fAPI.CreateComputePipelines(fDevice, VK_NULL_HANDLE, 1,
				&pipeline, NULL, &fBitmapPipeline));
			fAPI.DestroyShaderModule(fDevice, pipeline.stage.module, NULL);
		}
	}
	return !fFailed;
}


bool
VulkanCompositor::Init(bool allowSoftware)
{
	if (!_OpenDevice(allowSoftware) || !_CreatePipeline())
		return false;
	VkCommandPoolCreateInfo pool = {};
	pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool.queueFamilyIndex = fFamily;
	pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	if (!_Check(fAPI.CreateCommandPool(fDevice, &pool, NULL, &fCommandPool)))
		return false;
	VkCommandBufferAllocateInfo commands = {};
	commands.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	commands.commandPool = fCommandPool;
	commands.commandBufferCount = 1;
	commands.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	VkFenceCreateInfo fence = {};
	fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	if (!_Check(fAPI.AllocateCommandBuffers(fDevice, &commands, &fCommands))
		|| !_Check(fAPI.CreateFence(fDevice, &fence, NULL, &fFence)))
		return false;

	// Some ICDs compile on first dispatch. Warm up before taking the
	// desktop lock. Also check that the host mapping is coherent.
	Draw fill = {};
	fill.width = fill.height = 1;
	fill.color = 0xff123456;
	fTimeout = 2000000000;
	bool ok = Begin(1, 1, 0) && Dispatch(fill) && Finish()
		&& Pixels() && Pixels()[0] == fill.color;
	fTimeout = 100000000;
	return ok;
}


void
VulkanCompositor::_Free(Buffer& buffer)
{
	if (buffer.data && (&buffer != &fOutput || !fIntel))
		fAPI.UnmapMemory(fDevice, buffer.memory);
	if (buffer.handle)
		fAPI.DestroyBuffer(fDevice, buffer.handle, NULL);
	if (buffer.memory)
		fAPI.FreeMemory(fDevice, buffer.memory, NULL);
#ifdef __HAIKU__
	if (&buffer == &fOutput && fIntel) {
		delete fIntel;
		fIntel = nullptr;
		fIntelTarget = false;
		fScanoutBits = nullptr;
	}
#endif
	buffer = {};
}


bool
VulkanCompositor::_Resize(Buffer& buffer, uint32_t words, bool local)
{
	if (buffer.capacity >= words)
		return true;
	_Free(buffer);
	// Grow in 4 MiB units. Never allocate more than one descriptor can span.
	uint32_t budget = (&buffer == &fSource || &buffer == &fLocalSource)
		? kMaxSourceWords : kMaxWords;
	uint32_t limit = std::min(budget, fProperties.limits.maxStorageBufferRange / 4);
	if (words > limit)
		return false;
	words = std::min(limit, (words + 0xfffff) & ~0xfffffu);
#ifdef __HAIKU__
	if (&buffer == &fOutput && fUseIntel) {
		if (_CreateIntelOutput(words))
			return true;
		_Free(buffer);
		if (fFailed)
			return false;
		fUseIntel = false;
	}
#endif
	VkBufferCreateInfo info = {};
	info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	info.size = words * 4;
	info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	if (fDiscrete)
		info.usage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	if (!_Check(fAPI.CreateBuffer(fDevice, &info, NULL, &buffer.handle)))
		return false;
	VkMemoryRequirements req;
	fAPI.GetBufferMemoryRequirements(fDevice, buffer.handle, &req);
	VkMemoryAllocateInfo alloc = {};
	alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	alloc.allocationSize = req.size;
	const uint32_t required = local ? VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT
		: VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	uint32_t best = UINT32_MAX;
	for (uint32_t i = 0; i < fMemory.memoryTypeCount; i++) {
		uint32_t flags = fMemory.memoryTypes[i].propertyFlags;
		if ((req.memoryTypeBits & (1u << i)) && (flags & required) == required) {
			best = i;
			if (local || (flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) != 0)
				break;
		}
	}
	if (best == UINT32_MAX)
		return _Check(VK_ERROR_FEATURE_NOT_PRESENT);
	alloc.memoryTypeIndex = best;
	void* data = NULL;
	if (!_Check(fAPI.AllocateMemory(fDevice, &alloc, NULL, &buffer.memory))
		|| !_Check(fAPI.BindBufferMemory(fDevice, buffer.handle, buffer.memory, 0))
		|| (!local && !_Check(fAPI.MapMemory(fDevice, buffer.memory, 0, info.size, 0, &data))))
		return false;
	buffer.data = (uint32_t*)data;
	buffer.capacity = words;
	buffer.cached = (fMemory.memoryTypes[best].propertyFlags
		& VK_MEMORY_PROPERTY_HOST_CACHED_BIT) != 0;
	return true;
}


bool
VulkanCompositor::IsV3D() const
{
	return strncmp(Name(), "V3D ", 4) == 0;
}


// V3D 4.2 takes 11 ms for two cached 400x300 layers, but 181 ms at
// 1080p, longer than the desktop fence deadline. Avoid large uploads up
// front and check the total work again after clipping and layering.
bool
VulkanCompositor::FitsDesktopFrame(uint64_t pixels, uint64_t sourcePixels) const
{
	return !IsV3D() || (pixels <= 256 * 1024 && sourcePixels <= 1024 * 1024);
}


bool
VulkanCompositor::FitsSources(uint64_t pixels) const
{
	uint32_t limit = std::min(kMaxSourceWords, fProperties.limits.maxStorageBufferRange / 4);
	return limit >= kTableWords && pixels <= limit - kTableWords;
}


VulkanCompositor::Entry*
VulkanCompositor::_FindSource(uint64_t key, uint32_t pitch, uint32_t rows)
{
	for (Entry& entry : fCache) {
		if (entry.key == key && entry.width == pitch && entry.height == rows)
			return &entry;
	}
	return nullptr;
}


void
VulkanSourcePlan::Add(uint64_t key, uint32_t pitch, uint32_t rows)
{
	if (!fGPU._FindSource(key, pitch, rows)) {
		fPixels += uint64_t(pitch) * rows;
		fEntries++;
	}
}


bool
VulkanCompositor::Begin(uint32_t width, uint32_t height, uint64_t sourcePixels, bool reserveBlur,
	const VulkanSourcePlan* plan)
{
	fWork = 0;
	fReadyToPresent = false;
	fBlurReserved = false;
	fFrame++;
	fSharedCount = 0;
	uint64_t area = uint64_t(width) * height;
	uint32_t limit = std::min(kMaxWords, fProperties.limits.maxStorageBufferRange / 4);
	if (fFailed || !fFence || !area || area > limit || !FitsSources(sourcePixels))
		return false;
	// Two 1/8-scale scratch images follow the display pixels. They never
	// participate in scanout, source uploads or readback.
	if (reserveBlur) {
		area += 2 * uint64_t((width + 7) / 8) * ((height + 7) / 8);
		if (area > limit)
			return false;
	}
	// No prior submission can still reference these descriptors or mappings.
	for (Shared& shared : fShared) {
		if (shared.area >= 0 && fFrame - shared.frame > 60)
			_Release(shared);
	}
	if (width != fWidth || height != fHeight)
		fUsed = 0;
	fWidth = width;
	fHeight = height;
	fTable = 0;
	fUploaded = 0;
	fFirstRow = height;
	fEndRow = 0;
	fTablesCopied = false;
	// A cancelled frame may contain uploads that never reached the GPU.
	// A new scene can fit in the allocation but not after stale entries.
	// Reclaim them before recording any commands that reference offsets.
	bool full = plan && (fUsed + plan->fPixels > fSource.capacity
		|| fCache.size() + plan->fEntries > kMaxEntries);
	if (full || fUncommitted || fUsed == 0 || sourcePixels + kTableWords > fSource.capacity) {
		fCache.clear();
		fUsed = kTableWords;
	}
	fUncommitted = false;
	uint32_t needed = uint32_t(sourcePixels) + kTableWords;
	if (!_Resize(fSource, needed) || (!fDiscrete && !_Resize(fOutput, uint32_t(area))))
		return false;
	// On discrete devices each blend would otherwise make several trips
	// across PCIe per pixel. Keep the scene and the working target in VRAM.
	if (fDiscrete && (!_Resize(fLocalSource, needed, true)
			|| !_Resize(fLocalOutput, uint32_t(area), true)))
		return false;
	if (!_Bind(fDiscrete ? fLocalSource : fSource, fDiscrete ? fLocalOutput : fOutput))
		return false;
	for (uint32_t i = 0; i < kMaxShared; i++) {
		const Shared& item = fShared[i];
		if (item.frame == fFrame && item.buffer.handle) {
			_WriteSet(fSets[i + 1], fSource, fOutput, item.buffer);
			fSharedCount++;
		}
	}
	fBlurReserved = reserveBlur;
	return true;
}


void
VulkanCompositor::_WriteSet(VkDescriptorSet set, const Buffer& source,
	const Buffer& destination, const Buffer& pixels)
{
	VkDescriptorBufferInfo buffers[3] = {
		{source.handle, 0, source.capacity * 4},
		{destination.handle, 0, destination.capacity * 4},
		{pixels.handle, 0, pixels.capacity * 4}
	};
	VkWriteDescriptorSet writes[3] = {};
	for (int i = 0; i < 3; i++) {
		writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[i].dstSet = set;
		writes[i].dstBinding = i;
		writes[i].descriptorCount = 1;
		writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		writes[i].pBufferInfo = &buffers[i];
	}
	fAPI.UpdateDescriptorSets(fDevice, 3, writes, 0, NULL);
}


bool
VulkanCompositor::_Bind(const Buffer& source, const Buffer& destination, bool bitmap)
{
	_WriteSet(fSets[0], source, destination, source);
	VkCommandBufferBeginInfo begin = {};
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	if (!_Check(fAPI.BeginCommandBuffer(fCommands, &begin)))
		return false;
	fAPI.CmdBindPipeline(fCommands, VK_PIPELINE_BIND_POINT_COMPUTE,
		bitmap ? fBitmapPipeline : fPipeline);
	fAPI.CmdBindDescriptorSets(fCommands, VK_PIPELINE_BIND_POINT_COMPUTE,
		fPipelineLayout, 0, 1, &fSets[0], 0, NULL);
	return true;
}


#if defined(__x86_64__)
// Long unchanged rows dominate direct-window polling. Compare 256 bytes
// per branch without reading past the clip, even at an unaligned edge.
__attribute__((target("avx2"))) static bool
equal_row_avx2(const uint8_t* a, const uint8_t* b, size_t bytes)
{
	while (bytes >= 256) {
		__m256i diff = _mm256_setzero_si256();
		#pragma GCC unroll 8
		for (int i = 0; i < 256; i += 32) {
			__m256i x = _mm256_loadu_si256((const __m256i*)(a + i));
			__m256i y = _mm256_loadu_si256((const __m256i*)(b + i));
			diff = _mm256_or_si256(diff, _mm256_xor_si256(x, y));
		}
		if (!_mm256_testz_si256(diff, diff))
			return false;
		a += 256;
		b += 256;
		bytes -= 256;
	}
	return !bytes || !memcmp(a, b, bytes);
}
#endif


static inline bool
equal_row(const void* a, const void* b, size_t bytes)
{
#if defined(__x86_64__)
	if (bytes >= 256 && __builtin_cpu_supports("avx2"))
		return equal_row_avx2((const uint8_t*)a, (const uint8_t*)b, bytes);
#endif
	return !memcmp(a, b, bytes);
}


// Compare only visible content, never padding or an in-flight upload.
// A missing baseline asks the caller to rebuild the normal direct regions.
// A valid baseline with no differences returns an empty rectangle.
bool
VulkanCompositor::DirectChanges(uint64_t key, const void* pixels, uint32_t width,
	uint32_t height, uint32_t bytesPerRow, PresentRect clip, PresentRect& changed) const
{
	changed = {};
	if (fPending || fFailed || fUncommitted || !fUsed || !pixels
		|| !clip.width || !clip.height || width > bytesPerRow / 4
		|| uint64_t(clip.x) + clip.width > width || uint64_t(clip.y) + clip.height > height)
		return false;
	for (const Entry& entry : fCache) {
		if (entry.key != key || entry.width != width || entry.height != height
			|| entry.revision != 0)
			continue;
		const uint32_t* previous = fSource.data + entry.offset;
		changed = CompareRows(previous, width * 4, pixels, bytesPerRow, clip);
		return true;
	}
	return false;
}


// The caller clips to both surfaces first. A desktop mirror can have a
// different stride from the live window, unlike the packed upload cache.
VulkanCompositor::PresentRect
VulkanCompositor::CompareRows(const void* previous, uint32_t oldPitch,
	const void* pixels, uint32_t bytesPerRow, PresentRect clip)
{
	uint32_t left = clip.x + clip.width, top = clip.y + clip.height;
	uint32_t right = 0, bottom = 0;
	for (uint32_t y = clip.y; y < clip.y + clip.height; y++) {
		const uint8_t* row = (const uint8_t*)pixels + size_t(y) * bytesPerRow;
		const uint8_t* old = (const uint8_t*)previous + size_t(y) * oldPitch;
		if (equal_row(old + clip.x * 4, row + clip.x * 4, clip.width * 4))
			continue;
		uint32_t start = clip.x, end = clip.x + clip.width;
		// Stop trimming as soon as we reach the bounds of earlier
		// rows. Dense animation needs no per-pixel search.
		while (start < left && end - start > 16
			&& !memcmp(old + start * 4, row + start * 4, 64))
			start += 16;
		while (end > right && end - start > 16) {
			uint32_t block = start + ((end - start - 1) & ~15u);
			if (memcmp(old + block * 4, row + block * 4, (end - block) * 4))
				break;
			end = block;
		}
		left = std::min(left, start);
		right = std::max(right, end);
		top = std::min(top, y);
		bottom = y + 1;
		if (left == clip.x && right == clip.x + clip.width
			&& bottom - top >= 128) {
			// A large moving image is cheaper to upload once.
			bottom = clip.y + clip.height;
			break;
		}
	}
	if (!bottom)
		return {};
	return {left, top, right - left, bottom - top};
}


void
VulkanCompositor::_Release(Shared& shared)
{
	_Free(shared.buffer);
#ifdef __HAIKU__
	if (shared.clone >= 0)
		delete_area(shared.clone);
#endif
	shared = {};
}


// An idle desktop may never draw the 60 frames that normally evict a
// closed window. Keep live mappings warm, including those for bitmaps
// whose producer still owns the original area in another team.
void
VulkanCompositor::TrimIdle(bool keepDirect)
{
	if (fFailed || fPending)
		return;

#ifdef __HAIKU__
	for (Shared& shared : fShared) {
		if (shared.area < 0 || shared.frame > fFrame)
			continue;
		area_info info;
		if (get_area_info(shared.area, &info) != B_OK || info.team != getpid()
			|| info.address != shared.base)
			_Release(shared);
	}
#endif

	// Overview and workspace transitions can leave a very large upload
	// buffer behind. Retain up to 16 MiB for ordinary drawing. The source
	// offsets and direct comparison baseline expire with the allocation.
	const uint32_t keepWords = 16 * 1024 * 1024 / sizeof(uint32_t);
	if (!keepDirect && fSource.capacity > keepWords) {
		fCache.clear();
		fUsed = 0;
		_Free(fLocalSource);
		_Free(fSource);
	}
}


// Import only app_server mappings of dedicated areas. A private alias keeps
// the pages and their virtual address alive across resize, close and even a
// fence timeout. It grants no other team access to the window.
uint32_t
VulkanCompositor::Share(int32_t area, const void* base, uint32_t pitch, uint32_t height)
{
#ifdef __HAIKU__
	if (!fHostMemory || fFailed || !fFrame || area < 0 || !base || !pitch || !height)
		return 0;
	uint64_t next = fFrame + 1;
	uint64_t words = uint64_t(pitch) * height;
	uint32_t index = kMaxShared;
	uint32_t used = 0;
	for (uint32_t i = 0; i < kMaxShared; i++) {
		Shared& item = fShared[i];
		if (item.area == area && item.base == base) {
			if (words > item.buffer.capacity)
				return 0;
			item.frame = next;
			return i + 1;
		}
		used += item.buffer.capacity;
		if (item.frame != next && (index == kMaxShared || item.frame < fShared[index].frame))
			index = i;
	}
	area_info info;
	if (index == kMaxShared || get_area_info(area, &info) != B_OK
		|| info.team != getpid() || info.address != base || words > info.size / 4
		|| info.size > fProperties.limits.maxStorageBufferRange
		|| info.size / 4 > kMaxWords)
		return 0;

	// Cap pinned pages at 128 MiB. Only evict mappings from retired frames.
	Shared& item = fShared[index];
	while (used - item.buffer.capacity + info.size / 4 > kMaxWords) {
		Shared* oldest = nullptr;
		for (Shared& other : fShared) {
			if (&other != &item && other.frame != next && other.buffer.handle
				&& (!oldest || other.frame < oldest->frame))
				oldest = &other;
		}
		if (!oldest)
			return 0;
		used -= oldest->buffer.capacity;
		_Release(*oldest);
	}
	_Release(item);
	void* address;
	item.clone = clone_area("compositor source", &address, B_ANY_ADDRESS,
		B_READ_AREA | B_WRITE_AREA, area);
	if (item.clone < 0)
		return 0;
	item.area = area;
	item.base = base;
	item.frame = next;
	if (!_ImportHost(item.buffer, info.size / 4, address, info.size)) {
		// Cache a rejected import too. Repeated attempts can swamp a frame.
		_Free(item.buffer);
		delete_area(item.clone);
		item.clone = -1;
		return 0;
	}
	return index + 1;
#else
	(void)area;
	(void)base;
	(void)pitch;
	(void)height;
	return 0;
#endif
}


bool
VulkanCompositor::CopyBitmap(Bitmap source, PresentRect rect, Bitmap destination,
	uint32_t x, uint32_t y)
{
	if (!fBitmapPipeline || fFailed || fPending || fUncommitted
		|| source.area == destination.area || source.base == destination.base
		|| !rect.width || !rect.height || rect.width > 65535 * 128 || rect.height > 65535
		|| uint64_t(rect.x) + rect.width > source.pitch
		|| uint64_t(rect.y) + rect.height > source.height
		|| uint64_t(x) + rect.width > destination.pitch
		|| uint64_t(y) + rect.height > destination.height)
		return false;

	// Reserve both slots together, then return them to the normal LRU.
	// Neither is a layer in the next frame. Leave the staged scene,
	// pending presentation and its output buffer intact.
	uint32_t src = Share(source.area, source.base, source.pitch, source.height);
	if (!src)
		return false;
	uint32_t dst = Share(destination.area, destination.base,
		destination.pitch, destination.height);
	Shared& input = fShared[src - 1];
	input.frame = fFrame;
	if (!dst)
		return false;
	Shared& output = fShared[dst - 1];
	output.frame = fFrame;
	if (!_Bind(input.buffer, output.buffer, true))
		return false;

	const uint32_t copy[] = {rect.y * source.pitch + rect.x, y * destination.pitch + x,
		source.pitch, destination.pitch, rect.width};
	fAPI.CmdPushConstants(fCommands, fPipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT,
		0, sizeof(copy), copy);
	fAPI.CmdDispatch(fCommands, (rect.width + 127) / 128, rect.height, 1);

	VkMemoryBarrier barrier = {};
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
	fAPI.CmdPipelineBarrier(fCommands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		0, 1, &barrier, 0, NULL, 0, NULL);
	return _Submit();
}


bool
VulkanCompositor::Surface(uint64_t key, uint64_t revision, const void* pixels,
	uint32_t width, uint32_t height, uint32_t bytesPerRow, uint32_t& offset,
	const Changes* changes, const PresentRect* polled, const PresentRect* retained)
{
	uint32_t pitch = retained ? Extent(width) : width;
	uint32_t rows = retained ? Extent(height) : height;
	uint64_t area = uint64_t(pitch) * rows;
	if (!pixels || !area || width > bytesPerRow / 4 || area > fSource.capacity
		|| pitch < width || rows < height || (retained && (polled || !revision)))
		return false;
	Entry* slot = _FindSource(key, pitch, rows);
	bool existing = slot != NULL;
	// Never acknowledge a concurrent write outside this frame's damage.
	// If Begin() evicted the baseline, force a full refresh next time.
	if (polled && (!existing || revision || slot->revision
			|| uint64_t(polled->x) + polled->width > width
			|| uint64_t(polled->y) + polled->height > height))
		return false;
	if (!existing) {
		if (area > fSource.capacity - fUsed || fCache.size() >= kMaxEntries) {
			// Abandon this frame before submitting it. The CPU draws it
			// and the next frame starts with an empty cache.
			fUsed = 0;
			return false;
		}
		fCache.push_back({key, 0, pitch, rows, fUsed, 0, 0});
		slot = &fCache.back();
		fUsed += uint32_t(area);
	}
	offset = slot->offset;
	// Revision zero is for direct windows. They can change without notifying us.
	if (revision && slot->revision == revision && slot->validWidth == width
		&& slot->validHeight == height)
		return true;
	// Only a complete sequence of invalidations since this exact cached
	// revision can limit the comparison. Direct clients bypass invalidation.
	PresentRect scan = {0, 0, width, height};
	if (polled)
		scan = *polled;
	uint32_t keepWidth = 0, keepHeight = 0;
	if (existing && revision && changes && changes->base && changes->base == slot->revision) {
		const PresentRect& r = changes->area;
		bool valid = r.width && r.height && uint64_t(r.x) + r.width <= width
			&& uint64_t(r.y) + r.height <= height;
		if (retained && !retained->x && !retained->y && (valid || (!r.width && !r.height))) {
			keepWidth = std::min(retained->width, slot->validWidth);
			keepHeight = std::min(retained->height, slot->validHeight);
		} else if (!retained && valid)
			scan = r;
	}
	// Record sparse rows in one transfer with one barrier. Keep a
	// bounded list even for alternating lines. The last region spans
	// any remaining gaps, which already contain valid cached pixels.
	const uint32_t kMaxRuns = 64;
	VkBufferCopy copies[kMaxRuns];
	uint32_t runs = 0;
	uint32_t first = 0, end = 0;
	auto flush = [&]() {
		if (end <= first)
			return;
		uint64_t bytes = uint64_t(end - first) * 4;
		if (fDiscrete) {
			uint64_t start = uint64_t(offset + first) * 4;
			copies[runs++] = {start, start, bytes};
		}
		fUploaded += bytes;
	};
	for (uint32_t y = scan.y; y < scan.y + scan.height; y++) {
		const uint8_t* row = (const uint8_t*)pixels + size_t(y) * bytesPerRow;
		uint32_t* target = fSource.data + offset + y * pitch;
		uint32_t left = scan.x, right = left + scan.width;
		// Scan the exposed strips and any edit within the preserved
		// intersection. Never compare against uninitialized padding.
		if (y < keepHeight) {
			left = std::min(width, keepWidth);
			const PresentRect& r = changes->area;
			if (y >= r.y && y < r.y + r.height) {
				if (left == width)
					right = r.x + r.width;
				left = std::min(left, r.x);
			}
			if (left == right)
				continue;
		}
		if (existing && y < slot->validHeight && right <= slot->validWidth && fSource.cached) {
			if (equal_row(target + left, row + left * 4, (right - left) * 4))
				continue;
			// Narrow edits such as a caret need only the changed cache lines.
			// Leave dense updates as a single contiguous transfer.
			while (right - left > 16 && !memcmp(target + left, row + left * 4, 64))
				left += 16;
			while (right - left > 16) {
				uint32_t block = left + ((right - left - 1) & ~15u);
				if (memcmp(target + block, row + block * 4, (right - block) * 4))
					break;
				right = block;
			}
		}
		uint32_t begin = y * pitch + left;
		// Keep a narrow vertical growth strip sparse on discrete GPUs.
		if (retained && runs == kMaxRuns - 1 && right - left < width / 2) {
			flush();
			_Upload(copies, runs);
			fUncommitted = true;
			runs = first = end = 0;
		}
		if (begin != end && runs < kMaxRuns - 1) {
			flush();
			first = begin;
		}
		memcpy(target + left, row + left * 4, (right - left) * 4);
		end = y * pitch + right;
	}
	flush();
	if (runs) {
		_Upload(copies, runs);
		fUncommitted = true;
	}
	slot->validWidth = width;
	slot->validHeight = height;
	slot->revision = revision;
	return true;
}


void
VulkanCompositor::_Upload(const VkBufferCopy* copies, uint32_t count)
{
	fAPI.CmdCopyBuffer(fCommands, fSource.handle, fLocalSource.handle, count, copies);
	VkMemoryBarrier barrier = {};
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	fAPI.CmdPipelineBarrier(fCommands, VK_PIPELINE_STAGE_TRANSFER_BIT,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
}


bool
VulkanCompositor::Table(const uint8_t* bytes, uint32_t count, uint32_t& offset)
{
	if (bytes == NULL || count > kTableWords - fTable)
		return false;
	offset = fTable;
	for (uint32_t i = 0; i < count; i++)
		fSource.data[fTable++] = bytes[i];
	return true;
}


bool
VulkanCompositor::Rect(int32_t left, int32_t top, int32_t right,
	int32_t bottom, uint32_t& offset)
{
	if (fTable > kTableWords - 4)
		return false;
	offset = fTable;
	fSource.data[fTable++] = left;
	fSource.data[fTable++] = top;
	fSource.data[fTable++] = right;
	fSource.data[fTable++] = bottom;
	return true;
}


void
VulkanCompositor::Barrier()
{
	VkMemoryBarrier barrier = {};
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
	fAPI.CmdPipelineBarrier(fCommands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
}


bool
VulkanCompositor::Dispatch(Draw draw, uint32_t slot)
{
	if (draw.x < 0 || draw.y < 0 || !draw.width || !draw.height
		|| uint64_t(draw.x) + draw.width > fWidth
		|| uint64_t(draw.y) + draw.height > fHeight || draw.op > SCALE
		|| draw.alpha > 255 || draw.width > 65535 * 8 || draw.height > 65535 * 8)
		return false;
	uint32_t limit = fUsed;
	if (slot) {
		if (slot > kMaxShared || draw.op < WINDOW || draw.op > CORNER
			|| fShared[slot - 1].frame != fFrame)
			return false;
		limit = fShared[slot - 1].buffer.capacity;
	}
	if (draw.op >= WINDOW && draw.op <= CORNER
		&& (draw.pitch < draw.width || (!slot && draw.offset < kTableWords)
			|| draw.offset + uint64_t(draw.height - 1) * draw.pitch + draw.width > limit))
		return false;
	if (draw.op == SCALE && (!draw.table || !draw.count
		|| draw.table > draw.pitch || draw.offset < kTableWords
		|| draw.offset + uint64_t(draw.count - 1) * draw.pitch + draw.table > fUsed))
		return false;
	if (draw.op == CORNER && (draw.count > 16
		|| uint64_t(draw.table) + draw.count * draw.count > fTable
		|| draw.x < draw.cornerX || draw.y < draw.cornerY
		|| int64_t(draw.x) + draw.width > int64_t(draw.cornerX) + draw.count
		|| int64_t(draw.y) + draw.height > int64_t(draw.cornerY) + draw.count))
		return false;
	if ((draw.op == SHADOW || draw.op == GLOW) && (draw.count > 256
		|| uint64_t(draw.table) + 4 * draw.count > fTable
		|| uint64_t(draw.profile) + 31 > fTable))
		return false;
	if (fDiscrete && draw.op >= CORNER && draw.op <= GLOW && !fTablesCopied) {
		// All tables will have been written by the time we submit the batch.
		VkBufferCopy tables = {0, 0, kTableWords * 4};
		_Upload(&tables, 1);
		fTablesCopied = true;
	}
	fFirstRow = std::min(fFirstRow, uint32_t(draw.y));
	fEndRow = std::max(fEndRow, draw.y + draw.height);
	draw.stride = fWidth;
	if (slot)
		fAPI.CmdBindDescriptorSets(fCommands, VK_PIPELINE_BIND_POINT_COMPUTE,
			fPipelineLayout, 0, 1, &fSets[slot], 0, NULL);
	_Dispatch(draw);
	if (slot)
		fAPI.CmdBindDescriptorSets(fCommands, VK_PIPELINE_BIND_POINT_COMPUTE,
			fPipelineLayout, 0, 1, &fSets[0], 0, NULL);
	return true;
}


void
VulkanCompositor::_Dispatch(const Draw& draw)
{
	uint64_t pixels = uint64_t(draw.width) * draw.height;
	if (draw.op == SHADOW || draw.op == GLOW)
		pixels *= draw.count + 1;
	fWork += pixels;
	fAPI.CmdPushConstants(fCommands, fPipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT,
		0, sizeof(draw), &draw);
	fAPI.CmdDispatch(fCommands, (draw.width + 7) / 8, (draw.height + 7) / 8, 1);
}


// Only run after drawing the whole desktop behind the panel. The private
// passes derive all offsets here, never from caller-provided draw commands.
bool
VulkanCompositor::Blur()
{
	return Blur({0, 0, fWidth, fHeight});
}


bool
VulkanCompositor::Blur(PresentRect rect)
{
	if (!fBlurReserved || !rect.width || !rect.height
		|| uint64_t(rect.x) + rect.width > fWidth || uint64_t(rect.y) + rect.height > fHeight
		|| rect.width > 65535 * 8 || rect.height > 65535 * 8)
		return false;
	Draw draw = {};
	draw.stride = fWidth;
	draw.cornerX = rect.x;
	draw.cornerY = rect.y;
	draw.pitch = draw.width = (rect.width + 7) / 8;
	draw.count = draw.height = (rect.height + 7) / 8;
	draw.profile = rect.width;
	draw.table = rect.height;
	draw.offset = fWidth * fHeight;
	// The reduction pass reads all 64 pixels in each tile.
	fWork += uint64_t(draw.width) * draw.height * 63;
	enum { REDUCE = SCALE + 1, HORIZONTAL, VERTICAL, EXPAND };
	for (draw.op = REDUCE; draw.op <= EXPAND; draw.op++) {
		if (draw.op == EXPAND) {
			draw.width = rect.width;
			draw.height = rect.height;
		}
		Barrier();
		_Dispatch(draw);
	}
	Barrier();
	fFirstRow = std::min(fFirstRow, rect.y);
	fEndRow = std::max(fEndRow, rect.y + rect.height);
	return true;
}


bool
VulkanCompositor::Finish(bool readBack)
{
	if (fFailed)
		return false;
	VkMemoryBarrier barrier = {};
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
	VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
	if (readBack && fDiscrete && fFirstRow < fEndRow) {
		// Keep the host mirror small until a frame actually needs it.
		if (!_Resize(fOutput, fWidth * fHeight))
			return false;
		barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		fAPI.CmdPipelineBarrier(fCommands, stage, VK_PIPELINE_STAGE_TRANSFER_BIT,
			0, 1, &barrier, 0, NULL, 0, NULL);
		uint32_t offset = fFirstRow * fWidth * 4;
		VkBufferCopy copy = {offset, offset, (fEndRow - fFirstRow) * fWidth * 4};
		fAPI.CmdCopyBuffer(fCommands, fLocalOutput.handle, fOutput.handle, 1, &copy);
		stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
		barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	}
	// The blitter reads a second import of the same coherent pages.
	if (readBack || fIntel) {
		barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
		fAPI.CmdPipelineBarrier(fCommands, stage,
			VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
	}
	if (!_Submit())
		return false;
	fReadyToPresent = !readBack;
	return true;
}


bool
VulkanCompositor::_Submit()
{
	if (!_Check(fAPI.EndCommandBuffer(fCommands))
		|| !_Check(fAPI.ResetFences(fDevice, 1, &fFence)))
		return false;
	VkSubmitInfo submit = {};
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1;
	submit.pCommandBuffers = &fCommands;
	// For object lifetimes Vulkan treats device loss like success on the
	// operation reporting it. A lost submit can still be pending. A lost
	// wait retires the submission. A timeout must keep it quarantined.
	VkResult submitted = fAPI.QueueSubmit(fQueue, 1, &submit, fFence);
	if (!_Check(submitted) && submitted != VK_ERROR_DEVICE_LOST)
		return false;
	fPending = true;
	VkResult waited = fAPI.WaitForFences(fDevice, 1, &fFence, VK_TRUE, fTimeout);
	fPending = waited != VK_SUCCESS && waited != VK_ERROR_DEVICE_LOST;
	fTimeoutHit = waited == VK_TIMEOUT;
	if (!_Check(waited))
		return false;
	fUncommitted = false;
	return true;
}


// Only the recovery thread owns this failed context. A timeout on the
// separate Intel display blitter must never be retired by a Vulkan fence.
bool
VulkanCompositor::PollFence()
{
	if (!CanPollFence())
		return false;
	VkResult status = fAPI.WaitForFences(fDevice, 1, &fFence, VK_TRUE, 0);
	if (status == VK_TIMEOUT)
		return false;
	if (status != VK_SUCCESS && status != VK_ERROR_DEVICE_LOST) {
		// An ambiguous wait error cannot authorize freeing the device.
		fTimeoutHit = false;
		return false;
	}
	if (status == VK_ERROR_DEVICE_LOST)
		fDeviceLost = true;
	fPending = false;
	return true;
}


// A KMS mode set may reuse the address, pitch and dimensions. Drop the
// old display reference, keeping the private composition buffers intact.
void
VulkanCompositor::DiscardScanout()
{
	if (fPending)
		return;
	fReadyToPresent = false;
	fScanoutBits = nullptr;
	_Free(fScanout);
#ifdef __HAIKU__
	if (fIntel)
		fIntel->Unbind();
	fIntelTarget = false;
#endif
}


bool
VulkanCompositor::MatchesScanout(const void* bits, uint32_t width, uint32_t height,
	uint32_t pitch, uint32_t generation) const
{
	return (fScanout.handle || fIntelTarget) && fScanoutBits == bits && fGeneration == generation
		&& fScanoutWidth == width && fScanoutHeight == height && fScanoutPitch == pitch;
}


bool
VulkanCompositor::ImportScanout(const void* bits, uint32_t pitch, uint32_t generation)
{
	if (fPending || fFailed || (!fDiscrete && !fIntel && !fUseAMD)
		|| !bits || pitch % 4 || pitch / 4 < fWidth
		|| !fHeight || uint64_t(pitch) * fHeight > fProperties.limits.maxStorageBufferRange)
		return false;
	if (fScanoutBits == bits && fGeneration == generation && fScanoutWidth == fWidth
		&& fScanoutHeight == fHeight && fScanoutPitch == pitch)
		return fScanout.handle != VK_NULL_HANDLE || fIntelTarget;

	// A completed frame belongs to the old mode, even if a driver
	// reused the address, dimensions and pitch for this generation.
	fReadyToPresent = false;
	// A driver without the import facility should only be probed once per mode.
	_Free(fScanout);
	fScanoutBits = bits;
	fScanoutPitch = pitch;
	fScanoutWidth = fWidth;
	fScanoutHeight = fHeight;
	fGeneration = generation;
#ifdef __HAIKU__
	if (fIntel) {
		fIntelTarget = fIntel->Bind(fProperties.deviceID, fWidth, fHeight, pitch);
		return fIntelTarget;
	}
#endif
	if (_ImportScanout(pitch))
		return true;
	_Free(fScanout);
	return false;
}


bool
VulkanCompositor::_FitsScanout(uint32_t width, uint32_t height, uint32_t pitch, uint64_t size) const
{
	if (width < fWidth || height < fHeight || width > pitch / 4
		|| size < uint64_t(pitch) * height)
		return false;
	if (!fUseAMD)
		return width == fWidth && height == fHeight;

	// amdgpu_kms rounds the allocation to 64x16 pixels and can retain a
	// slightly larger buffer after a mode change (mode.cpp: buffer_fits).
	// Only bind the visible rows. Present() always clips to the mode.
	uint64_t aligned = uint64_t((fWidth + 63) & ~63u) * ((fHeight + 15) & ~15u);
	return uint64_t(width) * height <= aligned * 5 / 4;
}


bool
VulkanCompositor::_ImportScanout(uint32_t pitch)
{
#ifdef __HAIKU__
	// Private RADV and NVK ABI, also used by Zink and the workstation's
	// vkbench (docs/x399-workstation/tests/vk_haiku_scanout.h). The driver
	// duplicates the display's memory handle and returns its actual layout.
	if (!fUseAMD && (fProperties.vendorID != 0x10de || !strstr(Name(), "NVK")))
		return false;
	ScanoutImport screen = {};
	screen.sType = (VkStructureType)1000399000;
	VkBufferCreateInfo info = {};
	info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	info.size = VkDeviceSize(pitch) * fHeight;
	info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	if (!_CheckImport(fAPI.CreateBuffer(fDevice, &info, NULL, &fScanout.handle)))
		return false;
	VkMemoryRequirements req;
	fAPI.GetBufferMemoryRequirements(fDevice, fScanout.handle, &req);
	for (uint32_t i = 0; i < fMemory.memoryTypeCount; i++) {
		if (!(req.memoryTypeBits & (1u << i))
			|| !(fMemory.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
			continue;
		VkMemoryAllocateInfo alloc = {};
		alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
		alloc.pNext = &screen;
		alloc.memoryTypeIndex = i;
		// As in vkbench, the allocation size is supplied by the import.
		VkDeviceMemory memory = VK_NULL_HANDLE;
		if (!_CheckImport(fAPI.AllocateMemory(fDevice, &alloc, NULL, &memory)) || !memory)
			return false;
		fScanout.memory = memory;
		if (screen.rowPitch != pitch || screen.size < req.size
			|| !_FitsScanout(screen.width, screen.height, screen.rowPitch, screen.size))
			return false;
		fScanout.capacity = uint32_t(info.size / 4);
		return _CheckImport(fAPI.BindBufferMemory(fDevice, fScanout.handle, memory, 0));
	}
#else
	(void)pitch;
#endif
	return false;
}


bool
VulkanCompositor::Present(const PresentRect* rects, uint32_t count)
{
	if (!fReadyToPresent || fFailed || (!fScanout.handle && !fIntelTarget)
		|| !rects || !count || count > 256
		|| fWidth != fScanoutWidth || fHeight != fScanoutHeight)
		return false;
	for (uint32_t i = 0; i < count; i++) {
		const PresentRect& r = rects[i];
		if (!r.width || !r.height || uint64_t(r.x) + r.width > fWidth
			|| uint64_t(r.y) + r.height > fHeight
			|| r.width > 65535 * 8 || r.height > 65535 * 8)
			return false;
	}

	fReadyToPresent = false;
#ifdef __HAIKU__
	if (fIntelTarget) {
		if (fIntel->Present(rects, count, fPending, fTimeout))
			return true;
		fIntelTarget = false;
		fFailed = fPending;
		return false;
	}
#endif
	// Reuse the opaque copy operation with a different destination stride.
	// One dispatch per disjoint damaged rectangle, even on padded screens.
	// The blend fence has retired the descriptor set's previous use.
	if (!_Bind(fDiscrete ? fLocalOutput : fOutput, fScanout))
		return false;
	Barrier();
	for (uint32_t i = 0; i < count; i++) {
		const PresentRect& r = rects[i];
		Draw d = {};
		d.op = WINDOW;
		d.alpha = 255;
		d.x = r.x;
		d.y = r.y;
		d.width = r.width;
		d.height = r.height;
		d.pitch = fWidth;
		d.offset = r.y * fWidth + r.x;
		d.stride = fScanoutPitch / 4;
		fAPI.CmdPushConstants(fCommands, fPipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT,
			0, sizeof(d), &d);
		fAPI.CmdDispatch(fCommands, (r.width + 7) / 8, (r.height + 7) / 8, 1);
	}
	VkMemoryBarrier barrier = {};
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
	fAPI.CmdPipelineBarrier(fCommands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
	return _Submit();
}
