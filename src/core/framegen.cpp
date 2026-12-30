#include "framegen.hpp"
#include <chrono>
#include <cstdlib>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <link.h>

namespace nrv {
namespace fs = std::filesystem;

static std::string g_program, g_dll;
static fs::path g_file;

static std::string in_quotes(const std::string& line) {   // the last "..." in a line
    const size_t b = line.rfind('"'), a = b == std::string::npos || !b ? std::string::npos : line.rfind('"', b - 1);
    return a == std::string::npos ? "" : line.substr(a + 1, b - a - 1);
}
static bool lsfg_loaded() {
    return dl_iterate_phdr([](dl_phdr_info* i, size_t, void*) { return int(i->dlpi_name && std::string(i->dlpi_name).find("liblsfg-vk-layer") != std::string::npos); }, nullptr) != 0;
}

// A function of our layer. The loader opens layers privately, so it is looked up in the library itself.
static void* ours(const char* name) {
    std::pair<const char*, void*> w{name, nullptr};
    dl_iterate_phdr([](dl_phdr_info* i, size_t, void* d) {
        if (!i->dlpi_name || std::string(i->dlpi_name).find("libnrv-catch") == std::string::npos) return 0;
        auto* w = static_cast<std::pair<const char*, void*>*>(d);
        if (void* h = dlopen(i->dlpi_name, RTLD_NOW | RTLD_NOLOAD)) { w->second = dlsym(h, w->first); dlclose(h); }
        return 1; }, &w);
    return w.second;
}
PFN_vkGetDeviceProcAddr below(const Gpu& gpu) {
    if (gpu.layered) if (const auto f = PFN_nrv_catch_below(ours("nrv_catch_below"))) if (const auto n = f(gpu.device)) return n;
    return vkGetDeviceProcAddr;
}

static std::string find_dll(const fs::path& config) {
    std::error_code e;
    std::string line;
    if (std::ifstream f(config / "lsfg-vk/conf.toml"); f)
        while (std::getline(f, line)) if (line.rfind("dll", 0) == 0) if (const std::string p = in_quotes(line); fs::is_regular_file(p, e)) return p;
    std::vector<fs::path> roots;
    for (const char* s : {".local/share/Steam", ".steam/steam"}) {
        const fs::path steam = fs::path(std::getenv("HOME")) / s;
        roots.push_back(steam);
        std::ifstream f(steam / "steamapps/libraryfolders.vdf");
        while (f && std::getline(f, line)) if (line.find("\"path\"") != std::string::npos) roots.push_back(in_quotes(line));
    }
    for (auto& r : roots) if (const fs::path p = r / "steamapps/common/Lossless Scaling/lsfg-vk.dll"; fs::is_regular_file(p, e)) return p;
    return "";
}

std::string FrameGen::prepare(const char* program) {
    std::error_code e;
    const fs::path exe = fs::read_symlink("/proc/self/exe", e);
    g_program = program;
    const char* x = std::getenv("XDG_CONFIG_HOME");
    const fs::path config = x && *x ? fs::path(x) : fs::path(std::getenv("HOME")) / ".config";
    g_dll = find_dll(config);
    if (g_dll.empty()) return "LSFG needs Lossless Scaling from Steam (lsfg-vk.dll not found)";
    // a file of our own: the user's ~/.config/lsfg-vk/conf.toml is only read
    g_file = config / "nr-video/lsfg.toml";
    fs::create_directories(g_file.parent_path(), e);
    if (!write(2)) return "LSFG: its settings could not be written";
    setenv("LSFGVK_CONFIG", g_file.c_str(), 1);
    for (const char* v : {"DISABLE_LSFGVK", "LSFGVK_ENV", "LSFGVK_PROFILE"}) unsetenv(v);
    const char* had = std::getenv("VK_ADD_LAYER_PATH");
    setenv("VK_ADD_LAYER_PATH", ((exe.parent_path() / "layer").string() + (had && *had ? std::string(":") + had : "")).c_str(), 1);
    return "";
}

bool FrameGen::write(int times) {
    const fs::path part = g_file.string() + ".new";
    {
        std::ofstream f(part);
        f << "# written by NR Video for its own process\nversion = 2\n\n[global]\nallow_fp16 = true\ndll = \"" << g_dll << "\"\nlog_level = \"error\"\n\n[[profile]]\nname = \"NR Video\"\nactive_in = [ \""
          << g_program << "\" ]\nmultiplier = " << times << "\nflow_scale = 1.0\nperformance_mode = false\npacing_mode = \"vsync\"\noverride_present_mode = false\n";
        if (!f.flush()) return false;
    }
    std::error_code e;
    fs::rename(part, g_file, e);
    return !e;
}

FrameGen::FrameGen(Gpu& gpu) : gpu_(gpu) {
    if (!gpu.layered) { failed_ = true; problem_ = "LSFG: a part of NR Video is missing, run the installer again"; return; }
    if (!lsfg_loaded()) { failed_ = true; problem_ = "LSFG needs lsfg-vk 2, which is not installed"; return; }
    catch_ = PFN_nrv_catch(ours("nrv_catch"));
    if (!catch_) { failed_ = true; problem_ = "LSFG: a part of NR Video did not load"; return; }
    VkHeadlessSurfaceCreateInfoEXT si{VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT};
    const auto make = PFN_vkCreateHeadlessSurfaceEXT(vkGetInstanceProcAddr(gpu.instance, "vkCreateHeadlessSurfaceEXT"));
    if (!make || make(gpu.instance, &si, nullptr, &surface_) != VK_SUCCESS) { failed_ = true; problem_ = "LSFG: the driver has no off-screen surface"; return; }
    VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    NRV_CHECK(vkCreateFence(gpu.device, &fc, nullptr, &fence_)); NRV_CHECK(vkCreateFence(gpu.device, &fc, nullptr, &taken_));
    VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, gpu.family};
    NRV_CHECK(vkCreateCommandPool(gpu.device, &pc, nullptr, &pool_));
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool_, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    NRV_CHECK(vkAllocateCommandBuffers(gpu.device, &ai, &cmd_)); NRV_CHECK(vkAllocateCommandBuffers(gpu.device, &ai, &copy_));
    catch_(surface_, &FrameGen::caught, this);
}

