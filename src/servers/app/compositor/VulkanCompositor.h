/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#ifndef VULKAN_COMPOSITOR_H
#define VULKAN_COMPOSITOR_H

#include <stdint.h>
#include <vector>

#include "ColorTransform.h"

#include "../../../add-ons/neural/vulkan/VulkanApi.h"


class VulkanSourcePlan;


// Portable so the same dispatch and shader can be tested on a host Vulkan ICD.
// The caller serializes frames and keeps shared sources stable until Finish().
// Only Present() writes the imported display, and waits for completion.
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
		ColorTransform transform;
	};

	VulkanCompositor();
	~VulkanCompositor();
	bool Init(bool allowSoftware = false);
	bool IsV3D() const;
	bool FitsDesktopFrame(uint64_t pixels, uint64_t sourcePixels) const;
	bool FitsDesktopFrame() const { return FitsDesktopFrame(fWork, 0); }
	const char* Name() const { return fProperties.deviceName; }
	bool Failed() const { return fFailed; }
	bool DeviceLost() const { return fDeviceLost; }
	bool OutOfMemory() const { return fOutOfMemory; }
	bool CanRecover() const { return !fPending && (fDeviceLost || fOutOfMemory || fTimeoutHit); }
	bool CanPollFence() const { return fPending && fTimeoutHit; }
	bool PollFence();
	bool Pending() const { return fPending; }
	// Between frames only. A polled direct client still needs its previous pixels.
	void TrimIdle(bool keepDirect);
	bool Begin(uint32_t width, uint32_t height, uint64_t sourcePixels,
		bool reserveBlur = false, const VulkanSourcePlan* plan = nullptr);
	static PresentRect CompareRows(const void* previous, uint32_t oldPitch,
		const void* pixels, uint32_t bytesPerRow, PresentRect clip);
	bool DirectChanges(uint64_t key, const void* pixels, uint32_t width,
		uint32_t height, uint32_t bytesPerRow, PresentRect clip, PresentRect& changed) const;
	// Tracked window resizes use the same pitch within each capacity
	// bucket. Direct windows and snapshots always remain tightly packed.
	static uint32_t Extent(uint32_t size) { return (size + 63) & ~63u; }
	bool FitsSources(uint64_t pixels) const;
	bool Surface(uint64_t key, uint64_t revision, const void* pixels,
		uint32_t width, uint32_t height, uint32_t bytesPerRow, uint32_t& offset,
		const Changes* changes = nullptr, const PresentRect* polled = nullptr,
		const PresentRect* retained = nullptr);
	bool Table(const uint8_t* bytes, uint32_t count, uint32_t& offset);
	bool Rect(int32_t left, int32_t top, int32_t right, int32_t bottom,
		uint32_t& offset);
	void Barrier();
	// Reserve a shared area before Begin(). Exclude successful imports from
	// sourcePixels. Slot zero means stage normally. Slots last one frame.
	static constexpr uint32_t kMaxShared = 16;
	bool SupportsShared() const { return fHostMemory; }
	uint32_t SharedCount() const { return fSharedCount; }
	uint32_t Share(int32_t area, const void* base, uint32_t pitch, uint32_t height);
	// Synchronous one-to-one copy between app_server mappings, between frames.
	// Coordinates and strides are in pixels. A pending failure requires
	// retiring the destination before CPU fallback.
	struct Bitmap {
		int32_t area;
		const void* base;
		uint32_t pitch, height;
	};
	bool SupportsBitmapCopy() const { return fBitmapPipeline != VK_NULL_HANDLE; }
	bool CopyBitmap(Bitmap source, PresentRect rect, Bitmap destination,
		uint32_t x, uint32_t y);
	bool Dispatch(Draw draw, uint32_t slot = 0);
	bool Blur();
	bool Blur(PresentRect rect);
	// The benchmark can leave the frame on the device to isolate readback.
	bool Finish(bool readBack = true);
	// Discard the old display between frames, even on same-size mode sets.
	void DiscardScanout();
	// Import the display owned by the accelerant after Begin().
	bool ImportScanout(const void* bits, uint32_t pitch, uint32_t generation);
	bool MatchesScanout(const void* bits, uint32_t width, uint32_t height,
		uint32_t pitch, uint32_t generation) const;
	bool Present(const PresentRect* rects, uint32_t count);
	bool SupportsOutputRetrace() const { return fUseAMD || fUseIntel; }
	bool SupportsAMDScanout() const { return fUseAMD; }
	bool SupportsIntelScanout() const { return fUseIntel; }
	bool IsDiscrete() const { return fDiscrete; }
	const uint32_t* Pixels() const { return fOutput.data; }
	// Owned staging and local allocations. Imported scanout and shared
	// windows already belong to other owners.
	uint64_t ResidentBytes() const
	{
		return (uint64_t(fSource.capacity) + fOutput.capacity + fLocalSource.capacity
			+ fLocalOutput.capacity) * 4;
	}
	uint64_t Uploaded() const { return fUploaded; }

