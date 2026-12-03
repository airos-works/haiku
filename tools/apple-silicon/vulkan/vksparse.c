/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/* vksparse: sparse residency buffers, the bind/unbind/rebind paths of the
 * kernel's VM_BIND (honeykrisp maps a scratch page over everything not bound,
 * DRM_ASAHI_BIND_SINGLE_PAGE, and replaces mappings in place).
 *
 * A <MiB> sparse buffer; each round binds a random set of its blocks to
 * blocks of one memory pool (and unbinds the rest of the last round's), has
 * a compute shader write a hash into every word of the buffer, copies the
 * whole buffer to the host and checks: bound blocks hold the hash, unbound
 * ones read zero (residencyNonResidentStrict).
 *
 * usage: vksparse [rounds] [MiB] [pool blocks]
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <vulkan/vulkan.h>

#include "spv_sparse_comp.h"

#define CHECK(call) do { VkResult _r = (call); if (_r != VK_SUCCESS) { \
	fprintf(stderr, "vksparse: %s failed (%d) at line %d\n", #call, _r, __LINE__); exit(1); } } while (0)

static VkDevice sDevice;
static VkPhysicalDeviceMemoryProperties sMemory;

static double
now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static uint32_t sSeed = 777;
static uint32_t
lcg(void)
{
	sSeed = sSeed * 1664525u + 1013904223u;
	return sSeed >> 8;
}

static uint32_t
memory_type(uint32_t bits, VkMemoryPropertyFlags flags)
{
	for (uint32_t i = 0; i < sMemory.memoryTypeCount; i++) {
		if ((bits & (1u << i)) && (sMemory.memoryTypes[i].propertyFlags & flags) == flags)
			return i;
	}
	fprintf(stderr, "vksparse: no memory type\n");
	exit(1);
}

static uint32_t
expected(uint32_t i, uint32_t seed)
{
	uint32_t x = i * 2654435761u ^ seed;
	x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
	return x | 1u;
}

int
main(int argc, char** argv)
{
	uint32_t rounds = argc > 1 ? atoi(argv[1]) : 50;
	uint64_t size = (uint64_t)(argc > 2 ? atoi(argv[2]) : 64) << 20;
	uint32_t poolBlocks = argc > 3 ? atoi(argv[3]) : 64;

	VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
	app.pApplicationName = "vksparse";
	app.apiVersion = VK_API_VERSION_1_1;
	VkInstanceCreateInfo iinfo = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
	iinfo.pApplicationInfo = &app;
	VkInstance instance;
	CHECK(vkCreateInstance(&iinfo, NULL, &instance));
	uint32_t count = 1;
	VkPhysicalDevice pdev;
	VkResult r = vkEnumeratePhysicalDevices(instance, &count, &pdev);
	if ((r != VK_SUCCESS && r != VK_INCOMPLETE) || count == 0) {
		fprintf(stderr, "vksparse: no device\n");
		return 1;
	}
	VkPhysicalDeviceProperties props;
	vkGetPhysicalDeviceProperties(pdev, &props);
	VkPhysicalDeviceFeatures features;
	vkGetPhysicalDeviceFeatures(pdev, &features);
	vkGetPhysicalDeviceMemoryProperties(pdev, &sMemory);
	printf("device: %s; sparseBinding %d, sparseResidencyBuffer %d, nonResidentStrict %d\n",
		props.deviceName, features.sparseBinding, features.sparseResidencyBuffer,
		props.sparseProperties.residencyNonResidentStrict);
	if (!features.sparseBinding || !features.sparseResidencyBuffer)
		return 1;

	uint32_t families = 8;
	VkQueueFamilyProperties family[8];
	vkGetPhysicalDeviceQueueFamilyProperties(pdev, &families, family);
	uint32_t queueFamily = 0;
	while (queueFamily < families && !((family[queueFamily].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT)
			&& (family[queueFamily].queueFlags & VK_QUEUE_COMPUTE_BIT)))
		queueFamily++;
	if (queueFamily == families) {
		fprintf(stderr, "vksparse: no queue family with sparse binding and compute\n");
		return 1;
	}
	float priority = 1.0f;
	VkDeviceQueueCreateInfo qinfo = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
	qinfo.queueFamilyIndex = queueFamily;
	qinfo.queueCount = 1;
	qinfo.pQueuePriorities = &priority;
	VkPhysicalDeviceFeatures enable = {};
	enable.sparseBinding = VK_TRUE;
	enable.sparseResidencyBuffer = VK_TRUE;
	VkDeviceCreateInfo dinfo = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
	dinfo.queueCreateInfoCount = 1;
	dinfo.pQueueCreateInfos = &qinfo;
	dinfo.pEnabledFeatures = &enable;
	CHECK(vkCreateDevice(pdev, &dinfo, NULL, &sDevice));
	VkQueue queue;
	vkGetDeviceQueue(sDevice, queueFamily, 0, &queue);

	/* the sparse buffer and the memory pool its blocks come from */
	VkBufferCreateInfo binfo = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
	binfo.flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT;
	binfo.size = size;
	binfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
	VkBuffer sparse;
	double t0 = now();
	CHECK(vkCreateBuffer(sDevice, &binfo, NULL, &sparse));
	double tCreate = now() - t0;
	VkMemoryRequirements req;
	vkGetBufferMemoryRequirements(sDevice, sparse, &req);
	const uint64_t block = req.alignment;
	const uint32_t blocks = size / block;
	if (poolBlocks > blocks)
		poolBlocks = blocks;
	printf("buffer: %llu MiB in %u blocks of %llu KiB (created in %.1f ms), pool of %u blocks\n",
		(unsigned long long)(size >> 20), blocks, (unsigned long long)(block >> 10),
		tCreate * 1000, poolBlocks);
	VkMemoryAllocateInfo minfo = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
	minfo.allocationSize = block * poolBlocks;
	minfo.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	VkDeviceMemory pool;
	CHECK(vkAllocateMemory(sDevice, &minfo, NULL, &pool));

	VkBufferCreateInfo hinfo = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
	hinfo.size = size;
	hinfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	VkBuffer host;
	CHECK(vkCreateBuffer(sDevice, &hinfo, NULL, &host));
	VkMemoryRequirements hreq;
	vkGetBufferMemoryRequirements(sDevice, host, &hreq);
	minfo.allocationSize = hreq.size;
	minfo.memoryTypeIndex = memory_type(hreq.memoryTypeBits,
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	VkDeviceMemory hostMemory;
	CHECK(vkAllocateMemory(sDevice, &minfo, NULL, &hostMemory));
	CHECK(vkBindBufferMemory(sDevice, host, hostMemory, 0));
	uint32_t* words;
	CHECK(vkMapMemory(sDevice, hostMemory, 0, VK_WHOLE_SIZE, 0, (void**)&words));

	/* the compute pipeline */
	VkDescriptorSetLayoutBinding binding = { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
		VK_SHADER_STAGE_COMPUTE_BIT, NULL };
	VkDescriptorSetLayoutCreateInfo dlinfo = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
	dlinfo.bindingCount = 1;
	dlinfo.pBindings = &binding;
	VkDescriptorSetLayout setLayout;
	CHECK(vkCreateDescriptorSetLayout(sDevice, &dlinfo, NULL, &setLayout));
	VkPushConstantRange range = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 8 };
	VkPipelineLayoutCreateInfo plinfo = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	plinfo.setLayoutCount = 1;
	plinfo.pSetLayouts = &setLayout;
	plinfo.pushConstantRangeCount = 1;
	plinfo.pPushConstantRanges = &range;
	VkPipelineLayout layout;
	CHECK(vkCreatePipelineLayout(sDevice, &plinfo, NULL, &layout));
	VkShaderModuleCreateInfo sminfo = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
	sminfo.codeSize = sizeof(spv_sparse_comp);
	sminfo.pCode = spv_sparse_comp;
	VkShaderModule module;
	CHECK(vkCreateShaderModule(sDevice, &sminfo, NULL, &module));
	VkComputePipelineCreateInfo cpinfo = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
	cpinfo.stage = (VkPipelineShaderStageCreateInfo){ VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
		NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, "main", NULL };
	cpinfo.layout = layout;
	VkPipeline pipeline;
	CHECK(vkCreateComputePipelines(sDevice, VK_NULL_HANDLE, 1, &cpinfo, NULL, &pipeline));
	VkDescriptorPoolSize psize = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
	VkDescriptorPoolCreateInfo dpinfo = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
	dpinfo.maxSets = 1;
	dpinfo.poolSizeCount = 1;
	dpinfo.pPoolSizes = &psize;
	VkDescriptorPool dpool;
	CHECK(vkCreateDescriptorPool(sDevice, &dpinfo, NULL, &dpool));
	VkDescriptorSetAllocateInfo dsinfo = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
	dsinfo.descriptorPool = dpool;
	dsinfo.descriptorSetCount = 1;
	dsinfo.pSetLayouts = &setLayout;
	VkDescriptorSet set;
	CHECK(vkAllocateDescriptorSets(sDevice, &dsinfo, &set));
	VkDescriptorBufferInfo dbuffer = { sparse, 0, VK_WHOLE_SIZE };
	VkWriteDescriptorSet write = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, set, 0, 0, 1,
		VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbuffer, NULL };
	vkUpdateDescriptorSets(sDevice, 1, &write, 0, NULL);

	VkCommandPoolCreateInfo pinfo = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
	pinfo.queueFamilyIndex = queueFamily;
	pinfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	VkCommandPool cpool;
	CHECK(vkCreateCommandPool(sDevice, &pinfo, NULL, &cpool));
	VkCommandBufferAllocateInfo cinfo = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
	cinfo.commandPool = cpool;
	cinfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	cinfo.commandBufferCount = 1;
	VkCommandBuffer cmd;
	CHECK(vkAllocateCommandBuffers(sDevice, &cinfo, &cmd));
	VkFenceCreateInfo finfo = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
	VkFence fence;
	CHECK(vkCreateFence(sDevice, &finfo, NULL, &fence));
	VkSemaphoreCreateInfo seminfo = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
	VkSemaphore bound;
	CHECK(vkCreateSemaphore(sDevice, &seminfo, NULL, &bound));

	int32_t* where = calloc(blocks, sizeof(int32_t));	/* pool block bound there, or -1 */
	for (uint32_t b = 0; b < blocks; b++)
		where[b] = -1;
	VkSparseMemoryBind* binds = calloc(blocks, sizeof(VkSparseMemoryBind));
	uint64_t wrongBound = 0, wrongUnbound = 0, bindOps = 0;
	double bindTime = 0, gpuTime = 0;
	for (uint32_t round = 0; round < rounds; round++) {
		/* a new random placement of the pool's blocks; everything else unbound */
		int32_t* next = malloc(blocks * sizeof(int32_t));
		for (uint32_t b = 0; b < blocks; b++)
			next[b] = -1;
		uint32_t placed = round % 5 == 4 ? poolBlocks / 2 : poolBlocks;
		for (uint32_t p = 0; p < placed; p++) {
			uint32_t b;
			do
				b = lcg() % blocks;
			while (next[b] >= 0);
			next[b] = p;
		}
		uint32_t n = 0;
		for (uint32_t b = 0; b < blocks; b++) {
			if (next[b] == where[b])
				continue;
			binds[n].resourceOffset = (uint64_t)b * block;
			binds[n].size = block;
			binds[n].memory = next[b] >= 0 ? pool : VK_NULL_HANDLE;
			binds[n].memoryOffset = next[b] >= 0 ? (uint64_t)next[b] * block : 0;
			n++;
		}
		free(where);
		where = next;
		VkSparseBufferMemoryBindInfo bufferBind = { sparse, n, binds };
		VkBindSparseInfo bsinfo = { VK_STRUCTURE_TYPE_BIND_SPARSE_INFO };
		bsinfo.bufferBindCount = 1;
		bsinfo.pBufferBinds = &bufferBind;
		bsinfo.signalSemaphoreCount = 1;
		bsinfo.pSignalSemaphores = &bound;
		double t = now();
		CHECK(vkQueueBindSparse(queue, 1, &bsinfo, VK_NULL_HANDLE));
		bindTime += now() - t;
		bindOps += n;

		uint32_t seed = 0x1000 + round;
		VkCommandBufferBeginInfo begin = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
		begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		CHECK(vkResetCommandBuffer(cmd, 0));
		CHECK(vkBeginCommandBuffer(cmd, &begin));
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
		uint32_t push[2] = { seed, 16 };
		vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 8, push);
		vkCmdDispatch(cmd, (uint32_t)(size / 4 / 16 / 256), 1, 1);
		VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_SHADER_WRITE_BIT,
			VK_ACCESS_TRANSFER_READ_BIT };
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
			VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
		VkBufferCopy copy = { 0, 0, size };
		vkCmdCopyBuffer(cmd, sparse, host, 1, &copy);
		VkMemoryBarrier hb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT,
			VK_ACCESS_HOST_READ_BIT };
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
			1, &hb, 0, NULL, 0, NULL);
		CHECK(vkEndCommandBuffer(cmd));
		VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
		VkSubmitInfo submit = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
		submit.waitSemaphoreCount = 1;
		submit.pWaitSemaphores = &bound;
		submit.pWaitDstStageMask = &waitStage;
		submit.commandBufferCount = 1;
		submit.pCommandBuffers = &cmd;
		t = now();
		CHECK(vkQueueSubmit(queue, 1, &submit, fence));
		CHECK(vkWaitForFences(sDevice, 1, &fence, VK_TRUE, UINT64_MAX));
		gpuTime += now() - t;
		CHECK(vkResetFences(sDevice, 1, &fence));

		const uint32_t perBlock = block / 4;
		for (uint32_t b = 0; b < blocks; b++) {
			const uint32_t* w = words + (uint64_t)b * perBlock;
			if (where[b] >= 0) {
				for (uint32_t i = 0; i < perBlock; i++) {
					if (w[i] != expected(b * perBlock + i, seed)) {
						wrongBound++;
						break;
					}
				}
			} else {
				for (uint32_t i = 0; i < perBlock; i++) {
					if (w[i] != 0) {
						wrongUnbound++;
						break;
					}
				}
			}
		}
	}
	printf("%u rounds: %llu block binds/unbinds (%.2f ms per vkQueueBindSparse), "
		"%.2f ms per fill+copy; wrong blocks: %llu bound, %llu unbound (%s)\n", rounds,
		(unsigned long long)bindOps, bindTime * 1000 / rounds, gpuTime * 1000 / rounds,
		(unsigned long long)wrongBound, (unsigned long long)wrongUnbound,
		wrongBound == 0 && wrongUnbound == 0 ? "PASS" : "FAIL");
	vkDeviceWaitIdle(sDevice);
	vkDestroyBuffer(sDevice, sparse, NULL);
	vkFreeMemory(sDevice, pool, NULL);
	vkDestroyDevice(sDevice, NULL);
	vkDestroyInstance(instance, NULL);
	return wrongBound == 0 && wrongUnbound == 0 ? 0 : 2;
}
