#include "vk_xess_fg.h"
#include "xess_geometry.h"
extern "C" {
#include "cfg.h"
#include "host.h"
#include "gfx.h"
#include "vk.h"
}
#ifndef _WIN32
int vk_xess_fg_supported(void) { return 0; }
void vk_xess_fg_device_exts(const VkExtensionProperties *, uint32_t, const char **, uint32_t *, uint32_t) {}
int vk_xess_fg_open(void *, uint32_t, uint32_t, VkImage[3]) { return 0; }
int vk_xess_fg_live(void) { return 0; }
int vk_xess_fg_generating(void) { return 0; }
unsigned vk_xess_fg_last_shown(void) { return 1; }
int vk_xess_fg_close(void) { return 1; }
VkResult vk_xess_fg_acquire(VkSemaphore, uint32_t *) { return VK_ERROR_FEATURE_NOT_PRESENT; }
VkResult vk_xess_fg_present(uint32_t, VkSemaphore, uint64_t, int) { return VK_ERROR_FEATURE_NOT_PRESENT; }
int vk_xess_fg_prepare(VkCommandBuffer, const VkFgScene *) { return 0; }
int vk_xess_fg_hudless(VkCommandBuffer, VkImage, VkFormat, uint32_t, uint32_t, uint32_t, uint32_t, int) { return 0; }
int vk_xess_fg_generate(uint64_t) { return 0; }
void vk_xess_fg_composite(VkCommandBuffer, uint64_t, VkFormat, const int[4], const int[4]) {}
void vk_xess_fg_marker(uint64_t, int) {}
void vk_xess_fg_sleep(uint64_t) {}
#else
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#include <d3d12.h>
#include <vulkan/vulkan_win32.h>
#include <array>
#include <cstring>
#include <mutex>
#include "third_party/xess_bridge/bridge_api.h"

extern "C" {
int VulkanStoryXessFgCreateSharedImage(rsf_xess_bridge *, uint32_t, uint32_t, uint32_t, HANDLE *, ID3D12Resource **);
void VulkanStoryXessFgReleaseImage(ID3D12Resource *);
int VulkanStoryXessFgCreateSharedFence(rsf_xess_bridge *, HANDLE *);
int VulkanStoryXessFgWaitIdle(rsf_xess_bridge *);
int VulkanStoryXessFgPrepareDestroy(rsf_xess_bridge *);
int VulkanStoryXessFgDestroyChecked(rsf_xess_bridge *);
int VulkanStoryXessFgSetEnabled(rsf_xess_bridge *, uint32_t);
int VulkanStoryXessFgSleep(rsf_xess_bridge *, uint32_t);
int VulkanStoryXessFgMarker(rsf_xess_bridge *, uint32_t, int);
}