private:
	friend class PresentationTest;
	friend class VulkanSourcePlan;
	// Private RADV and NVK import ABI. The driver fills in the actual
	// allocation layout when it duplicates the display memory handle.
	struct ScanoutImport {
		VkStructureType sType;
		void* pNext;
		uint32_t width, height, rowPitch;
		VkDeviceSize size;
	};
	struct Buffer {
		VkBuffer handle;
		VkDeviceMemory memory;
		uint32_t* data;
		uint32_t capacity;
		bool cached;
	};
	struct Entry {
		uint64_t key, revision;
		uint32_t width, height, offset, validWidth, validHeight;
	};
	Entry* _FindSource(uint64_t key, uint32_t pitch, uint32_t rows);
	bool _Resize(Buffer& buffer, uint32_t words, bool local = false);
	void _Upload(const VkBufferCopy* copies, uint32_t count);
	void _Free(Buffer& buffer);
	bool _OpenDevice(bool allowSoftware);
	bool _CreatePipeline();
	bool _Check(VkResult result);
	bool _CheckImport(VkResult result);
	bool _Submit();
	void _Dispatch(const Draw& draw);
	struct Shared {
		int32_t area = -1, clone = -1;
		const void* base = nullptr;
		Buffer buffer = {};
		uint64_t frame = 0;
	};
	void _Release(Shared& shared);
	bool _ImportHost(Buffer& buffer, uint32_t words, void* address, size_t size);
	void _WriteSet(VkDescriptorSet set, const Buffer& source, const Buffer& destination,
		const Buffer& pixels);
	bool _Bind(const Buffer& source, const Buffer& destination, bool bitmap = false);
	bool _ImportScanout(uint32_t pitch);
	bool _FitsScanout(uint32_t width, uint32_t height, uint32_t pitch, uint64_t size) const;
	bool _SupportsHostMemory(PFN_vkGetPhysicalDeviceProperties2 properties);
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
	VkDescriptorSet fSets[1 + kMaxShared] = {};
	Shared fShared[kMaxShared];
	uint64_t fFrame = 0;
	uint32_t fSharedCount = 0;
	bool fHostMemory = false;
	VkPipelineLayout fPipelineLayout = {};
	VkPipeline fPipeline = {}, fBitmapPipeline = {};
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
	uint64_t fWork = 0;
	uint64_t fTimeout = 0;
	bool fFailed = false, fPending = false, fDeviceLost = false, fOutOfMemory = false;
	bool fTimeoutHit = false;
};


// Count only the packed sources that need new slots in this frame.
// Existing entries can be overwritten in place even at a new revision.
class VulkanSourcePlan {
public:
	explicit VulkanSourcePlan(VulkanCompositor& gpu) : fGPU(gpu) {}
	void Add(uint64_t key, uint32_t pitch, uint32_t rows);

private:
	friend class VulkanCompositor;
	VulkanCompositor& fGPU;
	uint64_t fPixels = 0;
	uint32_t fEntries = 0;
};

#endif
