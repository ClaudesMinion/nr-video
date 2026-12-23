// Finds the video in a window by what keeps changing. A wrong answer is harmless: the overlay always shows the same place it read.
#pragma once
#include "pipeline.hpp"
#include "change_spv.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace nrv {

class Finder {
public:
    explicit Finder(Gpu& g) : gpu_(g) {
        k_.create(g, change_spv, sizeof change_spv, "tib", 0);
        VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, g.family};
        NRV_CHECK(vkCreateCommandPool(g.device, &pc, nullptr, &pool_));
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool_, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        NRV_CHECK(vkAllocateCommandBuffers(g.device, &ai, &cmd_));
        VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        NRV_CHECK(vkCreateFence(g.device, &fc, nullptr, &fence_));
    }
    ~Finder() {
        gpu_.free(last_); gpu_.free(cells_); k_.destroy(gpu_);
        vkDestroyFence(gpu_.device, fence_, nullptr); vkDestroyCommandPool(gpu_.device, pool_, nullptr);
    }
    void reset() { frames_ = 0; agree_ = 0; found_ = {}; candidate_ = {}; std::fill(heat_.begin(), heat_.end(), 0.0f); }
    const Rect& area() const { return found_; }   // w 0: none yet

    void look(const Image& in) {
        const uint32_t w = in.w / 4, h = in.h / 4;
        if (!last_.handle || last_.w != w || last_.h != h) {
            vkQueueWaitIdle(gpu_.queue);
            gpu_.free(last_); gpu_.free(cells_);
            last_ = gpu_.image(w, h, VK_FORMAT_R16_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT);
            cells_ = gpu_.buffer(VkDeviceSize(w) * h * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
            heat_.assign(size_t(w) * h, 0.0f);
            reset();
        }
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
        NRV_CHECK(vkBeginCommandBuffer(cmd_, &bi));
        if (last_.layout != VK_IMAGE_LAYOUT_GENERAL) to_layout(cmd_, last_, VK_IMAGE_LAYOUT_GENERAL);
        k_.run(gpu_, cmd_, {Kernel::tex(in), Kernel::img(last_), Kernel::buf(cells_)}, nullptr, (w + 7) / 8, (h + 7) / 8);
        NRV_CHECK(vkEndCommandBuffer(cmd_));
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &cmd_;
        NRV_CHECK(vkQueueSubmit(gpu_.queue, 1, &si, fence_));
        NRV_CHECK(vkWaitForFences(gpu_.device, 1, &fence_, VK_TRUE, 5'000'000'000ull));
        NRV_CHECK(vkResetFences(gpu_.device, 1, &fence_));
        if (frames_++ == 0) return;   // nothing to compare the first with
        const auto* c = static_cast<const uint32_t*>(cells_.mapped);
        for (size_t i = 0; i < heat_.size(); ++i) heat_[i] = heat_[i] * 0.96f + float(c[i]) * 0.04f;
        if (frames_ < 20 || frames_ % 6) return;
        judge(int(w), int(h));
    }

private:
    void judge(int w, int h) {
        const int B = 8, bw = w / B, bh = h / B;
        const auto hot = [&](int x, int y) { return heat_[size_t(y) * w + x] > 0.12f; };
        std::vector<int> mark(size_t(bw) * bh, 0);
        for (int y = 0; y < bh; ++y) for (int x = 0; x < bw; ++x) {
            int n = 0;
            for (int j = 0; j < B; ++j) for (int i = 0; i < B; ++i) n += hot(x * B + i, y * B + j);
            mark[size_t(y) * bw + x] = n >= 12 ? -1 : 0;
        }
        int best = 0, x0 = 0, y0 = 0, x1 = 0, y1 = 0, id = 0;
        std::vector<int> todo;
        for (int s = 0; s < bw * bh; ++s) if (mark[size_t(s)] == -1) {
            int n = 0, ax = bw, ay = bh, bx = 0, by = 0;
            todo.assign(1, s); mark[size_t(s)] = ++id;
            while (!todo.empty()) {
                const int q = todo.back(); todo.pop_back(); ++n;
                const int x = q % bw, y = q / bw;
                ax = std::min(ax, x); bx = std::max(bx, x); ay = std::min(ay, y); by = std::max(by, y);
                for (int j = -2; j <= 2; ++j) for (int i = -2; i <= 2; ++i)   // small calm patches do not split a video
                    if (x + i >= 0 && x + i < bw && y + j >= 0 && y + j < bh && mark[size_t(y + j) * bw + x + i] == -1) { mark[size_t(y + j) * bw + x + i] = id; todo.push_back((y + j) * bw + x + i); }
            }
            if (n > best) { best = n; x0 = ax * B; y0 = ay * B; x1 = (bx + 1) * B; y1 = (by + 1) * B; }
        }
        Rect r;
        if (best && (x1 - x0) >= 48 && (y1 - y0) >= 28) {
            // to the cell: the outermost line in which enough is changing
            const auto col = [&](int x) { int n = 0; for (int y = y0; y < y1; ++y) n += hot(x, y); return n * 12 >= y1 - y0; };
            const auto row = [&](int y) { int n = 0; for (int x = x0; x < x1; ++x) n += hot(x, y); return n * 12 >= x1 - x0; };
            int l = std::max(0, x0 - B), rr = std::min(w, x1 + B), t = std::max(0, y0 - B), b = std::min(h, y1 + B);
            while (l < rr && !col(l)) ++l;
            while (rr > l && !col(rr - 1)) --rr;
            while (t < b && !row(t)) ++t;
            while (b > t && !row(b - 1)) --b;
            r = {float(l * 4), float(t * 4), float((rr - l) * 4), float((b - t) * 4)};
        }
        const auto near = [](const Rect& a, const Rect& b, float d) { return std::abs(a.x - b.x) <= d && std::abs(a.y - b.y) <= d && std::abs(a.x + a.w - b.x - b.w) <= d && std::abs(a.y + a.h - b.y - b.h) <= d; };
        if (found_.w > 0) {
            // A calm scene shrinks what changes; the video itself has not moved then. Only growth, or a really different place, counts.
            const bool inside = r.w == 0 || (r.x >= found_.x - 8 && r.y >= found_.y - 8 && r.x + r.w <= found_.x + found_.w + 8 && r.y + r.h <= found_.y + found_.h + 8);
            if (inside) { agree_ = 0; return; }
        }
        if (r.w > 0 && near(r, candidate_, 8)) ++agree_; else agree_ = 0;
        candidate_ = r;
        if (agree_ >= (found_.w > 0 ? 8 : 3)) { found_ = r; agree_ = 0; }
    }

    Gpu& gpu_;
    Kernel k_;
    Image last_;
    Buffer cells_;
    std::vector<float> heat_;
    VkCommandPool pool_{}; VkCommandBuffer cmd_{}; VkFence fence_{};
    int frames_{}, agree_{};
    Rect found_, candidate_;
};

}  // namespace nrv