namespace {
struct Image {
    VkImage image{};
    VkDeviceMemory memory{};
    ID3D12Resource *dx{};
    VkFormat format{};
    uint32_t width{}, height{};
    bool initialized{}, external{};
};
struct Guides {
    uint64_t id{}, fence{}, done{};
    VkFgScene scene{};
    Image depth, motion, hudless, srgb, encoded, captured_depth, captured_motion;
    VkBuffer depth_copy{};
    VkDeviceSize depth_capacity{};
    VmaAllocation depth_memory{};
    bool prepared{}, hud{}, mapped{};
    float motion_scale_x{1}, motion_scale_y{1};
};
std::mutex guard;
rsf_xess_bridge *bridge;
VkSemaphore timeline;
VkCommandPool pool;
VkCommandBuffer commands[6];
Image colors[3];
uint64_t color_done[3], sequence;
uint32_t width, height, next_image;
bool interop_ready, enabled;
int running, live;
unsigned last_shown = 1;
uint64_t rendered_total, generated_total;
Guides slots[6];
struct Marker { uint64_t id; unsigned bits; } markers[128];
// Every native image and semaphore handle stays in this owner. Vulkan and DX12
// must both drain successfully before it can destroy or replace any of them.
bool wait(uint64_t value) {
    if (!value) return true;
    VkSemaphoreWaitInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
    info.semaphoreCount = 1; info.pSemaphores = &timeline; info.pValues = &value;
    return vkWaitSemaphores(vk_ctx()->device, &info, 10000000000ull) == VK_SUCCESS;
}
void barrier(VkCommandBuffer cb, Image &im, bool release, VkImageLayout layout = VK_IMAGE_LAYOUT_GENERAL) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.oldLayout = im.initialized ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout = layout;
    b.srcQueueFamilyIndex = im.external ? VK_QUEUE_FAMILY_EXTERNAL : VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = im.external ? vk_ctx()->gfx_family : VK_QUEUE_FAMILY_IGNORED;
    if (release) { b.srcQueueFamilyIndex = vk_ctx()->gfx_family; b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL; }
    b.image = im.image; b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO}; d.imageMemoryBarrierCount = 1; d.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cb, &d);
    im.initialized = true; im.external = release;
}
void destroy(Image &im);
bool image(Image &im, VkFormat format, uint32_t iw = 0, uint32_t ih = 0) {
    if (!iw) iw = width;
    if (!ih) ih = height;
    if (im.image && im.width == iw && im.height == ih) return true;
    if (im.image) destroy(im);
    VkCtx *c = vk_ctx(); HANDLE handle = nullptr;
    if (VulkanStoryXessFgCreateSharedImage(bridge, iw, ih, format, &handle, &im.dx) != 0) return false;
    VkExternalMemoryImageCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
    external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO}; info.pNext = &external;
    info.imageType = VK_IMAGE_TYPE_2D; info.format = format; info.extent = {iw, ih, 1};
    info.mipLevels = info.arrayLayers = 1; info.samples = VK_SAMPLE_COUNT_1_BIT; info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (format == VK_FORMAT_B8G8R8A8_UNORM) info.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    VkResult result = vkCreateImage(c->device, &info, nullptr, &im.image);
    if (result != VK_SUCCESS) { CloseHandle(handle); return false; }
    VkMemoryRequirements req{}; vkGetImageMemoryRequirements(c->device, im.image, &req);
    auto properties = reinterpret_cast<PFN_vkGetMemoryWin32HandlePropertiesKHR>(vkGetDeviceProcAddr(c->device, "vkGetMemoryWin32HandlePropertiesKHR"));
    VkMemoryWin32HandlePropertiesKHR props{VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
    if (!properties || properties(c->device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT, handle, &props) != VK_SUCCESS) { CloseHandle(handle); return false; }
    uint32_t type = 0, bits = req.memoryTypeBits & props.memoryTypeBits;
    while (type < c->mem_props.memoryTypeCount && !(bits & (1u << type))) ++type;
    if (type == c->mem_props.memoryTypeCount) { CloseHandle(handle); return false; }
    VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO}; dedicated.image = im.image;
    VkImportMemoryWin32HandleInfoKHR imported{VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR};
    imported.pNext = &dedicated; imported.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT; imported.handle = handle;
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; alloc.pNext = &imported;
    alloc.allocationSize = req.size; alloc.memoryTypeIndex = type;
    result = vkAllocateMemory(c->device, &alloc, nullptr, &im.memory);
    CloseHandle(handle);
    if (result != VK_SUCCESS || vkBindImageMemory(c->device, im.image, im.memory, 0) != VK_SUCCESS) return false;
    im.format = format; im.width = iw; im.height = ih;
    return true;
}
void destroy(Image &im) {
    VkDevice device = vk_ctx()->device;
    if (im.image) vkDestroyImage(device, im.image, nullptr);
    if (im.memory) vkFreeMemory(device, im.memory, nullptr);
    if (im.dx) VulkanStoryXessFgReleaseImage(im.dx);
    im = {};
}
bool ordinary(Image &im, VkFormat format, uint32_t w, uint32_t h, bool mutable_format = false) {
    if (im.image && im.width == w && im.height == h) return true;
    if (im.image) destroy(im);
    VkCtx *c = vk_ctx();
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.flags = mutable_format ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0;
    info.imageType = VK_IMAGE_TYPE_2D; info.format = format; info.extent = {w, h, 1};
    info.mipLevels = info.arrayLayers = 1; info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (vkCreateImage(c->device, &info, nullptr, &im.image) != VK_SUCCESS) return false;
    VkMemoryRequirements req{}; vkGetImageMemoryRequirements(c->device, im.image, &req);
    uint32_t type = 0;
    while (type < c->mem_props.memoryTypeCount && !(req.memoryTypeBits & (1u << type))) ++type;
    if (type == c->mem_props.memoryTypeCount) return false;
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.allocationSize = req.size; ai.memoryTypeIndex = type;
    if (vkAllocateMemory(c->device, &ai, nullptr, &im.memory) != VK_SUCCESS ||
        vkBindImageMemory(c->device, im.image, im.memory, 0) != VK_SUCCESS) return false;
    im.width = w; im.height = h; im.format = format;
    return true;
}
Guides *current() {
    uint64_t id = vk_reflex_submit_id();
    if (!id || id > UINT32_MAX) return nullptr;
    return &slots[id % 6];
}
void blit(VkCommandBuffer cb, VkImage source, VkImageAspectFlags aspect, uint32_t sw, uint32_t sh,
          Image &dest, const int rect[4], uint32_t level = 0, uint32_t layer = 0, VkFilter filter = VK_FILTER_NEAREST) {
    VkImageBlit b{}; b.srcSubresource = {aspect, level, layer, 1}; b.srcOffsets[1] = {int(sw), int(sh), 1};
    b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    b.dstOffsets[0] = {rect[0], rect[1], 0}; b.dstOffsets[1] = {rect[0] + rect[2], rect[1] + rect[3], 1};
    vkCmdBlitImage(cb, source, VK_IMAGE_LAYOUT_GENERAL, dest.image, VK_IMAGE_LAYOUT_GENERAL, 1, &b, filter);
}
void clear(VkCommandBuffer cb, Image &im, float value = 0) {
    VkClearColorValue c{}; c.float32[0] = value; c.float32[3] = 1;
    VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cb, im.image, VK_IMAGE_LAYOUT_GENERAL, &c, 1, &range);
}
void layout(VkCommandBuffer cb, VkImage image, VkImageLayout before, VkImageLayout after) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.oldLayout = before; b.newLayout = after; b.image = image;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO}; d.imageMemoryBarrierCount = 1; d.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cb, &d);
}
void memory_barrier(VkCommandBuffer cb) {
    VkMemoryBarrier2 b{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO}; d.memoryBarrierCount = 1; d.pMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cb, &d);
}
}

