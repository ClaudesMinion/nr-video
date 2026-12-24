// Shows frames when their time comes, on a thread of its own: the next picture is being worked on meanwhile.
#pragma once
#include "framegen.hpp"
#include "overlay.hpp"
#include <chrono>
#include <condition_variable>
#include <deque>
#include <thread>

namespace nrv {

class Presenter {
public:
    using Clock = std::chrono::steady_clock;
    struct Item {
        Clock::time_point due;
        FrameGen::Picture* picture;
        FrameGen::Picture* real;          // the one these frames lead up to: shown last, so it is still there
        int x, y;
        Overlay::Box clip;
        std::vector<Overlay::Box> holes;
        Overlay::Seen seen;
    };
    explicit Presenter(Overlay& o) : overlay_(o), thread_([this] { run(); }) {}
    ~Presenter() { flush(); { std::lock_guard g(lock_); quit_ = true; } wake_.notify_all(); thread_.join(); }
    void add(Item i) { { std::lock_guard g(lock_); items_.push_back(std::move(i)); } wake_.notify_all(); }
    // Forgets what is not shown yet. Afterwards nothing is being shown.
    void flush() {
        std::unique_lock g(lock_);
        for (auto& i : items_) i.picture->busy = false;
        items_.clear();
        idle_.wait(g, [this] { return !working_; });
    }
    std::string error() { std::lock_guard g(lock_); return error_; }
    int shown() { std::lock_guard g(lock_); return shown_; }

private:
    void run() {
        std::unique_lock g(lock_);
        for (;;) {
            if (quit_) return;
            if (items_.empty()) { wake_.wait(g); continue; }
            const auto now = Clock::now();
            if (items_.front().due > now) { wake_.wait_until(g, items_.front().due); continue; }
            // too late for this one if the next is due as well
            while (items_.size() > 1 && items_[1].due <= now) { items_.front().picture->busy = false; items_.pop_front(); }
            Item i = std::move(items_.front()); items_.pop_front();
            working_ = true;
            g.unlock();
            bool ok = false; std::string e;
            try { ok = overlay_.present(&i.picture->image, i.x, i.y, i.clip, i.holes, std::move(i.seen), &i.real->image); }
            catch (const std::exception& x) { e = x.what(); }
            i.picture->busy = false;
            g.lock();
            working_ = false; shown_ += ok;
            if (!e.empty()) error_ = e;
            idle_.notify_all();
        }
    }
    Overlay& overlay_;
    std::mutex lock_;
    std::condition_variable wake_, idle_;
    std::deque<Item> items_;
    bool quit_ = false, working_ = false;
    int shown_ = 0;
    std::string error_;
    std::thread thread_;
};

}  // namespace nrv
