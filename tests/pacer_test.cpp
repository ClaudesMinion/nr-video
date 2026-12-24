// The timing of frames in between: videos of several rates on a 165 Hz screen, with processing that takes a varying time.
#include "pacer.hpp"
#include <cstdio>
#include <random>
int main() {
    int bad = 0;
    std::mt19937 rnd(7);
    for (double fps : {23.976, 25.0, 29.97, 50.0, 59.94}) for (int times : {2, 3}) {
        nrv::Pacer p;
        const double gap = 1000 / fps, grid = 1000 / 165.0, even = gap / times;
        std::uniform_real_distribution<double> work(gap * 0.35, gap * 0.6);
        double before = 0, worst = 0, sum = 0; int n = 0, late = 0, order = 0;
        for (int k = 0; k < 900; ++k) {
            const double meant = std::ceil((1000 + k * gap) / grid) * grid, ready = meant + work(rnd) + (k % 97 == 96 ? gap * 0.3 : 0);   // now and then a slow one
            const auto t = p.next(meant, ready, times);
            for (double x : t) {
                if (k > 60) {
                    if (x <= before) ++order;
                    const double e = std::abs(x - before - even); worst = std::max(worst, e); sum += e; ++n;
                    if (x < ready - 1) ++late;
                }
                before = x;
            }
        }
        const bool ok = !order && sum / n < 0.5 && worst < even * 0.5 && late < n / 30;
        std::printf("%6.3f fps %dx: one frame every %.2f ms, off by %.2f on average, %.2f at worst; %d of %d late; lag %.1f ms %s\n", fps, times, even, sum / n, worst, late, n, p.lag(), ok ? "" : "WRONG");
        bad += !ok;
    }
    // a pause and a jump start afresh, a left-out picture keeps the beat
    nrv::Pacer p; double t = 1000;
    const auto after = [&](double gap) { t += gap; return p.next(t, t + 15, 2); };
    std::vector<double> r;
    for (int k = 0; k < 60; ++k) r = after(40);
    const double last = r.back(); r = after(80);
    if (r.size() != 2 || std::abs(r[1] - last - 80) > 1 || std::abs(r[1] - r[0] - 20) > 0.5) { ++bad; std::printf("WRONG: a left-out picture\n"); }
    if (after(5000).size() != 1) { ++bad; std::printf("WRONG: after a pause\n"); }
    return bad ? 1 : 0;
}
