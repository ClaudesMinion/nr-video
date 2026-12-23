#include "fsr4.hpp"
#include <cstdlib>
#include <dlfcn.h>
#include <unistd.h>

namespace nrv {
namespace {

struct Header { uint64_t type; Header* next; };
struct Dim { uint32_t w, h; };
struct Vec { float x, y; };
struct Desc { uint32_t type, format, width, height, depth, mips, flags, usage; };
struct Resource { void* resource; Desc desc; uint32_t state; };
struct BackendVk { Header h; VkDevice device; VkPhysicalDevice physical; PFN_vkGetDeviceProcAddr proc; };
struct CreateUpscale { Header h; uint32_t flags; Dim max_render, max_upscale; void (*message)(uint32_t, const wchar_t*); };
struct DispatchUpscale {
    Header h;
    void* cmd;
    Resource colour, depth, motion, exposure, reactive, transparency, output;
    Vec jitter, motion_scale;
    Dim render, upscale;
    bool sharpen; float sharpness, frame_ms, pre_exposure;
    bool reset; float near_, far_, fov, metres;
    uint32_t flags;
};
enum { TEXTURE2D = 2, READ = 1 << 2, UAV_STATE = 1 << 1, USE_UAV = 1 << 1, USE_DEPTH = 1 << 2 };
enum { F_RGBA16F = 4, F_RG16F = 18, F_R8 = 25, F_R32F = 28 };
enum { NON_LINEAR = 1 << 8, DISPATCH_SRGB = 1 << 1 };

Resource res(const Image& i, uint32_t format, uint32_t state, uint32_t usage) {
    return {reinterpret_cast<void*>(i.handle), {TEXTURE2D, format, i.w, i.h, 1, 1, 0, usage}, state};
}
using Create = uint32_t (*)(void**, Header*, const void*);
using Destroy = uint32_t (*)(void**, const void*);
using Dispatch = uint32_t (*)(void**, const Header*);

}  // namespace

std::string Fsr4::find() {
    std::vector<std::string> places;
    if (const char* e = std::getenv("NRVIDEO_FSR4")) places.push_back(e);
    if (const char* h = std::getenv("HOME")) places.push_back(std::string(h) + "/.local/lib/nr-video/amd_fidelityfx_upscaler_vk.so");
    places.push_back("/opt/lichii-bin/lib/amd_fidelityfx_upscaler_vk.so");
    for (auto& p : places) if (!access(p.c_str(), R_OK)) return p;
    return {};
}

void Fsr4::create(const Gpu& gpu, const std::string& path, uint32_t sw, uint32_t sh, uint32_t ow, uint32_t oh) {
    if (path.empty()) throw std::runtime_error("the FSR 4 library (amd_fidelityfx_upscaler_vk.so) was not found");
    lib = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!lib) throw std::runtime_error(std::string("FSR 4: ") + dlerror());
    BackendVk b{{3, nullptr}, gpu.device, gpu.physical, vkGetDeviceProcAddr};
    CreateUpscale c{{0x00010000u, &b.h}, NON_LINEAR, {sw, sh}, {ow, oh}, nullptr};
    const auto f = Create(dlsym(lib, "ffxCreateContext"));
    const uint32_t r = f ? f(&ctx, &c.h, nullptr) : 1;
    if (r) { ctx = nullptr; dlclose(lib); lib = nullptr; throw std::runtime_error("FSR 4 would not start (code " + std::to_string(r) + ")"); }
}

void Fsr4::destroy() {
    if (ctx) Destroy(dlsym(lib, "ffxDestroyContext"))(&ctx, nullptr);
    if (lib) dlclose(lib);
    ctx = lib = nullptr;
}

void Fsr4::record(VkCommandBuffer cmd, const Image& colour, const Image& depth, const Image& motion, const Image& exposure, const Image* reactive,
                  const Image& out, float frame_ms, bool reset, float sharpness) {
    DispatchUpscale d{};
    d.h.type = 0x00010001u;
    d.cmd = cmd;
    d.colour = res(colour, F_RGBA16F, READ, 0);
    d.depth = res(depth, F_R32F, READ, USE_DEPTH);
    d.motion = res(motion, F_RG16F, READ, 0);
    d.exposure = res(exposure, F_R32F, READ, 0);
    if (reactive) d.reactive = res(*reactive, F_R8, READ, 0);
    d.output = res(out, F_RGBA16F, UAV_STATE, USE_UAV);
    d.motion_scale = {1, 1};
    d.render = {colour.w, colour.h}; d.upscale = {out.w, out.h};
    d.sharpen = sharpness > 0; d.sharpness = sharpness;
    d.frame_ms = frame_ms; d.pre_exposure = 1; d.reset = reset;
    d.near_ = 0.1f; d.far_ = 1000; d.fov = 1; d.metres = 1;
    d.flags = DISPATCH_SRGB;
    if (const uint32_t r = Dispatch(dlsym(lib, "ffxDispatch"))(&ctx, &d.h))
        throw std::runtime_error("FSR 4 refused a frame (code " + std::to_string(r) + ")");
}

}  // namespace nrv
