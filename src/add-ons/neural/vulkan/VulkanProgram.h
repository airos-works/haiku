/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef VULKAN_PROGRAM_H
#define VULKAN_PROGRAM_H


#include <Locker.h>

#include "VulkanPlan.h"


/*!	A plan made real on a device: the memory with the weights in it, and
	the commands, recorded once, that run all the steps. A run copies the
	inputs to memory the device shares with the CPU, submits the commands
	(which begin by copying from there and end by copying the results
	back), waits and copies the outputs out.

	The inputs stay in the device's memory from run to run: what the
	caller says did not change is not copied again (RunWithChanges()).
	The commands that copy in are recorded anew for each run, with only
	what changed. Asked to (VulkanDevice::IsUnified()), a device whose
	memory the CPU reaches has the inputs written straight into the
	tensors the shaders read instead, and copies nothing in.

	Where a step can be done by more than one shader, the program times
	them on the device when it is made and keeps the fastest: which one
	that is depends on the size of the layer and on the device in ways
	that no rule has been found for.
*/
class VulkanProgram : public BNeuralProgram {
public:
								VulkanProgram(VulkanDevice* device);
	virtual						~VulkanProgram();

			status_t			Init(const VulkanPlan& plan);

	virtual	status_t			Run(void* const* tensors);
	virtual	status_t			RunWithChanges(void* const* tensors,
									const neural_input_change* changes);
	virtual	bigtime_t			LastDeviceTime() const;

private:
	//! A tensor that goes in or out, and where in the shared memory.
	struct Transfer {
		int32				tensor;
		//! of the partition's inputs (or outputs)
		int32				index;
		uint32				positions;
		uint32				channels;
		uint32				groups;
		uint64				offset;
		//! where it is in the tensors, and how large there
		uint64				device_offset;
		uint64				bytes;
		//! an input the device has as the caller gave it last
		bool				valid;
	};

	//! What a command buffer of a profiled program does.
	struct Phase {
		uint32				shader;
		int32				op;
		neural_operator_code code;
		bigtime_t			time;
	};

			status_t			_CreateBuffers(const VulkanPlan& plan);
			status_t			_UploadConstants(const VulkanPlan& plan);
			status_t			_CreateDescriptors(const VulkanPlan& plan);
			status_t			_CreateCommands();
			status_t			_Tune(const VulkanPlan& plan);
			status_t			_Record(const VulkanPlan& plan);
			status_t			_CopyIn(void* const* tensors,
									const neural_input_change* changes,
									bool& _deviceCopies);
			void				_RecordCopies(VkCommandBuffer commands,
									const VulkanPlan& plan, bool in);
			status_t			_RecordStep(VkCommandBuffer commands,
									const VulkanPlan& plan, int32 index,
									VkPipeline& bound);
			void				_Barrier(VkCommandBuffer commands,
									VkPipelineStageFlags from,
									VkAccessFlags fromAccess,
									VkPipelineStageFlags to,
									VkAccessFlags toAccess);
			void				_Region(const VulkanPlan& plan,
									const PlanBinding& binding,
									VkDescriptorBufferInfo& info) const;
			void				_PrintStatistics() const;

			VulkanDevice*		fDevice;
			BLocker				fLock;

			VulkanBuffer		fTensors;
			VulkanBuffer		fConstants;
			VulkanBuffer		fShared;

			VkDescriptorPool	fDescriptorPool;
			VkDescriptorSet*	fSets;
			VkCommandPool		fCommandPool;
			VkCommandBuffer*	fCommands;
			int32				fCommandCount;
			//! the copying in, recorded for each run (not unified)
			VkCommandBuffer		fCopyIn;
			bool				fUnified;
			VkFence				fFence;
			//! per step: which of its variants is used
			uint8*				fChoices;

			Transfer*			fInputs;
			int32				fInputCount;
			Transfer*			fOutputs;
			int32				fOutputCount;

			// NEURAL_VULKAN_STATS and NEURAL_VULKAN_PROFILE
			bool				fStatistics;
			Phase*				fPhases;
			int32				fPhaseCount;
			int64				fRuns;
			bigtime_t			fCopyInTime;
			bigtime_t			fSubmitTime;
			bigtime_t			fWaitTime;
			bigtime_t			fCopyOutTime;
			bigtime_t			fLastDeviceTime;
};


#endif	// VULKAN_PROGRAM_H
