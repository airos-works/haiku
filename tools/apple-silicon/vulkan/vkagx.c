/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/* vkagx: a deterministic off-screen Vulkan render and compute check, the same
 * program on Fedora (honeykrisp on Linux' asahi driver) and on air/OS
 * (honeykrisp on apple_agx), so that their frames can be compared.
 *
 * Draws <triangles> textured, depth-tested triangles (positions, colours and
 * texture coordinates from a fixed generator, all exactly representable, no
 * trigonometry anywhere) into a <width>x<height> RGBA8 target <frames> times,
 * each frame shifted a little, then reads the last frame back and prints its
 * FNV-1a hash. A compute shader fills 1M words with an integer hash and the
 * result is checked against the CPU's. GPU time per frame from timestamps.
 *
 * usage: vkagx [frames] [width] [height] [triangles] [samples 1|4]
 *   VKAGX_PPM=file    write the last frame
 *   VKAGX_DEVICE=n    the n-th physical device
 *
 * Shaders: glslangValidator -V --vn spv_<name> -o spv_<name>.h <name>
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <vulkan/vulkan.h>

#include "spv_scene_vert.h"
#include "spv_scene_frag.h"
#include "spv_fill_comp.h"

#define CHECK(call) do { VkResult _r = (call); if (_r != VK_SUCCESS) { \
	fprintf(stderr, "vkagx: %s failed (%d) at line %d\n", #call, _r, __LINE__); exit(1); } } while (0)

static VkDevice sDevice;
static VkPhysicalDeviceMemoryProperties sMemory;

static double
now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static uint32_t sSeed = 12345;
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
	fprintf(stderr, "vkagx: no memory type for %x\n", flags);
	exit(1);
}

static VkDeviceMemory
allocate(VkMemoryRequirements req, VkMemoryPropertyFlags flags)
{
	VkMemoryAllocateInfo info = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
	info.allocationSize = req.size;
	info.memoryTypeIndex = memory_type(req.memoryTypeBits, flags);
	VkDeviceMemory memory;
	CHECK(vkAllocateMemory(sDevice, &info, NULL, &memory));
	return memory;
}

static VkBuffer
make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkDeviceMemory* memory, void** map)
{
	VkBufferCreateInfo info = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
	info.size = size;
	info.usage = usage;
	VkBuffer buffer;
	CHECK(vkCreateBuffer(sDevice, &info, NULL, &buffer));
	VkMemoryRequirements req;
	vkGetBufferMemoryRequirements(sDevice, buffer, &req);
	*memory = allocate(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	CHECK(vkBindBufferMemory(sDevice, buffer, *memory, 0));
	if (map != NULL)
		CHECK(vkMapMemory(sDevice, *memory, 0, VK_WHOLE_SIZE, 0, map));
	return buffer;
}

static VkImage
make_image(VkFormat format, uint32_t width, uint32_t height, VkSampleCountFlagBits samples,
	VkImageUsageFlags usage, VkImageAspectFlags aspect, VkImageView* view)
{
	VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
	info.imageType = VK_IMAGE_TYPE_2D;
	info.format = format;
	info.extent = (VkExtent3D){ width, height, 1 };
	info.mipLevels = 1;
	info.arrayLayers = 1;
	info.samples = samples;
	info.tiling = VK_IMAGE_TILING_OPTIMAL;
	info.usage = usage;
	VkImage image;
	CHECK(vkCreateImage(sDevice, &info, NULL, &image));
	VkMemoryRequirements req;
	vkGetImageMemoryRequirements(sDevice, image, &req);
	VkDeviceMemory memory = allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	CHECK(vkBindImageMemory(sDevice, image, memory, 0));
	VkImageViewCreateInfo vinfo = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
	vinfo.image = image;
	vinfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
	vinfo.format = format;
	vinfo.subresourceRange = (VkImageSubresourceRange){ aspect, 0, 1, 0, 1 };
	CHECK(vkCreateImageView(sDevice, &vinfo, NULL, view));
	return image;
}

static VkShaderModule
shader(const uint32_t* code, size_t size)
{
	VkShaderModuleCreateInfo info = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
	info.codeSize = size;
	info.pCode = code;
	VkShaderModule module;
	CHECK(vkCreateShaderModule(sDevice, &info, NULL, &module));
	return module;
}

static void
barrier(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect, VkImageLayout from,
	VkImageLayout to, VkAccessFlags src, VkAccessFlags dst, VkPipelineStageFlags srcStage,
	VkPipelineStageFlags dstStage)
{
	VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
	b.srcAccessMask = src;
	b.dstAccessMask = dst;
	b.oldLayout = from;
	b.newLayout = to;
	b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.image = image;
	b.subresourceRange = (VkImageSubresourceRange){ aspect, 0, 1, 0, 1 };
	vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, NULL, 0, NULL, 1, &b);
}

static uint32_t
compute_expected(uint32_t i, uint32_t seed)
{
	uint32_t x = i * 2654435761u ^ seed;
	x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
	return x + (i << 3);
}

struct vertex { float pos[3]; float color[4]; float uv[2]; };

int
main(int argc, char** argv)
{
	uint32_t frames = argc > 1 ? atoi(argv[1]) : 100;
	uint32_t width = argc > 2 ? atoi(argv[2]) : 1024;
	uint32_t height = argc > 3 ? atoi(argv[3]) : 768;
	uint32_t triangles = argc > 4 ? atoi(argv[4]) : 300;
	VkSampleCountFlagBits samples = argc > 5 && atoi(argv[5]) == 4
		? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_1_BIT;
	const VkFormat colorFormat = VK_FORMAT_R8G8B8A8_UNORM;
	const VkFormat depthFormat = VK_FORMAT_D32_SFLOAT;

	VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
	app.pApplicationName = "vkagx";
	app.apiVersion = VK_API_VERSION_1_1;
	VkInstanceCreateInfo iinfo = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
	iinfo.pApplicationInfo = &app;
	VkInstance instance;
	CHECK(vkCreateInstance(&iinfo, NULL, &instance));

	uint32_t count = 0;
	CHECK(vkEnumeratePhysicalDevices(instance, &count, NULL));
	if (count == 0) {
		fprintf(stderr, "vkagx: no physical device\n");
		return 1;
	}
	VkPhysicalDevice devices[8];
	if (count > 8)
		count = 8;
	CHECK(vkEnumeratePhysicalDevices(instance, &count, devices));
	uint32_t which = getenv("VKAGX_DEVICE") ? atoi(getenv("VKAGX_DEVICE")) : 0;
	if (which >= count)
		which = 0;
	VkPhysicalDevice pdev = devices[which];
	VkPhysicalDeviceDriverProperties driver = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
	VkPhysicalDeviceProperties2 props = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
	props.pNext = &driver;
	vkGetPhysicalDeviceProperties2(pdev, &props);
	vkGetPhysicalDeviceMemoryProperties(pdev, &sMemory);
	printf("device: %s, Vulkan %u.%u.%u, %s %s\n", props.properties.deviceName,
		VK_API_VERSION_MAJOR(props.properties.apiVersion),
		VK_API_VERSION_MINOR(props.properties.apiVersion),
		VK_API_VERSION_PATCH(props.properties.apiVersion), driver.driverName, driver.driverInfo);

	uint32_t families = 0;
	vkGetPhysicalDeviceQueueFamilyProperties(pdev, &families, NULL);
	VkQueueFamilyProperties family[8];
	if (families > 8)
		families = 8;
	vkGetPhysicalDeviceQueueFamilyProperties(pdev, &families, family);
	uint32_t queueFamily = 0;
	while (queueFamily < families && !(family[queueFamily].queueFlags & VK_QUEUE_GRAPHICS_BIT))
		queueFamily++;
	float priority = 1.0f;
	VkDeviceQueueCreateInfo qinfo = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
	qinfo.queueFamilyIndex = queueFamily;
	qinfo.queueCount = 1;
	qinfo.pQueuePriorities = &priority;
	VkDeviceCreateInfo dinfo = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
	dinfo.queueCreateInfoCount = 1;
	dinfo.pQueueCreateInfos = &qinfo;
	CHECK(vkCreateDevice(pdev, &dinfo, NULL, &sDevice));
	VkQueue queue;
	vkGetDeviceQueue(sDevice, queueFamily, 0, &queue);

	VkCommandPoolCreateInfo pinfo = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
	pinfo.queueFamilyIndex = queueFamily;
	pinfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	VkCommandPool pool;
	CHECK(vkCreateCommandPool(sDevice, &pinfo, NULL, &pool));
	VkCommandBuffer cmds[2];
	VkCommandBufferAllocateInfo cinfo = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
	cinfo.commandPool = pool;
	cinfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	cinfo.commandBufferCount = 2;
	CHECK(vkAllocateCommandBuffers(sDevice, &cinfo, cmds));
	VkFenceCreateInfo finfo = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
	finfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
	VkFence fences[2];
	CHECK(vkCreateFence(sDevice, &finfo, NULL, &fences[0]));
	CHECK(vkCreateFence(sDevice, &finfo, NULL, &fences[1]));

	/* the scene's geometry and texture */
	VkDeviceMemory vmem, tmem, rmem, cmem;
	struct vertex* verts;
	VkBuffer vbuf = make_buffer(sizeof(struct vertex) * 3 * triangles,
		VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, &vmem, (void**)&verts);
	for (uint32_t i = 0; i < triangles * 3; i++) {
		struct vertex* v = &verts[i];
		v->pos[0] = (float)((int)(lcg() % 513) - 256) / 256.0f;
		v->pos[1] = (float)((int)(lcg() % 513) - 256) / 256.0f;
		v->pos[2] = (float)(lcg() % 1024) / 1024.0f;
		for (int c = 0; c < 4; c++)
			v->color[c] = (float)(lcg() % 256) / 255.0f;
		v->uv[0] = (float)(lcg() % 129) / 64.0f;
		v->uv[1] = (float)(lcg() % 129) / 64.0f;
	}
	const uint32_t texSize = 256;
	uint8_t* texels;
	VkBuffer tbuf = make_buffer(texSize * texSize * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &tmem,
		(void**)&texels);
	for (uint32_t y = 0; y < texSize; y++) {
		for (uint32_t x = 0; x < texSize; x++) {
			uint8_t* t = texels + (y * texSize + x) * 4;
			t[0] = (x ^ y) & 0xff;
			t[1] = (x * 3) & 0xff;
			t[2] = (y * 5) & 0xff;
			t[3] = ((x + y) >> 1) & 0xff;
		}
	}
	VkImageView texView, colorView, msView = VK_NULL_HANDLE, depthView;
	VkImage tex = make_image(VK_FORMAT_R8G8B8A8_UNORM, texSize, texSize, VK_SAMPLE_COUNT_1_BIT,
		VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT,
		&texView);
	VkImage color = make_image(colorFormat, width, height, VK_SAMPLE_COUNT_1_BIT,
		VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
		VK_IMAGE_ASPECT_COLOR_BIT, &colorView);
	if (samples != VK_SAMPLE_COUNT_1_BIT) {
		make_image(colorFormat, width, height, samples, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
			VK_IMAGE_ASPECT_COLOR_BIT, &msView);
	}
	make_image(depthFormat, width, height, samples, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
		VK_IMAGE_ASPECT_DEPTH_BIT, &depthView);
	uint8_t* readback;
	VkBuffer rbuf = make_buffer((VkDeviceSize)width * height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
		&rmem, (void**)&readback);

	VkSamplerCreateInfo sinfo = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
	sinfo.magFilter = sinfo.minFilter = VK_FILTER_LINEAR;
	sinfo.addressModeU = sinfo.addressModeV = sinfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
	sinfo.maxLod = 0.0f;
	VkSampler sampler;
	CHECK(vkCreateSampler(sDevice, &sinfo, NULL, &sampler));

	/* render pass, pipeline */
	VkAttachmentDescription att[3] = {};
	att[0].format = colorFormat;
	att[0].samples = samples;
	att[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	att[0].storeOp = samples == VK_SAMPLE_COUNT_1_BIT ? VK_ATTACHMENT_STORE_OP_STORE
		: VK_ATTACHMENT_STORE_OP_DONT_CARE;
	att[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	att[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	att[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	att[0].finalLayout = samples == VK_SAMPLE_COUNT_1_BIT ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
		: VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	att[1] = att[0];
	att[1].format = depthFormat;
	att[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	att[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
	att[2] = att[0];
	att[2].samples = VK_SAMPLE_COUNT_1_BIT;
	att[2].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	att[2].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	att[2].finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	VkAttachmentReference colorRef = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
	VkAttachmentReference depthRef = { 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
	VkAttachmentReference resolveRef = { 2, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
	VkSubpassDescription sub = {};
	sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	sub.colorAttachmentCount = 1;
	sub.pColorAttachments = &colorRef;
	sub.pDepthStencilAttachment = &depthRef;
	if (samples != VK_SAMPLE_COUNT_1_BIT)
		sub.pResolveAttachments = &resolveRef;
	VkRenderPassCreateInfo rinfo = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
	rinfo.attachmentCount = samples == VK_SAMPLE_COUNT_1_BIT ? 2 : 3;
	rinfo.pAttachments = att;
	rinfo.subpassCount = 1;
	rinfo.pSubpasses = &sub;
	VkRenderPass pass;
	CHECK(vkCreateRenderPass(sDevice, &rinfo, NULL, &pass));
	VkImageView views[3] = { samples == VK_SAMPLE_COUNT_1_BIT ? colorView : msView, depthView,
		colorView };
	VkFramebufferCreateInfo fbinfo = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
	fbinfo.renderPass = pass;
	fbinfo.attachmentCount = rinfo.attachmentCount;
	fbinfo.pAttachments = views;
	fbinfo.width = width;
	fbinfo.height = height;
	fbinfo.layers = 1;
	VkFramebuffer framebuffer;
	CHECK(vkCreateFramebuffer(sDevice, &fbinfo, NULL, &framebuffer));

	VkDescriptorSetLayoutBinding binding = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
		VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
	VkDescriptorSetLayoutCreateInfo dlinfo = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
	dlinfo.bindingCount = 1;
	dlinfo.pBindings = &binding;
	VkDescriptorSetLayout setLayout, compLayout;
	CHECK(vkCreateDescriptorSetLayout(sDevice, &dlinfo, NULL, &setLayout));
	VkDescriptorSetLayoutBinding cbinding = { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
		VK_SHADER_STAGE_COMPUTE_BIT, NULL };
	dlinfo.pBindings = &cbinding;
	CHECK(vkCreateDescriptorSetLayout(sDevice, &dlinfo, NULL, &compLayout));
	VkPushConstantRange range = { VK_SHADER_STAGE_VERTEX_BIT, 0, 16 };
	VkPipelineLayoutCreateInfo plinfo = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	plinfo.setLayoutCount = 1;
	plinfo.pSetLayouts = &setLayout;
	plinfo.pushConstantRangeCount = 1;
	plinfo.pPushConstantRanges = &range;
	VkPipelineLayout layout, compPipelineLayout;
	CHECK(vkCreatePipelineLayout(sDevice, &plinfo, NULL, &layout));
	VkPushConstantRange crange = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 4 };
	plinfo.pSetLayouts = &compLayout;
	plinfo.pPushConstantRanges = &crange;
	CHECK(vkCreatePipelineLayout(sDevice, &plinfo, NULL, &compPipelineLayout));

	VkPipelineShaderStageCreateInfo stages[2] = {
		{ VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT,
			shader(spv_scene_vert, sizeof(spv_scene_vert)), "main", NULL },
		{ VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT,
			shader(spv_scene_frag, sizeof(spv_scene_frag)), "main", NULL },
	};
	VkVertexInputBindingDescription vbind = { 0, sizeof(struct vertex), VK_VERTEX_INPUT_RATE_VERTEX };
	VkVertexInputAttributeDescription vattr[3] = {
		{ 0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0 },
		{ 1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 12 },
		{ 2, 0, VK_FORMAT_R32G32_SFLOAT, 28 },
	};
	VkPipelineVertexInputStateCreateInfo vinput = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
	vinput.vertexBindingDescriptionCount = 1;
	vinput.pVertexBindingDescriptions = &vbind;
	vinput.vertexAttributeDescriptionCount = 3;
	vinput.pVertexAttributeDescriptions = vattr;
	VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
	ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	VkViewport viewport = { 0, 0, (float)width, (float)height, 0, 1 };
	VkRect2D scissor = { { 0, 0 }, { width, height } };
	VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
	vp.viewportCount = 1;
	vp.pViewports = &viewport;
	vp.scissorCount = 1;
	vp.pScissors = &scissor;
	VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
	rs.polygonMode = VK_POLYGON_MODE_FILL;
	rs.cullMode = VK_CULL_MODE_NONE;
	rs.lineWidth = 1.0f;
	VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
	ms.rasterizationSamples = samples;
	VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
	ds.depthTestEnable = VK_TRUE;
	ds.depthWriteEnable = VK_TRUE;
	ds.depthCompareOp = VK_COMPARE_OP_LESS;
	VkPipelineColorBlendAttachmentState blend = {};
	blend.blendEnable = VK_TRUE;
	blend.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
	blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	blend.colorBlendOp = VK_BLEND_OP_ADD;
	blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
	blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
	blend.alphaBlendOp = VK_BLEND_OP_ADD;
	blend.colorWriteMask = 0xf;
	VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
	cb.attachmentCount = 1;
	cb.pAttachments = &blend;
	VkGraphicsPipelineCreateInfo gpinfo = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
	gpinfo.stageCount = 2;
	gpinfo.pStages = stages;
	gpinfo.pVertexInputState = &vinput;
	gpinfo.pInputAssemblyState = &ia;
	gpinfo.pViewportState = &vp;
	gpinfo.pRasterizationState = &rs;
	gpinfo.pMultisampleState = &ms;
	gpinfo.pDepthStencilState = &ds;
	gpinfo.pColorBlendState = &cb;
	gpinfo.layout = layout;
	gpinfo.renderPass = pass;
	VkPipeline pipeline, compPipeline;
	double t0 = now();
	CHECK(vkCreateGraphicsPipelines(sDevice, VK_NULL_HANDLE, 1, &gpinfo, NULL, &pipeline));
	VkComputePipelineCreateInfo cpinfo = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
	cpinfo.stage = (VkPipelineShaderStageCreateInfo){ VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
		NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, shader(spv_fill_comp, sizeof(spv_fill_comp)), "main", NULL };
	cpinfo.layout = compPipelineLayout;
	CHECK(vkCreateComputePipelines(sDevice, VK_NULL_HANDLE, 1, &cpinfo, NULL, &compPipeline));
	printf("pipelines: %.1f ms\n", (now() - t0) * 1000);

	VkDescriptorPoolSize sizes[2] = { { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 },
		{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 } };
	VkDescriptorPoolCreateInfo dpinfo = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
	dpinfo.maxSets = 2;
	dpinfo.poolSizeCount = 2;
	dpinfo.pPoolSizes = sizes;
	VkDescriptorPool dpool;
	CHECK(vkCreateDescriptorPool(sDevice, &dpinfo, NULL, &dpool));
	VkDescriptorSetLayout setLayouts[2] = { setLayout, compLayout };
	VkDescriptorSetAllocateInfo dsinfo = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
	dsinfo.descriptorPool = dpool;
	dsinfo.descriptorSetCount = 2;
	dsinfo.pSetLayouts = setLayouts;
	VkDescriptorSet sets[2];
	CHECK(vkAllocateDescriptorSets(sDevice, &dsinfo, sets));
	const uint32_t words = 1 << 20;
	uint32_t* compOut;
	VkBuffer cbuf = make_buffer(words * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &cmem,
		(void**)&compOut);
	memset(compOut, 0, words * 4);
	VkDescriptorImageInfo dimage = { sampler, texView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
	VkDescriptorBufferInfo dbuffer = { cbuf, 0, VK_WHOLE_SIZE };
	VkWriteDescriptorSet writes[2] = {
		{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, sets[0], 0, 0, 1,
			VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &dimage, NULL, NULL },
		{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, sets[1], 0, 0, 1,
			VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbuffer, NULL },
	};
	vkUpdateDescriptorSets(sDevice, 2, writes, 0, NULL);

	VkQueryPoolCreateInfo qpinfo = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
	qpinfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
	qpinfo.queryCount = 4;
	VkQueryPool queries;
	CHECK(vkCreateQueryPool(sDevice, &qpinfo, NULL, &queries));

	/* the texture upload and the compute check, once */
	VkCommandBufferBeginInfo begin = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	VkSubmitInfo submit = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
	submit.commandBufferCount = 1;
	CHECK(vkWaitForFences(sDevice, 1, &fences[0], VK_TRUE, UINT64_MAX));
	CHECK(vkResetFences(sDevice, 1, &fences[0]));
	CHECK(vkBeginCommandBuffer(cmds[0], &begin));
	barrier(cmds[0], tex, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
		VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
		VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
	VkBufferImageCopy copy = {};
	copy.imageSubresource = (VkImageSubresourceLayers){ VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
	copy.imageExtent = (VkExtent3D){ texSize, texSize, 1 };
	vkCmdCopyBufferToImage(cmds[0], tbuf, tex, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
	barrier(cmds[0], tex, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
		VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
		VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
	const uint32_t seed = 0x5eed1234u;
	vkCmdBindPipeline(cmds[0], VK_PIPELINE_BIND_POINT_COMPUTE, compPipeline);
	vkCmdBindDescriptorSets(cmds[0], VK_PIPELINE_BIND_POINT_COMPUTE, compPipelineLayout, 0, 1,
		&sets[1], 0, NULL);
	vkCmdPushConstants(cmds[0], compPipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &seed);
	vkCmdDispatch(cmds[0], words / 64, 1, 1);
	VkMemoryBarrier hostBarrier = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL,
		VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT };
	vkCmdPipelineBarrier(cmds[0], VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hostBarrier, 0, NULL, 0, NULL);
	CHECK(vkEndCommandBuffer(cmds[0]));
	submit.pCommandBuffers = &cmds[0];
	CHECK(vkQueueSubmit(queue, 1, &submit, fences[0]));
	CHECK(vkWaitForFences(sDevice, 1, &fences[0], VK_TRUE, UINT64_MAX));
	uint32_t bad = 0;
	for (uint32_t i = 0; i < words; i++) {
		if (compOut[i] != compute_expected(i, seed))
			bad++;
	}
	printf("compute: %u of %u words wrong%s\n", bad, words, bad == 0 ? " (PASS)" : " (FAIL)");

	/* the frames, two in flight */
	double gpuTotal = 0;
	uint32_t gpuCount = 0;
	t0 = now();
	for (uint32_t frame = 0; frame < frames; frame++) {
		uint32_t slot = frame & 1;
		CHECK(vkWaitForFences(sDevice, 1, &fences[slot], VK_TRUE, UINT64_MAX));
		if (frame >= 2) {
			uint64_t ts[2];
			if (vkGetQueryPoolResults(sDevice, queries, slot * 2, 2, sizeof(ts), ts, 8,
					VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
				gpuTotal += (ts[1] - ts[0]) * (double)props.properties.limits.timestampPeriod;
				gpuCount++;
			}
		}
		CHECK(vkResetFences(sDevice, 1, &fences[slot]));
		VkCommandBuffer cmd = cmds[slot];
		CHECK(vkResetCommandBuffer(cmd, 0));
		CHECK(vkBeginCommandBuffer(cmd, &begin));
		vkCmdResetQueryPool(cmd, queries, slot * 2, 2);
		vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, queries, slot * 2);
		VkClearValue clear[3];
		clear[0].color = (VkClearColorValue){ { 0.25f, 0.5f, 0.75f, 1.0f } };
		clear[1].depthStencil = (VkClearDepthStencilValue){ 1.0f, 0 };
		clear[2] = clear[0];
		VkRenderPassBeginInfo rpbegin = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
		rpbegin.renderPass = pass;
		rpbegin.framebuffer = framebuffer;
		rpbegin.renderArea = scissor;
		rpbegin.clearValueCount = rinfo.attachmentCount;
		rpbegin.pClearValues = clear;
		vkCmdBeginRenderPass(cmd, &rpbegin, VK_SUBPASS_CONTENTS_INLINE);
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &sets[0], 0,
			NULL);
		VkDeviceSize offset = 0;
		vkCmdBindVertexBuffers(cmd, 0, 1, &vbuf, &offset);
		/* four copies of the scene, shifted per frame by exact amounts */
		for (int copyIndex = 0; copyIndex < 4; copyIndex++) {
			float push[4] = { (float)((int)(frame % 64) - 32) / 256.0f + (copyIndex & 1) * 0.25f,
				(float)((int)(frame % 32) - 16) / 512.0f + (copyIndex >> 1) * 0.25f,
				0.75f, 0 };
			vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 16, push);
			vkCmdDraw(cmd, triangles * 3, 1, 0, 0);
		}
		vkCmdEndRenderPass(cmd);
		vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, slot * 2 + 1);
		if (frame == frames - 1) {
			VkBufferImageCopy back = {};
			back.imageSubresource = (VkImageSubresourceLayers){ VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
			back.imageExtent = (VkExtent3D){ width, height, 1 };
			vkCmdCopyImageToBuffer(cmd, color, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rbuf, 1, &back);
			VkMemoryBarrier hb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL,
				VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT };
			vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
				0, 1, &hb, 0, NULL, 0, NULL);
		}
		CHECK(vkEndCommandBuffer(cmd));
		submit.pCommandBuffers = &cmd;
		CHECK(vkQueueSubmit(queue, 1, &submit, fences[slot]));
	}
	CHECK(vkWaitForFences(sDevice, 2, fences, VK_TRUE, UINT64_MAX));
	double elapsed = now() - t0;

	uint32_t hash = 2166136261u;
	for (size_t i = 0; i < (size_t)width * height * 4; i++)
		hash = (hash ^ readback[i]) * 16777619u;
	printf("frames: %u at %ux%u, %u triangles x4, %d sample(s): %.1f frames/s, GPU %.1f us/frame\n",
		frames, width, height, triangles, samples, frames / elapsed,
		gpuCount ? gpuTotal / gpuCount / 1000.0 : 0.0);
	printf("hash %08x\n", hash);
	const char* ppm = getenv("VKAGX_PPM");
	if (ppm != NULL) {
		FILE* f = fopen(ppm, "wb");
		if (f != NULL) {
			fprintf(f, "P6\n%u %u\n255\n", width, height);
			for (size_t i = 0; i < (size_t)width * height; i++)
				fwrite(readback + i * 4, 1, 3, f);
			fclose(f);
		}
	}
	vkDeviceWaitIdle(sDevice);
	return 0;
}