int vk_xess_fg_supported(void) { return interop_ready; }
int vk_xess_fg_live(void) { return __atomic_load_n(&live, __ATOMIC_ACQUIRE); }
int vk_xess_fg_generating(void) { return __atomic_load_n(&running, __ATOMIC_ACQUIRE); }
unsigned vk_xess_fg_last_shown(void) { return __atomic_load_n(&last_shown, __ATOMIC_ACQUIRE); }
void vk_xess_fg_device_exts(const VkExtensionProperties *have, uint32_t nhave,
                           const char **ext, uint32_t *count, uint32_t capacity) {
    interop_ready = false;
    const char *names[] = {VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME, VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME};
    for (const char *name : names) {
        bool found = false;
        for (uint32_t i = 0; i < nhave; ++i) found |= !strcmp(have[i].extensionName, name);
        if (!found) return;
    }
    if (*count + 2 > capacity) return;
    for (const char *name : names) {
        bool found = false;
        for (uint32_t i = 0; i < *count; ++i) found |= !strcmp(ext[i], name);
        if (!found) ext[(*count)++] = name;
    }
    interop_ready = true;
}
int vk_xess_fg_open(void *window, uint32_t w, uint32_t h, VkImage images[3]) {
    if (!interop_ready || !window || !w || !h) return 0;
    std::lock_guard lock(guard);
    VkCtx *c = vk_ctx();
    VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 p{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2}; p.pNext = &id;
    vkGetPhysicalDeviceProperties2(c->phys, &p);
    if (!id.deviceLUIDValid) return 0;
    uint64_t luid; memcpy(&luid, id.deviceLUID, sizeof luid);
    wchar_t directory[32768]; DWORD n = GetModuleFileNameW(nullptr, directory, 32700);
    if (!n || n >= 32700) return 0;
    while (n && directory[n - 1] != L'\\') --n;
    wcscpy(directory + n, L"xess\\");
    rsf_xess_bridge_create create{sizeof create, RSF_XESS_BRIDGE_ABI_VERSION, luid, reinterpret_cast<const uint16_t *>(directory)};
    int result = RsfXessBridgeCreate(&create, &bridge);
    if (result) { rt_log("xess-fg: DX12 context refused (%d)", result); return 0; }
    rsf_xess_bridge_start start{sizeof start, RSF_XESS_BRIDGE_ABI_VERSION, window, w, h, 0, 1};
    result = RsfXessBridgeStart(bridge, &start);
    if (result) { rt_log("xess-fg: swapchain refused (%d)", result); return 0; }
    width = w; height = h;
    HANDLE handle = nullptr;
    if (VulkanStoryXessFgCreateSharedFence(bridge, &handle)) return 0;
    VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO}; type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO}; si.pNext = &type;
    result = vkCreateSemaphore(c->device, &si, nullptr, &timeline);
    if (result != VK_SUCCESS) { CloseHandle(handle); return 0; }
    auto import = reinterpret_cast<PFN_vkImportSemaphoreWin32HandleKHR>(vkGetDeviceProcAddr(c->device, "vkImportSemaphoreWin32HandleKHR"));
    VkImportSemaphoreWin32HandleInfoKHR imported{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR};
    imported.semaphore = timeline; imported.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT; imported.handle = handle;
    result = import ? import(c->device, &imported) : VK_ERROR_EXTENSION_NOT_PRESENT;
    CloseHandle(handle);
    if (result != VK_SUCCESS) return 0;
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; pi.queueFamilyIndex = c->gfx_family;
    if (vkCreateCommandPool(c->device, &pi, nullptr, &pool) != VK_SUCCESS) return 0;
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ai.commandPool = pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 6;
    if (vkAllocateCommandBuffers(c->device, &ai, commands) != VK_SUCCESS) return 0;
    for (unsigned i = 0; i < 3; ++i) { if (!image(colors[i], VK_FORMAT_B8G8R8A8_UNORM)) return 0; images[i] = colors[i].image; }
    __atomic_store_n(&live, 1, __ATOMIC_RELEASE);
    rt_log("xess-fg: native DX12 presenter ready, %ux%u, shared Vulkan timeline", w, h);
    return 1;
}
int vk_xess_fg_close(void) {
    std::lock_guard lock(guard);
    if (!bridge) return 1;
    VkCtx *c = vk_ctx();
    vk_queue_lock(); VkResult idle = vkDeviceWaitIdle(c->device); vk_queue_unlock();
    if (idle != VK_SUCCESS || VulkanStoryXessFgWaitIdle(bridge) || VulkanStoryXessFgPrepareDestroy(bridge)) return 0;
    // The filter source views can name encoded scene images owned here. Both
    // queues are idle; drop those views before releasing their images.
    vk_color_release(); vk_fsr_release();
    for (auto &slot : slots) {
        destroy(slot.depth); destroy(slot.motion); destroy(slot.hudless); destroy(slot.srgb);
        destroy(slot.encoded); destroy(slot.captured_depth); destroy(slot.captured_motion);
        if (slot.depth_copy) vmaDestroyBuffer(c->vma, slot.depth_copy, slot.depth_memory);
        slot = {};
    }
    for (auto &color : colors) destroy(color);
    if (pool) vkDestroyCommandPool(c->device, pool, nullptr);
    pool = VK_NULL_HANDLE;
    if (timeline) vkDestroySemaphore(c->device, timeline, nullptr);
    timeline = VK_NULL_HANDLE;
    width = height = 0; enabled = false;
    __atomic_store_n(&live, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&running, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&last_shown, 1, __ATOMIC_RELEASE);
    if (VulkanStoryXessFgDestroyChecked(bridge)) return 0;
    if (rendered_total) rt_log("xess-fg: present totals: %llu rendered, %llu generated",
        (unsigned long long)rendered_total, (unsigned long long)generated_total);
    rendered_total = generated_total = 0;
    bridge = nullptr; pool = VK_NULL_HANDLE; timeline = VK_NULL_HANDLE;
    width = height = next_image = 0; sequence = 0;
    memset(color_done, 0, sizeof color_done); memset(markers, 0, sizeof markers);
    return 1;
}
VkResult vk_xess_fg_acquire(VkSemaphore acquired, uint32_t *index) {
    std::lock_guard lock(guard);
    if (!vk_xess_fg_live()) return VK_ERROR_OUT_OF_DATE_KHR;
    uint32_t i = next_image++ % 3;
    if (!wait(color_done[i])) return VK_TIMEOUT;
    VkCommandBuffer cb = commands[i];
    vkResetCommandBuffer(cb, 0);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(cb, &begin) != VK_SUCCESS) return VK_ERROR_DEVICE_LOST;
    barrier(cb, colors[i], false);
    if (vkEndCommandBuffer(cb) != VK_SUCCESS) return VK_ERROR_DEVICE_LOST;
    VkCommandBufferSubmitInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO}; command.commandBuffer = cb;
    VkSemaphoreSubmitInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}; signal.semaphore = acquired; signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2}; submit.commandBufferInfoCount = 1; submit.pCommandBufferInfos = &command;
    submit.signalSemaphoreInfoCount = 1; submit.pSignalSemaphoreInfos = &signal;
    vk_queue_lock(); VkResult result = vkQueueSubmit2(vk_ctx()->gfx_queue, 1, &submit, VK_NULL_HANDLE); vk_queue_unlock();
    *index = i;
    return result;
}
int vk_xess_fg_prepare(VkCommandBuffer cb, const VkFgScene *scene) {
    std::lock_guard lock(guard);
    if (!vk_xess_fg_live() || !scene || scene->inverted) return 0;
    Guides *slot = current(); uint64_t id = vk_reflex_submit_id();
    if (!slot) return 0;
    if (slot->id != id) {
        if (!wait(slot->done) || (slot->fence && !vk_sync_fence_wait(slot->fence, 10000000000ull))) return 0;
        slot->id = id; slot->prepared = slot->hud = slot->mapped = false;
    }
    if (!image(slot->depth, VK_FORMAT_R32_SFLOAT) || !image(slot->motion, VK_FORMAT_R16G16_SFLOAT) ||
        !ordinary(slot->captured_depth, VK_FORMAT_R32_SFLOAT, scene->w, scene->h) ||
        !ordinary(slot->captured_motion, VK_FORMAT_R16G16_SFLOAT, scene->w, scene->h) ||
        !image(slot->hudless, VK_FORMAT_B8G8R8A8_UNORM)) return 0;
    // D32F -> R32F is a byte-preserving transfer through a buffer: Vulkan does
    // not allow a depth-to-colour image blit. The shared depth is output-sized.
    VkDeviceSize need = VkDeviceSize(scene->w) * scene->h * 4;
    if (slot->depth_capacity < need) {
        if (slot->depth_copy) vmaDestroyBuffer(vk_ctx()->vma, slot->depth_copy, slot->depth_memory), slot->depth_copy = VK_NULL_HANDLE;
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bi.size = need;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VmaAllocationCreateInfo alloc{}; alloc.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        if (vmaCreateBuffer(vk_ctx()->vma, &bi, &alloc, &slot->depth_copy, &slot->depth_memory, nullptr) != VK_SUCCESS) return 0;
        slot->depth_capacity = need;
    }
    barrier(cb, slot->captured_depth, false); barrier(cb, slot->captured_motion, false);
    memory_barrier(cb);
    VkBufferImageCopy copy{}; copy.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1}; copy.imageExtent = {scene->w, scene->h, 1};
    vkCmdCopyImageToBuffer(cb, scene->depth, VK_IMAGE_LAYOUT_GENERAL, slot->depth_copy, 1, &copy);
    memory_barrier(cb); copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vkCmdCopyBufferToImage(cb, slot->depth_copy, slot->captured_depth.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    int rect[4] = {0, 0, int(scene->w), int(scene->h)};
    blit(cb, scene->mv, VK_IMAGE_ASPECT_COLOR_BIT, scene->w, scene->h, slot->captured_motion, rect);
    memory_barrier(cb);
    slot->scene = *scene; slot->prepared = true;
    return 1;
}
int vk_xess_fg_hudless(VkCommandBuffer cb, VkImage source, VkFormat, uint32_t level, uint32_t layer,
                       uint32_t w, uint32_t h, int hdr) {
    std::lock_guard lock(guard);
    Guides *slot = current();
    if (!vk_xess_fg_live() || !slot || !slot->prepared || slot->id != vk_reflex_submit_id() || hdr) return 0;
    // Capture scene-linear colour before the HUD, then encode exactly as the
    // game's final copy. Window scaling/colour grading is deferred to present,
    // where the actual crop and fitted rectangle are known.
    if (!ordinary(slot->srgb, VK_FORMAT_B8G8R8A8_SRGB, w, h) ||
        !ordinary(slot->encoded, VK_FORMAT_B8G8R8A8_UNORM, w, h, true)) return 0;
    barrier(cb, slot->srgb, false);
    int rect[4] = {0, 0, int(w), int(h)};
    blit(cb, source, VK_IMAGE_ASPECT_COLOR_BIT, w, h, slot->srgb, rect, level, layer, VK_FILTER_LINEAR);
    memory_barrier(cb);
    VkImageCopy copy{}; copy.srcSubresource = copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; copy.extent = {w, h, 1};
    barrier(cb, slot->encoded, false);
    vkCmdCopyImage(cb, slot->srgb.image, VK_IMAGE_LAYOUT_GENERAL, slot->encoded.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    memory_barrier(cb); slot->hud = true;
    return 1;
}
void vk_xess_fg_composite(VkCommandBuffer cb, uint64_t frame, VkFormat format, const int crop[4], const int to[4]) {
    std::lock_guard lock(guard);
    if (!vk_xess_fg_live() || !frame) return;
    Guides &s = slots[frame % 6];
    if (s.id != frame || !s.prepared || !s.hud || s.mapped || crop[2] <= 0 || crop[3] <= 0 ||
        crop[0] < 0 || crop[1] < 0 || crop[0] + crop[2] > int(s.encoded.width) ||
        crop[1] + crop[3] > int(s.encoded.height)) return;
    bool srgb = format == VK_FORMAT_R8G8B8A8_SRGB || format == VK_FORMAT_B8G8R8A8_SRGB;
    VkFormat input_format = srgb ? VK_FORMAT_B8G8R8A8_SRGB : VK_FORMAT_B8G8R8A8_UNORM;
    VkImage input = srgb ? s.srgb.image : s.encoded.image;
    barrier(cb, s.depth, false); barrier(cb, s.motion, false); barrier(cb, s.hudless, false);
    clear(cb, s.depth, 1); clear(cb, s.motion); clear(cb, s.hudless); memory_barrier(cb);
    // Slots 0 and 1 belong to the normal present. These six source views have
    // independent lifetimes, proved by this frame's DX12 done value on reuse.
    unsigned filter_slot = 2 + unsigned(frame % 6);
    VkImage graded = vk_color_record(cb, filter_slot, input, input_format, crop);
    int zero_crop[4] = {0, 0, crop[2], crop[3]};
    const int *region = graded ? zero_crop : crop;
    VkImage source = graded ? graded : input;
    VkFormat source_format = graded ? VK_FORMAT_R16G16B16A16_SFLOAT : input_format;
    uint32_t source_w = graded ? crop[2] : s.encoded.width, source_h = graded ? crop[3] : s.encoded.height;
    layout(cb, s.hudless.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    bool fsr = vk_fsr_record(cb, filter_slot, source, source_format, source_w, source_h, region, s.hudless.image, to);
    if (!fsr) {
        VkImageBlit b{}; b.srcSubresource = b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        b.srcOffsets[0] = {region[0], region[1], 0}; b.srcOffsets[1] = {region[0] + crop[2], region[1] + crop[3], 1};
        b.dstOffsets[0] = {to[0], to[1], 0}; b.dstOffsets[1] = {to[0] + to[2], to[1] + to[3], 1};
        vkCmdBlitImage(cb, source, VK_IMAGE_LAYOUT_GENERAL, s.hudless.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_LINEAR);
    }
    layout(cb, s.hudless.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    int render_crop[4]; float velocity_scale[2];
    if (!xess_present_geometry(s.scene.projection_matrix, s.encoded.width, s.encoded.height, s.scene.w, s.scene.h,
        width, height, crop, to, render_crop, velocity_scale)) return;
    int rx = render_crop[0], ry = render_crop[1], rw = render_crop[2], rh = render_crop[3];
    VkImageBlit b{}; b.srcSubresource = b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    b.srcOffsets[0] = {rx, ry, 0}; b.srcOffsets[1] = {rx + rw, ry + rh, 1};
    b.dstOffsets[0] = {to[0], to[1], 0}; b.dstOffsets[1] = {to[0] + to[2], to[1] + to[3], 1};
    vkCmdBlitImage(cb, s.captured_depth.image, VK_IMAGE_LAYOUT_GENERAL, s.depth.image, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_NEAREST);
    vkCmdBlitImage(cb, s.captured_motion.image, VK_IMAGE_LAYOUT_GENERAL, s.motion.image, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_NEAREST);
    s.motion_scale_x = velocity_scale[0]; s.motion_scale_y = velocity_scale[1];
    memory_barrier(cb); s.mapped = true;
}
int vk_xess_fg_generate(uint64_t fence) {
    std::lock_guard lock(guard);
    Guides *slot = current();
    if (slot && slot->id == vk_reflex_submit_id()) slot->fence = fence;
    return 0; // Interpolation belongs to DXGI Present, never a second Vulkan blit.
}
void vk_xess_fg_marker(uint64_t frame, int marker) {
    std::lock_guard lock(guard);
    if (!bridge || !frame || frame > UINT32_MAX || marker < 0 || marker > 6) return;
    auto &entry = markers[frame % 128]; if (entry.id != frame) entry = {frame, 0};
    if (entry.bits & (1u << marker)) return;
    // XeLL and Vulkan latency marker enums use the same seven stage values.
    if (!VulkanStoryXessFgMarker(bridge, uint32_t(frame), marker)) entry.bits |= 1u << marker;
}
void vk_xess_fg_sleep(uint64_t frame) {
    std::lock_guard lock(guard);
    if (bridge && frame && frame <= UINT32_MAX) VulkanStoryXessFgSleep(bridge, uint32_t(frame));
}
VkResult vk_xess_fg_present(uint32_t index, VkSemaphore rendered, uint64_t frame, int vsync) {
    std::lock_guard lock(guard);
    if (!vk_xess_fg_live() || index >= 3 || !frame || frame > UINT32_MAX) return VK_ERROR_OUT_OF_DATE_KHR;
    // The acquired slot has a distinct release list. Its last DX12 done value
    // proved that the previous use of both lists completed before acquire.
    VkCommandBuffer cb = commands[index + 3]; vkResetCommandBuffer(cb, 0);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(cb, &begin) != VK_SUCCESS) return VK_ERROR_DEVICE_LOST;
    Guides &slot = slots[frame % 6];
    bool valid = slot.id == frame && slot.prepared && slot.hud && slot.mapped;
    if (!valid) {
        // Menus and loading still have a real backbuffer and a passthrough
        // presentation. A missing scene never borrows guides from an older frame.
        if (!wait(slot.done)) return VK_TIMEOUT;
        if (!image(slot.depth, VK_FORMAT_R32_SFLOAT) || !image(slot.motion, VK_FORMAT_R16G16_SFLOAT) ||
            !image(slot.hudless, VK_FORMAT_B8G8R8A8_UNORM)) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        barrier(cb, slot.depth, false); barrier(cb, slot.motion, false); barrier(cb, slot.hudless, false);
        clear(cb, slot.depth, 1); clear(cb, slot.motion); clear(cb, slot.hudless); memory_barrier(cb);
    }
    barrier(cb, colors[index], true); barrier(cb, slot.depth, true); barrier(cb, slot.motion, true); barrier(cb, slot.hudless, true);
    if (vkEndCommandBuffer(cb) != VK_SUCCESS) return VK_ERROR_DEVICE_LOST;
    uint64_t ready = sequence + 1, done = sequence + 2; sequence = done;
    VkCommandBufferSubmitInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO}; command.commandBuffer = cb;
    VkSemaphoreSubmitInfo wait_info{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}; wait_info.semaphore = rendered;
    wait_info.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSemaphoreSubmitInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}; signal.semaphore = timeline; signal.value = ready;
    signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2}; submit.commandBufferInfoCount = 1; submit.pCommandBufferInfos = &command;
    submit.waitSemaphoreInfoCount = submit.signalSemaphoreInfoCount = 1;
    submit.pWaitSemaphoreInfos = &wait_info; submit.pSignalSemaphoreInfos = &signal;
    vk_queue_lock(); VkResult result = vkQueueSubmit2(vk_ctx()->gfx_queue, 1, &submit, VK_NULL_HANDLE); vk_queue_unlock();
    if (result != VK_SUCCESS) return result;
    if (enabled != valid) {
        int result = VulkanStoryXessFgSetEnabled(bridge, valid ? 1 : 0);
        if (result < 0) return VK_ERROR_DEVICE_LOST;
        enabled = valid;
    }
    rsf_xess_bridge_frame f{}; f.struct_size = sizeof f; f.abi_version = RSF_XESS_BRIDGE_ABI_VERSION;
    f.frame_id = uint32_t(frame); f.reset = !valid || slot.scene.reset; f.vsync = vsync;
    f.color = colors[index].dx; f.depth = slot.depth.dx; f.motion = slot.motion.dx; f.hudless = slot.hudless.dx;
    if (valid) {
        memcpy(f.view_matrix, slot.scene.view_matrix, sizeof f.view_matrix);
        memcpy(f.projection_matrix, slot.scene.projection_matrix, sizeof f.projection_matrix);
    } else for (int i = 0; i < 4; ++i) f.view_matrix[i * 5] = f.projection_matrix[i * 5] = 1.0f;
    f.jitter_x = valid ? slot.scene.jx : 0; f.jitter_y = valid ? slot.scene.jy : 0;
    f.motion_scale_x = valid ? slot.motion_scale_x : 1;
    f.motion_scale_y = valid ? slot.motion_scale_y : 1;
    f.ready_fence_value = ready; f.done_fence_value = done;
    rsf_xess_bridge_present_status status{sizeof status, RSF_XESS_BRIDGE_ABI_VERSION};
    int code = RsfXessBridgePresent(bridge, &f, &status);
    slot.done = color_done[index] = done;
    if (code >= 0) { ++rendered_total; if (status.frames_presented > 1) generated_total += status.frames_presented - 1; }
    __atomic_store_n(&running, valid && status.fg_enabled && code >= 0, __ATOMIC_RELEASE);
    __atomic_store_n(&last_shown, status.frames_presented ? status.frames_presented : 1, __ATOMIC_RELEASE);
    if (frame <= 8 || !(frame % 600)) rt_log("xess-fg: frame %llu, guides %d, enabled %u, presents %u, result %d/%d",
        (unsigned long long)frame, valid, status.fg_enabled, status.frames_presented, code, status.fg_result);
    return code < 0 ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}
#endif
