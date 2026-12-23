// The delay line alone: a tone while the delay glides from 0 to 24 ms and on to 10 ms. No jump, the right delay at rest, little bend of pitch.
#include "audio.hpp"
#include <cmath>
#include <cstdio>
#include <vector>
int main() {
    static nrv::DelayLine d;
    const double rate = 48000, tone = 440; const int block = 1024, n = int(rate * 11) / block * block;
    std::vector<float> in(n, 0.0f), out(n, 0.0f), out2(n, 0.0f);
    for (int i = 0; i < n; ++i) in[size_t(i)] = float(0.5 * std::sin(2 * M_PI * tone * i / rate));
    for (int i = 0; i < n; i += block) {
        if (i >= rate * 1) d.aim(0.024);
        if (i >= rate * 6) d.aim(0.010);
        const float* a[2] = {&in[size_t(i)], &in[size_t(i)]}; float* b[2] = {&out[size_t(i)], &out2[size_t(i)]};
        d.run(a, b, block);
    }
    const double limit = 0.5 * std::pow(2 * M_PI * tone / rate, 2) * 1.05;   // how sharply such a tone can bend
    double worst = 0; for (int i = 100; i < n - 1; ++i) worst = std::max(worst, std::abs(double(out[size_t(i - 1)]) - 2 * out[size_t(i)] + out[size_t(i + 1)]));
    const auto rest = [&](double t, double ms) { double e = 0; const int k = int(std::lround(ms * rate / 1000)) + 2; for (int i = int(t * rate); i < int(t * rate) + 4800; ++i) e = std::max(e, std::abs(double(out[size_t(i)]) - in[size_t(i - k)])); return e; };
    const double a = rest(5.5, 24), b = rest(10.5, 10);
    std::printf("sharpest bend %.6f (limit %.6f), error at rest %.1e at 24 ms, %.1e at 10 ms, now %.3f ms\n", worst, limit, a, b, d.now() * 1000);
    return worst < limit && a < 1e-6 && b < 1e-6 ? 0 : 1;
}
