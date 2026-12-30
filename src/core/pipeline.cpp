#include "pipeline.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include "prep_spv.h"
#include "half_spv.h"
#include "motion_spv.h"
#include "dense_spv.h"
#include "spatial_spv.h"
#include "down_spv.h"
#include "compose_spv.h"

namespace nrv {

static uint32_t groups(uint32_t n, uint32_t g) { return (n + g - 1) / g; }

Pipeline::Pipeline(Gpu& gpu, std::string weights, std::string shaders, std::string fsr4)
    : gpu_(gpu), weights_(std::move(weights)), shaders_(std::move(shaders)), fsr4_path_(std::move(fsr4)) {
    prep_.create(gpu, prep_spv, sizeof prep_spv, "tii", 28);
    half_.create(gpu, half_spv, sizeof half_spv, "ti", 0);
    motion_.create(gpu, motion_spv, sizeof motion_spv, "tttib", 8);
    dense_.create(gpu, dense_spv, sizeof dense_spv, "tttii", 0);
    spatial_.create(gpu, spatial_spv, sizeof spatial_spv, "ti", 0);
    down_.create(gpu, down_spv, sizeof down_spv, "ti", 4);
    compose_.create(gpu, compose_spv, sizeof compose_spv, "tti", 20);
    stats_ = gpu.buffer(16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; pi.queueFamilyIndex = gpu.family;
    NRV_CHECK(vkCreateCommandPool(gpu.device, &pi, nullptr, &pool_));
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = pool_; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 2;
    NRV_CHECK(vkAllocateCommandBuffers(gpu.device, &ai, cmd_));
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    NRV_CHECK(vkCreateFence(gpu.device, &fi, nullptr, &fence_));
    VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qi.queryType = VK_QUERY_TYPE_TIMESTAMP; qi.queryCount = 6;
    NRV_CHECK(vkCreateQueryPool(gpu.device, &qi, nullptr, &queries_));
}

Pipeline::~Pipeline() {
    if (making_.valid()) if (const Net n = making_.get(); n.ctx) amdnr_destroy(n.ctx);
    gpu_.idle();
    drop();
    clear();
    for (auto* k : {&prep_, &half_, &motion_, &dense_, &spatial_, &down_, &compose_}) k->destroy(gpu_);
    gpu_.free(stats_);
    vkDestroyQueryPool(gpu_.device, queries_, nullptr);
    vkDestroyFence(gpu_.device, fence_, nullptr);
    vkDestroyCommandPool(gpu_.device, pool_, nullptr);
}

void Pipeline::clear() {
    fsr4_.destroy();
    for (auto* i : {&colour_, &dense_mv_, &reactive_, &depth_, &exposure_, &big_, &half_way_, &fit_, &shown_}) gpu_.free(*i);
    for (auto& p : luma_) for (auto& i : p) gpu_.free(i);
    for (auto& i : mv_) gpu_.free(i);
}

void Pipeline::set(const Settings& s) {
    if (s.upscaler != set_.upscaler) fsr_failed_ = false, fresh_ = true;
    if (s.nr != set_.nr || s.nr_quality != set_.nr_quality || s.nr_full != set_.nr_full) nr_failed_ = no_full_ = false;
    set_ = s;
}

VkCommandBuffer Pipeline::begin(int k) {
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    NRV_CHECK(vkBeginCommandBuffer(cmd_[k], &bi));
    return cmd_[k];
}

void Pipeline::submit(VkCommandBuffer cmd) {
    NRV_CHECK(vkEndCommandBuffer(cmd));
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1; si.pCommandBuffers = &cmd;
    NRV_CHECK(gpu_.submit(si, fence_));
    NRV_CHECK(vkWaitForFences(gpu_.device, 1, &fence_, VK_TRUE, 5'000'000'000ull));
    NRV_CHECK(vkResetFences(gpu_.device, 1, &fence_));
}

void Pipeline::build(uint32_t sw, uint32_t sh, uint32_t ow, uint32_t oh, uint32_t bw, uint32_t bh) {
    gpu_.idle();
    if (ow != ow_ || oh != oh_) { drop(); nr_failed_ = no_full_ = false; }   // NR knows only the size shown
    clear();
    sw_ = sw; sh_ = sh; ow_ = ow; oh_ = oh; bw_ = bw; bh_ = bh;
    fresh_ = true; fsr_failed_ = false;
    const VkImageUsageFlags rw = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
    const VkImageUsageFlags copy = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    colour_ = gpu_.image(sw, sh, VK_FORMAT_R16G16B16A16_SFLOAT, rw | copy);
    levels_ = 1;
    while (levels_ < kLevels && std::min(sw, sh) >> levels_ >= 32) ++levels_;
    for (int l = 0; l < levels_; ++l) {
        const uint32_t w = std::max(1u, sw >> l), h = std::max(1u, sh >> l);
        for (auto& p : luma_) p[l] = gpu_.image(w, h, VK_FORMAT_R16_SFLOAT, rw);
        mv_[l] = gpu_.image(groups(w, 8), groups(h, 8), VK_FORMAT_R16G16B16A16_SFLOAT, rw);
    }
    dense_mv_ = gpu_.image(sw, sh, VK_FORMAT_R16G16_SFLOAT, rw | copy);
    reactive_ = gpu_.image(sw, sh, VK_FORMAT_R8_UNORM, rw | copy);
    depth_ = gpu_.image(sw, sh, VK_FORMAT_D32_SFLOAT, VK_IMAGE_USAGE_SAMPLED_BIT | copy);
    exposure_ = gpu_.image(1, 1, VK_FORMAT_R32_SFLOAT, rw | copy);
    big_ = gpu_.image(bw, bh, VK_FORMAT_R16G16B16A16_SFLOAT, rw | copy);
    shown_ = gpu_.image(ow, oh, VK_FORMAT_A2B10G10R10_UNORM_PACK32, rw | copy, true);
    auto cmd = begin(0);
    if (bw != ow || bh != oh) {
        half_way_ = gpu_.image(ow, bh, VK_FORMAT_R16G16B16A16_SFLOAT, rw);
        fit_ = gpu_.image(ow, oh, VK_FORMAT_R16G16B16A16_SFLOAT, rw);
        to_layout(cmd, half_way_, VK_IMAGE_LAYOUT_GENERAL);
        to_layout(cmd, fit_, VK_IMAGE_LAYOUT_GENERAL);
    }
    for (auto* i : {&colour_, &dense_mv_, &reactive_, &depth_, &exposure_, &big_, &shown_}) to_layout(cmd, *i, VK_IMAGE_LAYOUT_GENERAL);
    for (auto& p : luma_) for (int l = 0; l < levels_; ++l) to_layout(cmd, p[l], VK_IMAGE_LAYOUT_GENERAL);
    for (int l = 0; l < levels_; ++l) to_layout(cmd, mv_[l], VK_IMAGE_LAYOUT_GENERAL);
    const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    const VkImageSubresourceRange deep{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    const VkClearDepthStencilValue far_away{0.5f, 0};
    const VkClearColorValue one{{1, 0, 0, 0}}, zero{};
    vkCmdClearColorImage(cmd, exposure_.handle, exposure_.layout, &one, 1, &all);
    to_layout(cmd, exposure_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    vkCmdClearDepthStencilImage(cmd, depth_.handle, depth_.layout, &far_away, 1, &deep);
    vkCmdClearColorImage(cmd, dense_mv_.handle, dense_mv_.layout, &zero, 1, &all);
    vkCmdClearColorImage(cmd, reactive_.handle, reactive_.layout, &zero, 1, &all);
    to_layout(cmd, depth_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    submit(cmd);
}

// Puts the network the settings ask for to work, or starts making it. The GPU is done with everything here: run() waits for it.
void Pipeline::renew() {
    if (!set_.nr || nr_failed_) drop();
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(set_.nr && !nr_.ctx ? patience_ms : 0);
    for (;;) {
        const Net want{nullptr, ow_, oh_, set_.nr_quality, set_.nr_full && !no_full_};
        if (making_.valid()) {
            if (making_.wait_until(until) != std::future_status::ready) return;
            const Net n = making_.get();
            if (!set_.nr || !n.same(want)) { if (n.ctx) amdnr_destroy(n.ctx); }   // something else is wanted by now
            else if (n.ctx) { drop(); nr_ = n; ++networks_; }
            else {
                std::fprintf(stderr, "NR: %s\n", n.why.c_str());
                if (n.full) no_full_ = true; else { nr_failed_ = true; drop(); }
            }
            continue;
        }
        if (!set_.nr || nr_failed_ || (nr_.ctx && nr_.same(want))) return;
        making_ = std::async(std::launch::async, [n = want, g = gpu_, weights = weights_, shaders = shaders_, format = shown_.format]() mutable {
            AmdnrDevice d{};
            d.instance = g.instance; d.physical_device = g.physical; d.device = g.device; d.queue = g.queue; d.queue_family = g.family;
            d.queue_lock = [](void* m) { static_cast<std::mutex*>(m)->lock(); }; d.queue_unlock = [](void* m) { static_cast<std::mutex*>(m)->unlock(); };
            d.queue_user = g.turn.get();
            AmdnrConfig c{};
            c.weights_dir = weights.c_str(); c.shaders_dir = shaders.c_str();
            c.model_id = n.full ? AMDNR_MODEL_FULL : AMDNR_MODEL_OPT_ULTRA;
            c.temporal_cadence = 1; c.passes = 1; c.preset = n.quality; c.frame_format = format;
            if (const auto r = amdnr_create(&d, &c, n.w, n.h, &n.ctx); r != AMDNR_OK) { n.ctx = nullptr; n.why = std::to_string(int(r)) + " " + amdnr_last_error(nullptr); }
            return n;
        });
    }
}

Image& Pipeline::run(Image& in, Rect part, uint32_t ow, uint32_t oh, float frame_ms) {
    uint32_t sw = ow, sh = oh;
    if (set_.upscaler != Upscaler::Off && set_.source_height && set_.source_height < oh) {
        sh = set_.source_height & ~1u;
        sw = uint32_t(std::lround(double(sh) * ow / oh)) & ~1u;
    }
    uint32_t bw = ow, bh = oh;
    if (set_.upscaler == Upscaler::Fsr4 && set_.super > 1.01f) {
        bw = uint32_t(std::lround(float(ow) * set_.super)) & ~7u;
        bh = uint32_t(std::lround(float(oh) * set_.super)) & ~7u;
    }
    if (bw != bw_ || bh != bh_ || sw != sw_ || sh != sh_ || ow != ow_ || oh != oh_) build(sw, sh, ow, oh, bw, bh);
    problem_.clear();

    // FSR 4 and NR are made when first needed and dropped when switched off, so that they hold no memory then.
    const bool want_fsr = set_.upscaler == Upscaler::Fsr4;
    if (want_fsr && !fsr4_.ready() && !fsr_failed_) {
        try { fsr4_.create(gpu_, fsr4_path_, sw, sh, bw, bh); fresh_ = true; }
        catch (const std::exception& e) { fsr_failed_ = true; std::fprintf(stderr, "%s\n", e.what()); }
    } else if (!want_fsr && fsr4_.ready()) fsr4_.destroy();
    if (want_fsr && fsr_failed_) problem_ = "FSR 4 did not start; using the plain upscaler";
    renew();
    if (set_.nr && no_full_) problem_ += (problem_.empty() ? "" : ". ") + std::string("The Full network did not start; Efficient runs");
    if (set_.nr && nr_failed_) problem_ += (problem_.empty() ? "" : ". ") + std::string("NR did not start");

    // First: the source picture and where everything in it came from.
    const bool temporal = want_fsr && fsr4_.ready();
    now_ ^= 1;
    auto* cur = luma_[now_]; auto* old = luma_[now_ ^ 1];
    auto cmd = begin(0);
    vkCmdResetQueryPool(cmd, queries_, 0, 6);
    vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, queries_, 0);
    if (colour_.layout != VK_IMAGE_LAYOUT_GENERAL) to_layout(cmd, colour_, VK_IMAGE_LAYOUT_GENERAL);
    if (dense_mv_.layout != VK_IMAGE_LAYOUT_GENERAL) to_layout(cmd, dense_mv_, VK_IMAGE_LAYOUT_GENERAL);
    if (reactive_.layout != VK_IMAGE_LAYOUT_GENERAL) to_layout(cmd, reactive_, VK_IMAGE_LAYOUT_GENERAL);
    struct { float ox, oy, ew, eh; int w, h, area; } pp{part.x, part.y, part.w, part.h, int(sw), int(sh), part.w / float(sw) > 2.05f};
    prep_.run(gpu_, cmd, {Kernel::tex(in), Kernel::img(colour_), Kernel::img(cur[0])}, &pp, groups(sw, 8), groups(sh, 8));
    std::memset(stats_.mapped, 0, 16);
    if (temporal) {
        for (int l = 1; l < levels_; ++l)
            half_.run(gpu_, cmd, {Kernel::tex(cur[l - 1]), Kernel::img(cur[l])}, nullptr, groups(cur[l].w, 8), groups(cur[l].h, 8));
        if (!fresh_) {
            for (int l = levels_ - 1; l >= 0; --l) {
                const int pc[2] = {l == levels_ - 1, l == 0};
                motion_.run(gpu_, cmd, {Kernel::tex(cur[l]), Kernel::tex(old[l]), Kernel::tex(mv_[std::min(l + 1, levels_ - 1)]),
                                        Kernel::img(mv_[l]), Kernel::buf(stats_)}, pc, groups(mv_[l].w, 4), groups(mv_[l].h, 4));
            }
            dense_.run(gpu_, cmd, {Kernel::tex(cur[0]), Kernel::tex(old[0]), Kernel::tex(mv_[0]), Kernel::img(dense_mv_), Kernel::img(reactive_)},
                       nullptr, groups(sw, 8), groups(sh, 8));
        }
    }
    vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, queries_, 1);
    submit(cmd);
    const auto* st = static_cast<const uint32_t*>(stats_.mapped);
    timing_ = {};
    timing_.cut = temporal && !fresh_ && st[0] && st[1] > st[0] * 55 / 100;
    timing_.still = temporal && !fresh_ && st[0] && st[2] == 0;

    // Then the picture itself.
    cmd = begin(1);
    vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, queries_, 2);
    Image* result = &colour_;
    if (temporal) {
        for (auto* i : {&colour_, &dense_mv_, &reactive_}) to_layout(cmd, *i, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        fsr4_.record(cmd, colour_, depth_, dense_mv_, exposure_, &reactive_, big_, frame_ms, fresh_ || timing_.cut, set_.sharpness);
        barrier(cmd);
        result = &big_;
        if (fit_.handle) {
            int v = 0;
            down_.run(gpu_, cmd, {Kernel::tex(big_), Kernel::img(half_way_)}, &v, groups(ow, 8), groups(bh, 8));
            v = 1;
            down_.run(gpu_, cmd, {Kernel::tex(half_way_), Kernel::img(fit_)}, &v, groups(ow, 8), groups(oh, 8));
            result = &fit_;
        }
    } else if (sw != ow || sh != oh) {
        spatial_.run(gpu_, cmd, {Kernel::tex(colour_), Kernel::img(big_)}, nullptr, groups(ow, 8), groups(oh, 8));
        result = &big_;
    }
    vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, queries_, 3);
    bool stopped = false;
    struct { float ox, oy, ew, eh, split; } cp{part.x, part.y, part.w, part.h, 0};
    to_layout(cmd, shown_, VK_IMAGE_LAYOUT_GENERAL);
    compose_.run(gpu_, cmd, {Kernel::tex(*result), Kernel::tex(in), Kernel::img(shown_)}, &cp, groups(ow, 8), groups(oh, 8));
    if (nr_.ctx) {
        AmdnrControls k{};
        k.strength = set_.nr_strength; k.paper_white_nits = 203; k.steady = set_.nr_steady ? 1.0f : 0.0f; k.spread = set_.nr_spread;
        amdnr_set_controls(nr_.ctx, &k);
        AmdnrFrame f{shown_.handle, shown_.format, ow, oh, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, AMDNR_COLOUR_SDR};
        if (const auto r = amdnr_record_dispatch(nr_.ctx, cmd, &f); r != AMDNR_OK) {
            problem_ = std::string("NR stopped: ") + amdnr_last_error(nr_.ctx);
            (nr_.full ? no_full_ : nr_failed_) = stopped = true;
        } else ++nr_passes_;
        barrier(cmd);
    }
    if (set_.compare > 0) {
        cp.split = set_.compare;
        // left of the line only: the result right of it is already in place
        compose_.run(gpu_, cmd, {Kernel::tex(*result), Kernel::tex(in), Kernel::img(shown_)}, &cp,
                     groups(uint32_t(std::lround(set_.compare * float(ow))), 8), groups(oh, 8));
    }
    vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, queries_, 4);
    barrier(cmd);
    submit(cmd);
    if (stopped) drop();
    fresh_ = false;

    uint64_t t[5]{};
    if (vkGetQueryPoolResults(gpu_.device, queries_, 0, 5, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
        const auto ms = [&](int a, int b) { return float(double(t[b] - t[a]) * gpu_.timestamp_ns * 1e-6); };
        timing_.prepare = ms(0, 1); timing_.upscale = ms(2, 3); timing_.nr = ms(3, 4);
        timing_.total = timing_.prepare + timing_.upscale + timing_.nr;
    }
    return shown_;
}

}  // namespace nrv
