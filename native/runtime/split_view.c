/* Local co-op's pictures on the GPU (split_view.h) */
#include <stdio.h>
#include <string.h>
#include "split_view.h"

int g_split_import;

static int type_of(VkPhysicalDevice phys, uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags rather) {
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(phys, &mp);
    for (int pass = 0; pass < 2; pass++)
        for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
            const VkMemoryPropertyFlags f = mp.memoryTypes[i].propertyFlags, need = pass ? want : want | rather;
            if ((bits >> i & 1) && (f & need) == need) return (int)i;
        }
    return -1;
}
static int import(VkDevice dev, VkPhysicalDevice phys, SplitBuffer *b) {
#ifdef VK_EXT_external_memory_host
    PFN_vkGetMemoryHostPointerPropertiesEXT props = (PFN_vkGetMemoryHostPointerPropertiesEXT)vkGetDeviceProcAddr(dev, "vkGetMemoryHostPointerPropertiesEXT");
    const VkExternalMemoryHandleTypeFlagBits kind = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    VkMemoryHostPointerPropertiesEXT hp = { .sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT };
    if (!g_split_import || !props || props(dev, kind, b->shared, &hp) != VK_SUCCESS || !hp.memoryTypeBits) return -1;
    VkExternalMemoryBufferCreateInfo ext = { .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = kind };
    VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &ext, .size = b->size,
                              .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    if (vkCreateBuffer(dev, &bi, NULL, &b->buffer) != VK_SUCCESS) { b->buffer = VK_NULL_HANDLE; return -1; }
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(dev, b->buffer, &mr);
    const int type = type_of(phys, mr.memoryTypeBits & hp.memoryTypeBits, 0, VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkImportMemoryHostPointerInfoEXT in = { .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, .handleType = kind, .pHostPointer = b->shared };
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &in, .allocationSize = b->size, .memoryTypeIndex = (uint32_t)type };
    if (type >= 0 && mr.size <= b->size && vkAllocateMemory(dev, &ai, NULL, &b->memory) == VK_SUCCESS) {
        if (vkBindBufferMemory(dev, b->buffer, b->memory, 0) == VK_SUCCESS) return 0;
        vkFreeMemory(dev, b->memory, NULL);
    }
    b->memory = VK_NULL_HANDLE;
    vkDestroyBuffer(dev, b->buffer, NULL); b->buffer = VK_NULL_HANDLE;
#else
    (void)dev; (void)phys; (void)b;
#endif
    return -1;
}
int split_make(VkDevice dev, VkPhysicalDevice phys, void *shared, size_t size, SplitBuffer *out) {
    memset(out, 0, sizeof *out);
    out->shared = shared; out->size = size;
    const int direct = !import(dev, phys, out);
    if (!direct) {
        VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT };
        if (vkCreateBuffer(dev, &bi, NULL, &out->buffer) != VK_SUCCESS) { out->buffer = VK_NULL_HANDLE; return -1; }
        VkMemoryRequirements mr; vkGetBufferMemoryRequirements(dev, out->buffer, &mr);
        const int type = type_of(phys, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = (uint32_t)type };
        if (type < 0 || vkAllocateMemory(dev, &ai, NULL, &out->memory) != VK_SUCCESS) { out->memory = VK_NULL_HANDLE; split_free(dev, out); return -1; }
        if (vkBindBufferMemory(dev, out->buffer, out->memory, 0) != VK_SUCCESS || vkMapMemory(dev, out->memory, 0, VK_WHOLE_SIZE, 0, (void **)&out->own) != VK_SUCCESS) {
            split_free(dev, out); return -1;
        }
    }
    fprintf(stderr, "video: the two games' pictures: %.0f MB shared, %s\n", (double)size / 1048576.0, direct ? "the GPU uses it directly" : "copied by the processor");
    return 0;
}
void split_free(VkDevice dev, SplitBuffer *b) {
    if (b->buffer) vkDestroyBuffer(dev, b->buffer, NULL);
    if (b->memory) vkFreeMemory(dev, b->memory, NULL);
    memset(b, 0, sizeof *b);
}
void split_out(SplitBuffer *b, size_t at, size_t n) { if (b->own) memcpy(b->shared + at, b->own + at, n); }
void split_in(SplitBuffer *b, size_t at, size_t n) { if (b->own) memcpy(b->own + at, b->shared + at, n); }
