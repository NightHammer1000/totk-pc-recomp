// The Intel SDK is loaded from xess/ next to the executable. No SDK code or binaries
// are embedded in the renderer; tools/fetch_xess.py supplies build-time headers.
#include "vk_xess.h"
extern "C" {
#include "cfg.h"
#include "host.h"
#include "vk.h"
}
#ifndef _WIN32
int vk_xess_library(void) { return 0; }
void vk_xess_instance_exts(const char **, uint32_t *, uint32_t) {}
void vk_xess_device_exts(VkInstance, VkPhysicalDevice, const VkExtensionProperties *, uint32_t, const char **, uint32_t *, uint32_t) {}
int vk_xess_device_features(VkInstance, VkPhysicalDevice, void **, size_t) { return 1; }
void vk_xess_device_refuse(void) {}
void vk_xess_init(void) {}
int vk_xess_available(void) { return 0; }
void vk_xess_release(void) {}
int vk_xess_dispatch(VkCommandBuffer, const VkXessDispatch *) { return 0; }
#else
#include <windows.h>
#include <xess/xess_vk.h>
#include <cstring>
#include <vector>

static struct {
    HMODULE dll;
    bool tried, available, instance_ready, device_ready, features_ready;
    xess_context_handle_t context;
    uint32_t ow, oh, quality, flags;
    uint64_t fences[8], sequence;
    decltype(&xessVKGetRequiredInstanceExtensions) instance;
    decltype(&xessVKGetRequiredDeviceExtensions) device;
    decltype(&xessVKGetRequiredDeviceFeatures) features;
    decltype(&xessVKCreateContext) create;
    decltype(&xessVKInit) init;
    decltype(&xessVKExecute) execute;
    decltype(&xessDestroyContext) destroy;
    decltype(&xessSetVelocityScale) velocity;
    decltype(&xessGetOptimalInputResolution) resolution;
} X;

int vk_xess_library(void) {
    if (X.tried) return X.dll != nullptr;
    X.tried = true;
    wchar_t path[32768];
    DWORD n = GetModuleFileNameW(nullptr, path, 32700);
    if (!n || n >= 32700) return 0;
    while (n && path[n - 1] != L'\\') --n;
    wcscpy(path + n, L"xess\\libxess.dll");
    X.dll = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!X.dll) return 0;
#define LOAD(member, symbol) X.member = reinterpret_cast<decltype(X.member)>(GetProcAddress(X.dll, #symbol)); if (!X.member) goto missing
    LOAD(instance, xessVKGetRequiredInstanceExtensions);
    LOAD(device, xessVKGetRequiredDeviceExtensions);
    LOAD(features, xessVKGetRequiredDeviceFeatures);
    LOAD(create, xessVKCreateContext);
    LOAD(init, xessVKInit);
    LOAD(execute, xessVKExecute);
    LOAD(destroy, xessDestroyContext);
    LOAD(velocity, xessSetVelocityScale);
    LOAD(resolution, xessGetOptimalInputResolution);
#undef LOAD
    return 1;
missing:
    rt_log("xess: libxess.dll lacks required Vulkan entry points");
    FreeLibrary(X.dll); X.dll = nullptr;
    return 0;
}

