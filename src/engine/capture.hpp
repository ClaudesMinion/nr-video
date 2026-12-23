// A PipeWire video stream of one window, as images on the GPU.
#pragma once
#include "vk.hpp"
#include <functional>
#include <map>
#include <memory>
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>

namespace nrv {

class Capture {
public:
    explicit Capture(Gpu& gpu);
    ~Capture();
    int fd() const;                 // readable when dispatch() has something to do
    void dispatch();
    void start(uint32_t node);
    void stop();
    bool running() const { return stream_ != nullptr; }
    // The newest picture, or null when there is none since the last call. Valid until release().
    Image* take(uint32_t& w, uint32_t& h);
    int64_t meant() const { return pts_; }   // when KWin meant the taken picture to be on the screen, monotonic ns; 0: unknown
    void release();
    Image* held() { const auto i = images_.find(held_); return held_ && i != images_.end() ? &i->second : nullptr; }   // the last one taken, if still kept
    std::function<void(const std::string&)> on_error;

private:
    static void s_state(void*, pw_stream_state, pw_stream_state, const char*);
    static void s_param(void*, uint32_t, const spa_pod*);
    static void s_remove(void*, pw_buffer*);
    Image import(const spa_buffer* b);

    Gpu& gpu_;
    pw_loop* loop_{};
    pw_context* context_{};
    pw_core* core_{};
    pw_stream* stream_{};
    spa_hook hook_{};
    spa_video_info_raw info_{};
    std::map<pw_buffer*, Image> images_;
    pw_buffer* held_{};
    int64_t pts_{};
    std::vector<uint64_t> modifiers_;
};

}  // namespace nrv
