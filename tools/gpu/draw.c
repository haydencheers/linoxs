// SPDX-License-Identifier: GPL-2.0
/*
 * Draws with Vulkan and without a window, to compare GPUs (plan G.4):
 *   draw DEVICE SCENE FRAMES OUT.ppm
 * DEVICE: part of its name. SCENE: shade (a fractal: the work is per pixel),
 * tris (a million triangles with depth in one call), calls (10,000 calls of
 * 3 vertices, each with other constants: the work is per command), read (a
 * small picture that the CPU reads each time: the way there and back).
 * Or `full`: takes memory that the CPU can see until there is no more; `own`:
 * memory that only the GPU sees, to 64 GB.
 * 1920 x 1080; `read` 64 x 64. Built in an environment by gpu-test.sh.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vulkan/vulkan.h>

#define CK(x) do { VkResult r_ = (x); if (r_) { fprintf(stderr, "%s: %d\n", #x, r_); exit(1); } } while (0)

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static VkDevice d;
static VkPhysicalDeviceMemoryProperties mp;

static VkDeviceMemory memory(VkMemoryRequirements r, VkMemoryPropertyFlags want)
{
	VkDeviceMemory m;
	uint32_t t = 0;
	while (!(r.memoryTypeBits >> t & 1) || (mp.memoryTypes[t].propertyFlags & want) != want)
		if (++t == mp.memoryTypeCount)
			exit(3);
	CK(vkAllocateMemory(d, &(VkMemoryAllocateInfo){ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, r.size, t }, NULL, &m));
	return m;
}

static VkShaderModule shader(const char *file)
{
	static uint32_t b[65536];
	FILE *f = fopen(file, "rb");
	size_t n = f ? fread(b, 1, sizeof(b), f) : 0;
	VkShaderModule m;
	CK(vkCreateShaderModule(d, &(VkShaderModuleCreateInfo){ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, n, b }, NULL, &m));
	return m;
}

static VkImageView picture(VkFormat f, uint32_t w, uint32_t h, VkImageUsageFlags u, VkImageAspectFlags a, VkImage *i)
{
	VkMemoryRequirements r;
	VkImageView v;
	CK(vkCreateImage(d, &(VkImageCreateInfo){ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, f, { w, h, 1 }, 1, 1, 1,
		VK_IMAGE_TILING_OPTIMAL, u }, NULL, i));
	vkGetImageMemoryRequirements(d, *i, &r);
	CK(vkBindImageMemory(d, *i, memory(r, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT), 0));
	CK(vkCreateImageView(d, &(VkImageViewCreateInfo){ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, *i, VK_IMAGE_VIEW_TYPE_2D, f, { 0 },
		{ a, 0, 1, 0, 1 } }, NULL, &v));
	return v;
}

int main(int argc, char **argv)
{
	if (argc < 5)
		return 2;
	const char *scene = argv[2];
	int frames = atoi(argv[3]), mode = !strcmp(scene, "shade") || !strcmp(scene, "read") ? 0 : !strcmp(scene, "tris") ? 1 : 2;
	uint32_t W = strcmp(scene, "read") ? 1920 : 64, H = strcmp(scene, "read") ? 1080 : 64;
	VkInstance in;
	CK(vkCreateInstance(&(VkInstanceCreateInfo){ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
		.pApplicationInfo = &(VkApplicationInfo){ VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1 } }, NULL, &in));
	VkPhysicalDevice all[8], p = NULL;
	VkPhysicalDeviceProperties pr;
	uint32_t n = 8;
	CK(vkEnumeratePhysicalDevices(in, &n, all));
	for (uint32_t i = 0; i < n && !p; i++) {
		vkGetPhysicalDeviceProperties(all[i], &pr);
		if (strstr(pr.deviceName, argv[1]))
			p = all[i];
	}
	if (!p)
		return fprintf(stderr, "no device %s\n", argv[1]), 1;
	vkGetPhysicalDeviceMemoryProperties(p, &mp);
	float one = 1;
	CK(vkCreateDevice(p, &(VkDeviceCreateInfo){ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1,
		.pQueueCreateInfos = &(VkDeviceQueueCreateInfo){ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &one } }, NULL, &d));
	VkQueue q;
	vkGetDeviceQueue(d, 0, 0, &q);

	if (!strcmp(scene, "own")) {
		uint32_t t = 0, k = 0;
		VkDeviceMemory m;
		VkResult e = 0;
		while (mp.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
			t++;
		printf("heap %llu MB\n", (unsigned long long)(mp.memoryHeaps[mp.memoryTypes[t].heapIndex].size >> 20));
		fflush(stdout);
		for (; k < 256 && !e; k++)
			e = vkAllocateMemory(d, &(VkMemoryAllocateInfo){ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, 256 << 20, t }, NULL, &m);
		vkDeviceWaitIdle(d);
		printf("own: %u MB, error %d\n", k * 256, e);
		return 0;
	}

	if (!strcmp(scene, "full")) {
		static VkDeviceMemory got[4096];
		uint32_t t = 0, k = 0;
		VkResult e = 0;
		while (!(mp.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
			t++;
		for (; k < 4096; k++) {
			void *at;
			e = vkAllocateMemory(d, &(VkMemoryAllocateInfo){ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, 32 << 20, t }, NULL, &got[k]);
			if (!e)
				e = vkMapMemory(d, got[k], 0, VK_WHOLE_SIZE, 0, &at);
			if (e)
				break;
			memset(at, 1, 32 << 20);
		}
		printf("full after %u MB, error %d\n", k * 32, e);
		while (k)
			vkFreeMemory(d, got[--k], NULL);
		vkDestroyDevice(d, NULL);
		return 0;
	}

	VkImage img, zimg;
	VkImageView v[2];
	v[0] = picture(VK_FORMAT_R8G8B8A8_UNORM, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT, &img);
	v[1] = picture(VK_FORMAT_D32_SFLOAT, W, H, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, &zimg);
	VkBuffer buf;
	VkMemoryRequirements r;
	CK(vkCreateBuffer(d, &(VkBufferCreateInfo){ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT }, NULL, &buf));
	vkGetBufferMemoryRequirements(d, buf, &r);
	VkDeviceMemory m = memory(r, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
	CK(vkBindBufferMemory(d, buf, m, 0));
	unsigned char *out;
	CK(vkMapMemory(d, m, 0, VK_WHOLE_SIZE, 0, (void **)&out));

	VkRenderPass rp;
	VkAttachmentDescription at[2] = {
		{ 0, VK_FORMAT_R8G8B8A8_UNORM, 1, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
		  VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL },
		{ 0, VK_FORMAT_D32_SFLOAT, 1, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
		  VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL } };
	VkAttachmentReference c0 = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL }, z0 = { 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
	VkSubpassDependency dep = { 0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
		VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT };
	VkSubpassDescription sp = { .colorAttachmentCount = 1, .pColorAttachments = &c0, .pDepthStencilAttachment = &z0 };
	CK(vkCreateRenderPass(d, &(VkRenderPassCreateInfo){ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, 2, at, 1, &sp, 1, &dep }, NULL, &rp));
	VkFramebuffer fb;
	CK(vkCreateFramebuffer(d, &(VkFramebufferCreateInfo){ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, rp, 2, v, W, H, 1 }, NULL, &fb));

	struct { float time; int mode; float a, b; } k = { 0, mode, 0, 0 };
	VkPipelineLayout pl;
	VkPushConstantRange pc = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(k) };
	CK(vkCreatePipelineLayout(d, &(VkPipelineLayoutCreateInfo){ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc }, NULL, &pl));
	VkPipelineShaderStageCreateInfo st[2] = {
		{ VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, shader("draw.vert.spv"), "main" },
		{ VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, shader("draw.frag.spv"), "main" } };
	VkViewport vp = { 0, 0, (float)W, (float)H, 0, 1 };
	VkRect2D sc = { { 0, 0 }, { W, H } };
	VkPipelineColorBlendAttachmentState ba = { .colorWriteMask = 15 };
	VkPipeline pipe;
	CK(vkCreateGraphicsPipelines(d, NULL, 1, &(VkGraphicsPipelineCreateInfo){ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 2, .pStages = st,
		.pVertexInputState = &(VkPipelineVertexInputStateCreateInfo){ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO },
		.pInputAssemblyState = &(VkPipelineInputAssemblyStateCreateInfo){ VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST },
		.pViewportState = &(VkPipelineViewportStateCreateInfo){ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, &vp, 1, &sc },
		.pRasterizationState = &(VkPipelineRasterizationStateCreateInfo){ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1 },
		.pMultisampleState = &(VkPipelineMultisampleStateCreateInfo){ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = 1 },
		.pDepthStencilState = &(VkPipelineDepthStencilStateCreateInfo){ VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = 1, .depthWriteEnable = 1, .depthCompareOp = VK_COMPARE_OP_LESS },
		.pColorBlendState = &(VkPipelineColorBlendStateCreateInfo){ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &ba },
		.layout = pl, .renderPass = rp }, NULL, &pipe));

	VkCommandPool cp;
	CK(vkCreateCommandPool(d, &(VkCommandPoolCreateInfo){ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT }, NULL, &cp));
	VkCommandBuffer c;
	CK(vkAllocateCommandBuffers(d, &(VkCommandBufferAllocateInfo){ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, 0, 1 }, &c));
	VkFence fence;
	CK(vkCreateFence(d, &(VkFenceCreateInfo){ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }, NULL, &fence));
	double t0 = 0;
	for (int f = -2; f < frames; f++) {	/* two to warm up */
		if (!f)
			t0 = now();
		k.time = (float)(f < 0 ? 0 : f) / 60;
		CK(vkBeginCommandBuffer(c, &(VkCommandBufferBeginInfo){ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT }));
		VkClearValue cv[2] = { { .color = { { 0.1f, 0.1f, 0.2f, 1 } } }, { .depthStencil = { 1, 0 } } };
		vkCmdBeginRenderPass(c, &(VkRenderPassBeginInfo){ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, rp, fb, sc, 2, cv }, VK_SUBPASS_CONTENTS_INLINE);
		vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
		for (int i = 0; i < (mode == 2 ? 10000 : 1); i++) {
			k.a = (float)(i % 125) / 125;
			k.b = (float)(i / 125) / 80;
			vkCmdPushConstants(c, pl, pc.stageFlags, 0, sizeof(k), &k);
			vkCmdDraw(c, mode == 1 ? 3000000 : 3, 1, 0, 0);
		}
		vkCmdEndRenderPass(c);
		vkCmdCopyImageToBuffer(c, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &(VkBufferImageCopy){ 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0 }, { W, H, 1 } });
		CK(vkEndCommandBuffer(c));
		CK(vkQueueSubmit(q, 1, &(VkSubmitInfo){ VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &c }, fence));
		CK(vkWaitForFences(d, 1, &fence, 1, ~0ull));
		CK(vkResetFences(d, 1, &fence));
	}
	double t = (now() - t0) / frames;
	printf("%-5s %8.3f ms a frame, %7.1f a second, %s\n", scene, t * 1e3, 1 / t, pr.deviceName);
	FILE *o = fopen(argv[4], "wb");
	fprintf(o, "P6 %u %u 255\n", W, H);
	for (uint32_t i = 0; i < W * H; i++)
		fwrite(out + i * 4, 1, 3, o);
	fclose(o);
	vkDeviceWaitIdle(d);
	vkDestroyDevice(d, NULL);
	vkDestroyInstance(in, NULL);
	return 0;
}
