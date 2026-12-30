// A small Vulkan 1.3 context: one device, one queue, images, and compute kernels with push descriptors.
#pragma once
#include <vulkan/vulkan.h>
#include <cstdint>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

namespace nrv {

void check(VkResult r, const char* what);
#define NRV_CHECK(e) ::nrv::check((e), #e)

struct Image {
    VkImage handle{};
    VkDeviceMemory memory{};
    VkImageView view{};
    VkFormat format{};
    uint32_t w{}, h{};
    VkImageLayout layout{VK_IMAGE_LAYOUT_UNDEFINED};
};

struct Buffer {
    VkBuffer handle{};
    VkDeviceMemory memory{};
    void* mapped{};
    VkDeviceSize bytes{};
};

struct Gpu {
    VkInstance instance{};
    VkPhysicalDevice physical{};
    VkDevice device{};
    VkQueue queue{};             // a network may be made ready on another thread meanwhile: use it through submit and idle, or with turn held
    std::shared_ptr<std::mutex> turn = std::make_shared<std::mutex>();
    uint32_t family{};
    VkQueue show_queue{};        // compute only: pictures reach the screen on time while the other queue is busy with the next one
    uint32_t show_family{};
    bool layered{};              // our layer below lsfg-vk is there
    float timestamp_ns{};
    std::string name;
    VkPhysicalDeviceMemoryProperties mem{};
    VkSampler linear{};
    PFN_vkCmdPushDescriptorSetKHR push_descriptors{};

    // wayland: also enable the surface and swapchain extensions. layer: put our layer below lsfg-vk, for frame generation
    void create(bool wayland, bool layer = false);
    void destroy();
    VkResult submit(const VkSubmitInfo& si, VkFence fence) const { const std::lock_guard g(*turn); return vkQueueSubmit(queue, 1, &si, fence); }
    void idle() const { const std::lock_guard g(*turn); vkQueueWaitIdle(queue); }
    uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags want) const;
    Image image(uint32_t w, uint32_t h, VkFormat f, VkImageUsageFlags usage, bool shared = false);   // shared: used by both queues
    VkImageView make_view(VkImage image, VkFormat f);
    void free(Image& i);
    Buffer buffer(VkDeviceSize bytes, VkBufferUsageFlags usage);   // host visible, mapped
    void free(Buffer& b);
};

// Full barrier between two layouts of one image.
void to_layout(VkCommandBuffer cmd, Image& i, VkImageLayout layout);
// Everything written so far is visible to everything after.
void barrier(VkCommandBuffer cmd);

struct Kernel {
    struct Bind { const Image* image{}; const Buffer* buffer{}; bool storage{}; };
    static Bind tex(const Image& i) { return {&i, nullptr, false}; }
    static Bind img(const Image& i) { return {&i, nullptr, true}; }
    static Bind buf(const Buffer& b) { return {nullptr, &b, true}; }

    // layout: 't' sampled image, 'i' storage image, 'b' storage buffer, one letter per binding
    void create(const Gpu& gpu, const uint32_t* spirv, size_t bytes, const char* layout, uint32_t push_bytes);
    void destroy(const Gpu& gpu);
    void run(const Gpu& gpu, VkCommandBuffer cmd, const std::vector<Bind>& binds, const void* push, uint32_t gx, uint32_t gy) const;

    VkDescriptorSetLayout set_layout{};
    VkPipelineLayout layout{};
    VkPipeline pipeline{};
    std::string kinds;
    uint32_t push_bytes{};
};

}  // namespace nrv
