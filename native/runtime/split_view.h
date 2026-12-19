/* Local co-op's pictures on the GPU (split_view.c): a Vulkan buffer over the memory both games share (local_coop.h), so a
 * picture goes from player 2's GPU work into it and from it into player 1's without the processor copying it. Where the
 * driver does not take such memory (VK_EXT_external_memory_host), a buffer of its own, and the processor copies. */
#pragma once
#include <stddef.h>
#include <vulkan/vulkan.h>

typedef struct {
    VkBuffer buffer;
    VkDeviceMemory memory;
    unsigned char *own;      /* the buffer's own memory, where it is not the shared one */
    unsigned char *shared;
    size_t size;
} SplitBuffer;

extern int g_split_import;   /* the device takes a program's memory (video.c: the extension is there and enabled) */
int  split_make(VkDevice dev, VkPhysicalDevice phys, void *shared, size_t size, SplitBuffer *out);   /* 0 when made */
void split_free(VkDevice dev, SplitBuffer *b);   /* (the GPU done with it) */
void split_out(SplitBuffer *b, size_t at, size_t n);   /* player 2's, after the GPU's work: into the shared memory */
void split_in(SplitBuffer *b, size_t at, size_t n);    /* player 1's, before the GPU's work: out of it */
