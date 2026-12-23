// SPDX-License-Identifier: GPL-2.0
/* gpu-test.sh: how long are the rows of a linear picture, 300 wide? Mesa's code
 * for windows takes multiples of 256 bytes for granted between programs
 * (gpu/vulkan.c, row_length). Then a picture with other rows than it would
 * have here: is it refused? */
#include <stdio.h>
#include <string.h>
#include <vulkan/vulkan.h>

int main(void)
{
	VkInstance in;
	VkPhysicalDevice p[8];
	VkPhysicalDeviceProperties pp;
	uint32_t n = 8, i = 0;
	VkDevice d;
	VkImage im;
	VkSubresourceLayout l;
	const char *ext[] = { "VK_EXT_image_drm_format_modifier", "VK_EXT_external_memory_dma_buf" };

	if (vkCreateInstance(&(VkInstanceCreateInfo){ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo =
			&(VkApplicationInfo){ VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_2 } }, NULL, &in))
		return 1;
	vkEnumeratePhysicalDevices(in, &n, p);
	for (; i < n; i++) {
		vkGetPhysicalDeviceProperties(p[i], &pp);
		if (strstr(pp.deviceName, "Apple"))
			break;
	}
	if (i == n || vkCreateDevice(p[i], &(VkDeviceCreateInfo){ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1,
			.pQueueCreateInfos = &(VkDeviceQueueCreateInfo){ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1,
			.pQueuePriorities = (float[]){ 1 } }, .enabledExtensionCount = 2, .ppEnabledExtensionNames = ext }, NULL, &d))
		return 1;
	for (int k = 0; k < 3; k++) {	/* its own rows; 1280, as Mesa's; 1216, which nobody has */
		VkSubresourceLayout want = { .rowPitch = k == 1 ? 1280 : 1216 };
		VkImageDrmFormatModifierListCreateInfoEXT list = { VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_LIST_CREATE_INFO_EXT,
			.drmFormatModifierCount = 1, .pDrmFormatModifiers = (uint64_t[]){ 0 } };
		VkImageDrmFormatModifierExplicitCreateInfoEXT given = { VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT,
			.drmFormatModifierPlaneCount = 1, .pPlaneLayouts = &want };
		VkExternalMemoryImageCreateInfo e = { VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
			k ? (void *)&given : (void *)&list, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT };
		VkResult r = vkCreateImage(d, &(VkImageCreateInfo){ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &e, 0, VK_IMAGE_TYPE_2D,
			VK_FORMAT_B8G8R8A8_UNORM, { 300, 300, 1 }, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
			VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT }, NULL, &im);
		if (r) {
			printf("%srefused", k ? ", " : "");
			continue;
		}
		vkGetImageSubresourceLayout(d, im, &(VkImageSubresource){ VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT }, &l);
		printf("%srows of %llu", k ? ", " : "", (unsigned long long)l.rowPitch);
	}
	puts("");
	return 0;
}
