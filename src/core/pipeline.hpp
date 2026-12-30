// One video frame in, one enhanced frame out: back to the source's size, FSR 4 with estimated motion, one pass of NR.
#pragma once
#include "amdnr_vk.h"
#include "data.hpp"
#include "fsr4.hpp"
#include <cstdio>
#include <future>
#include <string>

namespace nrv {

enum class Upscaler { Off, Fsr4, Spatial };

struct Settings {
    Upscaler upscaler = Upscaler::Fsr4;
    uint32_t source_height = 0;      // the video's own height in pixels; 0: work at the captured size
    float super = 1.5f;              // super resolution: FSR 4 enlarges to this many times the screen's size, then it is shrunk back
    float sharpness = 0.0f;          // FSR 4's own sharpening, 0..1
    bool nr = true;
    AmdnrPreset nr_quality = AMDNR_PRESET_FASTER;   // Performance; the other choice is NATIVE
    bool nr_full = false;            // the Full network, NVIDIA's larger one, instead of Efficient
    float nr_strength = 1.0f;
    bool nr_steady = true;
    uint32_t nr_spread = 1;          // 2: each run of the network takes two frames, for videos with many frames a second
    float compare = 0.0f;            // 0: off; else where the line is, 0..1
};

struct Rect { float x{}, y{}, w{}, h{}; };

struct Timing { float prepare{}, upscale{}, nr{}, total{}; bool cut{}, still{}; };

class Pipeline {
public:
    Pipeline(Gpu& gpu, std::string weights, std::string shaders, std::string fsr4);
    ~Pipeline();
    void set(const Settings& s);
    // in: any sampled image, layout as in in.layout. part: the piece of it to work on. Waits for the GPU.
    // The answer is an A2B10G10R10 image of out_w x out_h in GENERAL layout, valid until the next call.
    Image& run(Image& in, Rect part, uint32_t out_w, uint32_t out_h, float frame_ms);
    void restart() { fresh_ = true; }                     // the next frame has nothing to do with the last
    const Timing& timing() const { return timing_; }
    uint64_t nr_passes() const { return nr_passes_; }     // pictures NR has worked on
    // The network another was asked for over keeps running until its successor is ready, which is made on another thread.
    int networks() const { return networks_; }            // how many have been put to work
    const char* network() const { return !nr_.ctx ? "none" : nr_.full ? "full" : "efficient"; }
    bool making() const { return making_.valid(); }
    int patience_ms = 1500;                               // with none to go on with: how long a picture waits for one. After that it goes without
    const std::string& problem() const { return problem_; }   // why a part is off although asked for, or empty
    void super_size(uint32_t& w, uint32_t& h) const { w = bw_; h = bh_; }
    void source_size(uint32_t& w, uint32_t& h) const { w = sw_; h = sh_; }

private:
    struct Net {
        AmdnrContext ctx{}; uint32_t w{}, h{}; AmdnrPreset quality{}; bool full{}; std::string why{};
        bool same(const Net& o) const { return w == o.w && h == o.h && quality == o.quality && full == o.full; }
    };
    void renew();
    void drop() { if (nr_.ctx) amdnr_destroy(nr_.ctx); nr_ = {}; }
    void build(uint32_t sw, uint32_t sh, uint32_t ow, uint32_t oh, uint32_t bw, uint32_t bh);
    void clear();
    VkCommandBuffer begin(int k);
    void submit(VkCommandBuffer cmd);

    static constexpr int kLevels = 6;
    Gpu& gpu_;
    std::string weights_, shaders_, fsr4_path_, problem_;
    Settings set_{};
    uint32_t sw_{}, sh_{}, ow_{}, oh_{}, bw_{}, bh_{};
    Kernel prep_, half_, motion_, dense_, spatial_, down_, compose_;
    Image colour_, luma_[2][kLevels], mv_[kLevels], dense_mv_, reactive_, depth_, exposure_, big_, half_way_, fit_, shown_;
    int levels_{};
    Buffer stats_;
    Fsr4 fsr4_;
    Net nr_;
    std::future<Net> making_;
    int networks_{};
    VkCommandPool pool_{};
    VkCommandBuffer cmd_[2]{};
    VkFence fence_{};
    VkQueryPool queries_{};
    int now_{};
    uint64_t nr_passes_{};
    bool fresh_{true}, fsr_failed_{}, nr_failed_{}, no_full_{};
    Timing timing_;
};

}  // namespace nrv
