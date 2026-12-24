// See catch.h. Loaded only by nr-video-engine, which names it when it makes its Vulkan instance.
#include "catch.h"
#include <vulkan/vk_layer.h>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>

#define EXPORT extern "C" __attribute__((visibility("default")))

namespace {
struct Device {
    PFN_vkGetDeviceProcAddr next{};
    PFN_vkDestroyDevice destroy{};
    PFN_vkCreateSwapchainKHR create_chain{};
    PFN_vkDestroySwapchainKHR destroy_chain{};
    PFN_vkGetSwapchainImagesKHR images{};
    PFN_vkQueuePresentKHR present{};
};
struct Chain { VkSurfaceKHR surface; VkFormat format; VkExtent2D extent; std::vector<VkImage> images; };
struct Catcher { NrvCatchFn fn; void* user; };
std::mutex lock;
struct Instance { VkInstance handle{}; PFN_vkGetInstanceProcAddr next{}; };
std::map<void*, Instance> instances;
std::map<void*, Device> devices;
std::map<VkSwapchainKHR, Chain> chains;
std::map<VkSurfaceKHR, Catcher> catchers;

// a queue, a device and everything else of one device share this first word
void* key(const void* h) { return *static_cast<void* const*>(h); }
Device device(const void* h) { std::lock_guard g(lock); auto i = devices.find(key(h)); return i == devices.end() ? Device{} : i->second; }

template <class T> T* link(const void* p, VkStructureType type) {
    auto* c = static_cast<const T*>(p);
    while (c && !(c->sType == type && c->function == VK_LAYER_LINK_INFO)) c = static_cast<const T*>(c->pNext);
    return const_cast<T*>(c);
}

VKAPI_ATTR VkResult VKAPI_CALL CreateInstance(const VkInstanceCreateInfo* ci, const VkAllocationCallbacks* a, VkInstance* out) {
    auto* l = link<VkLayerInstanceCreateInfo>(ci->pNext, VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO);
    if (!l) return VK_ERROR_INITIALIZATION_FAILED;
    const auto gipa = l->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    l->u.pLayerInfo = l->u.pLayerInfo->pNext;
    const VkResult r = PFN_vkCreateInstance(gipa(nullptr, "vkCreateInstance"))(ci, a, out);
    if (r == VK_SUCCESS) { std::lock_guard g(lock); instances[key(*out)] = {*out, gipa}; }
    return r;
}
VKAPI_ATTR void VKAPI_CALL DestroyInstance(VkInstance i, const VkAllocationCallbacks* a) {
    if (!i) return;
    PFN_vkGetInstanceProcAddr gipa;
    { std::lock_guard g(lock); gipa = instances[key(i)].next; instances.erase(key(i)); }
    PFN_vkDestroyInstance(gipa(i, "vkDestroyInstance"))(i, a);
}
VKAPI_ATTR VkResult VKAPI_CALL CreateDevice(VkPhysicalDevice p, const VkDeviceCreateInfo* ci, const VkAllocationCallbacks* a, VkDevice* out) {
    auto* l = link<VkLayerDeviceCreateInfo>(ci->pNext, VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO);
    if (!l) return VK_ERROR_INITIALIZATION_FAILED;
    const auto gipa = l->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    const auto gdpa = l->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    l->u.pLayerInfo = l->u.pLayerInfo->pNext;
    VkInstance instance; { std::lock_guard g(lock); instance = instances[key(p)].handle; }
    const VkResult r = PFN_vkCreateDevice(gipa(instance, "vkCreateDevice"))(p, ci, a, out);
    if (r != VK_SUCCESS) return r;
    Device d;
    d.next = gdpa;
    const auto get = [&](auto& f, const char* n) { f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(gdpa(*out, n)); };
    get(d.destroy, "vkDestroyDevice"); get(d.create_chain, "vkCreateSwapchainKHR"); get(d.destroy_chain, "vkDestroySwapchainKHR");
    get(d.images, "vkGetSwapchainImagesKHR"); get(d.present, "vkQueuePresentKHR");
    std::lock_guard g(lock); devices[key(*out)] = d;
    return r;
}
VKAPI_ATTR void VKAPI_CALL DestroyDevice(VkDevice v, const VkAllocationCallbacks* a) {
    if (!v) return;
    const Device d = device(v);
    { std::lock_guard g(lock); devices.erase(key(v)); }
    d.destroy(v, a);
}
VKAPI_ATTR VkResult VKAPI_CALL CreateSwapchain(VkDevice v, const VkSwapchainCreateInfoKHR* ci, const VkAllocationCallbacks* a, VkSwapchainKHR* out) {
    const Device d = device(v);
    bool ours; { std::lock_guard g(lock); ours = catchers.count(ci->surface); }
    if (!ours) return d.create_chain(v, ci, a, out);
    VkSwapchainCreateInfoKHR c = *ci;
    c.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    const VkResult r = d.create_chain(v, &c, a, out);
    if (r != VK_SUCCESS) return r;
    Chain ch{c.surface, c.imageFormat, c.imageExtent, {}};
    uint32_t n = 0;
    d.images(v, *out, &n, nullptr); ch.images.resize(n); d.images(v, *out, &n, ch.images.data());
    std::lock_guard g(lock); chains[*out] = std::move(ch);
    return r;
}
VKAPI_ATTR void VKAPI_CALL DestroySwapchain(VkDevice v, VkSwapchainKHR s, const VkAllocationCallbacks* a) {
    { std::lock_guard g(lock); chains.erase(s); }
    device(v).destroy_chain(v, s, a);
}
VKAPI_ATTR VkResult VKAPI_CALL QueuePresent(VkQueue q, const VkPresentInfoKHR* pi) {
    const Device d = device(q);
    if (pi->swapchainCount == 1) {
        NrvCaught f{}; Catcher c{};
        {
            std::lock_guard g(lock);
            if (auto i = chains.find(pi->pSwapchains[0]); i != chains.end())
                if (auto k = catchers.find(i->second.surface); k != catchers.end()) {
                    c = k->second;
                    f = {q, i->second.images[pi->pImageIndices[0]], i->second.format, i->second.extent, pi->waitSemaphoreCount, pi->pWaitSemaphores};
                }
        }
        if (c.fn) {
            c.fn(c.user, &f);
            VkPresentInfoKHR p = *pi;
            p.waitSemaphoreCount = 0; p.pWaitSemaphores = nullptr;
            return d.present(q, &p);
        }
    }
    return d.present(q, pi);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetDeviceProcAddr(VkDevice v, const char* n);
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetInstanceProcAddr(VkInstance i, const char* n);
PFN_vkVoidFunction own(const char* n, bool instance) {
#define OWN(name) if (!std::strcmp(n, "vk" #name)) return reinterpret_cast<PFN_vkVoidFunction>(&name)
    if (instance) { OWN(GetInstanceProcAddr); OWN(CreateInstance); OWN(DestroyInstance); OWN(CreateDevice); }
    OWN(GetDeviceProcAddr); OWN(DestroyDevice);
    if (!std::strcmp(n, "vkCreateSwapchainKHR")) return reinterpret_cast<PFN_vkVoidFunction>(&CreateSwapchain);
    if (!std::strcmp(n, "vkDestroySwapchainKHR")) return reinterpret_cast<PFN_vkVoidFunction>(&DestroySwapchain);
    if (!std::strcmp(n, "vkQueuePresentKHR")) return reinterpret_cast<PFN_vkVoidFunction>(&QueuePresent);
#undef OWN
    return nullptr;
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetDeviceProcAddr(VkDevice v, const char* n) {
    if (auto f = own(n, false)) return f;
    const Device d = device(v);
    return d.next ? d.next(v, n) : nullptr;
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetInstanceProcAddr(VkInstance i, const char* n) {
    if (auto f = own(n, true)) return f;
    if (!i) return nullptr;
    PFN_vkGetInstanceProcAddr g; { std::lock_guard l(lock); g = instances[key(i)].next; }
    return g ? g(i, n) : nullptr;
}
}  // namespace

EXPORT VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* v) {
    if (v->loaderLayerInterfaceVersion < 2) return VK_ERROR_INITIALIZATION_FAILED;
    v->loaderLayerInterfaceVersion = 2;
    v->pfnGetInstanceProcAddr = GetInstanceProcAddr; v->pfnGetDeviceProcAddr = GetDeviceProcAddr; v->pfnGetPhysicalDeviceProcAddr = nullptr;
    return VK_SUCCESS;
}
EXPORT void nrv_catch(VkSurfaceKHR s, NrvCatchFn fn, void* user) { std::lock_guard g(lock); if (fn) catchers[s] = {fn, user}; else catchers.erase(s); }
EXPORT PFN_vkGetDeviceProcAddr nrv_catch_below(VkDevice v) { return device(v).next; }