FrameGen::~FrameGen() {
    drop();
    if (catch_) catch_(surface_, nullptr, nullptr);
    if (surface_) vkDestroySurfaceKHR(gpu_.instance, surface_, nullptr);
    if (fence_) vkDestroyFence(gpu_.device, fence_, nullptr);
    if (taken_) vkDestroyFence(gpu_.device, taken_, nullptr);
    if (pool_) vkDestroyCommandPool(gpu_.device, pool_, nullptr);
}

void FrameGen::drop() {
    if (!w_) return;
    vkDeviceWaitIdle(gpu_.device);
    if (chain_) vkDestroySwapchainKHR(gpu_.device, chain_, nullptr);
    chain_ = {};
    for (auto s : done_) vkDestroySemaphore(gpu_.device, s, nullptr);
    done_.clear(); images_.clear();
    for (auto& p : ring_) { gpu_.free(p.image); p.busy = false; }
    w_ = h_ = 0; times_ = 0;
}

void FrameGen::build(uint32_t w, uint32_t h, int times) {
    drop();
    if (!write(times)) throw std::runtime_error("lsfg-vk's settings could not be written");
    w_ = w; h_ = h; times_ = times; fed_ = 0;
    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = surface_; ci.minImageCount = 3; ci.imageFormat = VK_FORMAT_A2B10G10R10_UNORM_PACK32; ci.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    ci.imageExtent = {w, h}; ci.imageArrayLayers = 1; ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    ci.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR; ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    ci.presentMode = VK_PRESENT_MODE_FIFO_KHR; ci.clipped = VK_TRUE;
    NRV_CHECK(vkCreateSwapchainKHR(gpu_.device, &ci, nullptr, &chain_));
    uint32_t n = 0;
    vkGetSwapchainImagesKHR(gpu_.device, chain_, &n, nullptr); images_.resize(n);
    vkGetSwapchainImagesKHR(gpu_.device, chain_, &n, images_.data());
    done_.resize(n);
    VkSemaphoreCreateInfo sc{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (auto& s : done_) NRV_CHECK(vkCreateSemaphore(gpu_.device, &sc, nullptr, &s));
    for (auto& p : ring_) p.image = gpu_.image(w, h, ci.imageFormat, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, true);
}

static void change(VkCommandBuffer cmd, VkImage i, VkImageLayout from, VkImageLayout to) { Image x; x.handle = i; x.layout = from; to_layout(cmd, x, to); }

static void copy(VkCommandBuffer cmd, VkImage a, VkImageLayout la, VkImage b, uint32_t w, uint32_t h) {
    VkImageCopy c{}; c.srcSubresource = c.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; c.extent = {w, h, 1};
    vkCmdCopyImage(cmd, a, la, b, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
}

void FrameGen::caught(void* self, const NrvCaught* f) { static_cast<FrameGen*>(self)->take(*f); }

void FrameGen::take(const NrvCaught& f) {
    Picture* to = nullptr;
    for (auto& p : ring_) if (!p.busy) { to = &p; break; }
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
    vkBeginCommandBuffer(copy_, &bi);
    if (to) {
        change(copy_, f.image, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        to->image.layout = VK_IMAGE_LAYOUT_UNDEFINED;
        to_layout(copy_, to->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        copy(copy_, f.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to->image.handle, w_, h_);
        to_layout(copy_, to->image, VK_IMAGE_LAYOUT_GENERAL);
        change(copy_, f.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    }
    vkEndCommandBuffer(copy_);
    const std::vector<VkPipelineStageFlags> at(f.wait_count, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, f.wait_count, f.waits, at.data(), 1, &copy_, 0, nullptr};
    if (vkQueueSubmit(f.queue, 1, &si, taken_) != VK_SUCCESS) { failed_ = true; return; }
    if (vkWaitForFences(gpu_.device, 1, &taken_, VK_TRUE, 1'000'000'000) != VK_SUCCESS) { failed_ = true; vkWaitForFences(gpu_.device, 1, &taken_, VK_TRUE, UINT64_MAX); }
    vkResetFences(gpu_.device, 1, &taken_);
    if (to) { to->busy = true; got_.push_back(to); }
}

std::vector<FrameGen::Picture*> FrameGen::make(Image& in, int times) {
    if (failed_) return {};
    const auto t0 = std::chrono::steady_clock::now();
    got_.clear();
    try {
        if (in.w != w_ || in.h != h_ || times != times_) build(in.w, in.h, times);
        uint32_t k = 0;
        VkResult r = vkAcquireNextImageKHR(gpu_.device, chain_, 1'000'000'000, VK_NULL_HANDLE, fence_, &k);
        if (r != VK_SUBOPTIMAL_KHR) check(r, "lsfg-vk: vkAcquireNextImageKHR");
        NRV_CHECK(vkWaitForFences(gpu_.device, 1, &fence_, VK_TRUE, 1'000'000'000)); NRV_CHECK(vkResetFences(gpu_.device, 1, &fence_));
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
        NRV_CHECK(vkBeginCommandBuffer(cmd_, &bi));
        change(cmd_, images_[k], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        copy(cmd_, in.handle, in.layout, images_[k], w_, h_);
        change(cmd_, images_[k], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        NRV_CHECK(vkEndCommandBuffer(cmd_));
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cmd_, 1, &done_[k]};
        NRV_CHECK(gpu_.submit(si, fence_));
        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, nullptr, 1, &done_[k], 1, &chain_, &k, nullptr};
        { const std::lock_guard g(*gpu_.turn); r = vkQueuePresentKHR(gpu_.queue, &pi); }
        NRV_CHECK(vkWaitForFences(gpu_.device, 1, &fence_, VK_TRUE, 1'000'000'000)); NRV_CHECK(vkResetFences(gpu_.device, 1, &fence_));
        if (r != VK_SUBOPTIMAL_KHR) check(r, "lsfg-vk: vkQueuePresentKHR");
        if (failed_) throw std::runtime_error("the GPU did not answer in time");
    } catch (const std::exception& e) {
        for (auto* p : got_) p->busy = false;
        got_.clear(); failed_ = true;
        problem_ = std::string("LSFG stopped: ") + e.what();
    }
    ++fed_;
    ms_ = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return got_;
}

}  // namespace nrv
