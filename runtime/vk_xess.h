// Intel XeSS: native Vulkan reconstruction and a Windows DX12 presentation owner.
#pragma once
#include <stddef.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif
int vk_xess_library(void);
void vk_xess_instance_exts(const char **ext, uint32_t *count, uint32_t capacity);
void vk_xess_device_exts(VkInstance instance, VkPhysicalDevice physical, const VkExtensionProperties *have, uint32_t nhave,
                         const char **ext, uint32_t *count, uint32_t capacity);
int vk_xess_device_features(VkInstance instance, VkPhysicalDevice physical, void **features, size_t bytes);
void vk_xess_device_refuse(void);
void vk_xess_init(void);
int vk_xess_available(void);
void vk_xess_release(void);
typedef struct {
    VkImage color, depth, motion, output;
    VkImageView color_view, depth_view, motion_view, output_view;
    VkFormat color_format, depth_format;
    uint32_t width, height, output_width, output_height;
    float jitter_x, jitter_y;
    int inverted, reset;
    uint64_t fence;
} VkXessDispatch;
int vk_xess_dispatch(VkCommandBuffer cb, const VkXessDispatch *frame);
#ifdef __cplusplus
}
#endif
