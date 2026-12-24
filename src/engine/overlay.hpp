// The picture on top of the player: a surface over the whole screen that lets every click and key through.
#pragma once
#include "vk.hpp"
#include <functional>
#include <map>
#include <mutex>
#include <wayland-client.h>
struct zwlr_layer_shell_v1; struct zwlr_layer_surface_v1; struct zkde_screencast_unstable_v1; struct zkde_screencast_stream_unstable_v1;
struct wp_presentation; struct wp_viewporter; struct wp_viewport; struct wp_fractional_scale_manager_v1; struct wp_fractional_scale_v1;
struct wp_color_manager_v1; struct wp_color_management_output_v1;

namespace nrv {

struct Wayland {
    wl_display* display{};
    wl_compositor* compositor{};
    zwlr_layer_shell_v1* layers{};
    zkde_screencast_unstable_v1* screencast{};
    wp_viewporter* viewporter{};
    wp_presentation* presentation{};
    wp_fractional_scale_manager_v1* scales{};
    wp_color_manager_v1* colors{};
    struct Output {
        wl_output* handle{}; std::string name; double hz{};
        wp_color_management_output_v1* color{}; bool changed{};      // its colours have to be asked for again
        double white{}, peak{}; bool hdr{};                          // nits; hdr: shows more than paper white
    };
    std::map<uint32_t, Output> outputs;
    void connect();
    void watch(Output& o);
    wl_output* output(const std::string& name) const;   // null: let KWin choose
    bool look();                                        // asks for changed colours, true: HDR came or went somewhere
    bool hdr(const std::string& name = {}) const;       // on this screen; no name: on any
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

// May be used from two threads: the engine's, and the one that shows frames when their time comes. It draws on a GPU queue of its own.
class Overlay {
public:
    Overlay(Gpu& gpu, Wayland& wl);
    ~Overlay() { hide(); }
    void show(wl_output* output);
    void hide();
    bool ready() const { return configured_ && w_ && scale_; }
    bool exists() const { return surface_ != nullptr; }
    void size(uint32_t& w, uint32_t& h) const;            // in real pixels
    // Shows the picture with its corner at x, y (real pixels), inside clip, with holes where cuts are. Null: an empty sheet.
    struct Box { int x0, y0, x1, y1; };
    // seen: called on the engine's thread with the time it really reached the screen, monotonic ns, and the time between two refreshes, 0: varies.
    using Seen = std::function<void(int64_t, uint32_t)>;
    // exact: the real frame that follows, when picture is one that LSFG made.
    bool present(Image* picture, int x, int y, Box clip, const std::vector<Box>& cuts, Seen seen = nullptr, Image* exact = nullptr);
    double scale() const { return scale_ / 120.0; }
    // HDR10: video whites rise from paper up to peak, nits; left of split (0..1 of the video) they do not.
    void hdr(bool on, float paper, float peak, float split);
    bool in_hdr() const { return chain_hdr_; }
    // set by the listeners
    void configure(uint32_t serial, uint32_t w, uint32_t h);
    void set_scale(uint32_t s) { std::lock_guard g(lock_); if (s != scale_) { scale_ = s; stale_ = true; } }
    bool closed = false;

private:
    void make_swapchain();
    void drop_swapchain();
    Gpu& gpu_; Wayland& wl_;
    std::recursive_mutex lock_;
    // the screen's own functions, past lsfg-vk: it would make frames of the whole sheet
    PFN_vkCreateSwapchainKHR create_chain_{}; PFN_vkDestroySwapchainKHR destroy_chain_{}; PFN_vkGetSwapchainImagesKHR chain_images_{};
    PFN_vkAcquireNextImageKHR acquire_{}; PFN_vkQueuePresentKHR present_{};
    wl_surface* surface_{};
    zwlr_layer_surface_v1* layer_{};
    wp_viewport* viewport_{};
    wp_fractional_scale_v1* fraction_{};
    uint32_t w_{}, h_{}, scale_{};
    bool configured_{}, stale_{}, hdr_{}, chain_hdr_{};
    float paper_ = 203, peak_ = 600, split_ = 0, told_ = 0;
    PFN_vkSetHdrMetadataEXT metadata_{};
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
