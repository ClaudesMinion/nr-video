// Quiet: the GPU no faster than the video needs. Work done early at a high clock costs more power than the same work done slower, just in time.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <unistd.h>
#include <vector>

namespace nrv {

// The driver's clock range (amdgpu overdrive). What was set before is kept in a file too, so that it can be put back after a crash.
class GpuClock {
public:
    struct State { std::string level; int lo = 0, hi = 0; bool operator==(const State&) const = default; };

    // device: Vulkan's number of the GPU, 0: any. roots: for tests.
    explicit GpuClock(uint32_t device = 0, std::string root = "/sys/class/drm", std::string note = {}) : note_(std::move(note)) {
        if (note_.empty()) { const char* r = std::getenv("XDG_RUNTIME_DIR"); note_ = std::string(r && *r ? r : "/tmp") + "/nr-video-clock"; }
        std::error_code e;
        for (int k = 0; k < 16 && dir_.empty(); ++k) {
            const std::string d = root + "/card" + std::to_string(k) + "/device";
            if (std::strtoul(text(d + "/vendor").c_str(), nullptr, 16) != 0x1002) continue;
            if (device && std::strtoul(text(d + "/device").c_str(), nullptr, 16) != device) continue;
            if (access((d + kLevel).c_str(), W_OK) || access((d + kRange).c_str(), W_OK)) continue;
            dir_ = d;
            int in = 0;
            std::istringstream s(text(d + kRange));
            for (std::string l; std::getline(s, l);) { if (l.find("OD_RANGE") == 0) in = 1; else if (in) std::sscanf(l.c_str(), "SCLK: %dMhz %dMhz", &least_, &most_); }
            if (most_ <= least_) dir_.clear();
        }
        if (dir_.empty()) return;
        // left behind by one that did not end properly
        std::ifstream f(note_); State was; int ours = 0;
        if (f >> was.level >> was.lo >> was.hi >> ours) { before_ = was; ours_ = ours; release(); }
    }
    ~GpuClock() { release(); }
    GpuClock(const GpuClock&) = delete;
    bool usable() const { return !dir_.empty(); }
    int most() const { return most_; }
    int least() const { return least_; }
    int capped() const { return ours_; }      // MHz, 0: not

    State state() const {
        State s; s.level = text(dir_ + kLevel);
        while (!s.level.empty() && std::isspace(static_cast<unsigned char>(s.level.back()))) s.level.pop_back();
        std::istringstream t(text(dir_ + kRange)); std::string l;
        while (std::getline(t, l) && l.find("OD_RANGE") != 0) { int n, v; if (std::sscanf(l.c_str(), "%d: %dM", &n, &v) == 2) (n ? s.hi : s.lo) = v; }
        return s;
    }
    // False: left alone, because someone wants the lowest clocks anyway or keeps changing them.
    bool cap(int mhz) {
        if (!usable() || gave_up_) return false;
        const State now = state();
        if (ours_ && !mine(now)) { ours_ = 0; std::remove(note_.c_str()); if (++taken_ > 3) { gave_up_ = true; return false; } }   // a power mode was switched: that counts from now on
        if (!ours_) before_ = now;
        if (before_.level == "low") return false;
        const int top = before_.level == "manual" && before_.hi > 0 ? before_.hi : most_;
        mhz = std::clamp(mhz, least_, top);
        if (mhz >= top) { release(); return true; }
        if (ours_ == mhz) return true;
        { std::ofstream f(note_); f << before_.level << ' ' << before_.lo << ' ' << before_.hi << ' ' << mhz << '\n'; }
        ours_ = mhz;
        if (range(std::min(mhz, before_.level == "manual" ? before_.lo : least_), mhz)) return true;
        release(); gave_up_ = true;
        return false;
    }
    void release() {
        if (!ours_ || !usable()) return;
        if (mine(state())) {                     // else someone has set it since: theirs stays
            if (before_.level == "manual") range(before_.lo, before_.hi);
            else { put(kRange, "r"); put(kRange, "c"); put(kLevel, before_.level); }
        }
        ours_ = 0;
        std::remove(note_.c_str());
    }

private:
    static constexpr const char* kLevel = "/power_dpm_force_performance_level";
    static constexpr const char* kRange = "/pp_od_clk_voltage";
    static std::string text(const std::string& f) { std::ifstream i(f); std::stringstream s; s << i.rdbuf(); return s.str(); }
    bool mine(const State& s) const { return s.level == "manual" && std::abs(s.hi - ours_) <= 5; }
    bool put(const char* f, const std::string& v) { FILE* o = std::fopen((dir_ + f).c_str(), "w"); if (!o) return false; const bool ok = std::fputs((v + "\n").c_str(), o) >= 0; return !std::fclose(o) && ok; }
    bool range(int lo, int hi) { return put(kLevel, "manual") && put(kRange, "s 0 " + std::to_string(lo)) && put(kRange, "s 1 " + std::to_string(hi)) && put(kRange, "c"); }
    std::string dir_, note_;
    int least_ = 0, most_ = 0, ours_ = 0, taken_ = 0;
    bool gave_up_ = false;
    State before_;
};

// Which clock: the lowest that has a picture ready in about three quarters of the time until the next one.
class QuietPace {
public:
    static constexpr double kAim = 0.75, kLow = 0.65, kHigh = 0.88;
    static constexpr int kFrames = 25, kFloor = 800;      // below that the voltage hardly falls any more, and the desktop itself gets slow
    void reset(int most, int least) { most_ = clock_ = most; floor_ = std::max(kFloor, least); slow_ = 0; quiet_ = 0; took_.clear(); }
    int clock() const { return clock_; }
    bool full() const { return clock_ >= most_; }
    // One picture took this long, and there is one every interval ms. True: the clock changed.
    bool picture(double ms, double interval) {
        took_.push_back(ms / interval);
        const int over = int(std::count_if(took_.begin(), took_.end(), [](double x) { return x > 1; }));
        const bool hurry = over >= 2 && !full();
        if (int(took_.size()) < kFrames && !hurry) return false;
        std::sort(took_.begin(), took_.end());
        const double load = hurry ? took_.back() : took_[took_.size() * 9 / 10];
        took_.clear();
        if (++quiet_ > 60) { slow_ = 0; quiet_ = 0; }     // now and then try again what was too slow
        const int was = clock_;
        if (load > kHigh) {
            slow_ = clock_; quiet_ = 0;
            clock_ = std::min(most_, std::max(step(clock_ * load / kAim), clock_ + 100));
        } else if (load < kLow) {
            int to = std::max({step(clock_ * load / kAim), step(clock_ * 0.7), floor_});
            if (slow_) to = std::max(to, slow_ + 100);
            clock_ = std::min(clock_, to);
        }
        return clock_ != was;
    }
private:
    static int step(double mhz) { return int(std::ceil(mhz / 50 - 1e-6)) * 50; }
    int most_ = 3000, floor_ = kFloor, clock_ = 3000, slow_ = 0, quiet_ = 0;
    std::vector<double> took_;
};

}  // namespace nrv
