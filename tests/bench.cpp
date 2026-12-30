// nrv-bench: a clip through the pipeline without a window, scored against its own original.
//   nrv-bench clip --out 2560x1440 --src 1280x720 [--up off|fsr4|spatial] [--nr fast|balanced|...] [--frames N] [--start S]
//             [--sharp X] [--crf N] [--dump K file.ppm] [--height H]
//   --network full|efficient; with --play and --switch 1 the other one takes over after a third of the time, and the first again after two
//   nrv-bench clip ... --play FPS [--quiet 1]   instead: at the speed of a video for --seconds 10, then the power, read once at the end
// The clip is shrunk to --src (with --crf also compressed at that size), stretched to --out bilinearly as a player would, and given
// to the pipeline. The score is against the clip shrunk to --out: PSNR and SSIM on brightness, "player" being the stretched picture itself.
#include "clock.hpp"
#include "pipeline.hpp"
#include <chrono>
#include <thread>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
using namespace nrv;

static double psnr(const uint8_t* a, const uint8_t* b, size_t px) {
    double s = 0;
    for (size_t i = 0; i < px * 4; ++i) if ((i & 3) != 3) { const double d = double(a[i]) - b[i]; s += d * d; }
    return 10 * std::log10(255.0 * 255.0 / std::max(1e-9, s / (3.0 * double(px))));
}
static double ssim(const uint8_t* a, const uint8_t* b, int w, int h) {
    const auto Y = [&](const uint8_t* p, int x, int y) { p += 4 * (size_t(y) * w + x); return 0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2]; };
    double sum = 0; size_t n = 0;
    for (int by = 0; by + 8 <= h; by += 4) for (int bx = 0; bx + 8 <= w; bx += 4) {
        double ma = 0, mb = 0, aa = 0, bb = 0, ab = 0;
        for (int y = 0; y < 8; ++y) for (int x = 0; x < 8; ++x) { const double p = Y(a, bx + x, by + y), q = Y(b, bx + x, by + y); ma += p; mb += q; aa += p * p; bb += q * q; ab += p * q; }
        ma /= 64; mb /= 64; aa = aa / 64 - ma * ma; bb = bb / 64 - mb * mb; ab = ab / 64 - ma * mb;
        sum += (2 * ma * mb + 6.5025) * (2 * ab + 58.5225) / ((ma * ma + mb * mb + 6.5025) * (aa + bb + 58.5225)); ++n;
    }
    return sum / double(n);
}
static double detail(const uint8_t* a, int w, int h) {   // mean strength of the finest detail
    double s = 0;
    for (int y = 1; y < h - 1; ++y) for (int x = 1; x < w - 1; ++x) { const uint8_t* p = a + 4 * (size_t(y) * w + x) + 1; s += std::abs(4 * p[0] - p[-4] - p[4] - p[-4 * w] - p[4 * w]); }
    return s / (double(w) * h);
}

