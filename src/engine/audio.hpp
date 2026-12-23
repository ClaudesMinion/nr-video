// Holds the player's sound back by as long as its picture takes, so that both meet again.
// A small sink of our own takes the player's stream and passes it on to the real output, later by the delay asked for.
#pragma once
#include <atomic>
#include <memory>
#include <string>

namespace nrv {

// The delay itself, without PipeWire: a ring of samples read a little behind where it is written. The reading place glides, over
// four seconds, so a change is a slight and slow bend of pitch (20 ms: half a percent), never a jump.
class DelayLine {
public:
    static constexpr int kChannels = 2, kSize = 1 << 15;       // 0.68 s at 48 kHz
    static constexpr double kGlide = 4.0;
    void rate(double hz) { rate_ = hz; }
    void aim(double seconds);                                  // from any thread
    double now() const { return shown_.load(std::memory_order_relaxed); }
    void run(const float* const in[kChannels], float* const out[kChannels], int n);   // in may be null: silence
private:
    float ring_[kChannels][kSize]{};
    int write_{};
    double rate_ = 48000, at_{}, from_{}, to_{}, place_ = 1;
    std::atomic<double> aim_{0}, shown_{0};
};

class AudioHold {
public:
    AudioHold();
    ~AudioHold();
    void follow(int pid);            // take the sound of this program and its children; 0: give everything back
    void aim(double seconds);        // the picture's delay, as measured
    double now() const;              // what is applied at the moment, in seconds
    int streams() const;             // how many sound streams are held
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

}  // namespace nrv
