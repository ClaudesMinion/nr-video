// The overlay by itself on the real desktop, for a few seconds: hdr_try <screen> <clear|picture> <sdr|hdr> <seconds> [paper] [peak]
// clear: nothing may change. picture: grey steps from black to white, 960x120, in the middle.
#include "overlay.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

int main(int argc, char** argv) try {
    if (argc < 2) { std::puts("hdr_try <screen> <clear|picture> <sdr|hdr> <seconds> [paper] [peak]"); }
    nrv::Wayland wl;
    try { wl.connect(); } catch (const std::exception&) { if (!wl.layers) throw; }   // only capture needs KWin's permission
    for (auto& [id, o] : wl.outputs) std::printf("%s: %.2f Hz, white %.0f, peak %.0f nits, hdr %d\n", o.name.c_str(), o.hz, o.white, o.peak, o.hdr);
    if (argc < 5) return 0;
    nrv::Gpu gpu; gpu.create(true, false);
    {
        nrv::Overlay o(gpu, wl);
        const float paper = argc > 5 ? float(atof(argv[5])) : 203, peak = argc > 6 ? float(atof(argv[6])) : 600;
        o.hdr(!std::strcmp(argv[3], "hdr"), paper, peak, 0);
        o.show(wl.output(argv[1]));
        while (!o.ready()) wl_display_roundtrip(wl.display);
        wl_display_roundtrip(wl.display);
        uint32_t w, h; o.size(w, h);
        nrv::Image picture;
        const bool clear = !std::strcmp(argv[2], "clear");
        if (!clear) {
            picture = gpu.image(960, 120, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, true);
            auto b = gpu.buffer(960 * 120 * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
            for (int y = 0; y < 120; ++y) for (int x = 0; x < 960; ++x) { auto* q = static_cast<uint8_t*>(b.mapped) + (y * 960 + x) * 4; q[0] = q[1] = q[2] = uint8_t(x / 60 * 17); q[3] = 255; }
            VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0, gpu.family}; VkCommandPool pool; NRV_CHECK(vkCreateCommandPool(gpu.device, &pc, nullptr, &pool));
            VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1}; VkCommandBuffer c; NRV_CHECK(vkAllocateCommandBuffers(gpu.device, &ai, &c));
            VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; NRV_CHECK(vkBeginCommandBuffer(c, &bi));
            {
                nrv::to_layout(c, picture, VK_IMAGE_LAYOUT_GENERAL);
                VkBufferImageCopy r{}; r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; r.imageExtent = {960, 120, 1};
                vkCmdCopyBufferToImage(c, b.handle, picture.handle, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
            }
            NRV_CHECK(vkEndCommandBuffer(c));
            VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &c;
            NRV_CHECK(vkQueueSubmit(gpu.queue, 1, &si, nullptr)); vkQueueWaitIdle(gpu.queue); vkDestroyCommandPool(gpu.device, pool, nullptr);
            gpu.free(b);
        }
        const int x = int(w) / 2 - 480, y = int(h) / 2 - 60;
        for (int k = 0; k < 4; ++k) { o.present(clear ? nullptr : &picture, x, y, {x, y, x + 960, y + 120}, {}); wl_display_roundtrip(wl.display); }
        std::printf("shown %ux%u, in HDR: %d, at %d %d\n", w, h, o.in_hdr(), x, y); std::fflush(stdout);
        sleep(unsigned(atoi(argv[4])));
        if (picture.handle) gpu.free(picture);
    }
} catch (const std::exception& e) { std::printf("%s\n", e.what()); return 1; }
