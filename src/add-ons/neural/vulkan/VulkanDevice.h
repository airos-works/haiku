/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef VULKAN_DEVICE_H
#define VULKAN_DEVICE_H


#include <Locker.h>
#include <SupportDefs.h>

#include "VulkanLibrary.h"


//! The compute shaders, see shaders/.
enum vulkan_shader {
	VULKAN_SHADER_CONV = 0,
	VULKAN_SHADER_CONV_POINTWISE,
	VULKAN_SHADER_CONV_QUAD,
	VULKAN_SHADER_CONV_TILED,
	VULKAN_SHADER_CONV_WINDOW,
	VULKAN_SHADER_CONV_MATVEC,
	VULKAN_SHADER_CONV_MATVEC_WIDE,
	VULKAN_SHADER_DEPTHWISE,
	VULKAN_SHADER_DEPTHWISE_MULTIPLIER,
	VULKAN_SHADER_DEPTHWISE_GRID,
	VULKAN_SHADER_POOL_AVERAGE,
	VULKAN_SHADER_POOL_MAXIMUM,
	VULKAN_SHADER_BINARY,
	VULKAN_SHADER_UNARY,
	VULKAN_SHADER_SOFTMAX,
	VULKAN_SHADER_SOFTMAX_ROWS,
	VULKAN_SHADER_MEAN,
	VULKAN_SHADER_MEAN_CHANNELS,
	VULKAN_SHADER_PAD,
	VULKAN_SHADER_RESIZE,
	VULKAN_SHADER_CONCAT,
	VULKAN_SHADER_CONCAT_PLACE,
	VULKAN_SHADER_GATHER,
	VULKAN_SHADER_REPACK,
	VULKAN_SHADER_TRANSPOSE,
	VULKAN_SHADER_MATMUL,
	VULKAN_SHADER_MATMUL_ROW,
	VULKAN_SHADER_MATMUL_ROW_DEEP,
	VULKAN_SHADER_LAYERNORM,

	VULKAN_SHADER_COUNT
};

const char* vulkan_shader_name(uint32 shader);


//! Invocations of a workgroup; the shaders' LOCAL_SIZE.
#define VULKAN_LOCAL_SIZE			64
//! Storage buffers a shader is given; the bindings of the one layout.
#define VULKAN_BINDING_COUNT		4
//! Bytes of push constants of the one layout: what every driver has.
#define VULKAN_PUSH_CONSTANT_SIZE	128


/*!	What a device can take, known without opening it: programs are planned
	against these. */
struct VulkanLimits {
	//! bytes one tensor or one set of weights may have
	uint64				max_range;
	//! workgroups a dispatch may have along x, y and z
	uint32				max_groups[3];
	//! what offsets of tensors in a buffer are multiples of
	uint32				alignment;

	void				SetTo(const VulkanPhysicalDevice& device);
};


/*!	Kinds of memory for a buffer: the device's own (on a card, the fast
	memory the CPU does not see), memory of the CPU's the device reads
	and writes (mapped), or, on a device that shares the memory of the
	CPU (integrated graphics), the device's memory mapped for the CPU too:
	inputs written there need no copy by the device. */
enum {
	VULKAN_MEMORY_DEVICE = 0,
	VULKAN_MEMORY_HOST = 1,
	VULKAN_MEMORY_UNIFIED = 2
};


struct VulkanBuffer {
	VkBuffer			buffer;
	VkDeviceMemory		memory;
	uint64				size;
	//! for memory the CPU reaches
	void*				address;
	//! counted as the device's memory (UsedMemory())
	bool				device_memory;
};


/*!	An open device: one for each graphics processor used, shared by all
	the programs of the team. It owns what they have in common: the queue
	(one thread submits at a time), the compiled shaders, and the count
	of the memory in use.
*/
class VulkanDevice {
public:
								VulkanDevice(const VulkanLibrary& library,
									int32 index);
								~VulkanDevice();

			status_t			Init();

