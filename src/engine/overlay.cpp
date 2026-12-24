#define VK_USE_PLATFORM_WAYLAND_KHR
#include "overlay.hpp"
#include "color-management-v1-client.h"
#include "fractional-scale-v1-client.h"
#include "presentation-time-client.h"
#include "framegen.hpp"
#include "viewporter-client.h"
#include "wlr-layer-shell-unstable-v1-client.h"
#include "zkde-screencast-unstable-v1-client.h"
#include "place_spv.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unistd.h>
#include <vulkan/vulkan_wayland.h>

namespace nrv {

static const wl_output_listener kOutput = {
    [](void*, wl_output*, int32_t, int32_t, int32_t, int32_t, int32_t, const char*, const char*, int32_t) {},
    [](void* d, wl_output*, uint32_t flags, int32_t, int32_t, int32_t mhz) { if (flags & WL_OUTPUT_MODE_CURRENT) static_cast<Wayland::Output*>(d)->hz = mhz / 1000.0; }, [](void*, wl_output*) {}, [](void*, wl_output*, int32_t) {},
    [](void* d, wl_output*, const char* n) { static_cast<Wayland::Output*>(d)->name = n; },
    [](void*, wl_output*, const char*) {}};

// What a screen shows, as KWin tells it: with HDR on its brightest is above paper white
static const wp_color_management_output_v1_listener kColor = {
    [](void* d, wp_color_management_output_v1*) { static_cast<Wayland::Output*>(d)->changed = true; }};
struct Described { Wayland::Output* o; bool ready = false, over = false; };
static const wp_image_description_v1_listener kDescription = {
    [](void* d, wp_image_description_v1*, uint32_t, const char*) { static_cast<Described*>(d)->over = true; },
    [](void* d, wp_image_description_v1*, uint32_t) { static_cast<Described*>(d)->ready = true; },
    [](void* d, wp_image_description_v1*, uint32_t, uint32_t) { static_cast<Described*>(d)->ready = true; }};
static const wp_image_description_info_v1_listener kInfo = {
    [](void* d, wp_image_description_info_v1*) { static_cast<Described*>(d)->over = true; },
    [](void*, wp_image_description_info_v1*, int32_t fd, uint32_t) { close(fd); },
    [](void*, wp_image_description_info_v1*, int32_t, int32_t, int32_t, int32_t, int32_t, int32_t, int32_t, int32_t) {},
    [](void*, wp_image_description_info_v1*, uint32_t) {}, [](void*, wp_image_description_info_v1*, uint32_t) {}, [](void*, wp_image_description_info_v1*, uint32_t) {},
    [](void* d, wp_image_description_info_v1*, uint32_t, uint32_t, uint32_t white) { static_cast<Described*>(d)->o->white = white; },
    [](void*, wp_image_description_info_v1*, int32_t, int32_t, int32_t, int32_t, int32_t, int32_t, int32_t, int32_t) {},
    [](void* d, wp_image_description_info_v1*, uint32_t, uint32_t peak) { static_cast<Described*>(d)->o->peak = peak; },
    [](void*, wp_image_description_info_v1*, uint32_t) {}, [](void*, wp_image_description_info_v1*, uint32_t) {}};

bool Wayland::look() {
    bool news = false;
    for (auto& [id, o] : outputs) {
        if (!o.changed) continue;
        o.changed = false;
        Described d{&o};
        auto* image = wp_color_management_output_v1_get_image_description(o.color);
        wp_image_description_v1_add_listener(image, &kDescription, &d);
        while (!d.ready && !d.over && wl_display_roundtrip(display) >= 0) {}
        if (d.ready) {
            wp_image_description_info_v1_add_listener(wp_image_description_v1_get_information(image), &kInfo, &d);
            while (!d.over && wl_display_roundtrip(display) >= 0) {}
        }
        wp_image_description_v1_destroy(image);
        const bool hdr = d.ready && o.white > 0 && o.peak > o.white * 1.05;
        news |= hdr != o.hdr; o.hdr = hdr;
    }
    return news;
}
bool Wayland::hdr(const std::string& name) const {
    for (auto& [id, o] : outputs) if (o.hdr && (name.empty() || o.name == name)) return true;
    return false;
}

static const wl_registry_listener kRegistry = {
    [](void* d, wl_registry* r, uint32_t id, const char* n, uint32_t v) {
        auto* w = static_cast<Wayland*>(d);
        const auto is = [&](const wl_interface& i) { return !std::strcmp(n, i.name); };
        if (is(wl_compositor_interface)) w->compositor = static_cast<wl_compositor*>(wl_registry_bind(r, id, &wl_compositor_interface, std::min(v, 4u)));
        else if (is(zwlr_layer_shell_v1_interface)) w->layers = static_cast<zwlr_layer_shell_v1*>(wl_registry_bind(r, id, &zwlr_layer_shell_v1_interface, 1));
        else if (is(zkde_screencast_unstable_v1_interface)) w->screencast = static_cast<zkde_screencast_unstable_v1*>(wl_registry_bind(r, id, &zkde_screencast_unstable_v1_interface, 1));
        else if (is(wp_viewporter_interface)) w->viewporter = static_cast<wp_viewporter*>(wl_registry_bind(r, id, &wp_viewporter_interface, 1));
        else if (is(wp_presentation_interface)) w->presentation = static_cast<wp_presentation*>(wl_registry_bind(r, id, &wp_presentation_interface, 1));
        else if (is(wp_fractional_scale_manager_v1_interface)) w->scales = static_cast<wp_fractional_scale_manager_v1*>(wl_registry_bind(r, id, &wp_fractional_scale_manager_v1_interface, 1));
        else if (is(wp_color_manager_v1_interface)) {
            static const wp_color_manager_v1_listener none = {[](void*, wp_color_manager_v1*, uint32_t) {}, [](void*, wp_color_manager_v1*, uint32_t) {}, [](void*, wp_color_manager_v1*, uint32_t) {}, [](void*, wp_color_manager_v1*, uint32_t) {}, [](void*, wp_color_manager_v1*) {}};
            w->colors = static_cast<wp_color_manager_v1*>(wl_registry_bind(r, id, &wp_color_manager_v1_interface, 1));
            wp_color_manager_v1_add_listener(w->colors, &none, nullptr);
            for (auto& [k, o] : w->outputs) w->watch(o);
        }
        else if (is(wl_output_interface) && v >= 4) {
            auto& o = w->outputs[id];
            o.handle = static_cast<wl_output*>(wl_registry_bind(r, id, &wl_output_interface, 4));
            wl_output_add_listener(o.handle, &kOutput, &o);
            w->watch(o);
        }
    },
    [](void* d, wl_registry*, uint32_t id) {
        auto* w = static_cast<Wayland*>(d);
        if (auto i = w->outputs.find(id); i != w->outputs.end()) { if (i->second.color) wp_color_management_output_v1_destroy(i->second.color); wl_output_release(i->second.handle); w->outputs.erase(i); }
    }};

void Wayland::watch(Output& o) {
    if (!colors || o.color) return;
    o.color = wp_color_manager_v1_get_output(colors, o.handle);
    wp_color_management_output_v1_add_listener(o.color, &kColor, &o);
    o.changed = true;
}
void Wayland::connect() {
    display = wl_display_connect(nullptr);
    if (!display) throw std::runtime_error("no Wayland desktop to connect to");
    wl_registry_add_listener(wl_display_get_registry(display), &kRegistry, this);
    wl_display_roundtrip(display);
    wl_display_roundtrip(display);
    look();
    if (!compositor || !layers || !viewporter || !scales) throw std::runtime_error("the desktop lacks a feature the overlay needs (KDE Plasma 6 on Wayland is supported)");
    if (!screencast) throw std::runtime_error("KWin did not allow window capture. Run the installer again: it registers this program with KWin");
}
wl_output* Wayland::output(const std::string& name) const {
    for (auto& [id, o] : outputs) if (o.name == name) return o.handle;
    return nullptr;
}
Wayland::~Wayland() { if (display) wl_display_disconnect(display); }

static const zkde_screencast_stream_unstable_v1_listener kStream = {
    [](void* d, zkde_screencast_stream_unstable_v1*) { static_cast<WindowStream*>(d)->ended(""); },
    [](void* d, zkde_screencast_stream_unstable_v1*, uint32_t node) { static_cast<WindowStream*>(d)->created(node); },
    [](void* d, zkde_screencast_stream_unstable_v1*, const char* e) { static_cast<WindowStream*>(d)->ended(e); }};
void WindowStream::open(Wayland& w, const std::string& uuid) {
    close();
    handle = zkde_screencast_unstable_v1_stream_window(w.screencast, uuid.c_str(), ZKDE_SCREENCAST_UNSTABLE_V1_POINTER_HIDDEN);
    zkde_screencast_stream_unstable_v1_add_listener(handle, &kStream, this);
}
void WindowStream::close() { if (handle) zkde_screencast_stream_unstable_v1_close(handle); handle = nullptr; }

static const zwlr_layer_surface_v1_listener kLayer = {
    [](void* d, zwlr_layer_surface_v1*, uint32_t s, uint32_t w, uint32_t h) { static_cast<Overlay*>(d)->configure(s, w, h); },
    [](void* d, zwlr_layer_surface_v1*) { static_cast<Overlay*>(d)->closed = true; }};
static const wp_fractional_scale_v1_listener kScale = {[](void* d, wp_fractional_scale_v1*, uint32_t s) { static_cast<Overlay*>(d)->set_scale(s); }};

Overlay::Overlay(Gpu& gpu, Wayland& wl) : gpu_(gpu), wl_(wl) {
    const PFN_vkGetDeviceProcAddr from = below(gpu);
    const auto get = [&](auto& f, const char* n) { f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(from(gpu.device, n)); };
    get(create_chain_, "vkCreateSwapchainKHR"); get(destroy_chain_, "vkDestroySwapchainKHR"); get(chain_images_, "vkGetSwapchainImagesKHR");
    get(acquire_, "vkAcquireNextImageKHR"); get(present_, "vkQueuePresentKHR");
    get(metadata_, "vkSetHdrMetadataEXT");
}

void Overlay::show(wl_output* output) {
    std::lock_guard g(lock_);
    hide();
    surface_ = wl_compositor_create_surface(wl_.compositor);
    viewport_ = wp_viewporter_get_viewport(wl_.viewporter, surface_);
    fraction_ = wp_fractional_scale_manager_v1_get_fractional_scale(wl_.scales, surface_);
    wp_fractional_scale_v1_add_listener(fraction_, &kScale, this);
    layer_ = zwlr_layer_shell_v1_get_layer_surface(wl_.layers, surface_, output, 3 /* overlay */, "nr-video");
    zwlr_layer_surface_v1_add_listener(layer_, &kLayer, this);
    zwlr_layer_surface_v1_set_anchor(layer_, 15);
    zwlr_layer_surface_v1_set_exclusive_zone(layer_, -1);
    zwlr_layer_surface_v1_set_keyboard_interactivity(layer_, 0);
    wl_region* none = wl_compositor_create_region(wl_.compositor);
    wl_surface_set_input_region(surface_, none);
    wl_region_destroy(none);
    wl_surface_commit(surface_);
    closed = false;
}

void Overlay::hdr(bool on, float paper, float peak, float split) {
    std::lock_guard g(lock_);
    if (on != hdr_) stale_ = true;   // the sheet has to be made anew
    hdr_ = on; paper_ = paper; peak_ = std::max(peak, paper); split_ = split;
}

void Overlay::configure(uint32_t serial, uint32_t w, uint32_t h) {
    std::lock_guard g(lock_);
    zwlr_layer_surface_v1_ack_configure(layer_, serial);
    if (w != w_ || h != h_) stale_ = true;
    w_ = w; h_ = h; configured_ = true;
    if (!scale_) scale_ = 120;
}

void Overlay::size(uint32_t& w, uint32_t& h) const {
    w = uint32_t(std::lround(double(w_) * scale_ / 120.0)); h = uint32_t(std::lround(double(h_) * scale_ / 120.0));
}

void Overlay::drop_swapchain() {
    if (!pool_) return;
    vkQueueWaitIdle(gpu_.show_queue);
    for (auto& i : images_) vkDestroyImageView(gpu_.device, i.view, nullptr);
    images_.clear();
    for (auto s : done_) vkDestroySemaphore(gpu_.device, s, nullptr);
    done_.clear();
    if (chain_) destroy_chain_(gpu_.device, chain_, nullptr);
    chain_ = {};
}

void Overlay::hide() {
    std::lock_guard g(lock_);
    drop_swapchain();
    if (pool_) vkQueueWaitIdle(gpu_.show_queue);
    if (got_) vkDestroySemaphore(gpu_.device, got_, nullptr);
    if (fence_) vkDestroyFence(gpu_.device, fence_, nullptr);
    if (pool_) vkDestroyCommandPool(gpu_.device, pool_, nullptr);
    if (vk_surface_) vkDestroySurfaceKHR(gpu_.instance, vk_surface_, nullptr);
    place_.destroy(gpu_); gpu_.free(cuts_); gpu_.free(blank_);
    got_ = {}; fence_ = {}; pool_ = {}; vk_surface_ = {};
    if (layer_) zwlr_layer_surface_v1_destroy(layer_);
    if (fraction_) wp_fractional_scale_v1_destroy(fraction_);
    if (viewport_) wp_viewport_destroy(viewport_);
    if (surface_) wl_surface_destroy(surface_);
    layer_ = nullptr; fraction_ = nullptr; viewport_ = nullptr; surface_ = nullptr;
    w_ = h_ = scale_ = 0; configured_ = stale_ = false;
    wl_display_flush(wl_.display);
}

struct Place { int x, y, w, h, clip[4], cuts; float paper, peak, knee; int hdr, line; };
static constexpr float kKnee = 0.6f;   // where, in linear light, the brightening starts: as in Everlit

void Overlay::make_swapchain() {
    if (!vk_surface_) {
        VkWaylandSurfaceCreateInfoKHR si{VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR, nullptr, 0, wl_.display, surface_};
        NRV_CHECK(vkCreateWaylandSurfaceKHR(gpu_.instance, &si, nullptr, &vk_surface_));
        // not vkGetPhysicalDeviceSurfaceSupportKHR: lsfg-vk answers that one, and only for the queues it can work on itself
        const auto can = PFN_vkGetPhysicalDeviceWaylandPresentationSupportKHR(vkGetInstanceProcAddr(gpu_.instance, "vkGetPhysicalDeviceWaylandPresentationSupportKHR"));
        const bool ok = can && can(gpu_.physical, gpu_.show_family, wl_.display);
        if (!ok) throw std::runtime_error("the GPU cannot draw on the overlay");
        VkSemaphoreCreateInfo sc{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        NRV_CHECK(vkCreateSemaphore(gpu_.device, &sc, nullptr, &got_));
        VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        NRV_CHECK(vkCreateFence(gpu_.device, &fc, nullptr, &fence_));
        VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, gpu_.show_family};
        NRV_CHECK(vkCreateCommandPool(gpu_.device, &pc, nullptr, &pool_));
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool_, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        NRV_CHECK(vkAllocateCommandBuffers(gpu_.device, &ai, &cmd_));
        place_.create(gpu_, place_spv, sizeof place_spv, "tibt", sizeof(Place));
        cuts_ = gpu_.buffer(64 * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        blank_ = gpu_.image(1, 1, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT);
    }
    drop_swapchain();
    size(extent_.width, extent_.height);
    wp_viewport_set_destination(viewport_, int(w_), int(h_));
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(gpu_.physical, vk_surface_, &n, nullptr);
    std::vector<VkSurfaceFormatKHR> f(n);
    vkGetPhysicalDeviceSurfaceFormatsKHR(gpu_.physical, vk_surface_, &n, f.data());
    VkSurfaceFormatKHR pick{VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    for (auto& x : f) if (x.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR && (x.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || x.format == VK_FORMAT_A2R10G10B10_UNORM_PACK32)) { pick = x; break; }
    chain_hdr_ = false; told_ = 0;
    if (hdr_) for (auto& x : f) if (x.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT && (x.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || x.format == VK_FORMAT_A2R10G10B10_UNORM_PACK32)) { pick = x; chain_hdr_ = true; break; }
    VkSurfaceCapabilitiesKHR caps;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu_.physical, vk_surface_, &caps);
    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = vk_surface_; ci.minImageCount = std::max(3u, caps.minImageCount); ci.imageFormat = pick.format; ci.imageColorSpace = pick.colorSpace;
    ci.imageExtent = extent_; ci.imageArrayLayers = 1; ci.imageUsage = VK_IMAGE_USAGE_STORAGE_BIT; ci.preTransform = caps.currentTransform;
    ci.compositeAlpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
    ci.presentMode = VK_PRESENT_MODE_MAILBOX_KHR; ci.clipped = VK_TRUE;
    NRV_CHECK(create_chain_(gpu_.device, &ci, nullptr, &chain_));
    chain_images_(gpu_.device, chain_, &n, nullptr);
    std::vector<VkImage> raw(n);
    chain_images_(gpu_.device, chain_, &n, raw.data());
    images_.resize(n);
    for (uint32_t k = 0; k < n; ++k) { images_[k].handle = raw[k]; images_[k].view = gpu_.make_view(raw[k], pick.format); }
    done_.resize(n);
    VkSemaphoreCreateInfo sc{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (auto& s : done_) NRV_CHECK(vkCreateSemaphore(gpu_.device, &sc, nullptr, &s));
    stale_ = false;
}

using Seen = Overlay::Seen;
static const wp_presentation_feedback_listener kSeen = {
    [](void*, struct wp_presentation_feedback*, wl_output*) {},
    [](void* d, struct wp_presentation_feedback* f, uint32_t hi, uint32_t lo, uint32_t ns, uint32_t refresh, uint32_t, uint32_t, uint32_t) {
        auto* s = static_cast<Seen*>(d);
        (*s)(int64_t((uint64_t(hi) << 32) | lo) * 1'000'000'000 + ns, refresh);
        delete s; wp_presentation_feedback_destroy(f);
    },
    [](void* d, struct wp_presentation_feedback* f) { delete static_cast<Seen*>(d); wp_presentation_feedback_destroy(f); }};

bool Overlay::present(Image* p, int x, int y, Box clip, const std::vector<Box>& cuts, Seen seen, Image* exact) {
    std::lock_guard g(lock_);
    if (!ready()) return false;
    if (!chain_ || stale_) make_swapchain();
    uint32_t k = 0;
    VkResult r = acquire_(gpu_.device, chain_, 100'000'000, got_, nullptr, &k);
    if (r == VK_TIMEOUT || r == VK_NOT_READY) return false;
    if (r == VK_ERROR_OUT_OF_DATE_KHR) { stale_ = true; return false; }
    if (r != VK_SUBOPTIMAL_KHR) check(r, "vkAcquireNextImageKHR");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
    NRV_CHECK(vkBeginCommandBuffer(cmd_, &bi));
    Image& target = images_[k];
    target.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    to_layout(cmd_, target, VK_IMAGE_LAYOUT_GENERAL);
    if (blank_.layout != VK_IMAGE_LAYOUT_GENERAL) to_layout(cmd_, blank_, VK_IMAGE_LAYOUT_GENERAL);
    const int n = int(std::min<size_t>(cuts.size(), 64));
    if (n) std::memcpy(cuts_.mapped, cuts.data(), size_t(n) * sizeof(Box));
    if (chain_hdr_ && metadata_ && told_ != peak_) {   // or the desktop expects 10000 nits and darkens it all
        told_ = peak_;
        VkHdrMetadataEXT m{VK_STRUCTURE_TYPE_HDR_METADATA_EXT};
        m.displayPrimaryRed = {0.708f, 0.292f}; m.displayPrimaryGreen = {0.170f, 0.797f}; m.displayPrimaryBlue = {0.131f, 0.046f}; m.whitePoint = {0.3127f, 0.3290f};
        m.maxLuminance = peak_; m.minLuminance = 0.001f; m.maxContentLightLevel = peak_; m.maxFrameAverageLightLevel = paper_;
        metadata_(gpu_.device, 1, &chain_, &m);
    }
    const Place pc{x, y, p ? int(p->w) : 0, p ? int(p->h) : 0, {clip.x0, clip.y0, clip.x1, clip.y1}, n, paper_, peak_, kKnee, chain_hdr_, p ? int(std::lround(split_ * float(p->w))) : 0};
    place_.run(gpu_, cmd_, {Kernel::tex(p ? *p : blank_), Kernel::img(target), Kernel::buf(cuts_), Kernel::tex(p ? exact ? *exact : *p : blank_)}, &pc, (extent_.width + 7) / 8, (extent_.height + 7) / 8);
    to_layout(cmd_, target, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    NRV_CHECK(vkEndCommandBuffer(cmd_));
    const VkPipelineStageFlags at = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 1, &got_, &at, 1, &cmd_, 1, &done_[k]};
    NRV_CHECK(vkQueueSubmit(gpu_.show_queue, 1, &si, fence_));
    if (seen && wl_.presentation) wp_presentation_feedback_add_listener(wp_presentation_feedback(wl_.presentation, surface_), &kSeen, new Seen(std::move(seen)));
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, nullptr, 1, &done_[k], 1, &chain_, &k, nullptr};
    r = present_(gpu_.show_queue, &pi);
    NRV_CHECK(vkWaitForFences(gpu_.device, 1, &fence_, VK_TRUE, 5'000'000'000ull));
    NRV_CHECK(vkResetFences(gpu_.device, 1, &fence_));
    if (r == VK_ERROR_OUT_OF_DATE_KHR) { stale_ = true; return false; }
    if (r != VK_SUBOPTIMAL_KHR) check(r, "vkQueuePresentKHR");
    return true;
}

}  // namespace nrv
