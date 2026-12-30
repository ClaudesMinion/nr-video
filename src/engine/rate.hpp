// The video's own frame rate, from the times of its new pictures. They come on the screen's grid (30 a second on 165 Hz: 30.3 ms, 36.4 ms, ...),
// so no single gap is right, and neither is the middle one: the mean of the ordinary gaps is.
#pragma once
#include <algorithm>
#include <cmath>
#include <deque>
#include <vector>

namespace nrv {

class Rate {
public:
    void reset() { *this = {}; }
    double interval() const { return told_ > 0 ? told_ : interval_; }      // ms per picture
    double fps() const { return 1000 / interval(); }
    bool told() const { return told_ > 0; }
    // The browser knows it; 0: it does not.
    void tell(double fps) { told_ = fps > 0 ? 1000 / fps : 0; came_.clear(); }
    // A new picture was meant for this time, ms.
    void picture(double at) {
        const double gap = at - last_;
        const bool on = last_ > 0 && gap > 0 && gap < 250;
        last_ = at;
        if (!on) came_.clear();
        doubt(at);
        if (!on) { gaps_.clear(); from_ = at; steps_ = 0; return; }   // the rate stays: a pause does not change it
        gaps_.push_back(gap);
        if (gaps_.size() > 24) gaps_.pop_front();
        double mean = ordinary();
        int now = nearest(mean);
        // Chrome may give 30 a second as nine gaps of 30.3 ms and one of 60.6: nothing is missing there, all of them together are right.
        if (now < 0) {
            double all = 0; for (double g : gaps_) all += g;
            all /= double(gaps_.size());
            if (const int k = nearest(all); k >= 0) { now = k; mean = all; }
        }
        if (gaps_.size() < 12 && !settled_) { if (gaps_.size() >= 4) interval_ = mean; return; }
        if (!settled_) { settled_ = true; take(now, mean, at); return; }
        if (now != family_) {
            agree_ = now == other_ ? agree_ + 1 : 1;
            other_ = now;
            if (agree_ >= 12) take(now, mean, at);
            return;
        }
        agree_ = 0;
        if (family_ < 0) { interval_ = mean; return; }
        // 24 or 23.976: one part in a thousand shows only over a long stretch
        steps_ += std::max(1.0, std::round(gap / interval_));
        if (steps_ < 600) return;
        const double whole = 1000 / kWhole[family_], long_mean = (at - from_) / steps_;
        if (family_ != 1 && family_ != 3) {            // 25 and 50 have no such sister
            const double off = long_mean / whole - 1;
            if (off > 0.0007 && off < 0.0014) interval_ = whole * 1.001;
            else if (std::abs(off) < 0.0003) interval_ = whole;
        }
        from_ = at; steps_ = 0;
    }

private:
    // What the browser says is dropped when two seconds of pictures say something else: it may speak of another video.
    void doubt(double at) {
        came_.push_back(at);
        if (told_ <= 0 || at - came_.front() < 2000) return;
        const double real = (at - came_.front()) / double(came_.size() - 1);
        if (real * 1.3 < told_ || real * 0.7 > told_) told_ = 0;
        while (at - came_.front() > 2000) came_.pop_front();
    }
    static constexpr double kWhole[] = {24, 25, 30, 50, 60};
    static int nearest(double ms) {
        int best = -1; double d = 0.03;
        for (int k = 0; k < 5; ++k) if (const double e = std::abs(ms * kWhole[k] / 1000 - 1); e < d) { d = e; best = k; }
        return best;
    }
    // Without pictures left out: their gaps are about twice as long.
    double ordinary() const {
        std::vector<double> s(gaps_.begin(), gaps_.end());
        std::nth_element(s.begin(), s.begin() + long(s.size() / 2), s.end());
        const double middle = s[s.size() / 2];
        double sum = 0; int n = 0;
        for (double g : gaps_) if (g > middle * 0.55 && g < middle * 1.7) { sum += g; ++n; }
        return sum / n;
    }
    void take(int family, double mean, double at) {
        family_ = family; agree_ = 0; from_ = at; steps_ = 0;
        interval_ = family < 0 ? mean : 1000 / kWhole[family];
    }
    std::deque<double> gaps_, came_;
    double told_ = 0, last_ = 0, interval_ = 1000.0 / 30, from_ = 0, steps_ = 0;
    int family_ = -1, other_ = -1, agree_ = 0;
    bool settled_ = false;
};

// The time there is for one picture. Work that takes too long makes pictures go missing, and the video then looks slower than it is, as if
// there were time enough. So a slower rate counts only after a while of keeping up with the one known before.
class Room {
public:
    void reset() { *this = {}; }
    double ms() const { return ms_; }
    void picture(double interval, double cost) {
        kept_up_ = cost < ms_ * 0.95 ? kept_up_ + 1 : 0;
        if (++seen_ <= 24 || interval < ms_ || kept_up_ > 40) ms_ = interval;
    }
private:
    double ms_ = 1000.0 / 30;
    int seen_ = 0, kept_up_ = 0;
};

// How many times the video's rate the screen can show, of those asked for.
inline int fitting(int times, double fps, double hz) {
    while (hz > 0 && times > 1 && fps * times > hz * 1.01) --times;
    return times;
}

// The screen's refreshes, from the last one a frame was seen at. A frame is handed over a little before the one it is for. How long before is
// up to KWin: too close to where it starts to draw, and frames land now on this refresh, now on the next. So the lead is moved until they
// all land alike; one refresh late every time is as even as none.
class Ticks {
public:
    double length() const { return length_; }      // ms, 0: not known, or it varies
    double lead() const { return lead_; }
    double aim(double t) const { return length_ > 0 ? at_ + std::round((t - at_) / length_) * length_ - lead_ : t; }
    void forget() { length_ = 0; begin(); }        // the lead stays: the desktop is the same one
    // A frame handed over at `due` was seen at `at`, with this long between two refreshes.
    void seen(double at, double length, double due) {
        if (length > 0 && std::abs(length - learnt_) > 0.05) { learnt_ = length; lead_ = kFirst; good_ = false; std::fill(misses_, misses_ + kLeads, -1.0); begin(); }
        at_ = at; length_ = length;
        if (length_ <= 0 || skip_-- > 0) return;
        skip_ = 0;
        ++landed_[std::clamp(int(std::lround((at - due - lead_) / length_)) + 1, 0, 3)];
        const int off = ++count_ - *std::max_element(landed_, landed_ + 4);
        if (count_ < kBatch && off <= (good_ ? 6 : 4)) return;   // a poor lead shows soon
        const double miss = double(off) / count_;
        const int now = int(std::lround(lead_));
        begin();
        misses_[now] = miss;
        if (miss <= (good_ ? 0.15 : 0.04)) { good_ = true; return; }   // a good one is not left for a single bad moment
        good_ = false;
        const int most = std::min(kLeads - 1, std::max(1, int(length_)));
        int next = 0, far = 0;                       // the one farthest from all that were tried: the poor ones lie together
        for (int k = 1; k <= most; ++k) {
            int near = misses_[k] < 0 ? kLeads : 0;
            for (int j = 1; j <= most; ++j) if (misses_[j] >= 0) near = std::min(near, std::min(std::abs(k - j), most - std::abs(k - j)));   // round the refresh
            if (near > far) { far = near; next = k; }
        }
        if (next) { lead_ = next; return; }
        int best = now;                              // all tried: the steadiest, and look again after a while
        for (int k = 1; k <= most; ++k) if (misses_[k] < misses_[best]) best = k;
        lead_ = best;
        if (++rounds_ >= 10) { rounds_ = 0; std::fill(misses_, misses_ + kLeads, -1.0); }
    }
private:
    static constexpr int kLeads = 9, kBatch = 40;
    static constexpr double kFirst = 2;
    void begin() { count_ = 0; skip_ = 10; std::fill(landed_, landed_ + 4, 0); }   // the next few are still on their way with the old lead
    double at_ = 0, length_ = 0, learnt_ = 0, lead_ = kFirst, misses_[kLeads] = {-1, -1, -1, -1, -1, -1, -1, -1, -1};
    int landed_[4] = {}, count_ = 0, skip_ = 12, rounds_ = 0;
    bool good_ = false;
};

}  // namespace nrv
