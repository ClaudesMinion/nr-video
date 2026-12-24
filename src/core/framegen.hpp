// Frames in between, by Lossless Scaling's frame generation. lsfg-vk (the installed layer, as it is) only works on what a program shows:
// so the picture is shown on a surface that is no screen, and our layer below lsfg-vk hands over every frame that arrives there.
// When they reach the real screen is up to the engine; lsfg-vk itself would show them right behind each other.
#pragma once
#include "catch.h"
#include "vk.hpp"
#include <array>
#include <atomic>

namespace nrv {

// The driver's side of our layer: functions from here go past lsfg-vk. The usual ones if the layer is not there.
PFN_vkGetDeviceProcAddr below(const Gpu& gpu);

class FrameGen {
public:
    // Before Gpu::create: names our settings file and our layer to the Vulkan loader. Empty, or why there will be no frame generation.
    static std::string prepare(const char* program);
    explicit FrameGen(Gpu& gpu);
    ~FrameGen();
    struct Picture { Image image; std::atomic<bool> busy{false}; };
    // The frames to show for this picture, in order, the picture itself last; empty if it did not work (see problem()).
    // Each is busy until whoever shows it says otherwise. times: 2 or 3. Waits for the GPU.
    std::vector<Picture*> make(Image& picture, int times);
    void restart() { drop(); }          // the next picture has nothing to do with the last; also frees the memory
    const std::string& problem() const { return problem_; }
    float ms() const { return ms_; }

private:
    static bool write(int times);
    static void caught(void* self, const NrvCaught* f);
    void take(const NrvCaught& f);
    void build(uint32_t w, uint32_t h, int times);
    void drop();
    Gpu& gpu_;
    PFN_nrv_catch catch_{};
    VkSurfaceKHR surface_{};
    VkSwapchainKHR chain_{};
    std::vector<VkImage> images_;
    std::vector<VkSemaphore> done_;
    std::array<Picture, 10> ring_;
    std::vector<Picture*> got_;
    VkSemaphore ready_{};
    VkFence fence_{}, taken_{};
    VkCommandPool pool_{};
    VkCommandBuffer cmd_{}, copy_{};
    uint32_t w_{}, h_{};
    int times_{}, fed_{};
    float ms_{};
    bool failed_{};
    std::string problem_;
};

}  // namespace nrv
