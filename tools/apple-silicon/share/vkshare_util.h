/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * What vkshare.c and glvkshare.c share: a Vulkan device with the external
 * memory, semaphore and fence extensions, images and buffers, one-shot
 * command buffers, the driver's counts (apple_agx's STATS), patterns.
 */
#ifndef VKSHARE_UTIL_H
#define VKSHARE_UTIL_H


#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <vulkan/vulkan.h>

#ifdef __HAIKU__
#include <graphics/apple_agx/apple_agx_haiku.h>
#endif

// not every test uses every helper
#pragma GCC diagnostic ignored "-Wunused-function"


static int sFailures;

#define CHECK(x) \
	do { \
		if (!(x)) { \
			fprintf(stderr, "  %s:%d: FAILED: %s\n", __FILE__, __LINE__, #x); \
			sFailures++; \
		} \
	} while (false)

#define VK(x) \
	do { \
		VkResult _result = (x); \
		if (_result != VK_SUCCESS) { \
			fprintf(stderr, "%s:%d: %s: %d\n", __FILE__, __LINE__, #x, \
				_result); \
			exit(3); \
		} \
	} while (false)


struct vk {
	VkInstance instance;
	VkPhysicalDevice physical;
	VkDevice device;
	VkQueue queue;
	uint32_t family;
	VkCommandPool pool;
	VkPhysicalDeviceMemoryProperties memory;
	uint8_t device_uuid[VK_UUID_SIZE];
	bool modifiers;
	PFN_vkGetMemoryFdKHR GetMemoryFd;
	PFN_vkGetMemoryFdPropertiesKHR GetMemoryFdProperties;
	PFN_vkGetSemaphoreFdKHR GetSemaphoreFd;
	PFN_vkImportSemaphoreFdKHR ImportSemaphoreFd;
	PFN_vkGetFenceFdKHR GetFenceFd;
	PFN_vkImportFenceFdKHR ImportFenceFd;
	PFN_vkGetImageDrmFormatModifierPropertiesEXT GetImageDrmFormatModifier;
};


static bool
has_extension(const VkExtensionProperties* list, uint32_t count,
	const char* name)
{
	for (uint32_t i = 0; i < count; i++) {
		if (strcmp(list[i].extensionName, name) == 0)
			return true;
	}
	return false;
}


//!	Returns false if the device lacks the fd extensions (no ABI 3).
static bool
vk_init(struct vk* vk)
{
	memset(vk, 0, sizeof(*vk));
	VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
	app.pApplicationName = "vkshare";
	app.apiVersion = VK_API_VERSION_1_3;
	VkInstanceCreateInfo instanceInfo
		= { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
	instanceInfo.pApplicationInfo = &app;
	VK(vkCreateInstance(&instanceInfo, NULL, &vk->instance));
	uint32_t count = 1;
	VkResult result = vkEnumeratePhysicalDevices(vk->instance, &count,
		&vk->physical);
	if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || count == 0) {
		fprintf(stderr, "no Vulkan device\n");
		exit(2);
	}

	VkPhysicalDeviceIDProperties id
		= { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES };
	VkPhysicalDeviceProperties2 properties
		= { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id };
	vkGetPhysicalDeviceProperties2(vk->physical, &properties);
	memcpy(vk->device_uuid, id.deviceUUID, VK_UUID_SIZE);
	vkGetPhysicalDeviceMemoryProperties(vk->physical, &vk->memory);

	uint32_t extensionCount = 0;
	vkEnumerateDeviceExtensionProperties(vk->physical, NULL, &extensionCount,
		NULL);
	VkExtensionProperties* extensions
		= calloc(extensionCount, sizeof(VkExtensionProperties));
	vkEnumerateDeviceExtensionProperties(vk->physical, NULL, &extensionCount,
		extensions);
	static const char* const kRequired[] = {
		"VK_KHR_external_memory_fd",
		"VK_KHR_external_semaphore_fd",
		"VK_KHR_external_fence_fd",
	};
	for (size_t i = 0; i < sizeof(kRequired) / sizeof(kRequired[0]); i++) {
		if (!has_extension(extensions, extensionCount, kRequired[i])) {
			fprintf(stderr, "%s: no %s\n", properties.properties.deviceName,
				kRequired[i]);
			free(extensions);
			return false;
		}
	}
	const char* enabled[8];
	uint32_t enabledCount = 0;
	for (size_t i = 0; i < sizeof(kRequired) / sizeof(kRequired[0]); i++)
		enabled[enabledCount++] = kRequired[i];
	vk->modifiers = has_extension(extensions, extensionCount,
			"VK_EXT_image_drm_format_modifier")
		&& has_extension(extensions, extensionCount,
			"VK_EXT_external_memory_dma_buf");
	if (vk->modifiers) {
		enabled[enabledCount++] = "VK_EXT_image_drm_format_modifier";
		enabled[enabledCount++] = "VK_EXT_external_memory_dma_buf";
	}
	free(extensions);

	float priority = 1;
	VkDeviceQueueCreateInfo queueInfo
		= { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
	queueInfo.queueFamilyIndex = 0;
	queueInfo.queueCount = 1;
	queueInfo.pQueuePriorities = &priority;
	VkDeviceCreateInfo deviceInfo = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
	deviceInfo.queueCreateInfoCount = 1;
	deviceInfo.pQueueCreateInfos = &queueInfo;
	deviceInfo.enabledExtensionCount = enabledCount;
	deviceInfo.ppEnabledExtensionNames = enabled;
	VK(vkCreateDevice(vk->physical, &deviceInfo, NULL, &vk->device));
	vkGetDeviceQueue(vk->device, 0, 0, &vk->queue);
	VkCommandPoolCreateInfo poolInfo
		= { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
	poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	VK(vkCreateCommandPool(vk->device, &poolInfo, NULL, &vk->pool));

#define LOAD(name) \
	vk->name = (PFN_vk##name##KHR)vkGetDeviceProcAddr(vk->device, \
		"vk" #name "KHR")
	LOAD(GetMemoryFd);
	LOAD(GetMemoryFdProperties);
	LOAD(GetSemaphoreFd);
	LOAD(ImportSemaphoreFd);
	LOAD(GetFenceFd);
	LOAD(ImportFenceFd);
	vk->GetImageDrmFormatModifier
		= (PFN_vkGetImageDrmFormatModifierPropertiesEXT)vkGetDeviceProcAddr(
			vk->device, "vkGetImageDrmFormatModifierPropertiesEXT");
#undef LOAD
	return true;
}


static void
vk_fini(struct vk* vk)
{
	vkDestroyCommandPool(vk->device, vk->pool, NULL);
	vkDestroyDevice(vk->device, NULL);
	vkDestroyInstance(vk->instance, NULL);
}


static uint32_t
vk_memory_type(struct vk* vk, uint32_t bits, VkMemoryPropertyFlags flags)
{
	for (uint32_t i = 0; i < vk->memory.memoryTypeCount; i++) {
		if ((bits & (1u << i)) != 0
			&& (vk->memory.memoryTypes[i].propertyFlags & flags) == flags)
			return i;
	}
	fprintf(stderr, "no memory type for %#x with %#x\n", bits, flags);
	exit(3);
}


//!	A host-visible buffer, mapped.
struct host_buffer {
	VkBuffer buffer;
	VkDeviceMemory memory;
	void* data;
	VkDeviceSize size;
};


static void
host_buffer_create(struct vk* vk, VkDeviceSize size, struct host_buffer* b)
{
	VkBufferCreateInfo info = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
	info.size = size;
	info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT
		| VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	VK(vkCreateBuffer(vk->device, &info, NULL, &b->buffer));
	VkMemoryRequirements requirements;
	vkGetBufferMemoryRequirements(vk->device, b->buffer, &requirements);
	VkMemoryAllocateInfo allocate = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = vk_memory_type(vk, requirements.memoryTypeBits,
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
			| VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	VK(vkAllocateMemory(vk->device, &allocate, NULL, &b->memory));
	VK(vkBindBufferMemory(vk->device, b->buffer, b->memory, 0));
	VK(vkMapMemory(vk->device, b->memory, 0, size, 0, &b->data));
	b->size = size;
}


static void
host_buffer_destroy(struct vk* vk, struct host_buffer* b)
{
	vkUnmapMemory(vk->device, b->memory);
	vkDestroyBuffer(vk->device, b->buffer, NULL);
	vkFreeMemory(vk->device, b->memory, NULL);
}


//!	An image whose memory can leave the device (or comes from outside).
struct shared_image {
	VkImage image;
	VkDeviceMemory memory;
	VkDeviceSize size;
	uint32_t type;
	uint64_t modifier;		// DRM_FORMAT_MOD_* or ~0: none
	VkDeviceSize row_pitch;
};

#define SHARE_WIDTH		256
#define SHARE_HEIGHT	192
#define SHARE_FORMAT	VK_FORMAT_R8G8B8A8_UNORM

#define DRM_FORMAT_MOD_LINEAR_VALUE		0ull
#define DRM_FORMAT_MOD_NONE_VALUE		(~0ull)


/*!	\a tiling: OPTIMAL or LINEAR with \a handle OPAQUE_FD, or
	DRM_FORMAT_MODIFIER with DMA_BUF (\a modifier: an explicit one with
	\a rowPitch, ~0: the driver's choice of linear and tiled). \a fd >= 0:
	imported from it (owned by Vulkan afterwards), with \a size and
	\a type the exporter's.
*/
static void
shared_image_create(struct vk* vk, VkImageTiling tiling,
	VkExternalMemoryHandleTypeFlagBits handle, uint64_t modifier,
	VkDeviceSize rowPitch, int fd, VkDeviceSize size, uint32_t type,
	struct shared_image* s)
{
	memset(s, 0, sizeof(*s));
	VkExternalMemoryImageCreateInfo external
		= { VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO };
	external.handleTypes = handle;
	VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
		&external };
	info.imageType = VK_IMAGE_TYPE_2D;
	info.format = SHARE_FORMAT;
	info.extent.width = SHARE_WIDTH;
	info.extent.height = SHARE_HEIGHT;
	info.extent.depth = 1;
	info.mipLevels = 1;
	info.arrayLayers = 1;
	info.samples = VK_SAMPLE_COUNT_1_BIT;
	info.tiling = tiling;
	info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT
		| VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
		| VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

	static const uint64_t kModifiers[] = { 0x0ull /* LINEAR */,
		(0x0cull << 56) | 1 /* APPLE_GPU_TILED */ };
	VkImageDrmFormatModifierListCreateInfoEXT list
		= { VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_LIST_CREATE_INFO_EXT };
	VkSubresourceLayout plane = { 0 };
	VkImageDrmFormatModifierExplicitCreateInfoEXT explicit
		= { VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT };
	if (tiling == VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT) {
		if (modifier == DRM_FORMAT_MOD_NONE_VALUE) {
			list.drmFormatModifierCount = 2;
			list.pDrmFormatModifiers = kModifiers;
			external.pNext = &list;
		} else {
			explicit.drmFormatModifier = modifier;
			explicit.drmFormatModifierPlaneCount = 1;
			plane.rowPitch = rowPitch;
			explicit.pPlaneLayouts = &plane;
			external.pNext = &explicit;
		}
	}
	VK(vkCreateImage(vk->device, &info, NULL, &s->image));

	s->modifier = DRM_FORMAT_MOD_NONE_VALUE;
	if (tiling == VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT) {
		VkImageDrmFormatModifierPropertiesEXT properties
			= { VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_PROPERTIES_EXT };
		VK(vk->GetImageDrmFormatModifier(vk->device, s->image, &properties));
		s->modifier = properties.drmFormatModifier;
		VkImageSubresource subresource
			= { VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT, 0, 0 };
		VkSubresourceLayout layout;
		vkGetImageSubresourceLayout(vk->device, s->image, &subresource,
			&layout);
		s->row_pitch = layout.rowPitch;
	}

	VkMemoryRequirements requirements;
	vkGetImageMemoryRequirements(vk->device, s->image, &requirements);
	VkMemoryDedicatedAllocateInfo dedicated
		= { VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO };
	dedicated.image = s->image;
	VkMemoryAllocateInfo allocate = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
		&dedicated };
	VkExportMemoryAllocateInfo exportInfo
		= { VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO };
	VkImportMemoryFdInfoKHR importInfo
		= { VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR };
	if (fd >= 0) {
		if (handle == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT) {
			// any type the descriptor allows that the image takes
			VkMemoryFdPropertiesKHR fdProperties
				= { VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR };
			VK(vk->GetMemoryFdProperties(vk->device, handle, fd,
				&fdProperties));
			CHECK((fdProperties.memoryTypeBits & requirements.memoryTypeBits)
				!= 0);
			type = vk_memory_type(vk, fdProperties.memoryTypeBits
				& requirements.memoryTypeBits, 0);
			size = requirements.size;
		}
		importInfo.handleType = handle;
		importInfo.fd = fd;
		dedicated.pNext = &importInfo;
		allocate.allocationSize = size;
		allocate.memoryTypeIndex = type;
	} else {
		exportInfo.handleTypes = handle;
		dedicated.pNext = &exportInfo;
		allocate.allocationSize = requirements.size;
		allocate.memoryTypeIndex = vk_memory_type(vk,
			requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	}
	VK(vkAllocateMemory(vk->device, &allocate, NULL, &s->memory));
	VK(vkBindImageMemory(vk->device, s->image, s->memory, 0));
	s->size = allocate.allocationSize;
	s->type = allocate.memoryTypeIndex;
}


static void
shared_image_destroy(struct vk* vk, struct shared_image* s)
{
	vkDestroyImage(vk->device, s->image, NULL);
	vkFreeMemory(vk->device, s->memory, NULL);
}


static VkCommandBuffer
commands_begin(struct vk* vk)
{
	VkCommandBufferAllocateInfo info
		= { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
	info.commandPool = vk->pool;
	info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	info.commandBufferCount = 1;
	VkCommandBuffer commands;
	VK(vkAllocateCommandBuffers(vk->device, &info, &commands));
	VkCommandBufferBeginInfo begin
		= { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	VK(vkBeginCommandBuffer(commands, &begin));
	return commands;
}


static void
image_barrier(VkCommandBuffer commands, VkImage image, VkImageLayout from,
	VkImageLayout to, uint32_t fromFamily, uint32_t toFamily)
{
	VkImageMemoryBarrier barrier = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
	barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT
		| VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.oldLayout = from;
	barrier.newLayout = to;
	barrier.srcQueueFamilyIndex = fromFamily;
	barrier.dstQueueFamilyIndex = toFamily;
	barrier.image = image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1;
	barrier.subresourceRange.layerCount = 1;
	vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
		VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &barrier);
}


//!	Many clears first (so that the copy comes late), then the buffer in.
static void
record_upload(VkCommandBuffer commands, VkImage image, VkBuffer buffer,
	uint32_t clears)
{
	VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
	for (uint32_t i = 0; i < clears; i++) {
		VkClearColorValue color = { .float32 = { i / (float)clears, 0.5f,
			0.25f, 1 } };
		vkCmdClearColorImage(commands, image,
			VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &range);
		VkMemoryBarrier barrier = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
		barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT,
			VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
	}
	VkBufferImageCopy copy = { 0 };
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1;
	copy.imageExtent.width = SHARE_WIDTH;
	copy.imageExtent.height = SHARE_HEIGHT;
	copy.imageExtent.depth = 1;
	vkCmdCopyBufferToImage(commands, buffer, image,
		VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
}


static void
record_download(VkCommandBuffer commands, VkImage image, VkBuffer buffer)
{
	VkBufferImageCopy copy = { 0 };
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1;
	copy.imageExtent.width = SHARE_WIDTH;
	copy.imageExtent.height = SHARE_HEIGHT;
	copy.imageExtent.depth = 1;
	vkCmdCopyImageToBuffer(commands, image,
		VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &copy);
	VkMemoryBarrier barrier = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
	vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT,
		VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
}


static void
submit(struct vk* vk, VkCommandBuffer commands, VkSemaphore wait,
	VkSemaphore signal, VkFence fence)
{
	VK(vkEndCommandBuffer(commands));
	VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
	VkSubmitInfo info = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
	info.waitSemaphoreCount = wait != VK_NULL_HANDLE ? 1 : 0;
	info.pWaitSemaphores = &wait;
	info.pWaitDstStageMask = &stage;
	info.commandBufferCount = 1;
	info.pCommandBuffers = &commands;
	info.signalSemaphoreCount = signal != VK_NULL_HANDLE ? 1 : 0;
	info.pSignalSemaphores = &signal;
	VK(vkQueueSubmit(vk->queue, 1, &info, fence));
}


static VkSemaphore
semaphore_create(struct vk* vk, VkExternalSemaphoreHandleTypeFlagBits handle)
{
	VkExportSemaphoreCreateInfo exportInfo
		= { VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO };
	exportInfo.handleTypes = handle;
	VkSemaphoreCreateInfo info = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
		handle != 0 ? &exportInfo : NULL };
	VkSemaphore semaphore;
	VK(vkCreateSemaphore(vk->device, &info, NULL, &semaphore));
	return semaphore;
}


static int
semaphore_fd(struct vk* vk, VkSemaphore semaphore,
	VkExternalSemaphoreHandleTypeFlagBits handle)
{
	VkSemaphoreGetFdInfoKHR info
		= { VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR };
	info.semaphore = semaphore;
	info.handleType = handle;
	int fd = -1;
	VK(vk->GetSemaphoreFd(vk->device, &info, &fd));
	return fd;
}


static void
semaphore_import(struct vk* vk, VkSemaphore semaphore,
	VkExternalSemaphoreHandleTypeFlagBits handle, int fd)
{
	VkImportSemaphoreFdInfoKHR info
		= { VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR };
	info.semaphore = semaphore;
	info.handleType = handle;
	info.fd = fd;
	if (handle == VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT)
		info.flags = VK_SEMAPHORE_IMPORT_TEMPORARY_BIT;
	VK(vk->ImportSemaphoreFd(vk->device, &info));
}


static int
memory_fd(struct vk* vk, VkDeviceMemory memory,
	VkExternalMemoryHandleTypeFlagBits handle)
{
	VkMemoryGetFdInfoKHR info = { VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR };
	info.memory = memory;
	info.handleType = handle;
	int fd = -1;
	VK(vk->GetMemoryFd(vk->device, &info, &fd));
	return fd;
}


static uint32_t
pattern(uint32_t seed, uint32_t x, uint32_t y)
{
	uint32_t v = seed * 2654435761u ^ (x * 73856093u) ^ (y * 19349663u);
	return v | 0xff000000u;
}


static void
fill_pattern(uint32_t* pixels, uint32_t seed)
{
	for (uint32_t y = 0; y < SHARE_HEIGHT; y++) {
		for (uint32_t x = 0; x < SHARE_WIDTH; x++)
			pixels[y * SHARE_WIDTH + x] = pattern(seed, x, y);
	}
}


//!	The number of pixels that differ.
static uint32_t
check_pattern(const uint32_t* pixels, uint32_t seed)
{
	uint32_t wrong = 0;
	for (uint32_t y = 0; y < SHARE_HEIGHT; y++) {
		for (uint32_t x = 0; x < SHARE_WIDTH; x++) {
			if (pixels[y * SHARE_WIDTH + x] != pattern(seed, x, y))
				wrong++;
		}
	}
	return wrong;
}


struct driver_counts {
	uint32_t buffers, syncobjs, object_fds, shared_buffers;
};


static struct driver_counts
driver_counts(void)
{
	struct driver_counts counts = { 0 };
#ifdef __HAIKU__
	int fd = open(APPLE_AGX_HAIKU_DEVICE_PATH, O_RDWR | O_CLOEXEC);
	if (fd < 0)
		return counts;
	struct apple_agx_haiku_stats stats;
	memset(&stats, 0, sizeof(stats));
	if (ioctl(fd, APPLE_AGX_HAIKU_OP(APPLE_AGX_HAIKU_NR_STATS), &stats,
			sizeof(stats)) == 0) {
		counts.buffers = stats.buffers;
		counts.syncobjs = stats.syncobjs;
		counts.object_fds = stats.object_fds;
		counts.shared_buffers = stats.shared_buffers;
	}
	close(fd);
#endif
	return counts;
}


static bool
same_driver_counts(struct driver_counts a, struct driver_counts b)
{
	if (memcmp(&a, &b, sizeof(a)) == 0)
		return true;
	fprintf(stderr, "  driver counts: buffers %u -> %u, syncobjs %u -> %u, "
		"object fds %u -> %u, shared buffers %u -> %u\n", a.buffers,
		b.buffers, a.syncobjs, b.syncobjs, a.object_fds, b.object_fds,
		a.shared_buffers, b.shared_buffers);
	return false;
}


#endif	// VKSHARE_UTIL_H
