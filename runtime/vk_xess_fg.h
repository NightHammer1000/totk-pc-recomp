// XeSS-FG's Windows presenter owns the HWND instead of Vulkan WSI. The renderer
// still records Vulkan; dedicated DX12 images and a shared timeline transfer ownership.
#pragma once
#include "vk_fg.h"
#ifdef __cplusplus
extern "C" {
#endif
int vk_xess_fg_supported(void);
void vk_xess_fg_device_exts(const VkExtensionProperties *, uint32_t, const char **, uint32_t *, uint32_t);
int vk_xess_fg_open(void *window, uint32_t width, uint32_t height, VkImage images[3]);
int vk_xess_fg_live(void);
int vk_xess_fg_generating(void);
unsigned vk_xess_fg_last_shown(void);
int vk_xess_fg_close(void);
VkResult vk_xess_fg_acquire(VkSemaphore acquired, uint32_t *index);
VkResult vk_xess_fg_present(uint32_t index, VkSemaphore rendered, uint64_t frame_id, int vsync);
int vk_xess_fg_prepare(VkCommandBuffer, const VkFgScene *);
int vk_xess_fg_hudless(VkCommandBuffer, VkImage, VkFormat, uint32_t, uint32_t, uint32_t, uint32_t, int);
int vk_xess_fg_generate(uint64_t fence);
void vk_xess_fg_composite(VkCommandBuffer, uint64_t frame, VkFormat source_format, const int crop[4], const int target[4]);
void vk_xess_fg_marker(uint64_t frame, int marker);
void vk_xess_fg_sleep(uint64_t frame);
#ifdef __cplusplus
}
#endif
