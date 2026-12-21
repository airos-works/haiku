/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#ifndef VULKAN_COMPOSITOR_H
#define VULKAN_COMPOSITOR_H

#include <stdint.h>
#include <vector>

#include "../../../add-ons/neural/vulkan/VulkanApi.h"


// Portable so the same dispatch and shader can be tested on a host Vulkan ICD.
// The caller serializes frames. Window pixels are copied before
// submission. Only Present() writes the imported display, and returns success
// only after the GPU has finished with it.
class VulkanCompositor {
public:
	enum Operation { FILL, WINDOW, PIXELS, CORNER, SHADOW, GLOW, SCALE };
	struct PresentRect {
		uint32_t x, y, width, height;
	};
	struct Changes {
		uint64_t base;
		PresentRect area;
	};
	struct Draw {
		int32_t x, y;
		uint32_t width, height, stride;
		uint32_t op, color, alpha;
		uint32_t offset, pitch;
		uint32_t table, count; // SCALE uses these for source width and height
		int32_t cornerX, cornerY;
		uint32_t flip, profile;
	};

	VulkanCompositor();
	~VulkanCompositor();
	bool Init(bool allowSoftware = false);
	const char* Name() const { return fProperties.deviceName; }
	bool Failed() const { return fFailed; }
	bool DeviceLost() const { return fDeviceLost; }
	bool Pending() const { return fPending; }
	bool Begin(uint32_t width, uint32_t height, uint64_t sourcePixels,
		bool reserveBlur = false);
	bool DirectChanges(uint64_t key, const void* pixels, uint32_t width,
		uint32_t height, uint32_t bytesPerRow, PresentRect clip, PresentRect& changed) const;
	bool Surface(uint64_t key, uint64_t revision, const void* pixels,
		uint32_t width, uint32_t height, uint32_t bytesPerRow, uint32_t& offset,
		const Changes* changes = nullptr, const PresentRect* polled = nullptr);
	bool Table(const uint8_t* bytes, uint32_t count, uint32_t& offset);
	bool Rect(int32_t left, int32_t top, int32_t right, int32_t bottom,
		uint32_t& offset);
	void Barrier();
	bool Dispatch(Draw draw);
	bool Blur();
	bool Blur(PresentRect rect);
	// The benchmark can leave the frame on the device to isolate readback.
	bool Finish(bool readBack = true);
	// Import the display owned by the accelerant. Identity changes on a mode set,
	// even when the dimensions stay the same. Call after Begin().
	bool ImportScanout(const void* bits, uint32_t pitch, uint32_t generation);
	bool MatchesScanout(const void* bits, uint32_t width, uint32_t height,
		uint32_t pitch, uint32_t generation) const;
	bool Present(const PresentRect* rects, uint32_t count);
	bool SupportsAMDScanout() const { return fUseAMD; }
	bool SupportsIntelScanout() const { return fUseIntel; }
	bool IsDiscrete() const { return fDiscrete; }
	const uint32_t* Pixels() const { return fOutput.data; }
	uint64_t Uploaded() const { return fUploaded; }

private:
	friend class PresentationTest;
	struct Buffer {
		VkBuffer handle;
		VkDeviceMemory memory;
		uint32_t* data;
		uint32_t capacity;
		bool cached;
	};
	struct Entry {
		uint64_t key, revision;
		uint32_t width, height, offset;
	};
	bool _Resize(Buffer& buffer, uint32_t words, bool local = false);
	void _Upload(uint32_t offset, uint32_t words);
	void _Free(Buffer& buffer);
	bool _OpenDevice(bool allowSoftware);
	bool _CreatePipeline();
	bool _Check(VkResult result);
	bool _CheckImport(VkResult result);
	bool _Submit();
	void _Dispatch(const Draw& draw);
	bool _Bind(const Buffer& source, const Buffer& destination);
	bool _ImportScanout(uint32_t pitch);
	bool _FitsScanout(uint32_t width, uint32_t height, uint32_t pitch, uint64_t size) const;
	bool _SupportsIntelOutput(PFN_vkGetPhysicalDeviceProperties2 properties);
	bool _CreateIntelOutput(uint32_t words);
	class IntelScanout* fIntel = nullptr;
	bool fUseAMD = false;
	bool fUseIntel = false, fIntelTarget = false;

	VulkanCompositor(const VulkanCompositor&) = delete;
	VulkanCompositor& operator=(const VulkanCompositor&) = delete;
	void* fLibrary = nullptr;
	VulkanInstanceFunctions fInstanceAPI = {};
	VulkanDeviceFunctions fAPI = {};
	VkInstance fInstance = {};
	VkPhysicalDevice fPhysical = {};
	VkPhysicalDeviceProperties fProperties = {};
	VkPhysicalDeviceMemoryProperties fMemory = {};
	VkDevice fDevice = {};
	uint32_t fFamily = 0;
	VkQueue fQueue = {};
	VkDescriptorSetLayout fLayout = {};
	VkDescriptorPool fPool = {};
	VkDescriptorSet fSet = {};
	VkPipelineLayout fPipelineLayout = {};
	VkPipeline fPipeline = {};
	VkCommandPool fCommandPool = {};
	VkCommandBuffer fCommands = {};
	VkFence fFence = {};
	Buffer fSource = {}, fOutput = {}, fLocalSource = {}, fLocalOutput = {};
	Buffer fScanout = {};
	const void* fScanoutBits = nullptr;
	uint32_t fScanoutPitch = 0, fGeneration = 0;
	uint32_t fScanoutWidth = 0, fScanoutHeight = 0;
	bool fReadyToPresent = false, fBlurReserved = false;
	bool fDiscrete = false, fUncommitted = false, fTablesCopied = false;
	uint32_t fFirstRow = 0, fEndRow = 0;
	std::vector<Entry> fCache;
	uint32_t fWidth = 0, fHeight = 0, fUsed = 0, fTable = 0;
	uint64_t fUploaded = 0;
	uint64_t fTimeout = 0;
	bool fFailed = false, fPending = false, fDeviceLost = false;
};

#endif
