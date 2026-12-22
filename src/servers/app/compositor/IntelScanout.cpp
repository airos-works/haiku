/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#include "IntelScanout.h"

#include <fcntl.h>
#include <new>
#include <stdlib.h>

#include "drm_fourcc.h"


IntelScanout::~IntelScanout()
{
	_Close();
	if (fArea >= 0)
		delete_area(fArea);
}


void*
IntelScanout::Allocate(size_t size)
{
	fSize = size;
	fArea = create_area("compositor output", &fAddress, B_ANY_ADDRESS,
		size, B_NO_LOCK, B_READ_AREA | B_WRITE_AREA);
	return fArea >= 0 ? fAddress : nullptr;
}


void
IntelScanout::_Close()
{
	if (fFd >= 0) {
		I915::DestroyBuffer(fFd, fBatch);
		close(fFd); // drops both userptr and published scanout references
		fFd = -1;
	}
}


bool
IntelScanout::Bind(uint32 device, uint32 width, uint32 height, uint32 pitch)
{
	_Close();
	if (_Bind(device, width, height, pitch))
		return true;
	_Close();
	return false;
}


bool
IntelScanout::_Bind(uint32 device, uint32 width, uint32 height, uint32 pitch)
{
	if (pitch >= I915::kMaxExtent || height >= I915::kMaxExtent
		|| (width * 4) % 64 || pitch % 64 || uint64(width) * height * 4 > fSize)
		return false;

	// Only support a single render node. An ambiguous match must never
	// route desktop pixels to a different display.
	if (access("/dev/dri/renderD129", F_OK) == 0)
		return false;
	fFd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
	if (fFd < 0)
		return false;
	int value = 0;
	drm_i915_getparam param = {};
	param.value = &value;
	param.param = I915_PARAM_CHIPSET_ID;
	if (I915::Ioctl(fFd, DRM_IOCTL_I915_GETPARAM, &param) != B_OK
		|| uint32(value) != device)
		return false;
	param.param = I915_PARAM_HAS_BLT;
	if (I915::Ioctl(fFd, DRM_IOCTL_I915_GETPARAM, &param) != B_OK || !value)
		return false;

	fTarget = {};
	fTarget.op = DRM_HAIKU_SCANOUT_GET;
	if (I915::Ioctl(fFd, DRM_HAIKU_IOCTL_SCANOUT, &fTarget) != B_OK
		|| !fTarget.handle || fTarget.format != DRM_FORMAT_XRGB8888
		|| fTarget.width != width || fTarget.height != height
		|| fTarget.pitch != pitch || fTarget.size < uint64(pitch) * height)
		return false;

	drm_i915_gem_userptr source = {};
	source.user_ptr = (addr_t)fAddress;
	source.user_size = fSize;
	if (I915::Ioctl(fFd, DRM_IOCTL_I915_GEM_USERPTR, &source) != B_OK)
		return false;
	fSource = source.handle;
	return I915::CreateBuffer(fFd, I915::kBatchSize, fBatch) == B_OK;
}


bool
IntelScanout::Present(const VulkanCompositor::PresentRect* rects, uint32 count,
	bool& pending, uint64 timeout)
{
	fill_rect_params clips[256];
	if (count > 256)
		return false;
	for (uint32 i = 0; i < count; i++) {
		const VulkanCompositor::PresentRect& r = rects[i];
		clips[i].left = r.x;
		clips[i].top = r.y;
		clips[i].right = r.x + r.width - 1;
		clips[i].bottom = r.y + r.height - 1;
	}
	return I915::Copy(fFd, fBatch, fSource, fTarget.width * 4,
		fTarget.handle, fTarget.pitch, fTarget.width, fTarget.height,
		clips, count, pending, timeout) == B_OK;
}


bool
VulkanCompositor::_SupportsHostMemory(PFN_vkGetPhysicalDeviceProperties2 properties)
{
	if (!properties || (fProperties.vendorID != 0x8086 && !fUseAMD)
		|| fProperties.deviceType != VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU
		|| fProperties.apiVersion < VK_API_VERSION_1_1
		|| (!fUseAMD && getenv("I915_KMS_NO_BLITTER") != NULL))
		return false;
	uint32_t count = 0;
	auto enumerate = fInstanceAPI.EnumerateDeviceExtensionProperties;
	if (enumerate(fPhysical, NULL, &count, NULL) != VK_SUCCESS || !count)
		return false;
	std::vector<VkExtensionProperties> extensions(count);
	if (enumerate(fPhysical, NULL, &count, extensions.data()) != VK_SUCCESS)
		return false;
	for (const auto& entry : extensions) {
		if (strcmp(entry.extensionName, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME))
			continue;
		VkPhysicalDeviceExternalMemoryHostPropertiesEXT host = {};
		host.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT;
		VkPhysicalDeviceProperties2 props = {};
		props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
		props.pNext = &host;
		properties(fPhysical, &props);
		return host.minImportedHostPointerAlignment > 0
			&& host.minImportedHostPointerAlignment <= B_PAGE_SIZE;
	}
	return false;
}


bool
VulkanCompositor::_CreateIntelOutput(uint32_t words)
{
	fIntel = new(std::nothrow) IntelScanout;
	return fIntel && _ImportHost(fOutput, words, nullptr, 0);
}


bool
VulkanCompositor::_ImportHost(Buffer& buffer, uint32_t words, void* address, size_t size)
{
	auto properties = (PFN_vkGetMemoryHostPointerPropertiesEXT)
		fInstanceAPI.GetDeviceProcAddr(fDevice, "vkGetMemoryHostPointerPropertiesEXT");
	if (!properties)
		return false;
	VkExternalMemoryBufferCreateInfo external = {};
	external.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
	external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
	VkBufferCreateInfo info = {};
	info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	info.pNext = &external;
	info.size = words * 4;
	info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	if (!_CheckImport(fAPI.CreateBuffer(fDevice, &info, NULL, &buffer.handle)))
		return false;
	VkMemoryRequirements req;
	fAPI.GetBufferMemoryRequirements(fDevice, buffer.handle, &req);
	VkMemoryAllocateInfo alloc = {};
	alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	alloc.allocationSize = (req.size + B_PAGE_SIZE - 1) & ~(VkDeviceSize)(B_PAGE_SIZE - 1);
	if (address && alloc.allocationSize > size)
		return false;
	VkImportMemoryHostPointerInfoEXT host = {};
	host.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT;
	host.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
	host.pHostPointer = address ? address : fIntel->Allocate(alloc.allocationSize);
	VkMemoryHostPointerPropertiesEXT types = {};
	types.sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT;
	if (!host.pHostPointer || properties(fDevice, host.handleType,
			host.pHostPointer, &types) != VK_SUCCESS)
		return false;
	alloc.pNext = &host;
	// RADV exposes imported system pages as coherent GTT memory. Intel
	// also uses the output with the blitter and needs a local allocation.
	uint32 required = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	if (!fUseAMD)
		required |= VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
	for (uint32 i = 0; i < fMemory.memoryTypeCount; i++) {
		if (!(types.memoryTypeBits & req.memoryTypeBits & (1u << i))
			|| (fMemory.memoryTypes[i].propertyFlags & required) != required)
			continue;
		alloc.memoryTypeIndex = i;
		if (!_CheckImport(fAPI.AllocateMemory(fDevice, &alloc, NULL, &buffer.memory))
			|| !_CheckImport(fAPI.BindBufferMemory(fDevice, buffer.handle, buffer.memory, 0)))
			return false;
		if (!address)
			buffer.data = (uint32_t*)host.pHostPointer;
		buffer.capacity = words;
		return true;
	}
	return false;
}
