// The picture on top of the player: a surface over the whole screen that lets every click and key through.
#pragma once
#include "vk.hpp"
#include <functional>
#include <map>
#include <wayland-client.h>
struct zwlr_layer_shell_v1; struct zwlr_layer_surface_v1; struct zkde_screencast_unstable_v1; struct zkde_screencast_stream_unstable_v1;
struct wp_presentation; struct wp_viewporter; struct wp_viewport; struct wp_fractional_scale_manager_v1; struct wp_fractional_scale_v1;

namespace nrv {

struct Wayland {
    wl_display* display{};
    wl_compositor* compositor{};
    zwlr_layer_shell_v1* layers{};
    zkde_screencast_unstable_v1* screencast{};
    wp_viewporter* viewporter{};
    wp_presentation* presentation{};
    wp_fractional_scale_manager_v1* scales{};
    std::map<uint32_t, std::pair<wl_output*, std::string>> outputs;
    void connect();
    wl_output* output(const std::string& name) const;   // null: let KWin choose
    ~Wayland();
};

// KWin's stream of one window. Calls back with the PipeWire node.
struct WindowStream {
    zkde_screencast_stream_unstable_v1* handle{};
    std::function<void(uint32_t)> created;
    std::function<void(std::string)> ended;
    void open(Wayland& w, const std::string& uuid);
    void close();
};

class Overlay {
public:
    Overlay(Gpu& gpu, Wayland& wl) : gpu_(gpu), wl_(wl) {}
    ~Overlay() { hide(); }
    void show(wl_output* output);
    void hide();
    bool ready() const { return configured_ && w_ && scale_; }
    bool exists() const { return surface_ != nullptr; }
    void size(uint32_t& w, uint32_t& h) const;            // in real pixels
    // Shows the picture with its corner at x, y (real pixels), inside clip, with holes where cuts are. Null: an empty sheet.
    struct Box { int x0, y0, x1, y1; };
    bool present(Image* picture, int x, int y, Box clip, const std::vector<Box>& cuts);
    double scale() const { return scale_ / 120.0; }
    // set by the listeners
    void configure(uint32_t serial, uint32_t w, uint32_t h);
    void set_scale(uint32_t s) { if (s != scale_) { scale_ = s; stale_ = true; } }
    bool closed = false;
    // For the next present: called with the time it really reached the screen, monotonic ns
    std::function<void(int64_t)> on_screen;

private:
    void make_swapchain();
    void drop_swapchain();
    Gpu& gpu_; Wayland& wl_;
    wl_surface* surface_{};
    zwlr_layer_surface_v1* layer_{};
    wp_viewport* viewport_{};
    wp_fractional_scale_v1* fraction_{};
    uint32_t w_{}, h_{}, scale_{};
    bool configured_{}, stale_{};
    VkSurfaceKHR vk_surface_{};
    VkSwapchainKHR chain_{};
    VkExtent2D extent_{};
    std::vector<Image> images_;
    Kernel place_;
    Buffer cuts_;
    Image blank_;
    std::vector<VkSemaphore> done_;
    VkSemaphore got_{};
    VkFence fence_{};
    VkCommandPool pool_{};
    VkCommandBuffer cmd_{};
};

}  // namespace nrv