static bool append(const char **ext, uint32_t *count, uint32_t capacity, const char *name) {
    for (uint32_t i = 0; i < *count; ++i) if (!strcmp(ext[i], name)) return true;
    if (*count == capacity) return false;
    ext[(*count)++] = name;
    return true;
}
void vk_xess_instance_exts(const char **ext, uint32_t *count, uint32_t capacity) {
    X.instance_ready = X.device_ready = X.features_ready = false;
    if (vk_upscaler_engine() != UPSCALER_XESS || !vk_xess_library()) return;
    uint32_t n = 0, version = 0; const char *const *names = nullptr;
    if (X.instance(&n, &names, &version) != XESS_RESULT_SUCCESS || version > VK_API_VERSION_1_3) return;
    for (uint32_t i = 0; i < n; ++i) if (!append(ext, count, capacity, names[i]))
        rt_fatal("xess: instance extension list exhausted");
    X.instance_ready = true;
}
void vk_xess_device_exts(VkInstance instance, VkPhysicalDevice physical, const VkExtensionProperties *have, uint32_t nhave,
                         const char **ext, uint32_t *count, uint32_t capacity) {
    if (vk_upscaler_engine() != UPSCALER_XESS || !vk_xess_library() || !X.instance_ready) return;
    uint32_t n = 0; const char *const *names = nullptr;
    if (X.device(instance, physical, &n, &names) != XESS_RESULT_SUCCESS) return;
    for (uint32_t i = 0; i < n; ++i) {
        bool supported = false;
        for (uint32_t j = 0; j < nhave; ++j) supported |= !strcmp(have[j].extensionName, names[i]);
        if (!supported) { rt_log("xess: missing device extension %s", names[i]); return; }
    }
    for (uint32_t i = 0; i < n; ++i) if (!append(ext, count, capacity, names[i]))
        rt_fatal("xess: device extension list exhausted");
    X.device_ready = true;
}
int vk_xess_device_features(VkInstance instance, VkPhysicalDevice physical, void **features, size_t bytes) {
    if (vk_upscaler_engine() != UPSCALER_XESS || !X.dll || !X.device_ready) return 1;
    // Intel may patch caller-owned nodes before returning a refusal. Restore all
    // of them so a failed optional provider cannot change the native device.
    void *head = *features;
    std::vector<unsigned char> saved(bytes);
    memcpy(saved.data(), head, bytes);
    int result = X.features(instance, physical, features);
    if (result == XESS_RESULT_SUCCESS) { X.features_ready = true; return 1; }
    memcpy(head, saved.data(), bytes); *features = head;
    rt_log("xess: device feature negotiation refused (%d)", result);
    return 0;
}
void vk_xess_device_refuse(void) { X.features_ready = false; }
void vk_xess_init(void) {
    if (vk_upscaler_engine() != UPSCALER_XESS || !vk_xess_library() || !X.features_ready) return;
    VkCtx *c = vk_ctx();
    int result = X.create(c->instance, c->phys, c->device, &X.context);
    X.available = result == XESS_RESULT_SUCCESS;
    rt_log("xess: Vulkan context %s (%d)", X.available ? "ready" : "unavailable", result);
}
int vk_xess_available(void) { return X.available; }
void vk_xess_release(void) {
    if (X.context) { X.destroy(X.context); X.context = nullptr; }
    X.available = false;
    X.ow = X.oh = X.quality = X.flags = 0;
    X.sequence = 0;
    memset(X.fences, 0, sizeof(X.fences));
    // Keep the DLL loaded: Vulkan's negotiated pNext nodes belong to it.
}
static void transition(VkCommandBuffer cb, VkImage image, VkImageLayout old_layout, VkImageLayout new_layout, bool depth = false) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.oldLayout = old_layout; b.newLayout = new_layout; b.image = image;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.subresourceRange = {depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO}; d.imageMemoryBarrierCount = 1; d.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cb, &d);
}
int vk_xess_dispatch(VkCommandBuffer cb, const VkXessDispatch *f) {
    if (!X.available || !f) return 0;
    const char *mode = cfg_value("TOTK_DLSS");
    uint32_t quality = !strcmp(mode, "quality") ? XESS_QUALITY_SETTING_QUALITY :
        !strcmp(mode, "balanced") ? XESS_QUALITY_SETTING_BALANCED :
        !strcmp(mode, "performance") ? XESS_QUALITY_SETTING_PERFORMANCE :
        !strcmp(mode, "ultra_performance") ? XESS_QUALITY_SETTING_ULTRA_PERFORMANCE : XESS_QUALITY_SETTING_AA;
    uint32_t flags = XESS_INIT_FLAG_ENABLE_AUTOEXPOSURE | (f->inverted ? XESS_INIT_FLAG_INVERTED_DEPTH : 0);
    if (X.ow != f->output_width || X.oh != f->output_height || X.quality != quality || X.flags != flags) {
        // Reinitialization changes SDK-owned descriptor rings. Finish every
        // previous dispatch before reusing them; never wait on the current list.
        for (uint64_t fence : X.fences) if (fence && fence != f->fence) { if (!vk_sync_fence_wait(fence, 10000000000ull)) return 0; }
        xess_vk_init_params_t init{};
        init.outputResolution = {f->output_width, f->output_height};
        init.qualitySetting = static_cast<xess_quality_settings_t>(quality); init.initFlags = flags;
        int result = X.init(X.context, &init);
        if (result != XESS_RESULT_SUCCESS) { rt_log("xess: initialization refused (%d)", result); return 0; }
        X.velocity(X.context, 1.0f, 1.0f);
        X.ow = f->output_width; X.oh = f->output_height; X.quality = quality; X.flags = flags;
        rt_log("xess: reconstruction %ux%u -> %ux%u, quality %u", f->width, f->height, X.ow, X.oh, quality);
    }
    uint64_t &retired = X.fences[X.sequence % 8];
    if (retired && retired != f->fence) { if (!vk_sync_fence_wait(retired, 10000000000ull)) return 0; }
    transition(cb, f->color, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    transition(cb, f->motion, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    transition(cb, f->depth, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, true);
    auto image = [](VkImage im, VkImageView view, VkFormat format, unsigned w, unsigned h, bool depth) {
        return xess_vk_image_view_info{view, im, {depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}, format, w, h};
    };
    xess_vk_execute_params_t p{};
    p.colorTexture = image(f->color, f->color_view, f->color_format, f->width, f->height, false);
    p.depthTexture = image(f->depth, f->depth_view, f->depth_format, f->width, f->height, true);
    p.velocityTexture = image(f->motion, f->motion_view, VK_FORMAT_R16G16_SFLOAT, f->width, f->height, false);
    p.outputTexture = image(f->output, f->output_view, VK_FORMAT_R16G16B16A16_SFLOAT, X.ow, X.oh, false);
    p.jitterOffsetX = f->jitter_x; p.jitterOffsetY = -f->jitter_y; p.exposureScale = 1.0f;
    p.inputWidth = f->width; p.inputHeight = f->height; p.resetHistory = f->reset;
    int result = X.execute(X.context, cb, &p);
    transition(cb, f->color, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    transition(cb, f->motion, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    transition(cb, f->depth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, true);
    if (result != XESS_RESULT_SUCCESS) { rt_log("xess: dispatch refused (%d)", result); return 0; }
    retired = f->fence; ++X.sequence;
    return 1;
}
#endif
