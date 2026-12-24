// The piece of NR Video that sits below lsfg-vk in its own process: every frame lsfg-vk shows on our off-screen surface is handed to us
// instead, and our real screen can be reached without going through lsfg-vk.
#pragma once
#include <vulkan/vulkan.h>

#define NRV_CATCH_LAYER "VK_LAYER_NRVIDEO_catch"

struct NrvCaught {
    VkQueue queue;
    VkImage image;              // in PRESENT_SRC layout, and to be left in it
    VkFormat format;
    VkExtent2D extent;
    uint32_t wait_count;        // these must be waited for, by the callback's own submit
    const VkSemaphore* waits;
};
typedef void (*NrvCatchFn)(void* user, const NrvCaught* frame);

extern "C" {
typedef void (*PFN_nrv_catch)(VkSurfaceKHR surface, NrvCatchFn fn, void* user);   // fn null: no longer
typedef PFN_vkGetDeviceProcAddr (*PFN_nrv_catch_below)(VkDevice device);          // the driver's side of this layer
}
