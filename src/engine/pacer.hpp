// When frames in between are shown. The player's pictures arrive on the screen's grid (24 a second on 165 Hz: 36 ms, 42 ms, ...) and take
// a varying time to work on; here they get an even beat, a fixed lag behind the player's, with the frames in between spread evenly.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace nrv {

class Pacer {
public:
    void reset() { gaps_.clear(); last_ = phase_ = 0; lag_ = -1; needs_.clear(); }
    double period() const { return period_; }
    double lag() const { return lag_; }
    // A new picture, in ms on any one clock: when the player meant it to be seen, when it and its in-between frames were ready.
    // Gives the time of each frame, the picture itself last. Only one time: the picture stands alone, show it without the others.
    std::vector<double> next(double meant, double ready, int times) {
        const double gap = meant - last_;
        const bool fresh = last_ == 0 || gap > 250 || gap <= 0;
        last_ = meant;
        if (fresh) { gaps_.clear(); phase_ = meant; return {ready}; }
        gaps_.push_back(gap);
        if (gaps_.size() > 24) gaps_.erase(gaps_.begin());
        std::vector<double> s = gaps_;
        std::nth_element(s.begin(), s.begin() + long(s.size() / 2), s.end());
        const double middle = s[s.size() / 2];
        double sum = 0; int n = 0;
        for (double g : gaps_) if (g < middle * 1.5 && g > middle * 0.5) { sum += g; ++n; }
        period_ = sum / n;
        phase_ += period_ * std::max(1.0, std::round(gap / period_));   // pictures left out, or repeated ones, take their time too
        const double off = meant - phase_;
        phase_ = std::abs(off) > period_ * 0.6 ? meant : phase_ + off * 0.15;
        // the first of them must be ready when its time comes
        const double need = ready - phase_ + period_ * (times - 1) / times + 1.0;
        needs_.push_back(need);
        if (needs_.size() > 64) needs_.erase(needs_.begin());
        std::vector<double> n64 = needs_;   // the few worst of them do not count: one late picture is no reason to hold all others back
        std::sort(n64.begin(), n64.end());
        const double want = n64[n64.size() - 1 - n64.size() / 20];
        if (lag_ < 0) lag_ = want;
        else if (needs_.size() < 40) lag_ += (want - lag_) * 0.3;   // the first ones are slow and say little: follow both ways
        else lag_ += std::clamp(want - lag_, -0.15, 1.0);
        lag_ = std::min(lag_, 250.0);
        std::vector<double> t;
        for (int k = times - 1; k >= 0; --k) t.push_back(phase_ + lag_ - period_ * k / times);
        return t;
    }
private:
    std::vector<double> gaps_, needs_;
    double last_ = 0, phase_ = 0, period_ = 1000.0 / 30, lag_ = -1;
};

}  // namespace nrv
