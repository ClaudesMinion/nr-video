// Tells a new picture of the video from the same one handed over again: a browser gives one on every refresh of the screen, 165 a second
// for a video with 30. Compared with the last new picture, so that a slow fade adds up until it counts.
#pragma once
#include "pipeline.hpp"
#include "repeat_spv.h"

namespace nrv {

class RepeatCheck {
public:
    static constexpr float kStep = 0.5f / 255;      // a cell has changed when its mean brightness moved this much: one step in half of its pixels
    static constexpr float kShare = 0.0002f;        // a picture is new when more of its cells than this have changed. Chrome's repeats: none at all
    explicit RepeatCheck(Gpu& g) : gpu_(g) {
        k_.create(g, repeat_spv, sizeof repeat_spv, "tiib", 12);
        VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, g.family};
        NRV_CHECK(vkCreateCommandPool(g.device, &pc, nullptr, &pool_));
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool_, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        NRV_CHECK(vkAllocateCommandBuffers(g.device, &ai, &cmd_));
        VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        NRV_CHECK(vkCreateFence(g.device, &fc, nullptr, &fence_));
        count_ = g.buffer(4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    }
    ~RepeatCheck() {
        for (auto& i : seen_) gpu_.free(i);
        gpu_.free(count_); k_.destroy(gpu_);
        vkDestroyFence(gpu_.device, fence_, nullptr); vkDestroyCommandPool(gpu_.device, pool_, nullptr);
    }
    void reset() { known_ = false; }
    float changed() const { return changed_; }      // the share of cells that differ, of the last picture looked at
    // Whether the video, at part of this picture, is one not seen yet.
    bool fresh(const Image& in, Rect part) {
        const uint32_t w = uint32_t(part.w) / 4, h = uint32_t(part.h) / 4;
        if (seen_[0].w != w || seen_[0].h != h) {
            vkQueueWaitIdle(gpu_.queue);
            for (auto& i : seen_) { gpu_.free(i); i = gpu_.image(w, h, VK_FORMAT_R16_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT); }
            known_ = false;
        }
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
        NRV_CHECK(vkBeginCommandBuffer(cmd_, &bi));
        for (auto& i : seen_) if (i.layout != VK_IMAGE_LAYOUT_GENERAL) to_layout(cmd_, i, VK_IMAGE_LAYOUT_GENERAL);
        *static_cast<uint32_t*>(count_.mapped) = 0;
        const float pc[3] = {part.x, part.y, kStep};
        k_.run(gpu_, cmd_, {Kernel::tex(in), Kernel::img(seen_[last_]), Kernel::img(seen_[last_ ^ 1]), Kernel::buf(count_)}, pc, (w + 7) / 8, (h + 7) / 8);
        NRV_CHECK(vkEndCommandBuffer(cmd_));
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &cmd_;
        NRV_CHECK(vkQueueSubmit(gpu_.queue, 1, &si, fence_));
        NRV_CHECK(vkWaitForFences(gpu_.device, 1, &fence_, VK_TRUE, 5'000'000'000ull));
        NRV_CHECK(vkResetFences(gpu_.device, 1, &fence_));
        changed_ = known_ ? float(*static_cast<const uint32_t*>(count_.mapped)) / float(w * h) : 1.0f;
        if (known_ && changed_ <= kShare) return false;
        last_ ^= 1; known_ = true;
        return true;
    }
private:
    Gpu& gpu_;
    Kernel k_;
    Image seen_[2];
    Buffer count_;
    int last_{};
    bool known_{};
    float changed_{};
    VkCommandPool pool_{}; VkCommandBuffer cmd_{}; VkFence fence_{};
};

}  // namespace nrv
