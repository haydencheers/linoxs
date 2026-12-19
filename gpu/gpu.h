/* SPDX-License-Identifier: GPL-2.0 */
/* linoxs-gpu: what main.c and vulkan.c give each other and virglrenderer/ */
#ifndef LINOXS_GPU_H
#define LINOXS_GPU_H

#include <stddef.h>
#include <stdint.h>

/* Pages of the machine that the GPU and a Linux program share. The relay has
 * them as a memory file, and passes that on to the program. */
struct gpu_memory {
	uint32_t id;
	uint8_t *at;
	size_t size;
	int state;
	struct gpu_memory *next;
};

/* Waits for the machine; or NULL. COMMANDS: not for pictures and the like, which
 * are to leave some room */
struct gpu_memory *gpu_memory_new(uint64_t size, int commands);
void gpu_memory_free(struct gpu_memory *m);
struct gpu_memory *gpu_memory_at(const void *at);
uint64_t gpu_machine_size(void);
uint64_t gpu_memory_used(void);

/* Set by what makes a "blob", for the thread that asked: its descriptor is the
 * relay's, not one of ours */
extern _Thread_local struct gpu_memory *gpu_exported;

/* The Mac's Vulkan driver; NULL, or what is wrong */
const char *vulkan_load(const char *path);

#endif
