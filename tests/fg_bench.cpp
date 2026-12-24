// fg_bench <clip> [--size 1920x1080] [--times 2|3] [--frames N] [--start S]
// Leaves out frames of a clip, has lsfg-vk make them again and compares with the real ones. "held" is the frame before instead,
// "mixed" the two neighbours blended: what one would see without frame generation, and the cheapest kind of it.
#include "framegen.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
using namespace nrv;
int main(int argc, char** argv) try {
    if (argc < 2) return 2;
    const auto arg = [&](const char* n, const char* d) { for (int i = 2; i + 1 < argc; ++i) if (!std::strcmp(argv[i], n)) return std::string(argv[i + 1]); return std::string(d); };
    int w, h; std::sscanf(arg("--size", "1920x1080").c_str(), "%dx%d", &w, &h);
    const int times = atoi(arg("--times", "2").c_str()), frames = atoi(arg("--frames", "60").c_str());
    const std::string so = std::to_string(w) + ":" + std::to_string(h);
    if (const std::string p = FrameGen::prepare("fg_bench"); !p.empty()) { std::printf("%s\n", p.c_str()); return 1; }
    Gpu gpu; gpu.create(false, true);
    FILE* f = popen(("ffmpeg -v error -ss " + arg("--start", "0") + " -i '" + argv[1] + "' -frames:v " + std::to_string(frames) + " -vf scale=" + so + " -f rawvideo -pix_fmt x2bgr10le -").c_str(), "r");
    int result = 0;
    {
        FrameGen fg(gpu);
        const size_t px = size_t(w) * h, bytes = px * 4;
        Buffer st = gpu.buffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        Image in = gpu.image(w, h, VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, gpu.family};
        VkCommandPool pool; NRV_CHECK(vkCreateCommandPool(gpu.device, &pi, nullptr, &pool));
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        VkCommandBuffer cmd; NRV_CHECK(vkAllocateCommandBuffers(gpu.device, &ai, &cmd));
        const auto once = [&](auto&& fn) {
            VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
            NRV_CHECK(vkBeginCommandBuffer(cmd, &bi)); fn(); NRV_CHECK(vkEndCommandBuffer(cmd));
            VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &cmd;
            NRV_CHECK(vkQueueSubmit(gpu.queue, 1, &si, nullptr)); NRV_CHECK(vkQueueWaitIdle(gpu.queue)); };
        VkBufferImageCopy bc{}; bc.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; bc.imageExtent = {uint32_t(w), uint32_t(h), 1};
        std::vector<std::vector<uint32_t>> left(times + 1, std::vector<uint32_t>(px));   // [0] the last picture fed, then those left out, then the next
        std::vector<uint32_t> out(px);
        const auto psnr = [&](auto&& a, const std::vector<uint32_t>& b) { double s = 0; for (size_t i = 0; i < px; ++i) for (int c = 0; c < 3; ++c) { const double d = (a(i, c) - double(b[i] >> (10 * c) & 1023)) / 4; s += d * d; } return 10 * std::log10(65025.0 / std::max(1e-9, s / (3.0 * px))); };
        const auto of = [](const std::vector<uint32_t>& v) { return [&v](size_t i, int c) { return double(v[i] >> (10 * c) & 1023); }; };
        double made = 0, held = 0, mixed = 0, real = 0, ms = 0, worst = 0; int n = 0, r = 0, wrong = 0; bool first = true;
        for (;;) {
            if (!first) std::swap(left[0], left[times]);
            bool end = false;
            for (int k = first ? times : 1; k <= times; ++k) if (fread(left[k].data(), 1, bytes, f) != bytes) end = true;
            if (end) break;
            std::memcpy(st.mapped, left[times].data(), bytes);
            once([&] { to_layout(cmd, in, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL); vkCmdCopyBufferToImage(cmd, st.handle, in.handle, in.layout, 1, &bc); to_layout(cmd, in, VK_IMAGE_LAYOUT_GENERAL); });
            const auto got = fg.make(in, times);
            if (!fg.problem().empty()) { std::printf("PROBLEM: %s\n", fg.problem().c_str()); result = 1; break; }
            if (r < 3) std::printf("picture %d: %zu frames, %.1f ms\n", r, got.size(), fg.ms());
            wrong += int(got.size()) != times;
            for (size_t k = 0; k < got.size(); ++k) {
                if (r >= 2 && int(got.size()) == times) {
                    once([&] { vkCmdCopyImageToBuffer(cmd, got[k]->image.handle, got[k]->image.layout, st.handle, 1, &bc); barrier(cmd); });
                    std::memcpy(out.data(), st.mapped, bytes);
                    const auto& want = left[k + 1];
                    if (int(k) + 1 == times) real += psnr(of(out), want);
                    else {
                        const double t = double(k + 1) / times;
                        made += psnr(of(out), want); held += psnr(of(left[0]), want); ++n;
                        mixed += psnr([&](size_t i, int c) { return double(left[0][i] >> (10 * c) & 1023) * (1 - t) + double(left[times][i] >> (10 * c) & 1023) * t; }, want);
                    }
                }
                got[k]->busy = false;
            }
            if (r >= 5) { ms += fg.ms(); worst = std::max(worst, double(fg.ms())); }
            ++r; first = false;
        }
        if (n) std::printf("%dx%d %dx: made %.2f dB, mixed %.2f, held %.2f; real one %.2f; %.2f ms (worst %.2f); wrong counts %d\n", w, h, times, made / n, mixed / n, held / n, real / (r - 2), ms / (r - 5), worst, wrong);
        else result = 1;
        gpu.free(in); gpu.free(st); vkDestroyCommandPool(gpu.device, pool, nullptr);
    }
    pclose(f); gpu.destroy();
    return result;
} catch (const std::exception& e) { std::fprintf(stderr, "error: %s\n", e.what()); return 1; }