int main(int argc, char** argv) try {
    if (argc < 2) return 2;
    const auto arg = [&](const char* n, const char* d) { for (int i = 2; i + 1 < argc; ++i) if (!std::strcmp(argv[i], n)) return std::string(argv[i + 1]); return std::string(d); };
    int ow, oh, sw, sh;
    std::sscanf(arg("--out", "2560x1440").c_str(), "%dx%d", &ow, &oh);
    std::sscanf(arg("--src", "1280x720").c_str(), "%dx%d", &sw, &sh);
    const int frames = atoi(arg("--frames", "30").c_str()), dump = atoi(arg("--dump", "-1").c_str());
    const std::string start = arg("--start", "0"), up = arg("--up", "fsr4"), nr = arg("--nr", "off"), crf = arg("--crf", "");
    const std::string clip = argv[1], n = std::to_string(frames), so = std::to_string(ow) + ":" + std::to_string(oh), ss = std::to_string(sw) + ":" + std::to_string(sh);
    const std::string in = "ffmpeg -v error -ss " + start + " -i '" + clip + "' -frames:v " + n + " ";
    const std::string raw = " -f rawvideo -pix_fmt rgba -";
    std::string player = in + "-vf scale=" + ss + ":flags=bicubic,scale=" + so + ":flags=" + arg("--stretch", "bilinear") + raw;
    if (!crf.empty()) player = in + "-vf scale=" + ss + ":flags=bicubic,format=yuv420p -c:v libx264 -crf " + crf + " -f matroska - | ffmpeg -v error -i - -vf scale=" + so + ":flags=" + arg("--stretch", "bilinear") + raw;
    FILE* ref = popen((in + "-vf scale=" + so + ":flags=bicubic" + raw).c_str(), "r");
    FILE* src = popen(player.c_str(), "r");

    Gpu gpu; gpu.create(false);
    double s_player = 0, s_out = 0, q_player = 0, q_out = 0, d_ref = 0, d_player = 0, d_out = 0, tp = 0, tu = 0, tn = 0; int count = 0, cuts = 0;
    {
        Pipeline pipe(gpu, everlit_data() + "/weights/310.9.16", everlit_data() + "/root", Fsr4::find());
        Settings st;
        st.upscaler = up == "fsr4" ? Upscaler::Fsr4 : up == "spatial" ? Upscaler::Spatial : Upscaler::Off;
        st.source_height = uint32_t(atoi(arg("--height", std::to_string(sh).c_str()).c_str()));
        st.super = float(atof(arg("--super", "1").c_str()));
        st.sharpness = float(atof(arg("--sharp", "0").c_str()));
        st.compare = float(atof(arg("--compare", "0").c_str()));
        st.nr = nr != "off"; st.nr_full = arg("--network", "efficient") == "full"; pipe.patience_ms = 600000;
        st.nr_quality = nr == "native" ? AMDNR_PRESET_NATIVE : nr == "high" ? AMDNR_PRESET_HIGH : nr == "fast" ? AMDNR_PRESET_FAST : nr == "fastest" ? AMDNR_PRESET_FASTEST : nr == "performance" ? AMDNR_PRESET_FASTER : AMDNR_PRESET_BALANCED;
        pipe.set(st);
        const size_t bytes = size_t(ow) * oh * 4;
        std::vector<uint8_t> want(bytes), got(bytes), out(bytes);
        Buffer staging = gpu.buffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        Image frame = gpu.image(ow, oh, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, gpu.family};
        VkCommandPool pool; NRV_CHECK(vkCreateCommandPool(gpu.device, &pi, nullptr, &pool));
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        VkCommandBuffer cmd; NRV_CHECK(vkAllocateCommandBuffers(gpu.device, &ai, &cmd));
        const auto once = [&](auto&& f) {
            VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
            NRV_CHECK(vkBeginCommandBuffer(cmd, &bi)); f(); NRV_CHECK(vkEndCommandBuffer(cmd));
            VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &cmd;
            NRV_CHECK(gpu.submit(si, nullptr)); gpu.idle();
        };
        VkBufferImageCopy bc{}; bc.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; bc.imageExtent = {uint32_t(ow), uint32_t(oh), 1};
        if (const double fps = atof(arg("--play", "0").c_str()); fps > 0) {
            std::vector<Image> film;
            while (int(film.size()) < frames && fread(got.data(), 1, bytes, src) == bytes) {
                film.push_back(gpu.image(ow, oh, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT));
                Image& f = film.back(); std::memcpy(staging.mapped, got.data(), bytes);
                once([&] { to_layout(cmd, f, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL); vkCmdCopyBufferToImage(cmd, staging.handle, f.handle, f.layout, 1, &bc); to_layout(cmd, f, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL); });
            }
            {
                GpuClock clock; QuietPace pace; pace.reset(clock.most(), clock.least());
                const bool quiet = arg("--quiet", "0") == "1";
                using T = std::chrono::steady_clock;
                const double gap = 1000 / fps; const int n = int(atof(arg("--seconds", "10").c_str()) * fps);
                const bool swap = arg("--switch", "0") == "1"; double worst = 0; int asked = 0, nets = 0; T::time_point when{};
                double sum = 0; int late = 0, m = 0; auto next = T::now();
                for (int k = 0; k < n; ++k) {
                    if (swap && (k == n / 3 || k == 2 * n / 3)) { st.nr_full = !st.nr_full; pipe.set(st); asked = k; nets = pipe.networks(); worst = 0; when = T::now(); }
                    const auto t = T::now();
                    pipe.run(film[size_t(k) % film.size()], {0, 0, float(ow), float(oh)}, uint32_t(ow), uint32_t(oh), float(gap));
                    const double ms = std::chrono::duration<double, std::milli>(T::now() - t).count();
                    if (asked) worst = std::max(worst, ms);
                    if (asked && pipe.networks() != nets) { std::printf("to %s: took over after %d pictures (%.2f s), longest picture meanwhile %.1f ms\n", pipe.network(), k - asked, std::chrono::duration<double>(T::now() - when).count(), worst); asked = 0; }
                    if (quiet && k > 15 && pace.picture(ms, gap)) { if (pace.full()) clock.release(); else clock.cap(pace.clock()); }
                    if (k >= n / 2) { sum += ms; ++m; late += ms > gap; }
                    next += std::chrono::duration_cast<T::duration>(std::chrono::duration<double, std::milli>(gap));
                    if (k == 5) next = T::now();      // the first ones build things
                    if (k + 1 < n) std::this_thread::sleep_until(next);
                }
                double watts = 0, mhz = 0;
                std::error_code e;
                for (int c = 0; c < 8; ++c) for (auto& h : std::filesystem::directory_iterator("/sys/class/drm/card" + std::to_string(c) + "/device/hwmon", e)) {
                    std::ifstream(h.path() / "power1_average") >> watts; std::ifstream(h.path() / "freq1_input") >> mhz; }
                std::printf("%-12s %.0f fps %s | %.1f W, GPU %.0f MHz, cap %d | %.1f ms per picture, %d late of %d\n", nr.c_str(), fps, quiet ? "Quiet" : "full ", watts / 1e6, mhz / 1e6, clock.capped(), sum / m, late, m);
            }
            gpu.idle();
            for (auto& f : film) gpu.free(f);
            gpu.free(frame); gpu.free(staging); vkDestroyCommandPool(gpu.device, pool, nullptr);
            pclose(ref); pclose(src);
            return 0;
        }
        for (int k = 0; k < frames; ++k) {
            if (fread(want.data(), 1, bytes, ref) != bytes || fread(got.data(), 1, bytes, src) != bytes) break;
            std::memcpy(staging.mapped, got.data(), bytes);
            once([&] { to_layout(cmd, frame, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
                       vkCmdCopyBufferToImage(cmd, staging.handle, frame.handle, frame.layout, 1, &bc);
                       to_layout(cmd, frame, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL); });
            Image& r = pipe.run(frame, {0, 0, float(ow), float(oh)}, uint32_t(ow), uint32_t(oh), 33.3f);
            if (!pipe.problem().empty()) { std::printf("PROBLEM: %s\n", pipe.problem().c_str()); return 1; }
            once([&] { vkCmdCopyImageToBuffer(cmd, r.handle, r.layout, staging.handle, 1, &bc); barrier(cmd); });
            const auto* p = static_cast<const uint32_t*>(staging.mapped);
            for (size_t i = 0; i < bytes / 4; ++i) {
                for (int c = 0; c < 3; ++c) out[4 * i + c] = uint8_t(((p[i] >> (10 * c) & 1023) * 255 + 511) / 1023);
                out[4 * i + 3] = 255;
            }
            cuts += pipe.timing().cut;
            if (k == dump) {
                const std::string base = arg("--name", "/tmp/nrv");
                const auto ppm = [&](const std::string& f, const std::vector<uint8_t>& v) {
                    FILE* o = fopen(f.c_str(), "wb"); fprintf(o, "P6\n%d %d\n255\n", ow, oh);
                    for (size_t i = 0; i < v.size(); i += 4) fwrite(&v[i], 1, 3, o); fclose(o); };
                ppm(base + "-out.ppm", out); ppm(base + "-player.ppm", got); ppm(base + "-original.ppm", want);
            }
            if (k < 5) continue;   // let the history fill
            const size_t px = bytes / 4;
            s_player += psnr(got.data(), want.data(), px); s_out += psnr(out.data(), want.data(), px);
            q_player += ssim(got.data(), want.data(), ow, oh); q_out += ssim(out.data(), want.data(), ow, oh);
            d_ref += detail(want.data(), ow, oh); d_player += detail(got.data(), ow, oh); d_out += detail(out.data(), ow, oh);
            tp += pipe.timing().prepare; tu += pipe.timing().upscale; tn += pipe.timing().nr; ++count;
        }
        gpu.idle();
        gpu.free(frame); gpu.free(staging); vkDestroyCommandPool(gpu.device, pool, nullptr);
    }
    gpu.destroy();
    pclose(ref); pclose(src);
    if (!count) { std::printf("no frames\n"); return 1; }
    std::printf("%-8s nr=%-8s | PSNR player %.2f -> %.2f dB | SSIM %.4f -> %.4f | detail %.0f %% -> %.0f %% of original | ms prep %.2f up %.2f nr %.2f = %.2f | cuts %d\n", up.c_str(), nr.c_str(),
                s_player / count, s_out / count, q_player / count, q_out / count, 100 * d_player / d_ref, 100 * d_out / d_ref, tp / count, tu / count, tn / count, (tp + tu + tn) / count, cuts);
} catch (const std::exception& e) { std::fprintf(stderr, "error: %s\n", e.what()); return 1; }
