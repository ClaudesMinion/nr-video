// FSR 4 through fsr4-vk's amd_fidelityfx_upscaler_vk.so: the FidelityFX API, loaded at run time, never linked.
// The structures below follow AMD's public FidelityFX API headers (MIT).
#pragma once
#include "vk.hpp"

namespace nrv {

struct Fsr4 {
    // path: the library file. max_*: the sizes this context is made for.
    void create(const Gpu& gpu, const std::string& path, uint32_t src_w, uint32_t src_h, uint32_t out_w, uint32_t out_h);
    void destroy();
    // colour, motion: SHADER_READ_ONLY; out: GENERAL. motion: pixels of the source, current position to previous position.
    void record(VkCommandBuffer cmd, const Image& colour, const Image& depth, const Image& motion, const Image& exposure, const Image* reactive,
                const Image& out, float frame_ms, bool reset, float sharpness);
    bool ready() const { return ctx != nullptr; }
    static std::string find();   // where the library is, or empty

    void* lib{};
    void* ctx{};
};

}  // namespace nrv