			VkDevice			Handle() const { return fDevice; }
			const VulkanDeviceFunctions& Functions() const
									{ return fFunctions; }
			const VulkanPhysicalDevice& Physical() const
									{ return fPhysical; }
			const VulkanLimits&	Limits() const { return fLimits; }
			uint32				QueueFamily() const
									{ return fPhysical.queue_family; }

			VkDescriptorSetLayout SetLayout() const { return fSetLayout; }
			VkPipelineLayout	PipelineLayout() const
									{ return fPipelineLayout; }
	//! Compiles the shader the first time it is asked for.
			status_t			GetPipeline(uint32 shader,
									VkPipeline* _pipeline);

	/*!	A buffer with memory of its own of a kind of VULKAN_MEMORY_*;
		memory the CPU reaches stays mapped at \c address. */
			status_t			CreateBuffer(uint64 size,
									VkBufferUsageFlags usage,
									uint32 kind, VulkanBuffer& buffer);
	/*!	Whether programs write their inputs straight into the device's
		memory (VULKAN_MEMORY_UNIFIED), which NEURAL_VULKAN_UNIFIED=1 asks
		for where the device has memory the CPU reaches. */
			bool				IsUnified() const { return fUnified; }
			void				DeleteBuffer(VulkanBuffer& buffer);

	//! Bytes of the device's memory that programs may still take.
			uint64				AvailableMemory();
	//! Bytes of it the programs of this team have.
			uint64				UsedMemory()
									{ return atomic_get64(&fAllocated); }

	/*!	Submits command buffers, in their order. Nothing is submitted to a
		device that has been lost (see _CheckAlive()). */
			status_t			Submit(VkCommandBuffer commands,
									VkFence fence);
			status_t			Submit(const VkCommandBuffer* commands,
									uint32 count, VkFence fence);
	/*!	Waits for submitted work, at most \a timeout microseconds (0: what
		a whole network may take). B_NEURAL_DEVICE_LOST when it does not
		end or the driver says that it failed; the device is not used any
		more then. */
			status_t			Wait(VkFence fence, bigtime_t timeout = 0);

			bool				IsLost() const
									{ return atomic_get(
										(int32*)&fLost) != 0; }
			void				SetLost() { atomic_set(&fLost, 1); }

	//! VK_ERROR_... as a status_t
			status_t			Error(VkResult result);

	/*!	Which variant of a step was the fastest when a program last timed
		it on this device and driver (see VulkanProgram::_Tune()): the
		choices are kept in a file, so that only the first program of a
		network pays for the timing. -1 when nothing is known. */
			int32				TunedChoice(uint64 key);
			void				SetTunedChoice(uint64 key, uint32 choice);
			void				SaveTunedChoices();

private:
			bool				_CheckAlive();
			void				_LoadTunedChoices();

			int32				_FindMemoryType(uint32 allowed,
									uint32 kind) const;

			const VulkanLibrary& fLibrary;
			VulkanPhysicalDevice fPhysical;
			VulkanLimits		fLimits;

			VkDevice			fDevice;
			VulkanDeviceFunctions fFunctions;
			VkQueue				fQueue;
			BLocker				fQueueLock;
			//! signaled for good: asked about before each submission
			VkFence				fAlive;
			bool				fUnified;
			bool				fMemoryBudget;

			VkDescriptorSetLayout fSetLayout;
			VkPipelineLayout	fPipelineLayout;
			VkPipelineCache		fPipelineCache;
			BLocker				fPipelineLock;
			VkPipeline			fPipelines[VULKAN_SHADER_COUNT];

			int64				fAllocated;

			struct Tuned {
				uint64			key;
				uint32			choice;
			};
			BLocker				fTunedLock;
			bool				fTunedLoaded;
			bool				fTunedChanged;
			Tuned*				fTuned;
			int32				fTunedCount;
			uint64				fDriverKey;
				// bytes of device memory, atomic
			int32				fLost;
};


#endif	// VULKAN_DEVICE_H
