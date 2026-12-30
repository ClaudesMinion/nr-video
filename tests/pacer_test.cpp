// The timing of frames in between: videos of several rates on a 165 Hz screen, with processing that takes a varying time.
#include "pacer.hpp"
#include "rate.hpp"
#include <cstdio>
#include <random>
int main() {
    int bad = 0;
    std::mt19937 rnd(7);
    for (double fps : {23.976, 25.0, 29.97, 50.0, 59.94}) for (int times : {2, 3}) {
        nrv::Pacer p; nrv::Rate rate;
        const double gap = 1000 / fps, grid = 1000 / 165.0, even = gap / times;
        std::uniform_real_distribution<double> work(gap * 0.35, gap * 0.6);
        double before = 0, worst = 0, sum = 0; int n = 0, late = 0, order = 0;
        for (int k = 0; k < 900; ++k) {
            const double meant = std::ceil((1000 + k * gap) / grid) * grid, ready = meant + work(rnd) + (k % 97 == 96 ? gap * 0.3 : 0);   // now and then a slow one
            rate.picture(meant);
            const auto t = p.next(meant, ready, times, rate.interval());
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
    const auto after = [&](double gap) { t += gap; return p.next(t, t + 15, 2, 40); };
    std::vector<double> r;
    for (int k = 0; k < 60; ++k) r = after(40);
    const double last = r.back(); r = after(80);
    if (r.size() != 2 || std::abs(r[1] - last - 80) > 1 || std::abs(r[1] - r[0] - 20) > 0.5) { ++bad; std::printf("WRONG: a left-out picture\n"); }
    if (after(5000).size() != 1) { ++bad; std::printf("WRONG: after a pause\n"); }
    // A browser on 165 Hz: a picture on every refresh, new only when the video has one. The rate exactly, the frames even.
    for (double fps : {24.0, 25.0, 30.0, 50.0, 60.0}) for (int times : {2, 3}) {
        nrv::Pacer q; nrv::Rate rate;
        const double tick = 1000 / 165.0; const int n = nrv::fitting(times, fps, 165);
        double before = 0, worst = 0; int shown = -1, pictures = 0; bool exact = true;
        for (int k = 0; k < 165 * 20; ++k) {
            const double now = 1000 + k * tick;
            const int which = int((now - 1000) * fps / 1000 + 1e-6);
            if (which == shown) continue;   // the same picture again
            shown = which; rate.picture(now); ++pictures;
            const auto t = q.next(now, now + 8, n, rate.interval());
            if (pictures > 14 && std::abs(rate.fps() - fps) > 0.001) exact = false;
            for (double x : t) { if (pictures > 90) worst = std::max(worst, std::abs(x - before - 1000 / fps / n)); before = x; }
        }
        const bool ok = exact && worst < 0.5;
        std::printf("165 arrivals, %.0f new, %dx (%dx fits): read as %.3f, frames off by %.2f ms at worst %s\n", fps, times, n, rate.fps(), worst, ok ? "" : "WRONG");
        bad += !ok;
    }
    {   // The browser says 29.97, and one picture never comes: the frames after it stay on the beat
        nrv::Pacer q; nrv::Rate rate; rate.tell(29.97);
        const double tick = 1000 / 165.0, gap = 1000 / 29.97; double before = 0, worst = 0, hole = 0;
        for (int k = 0; k < 400; ++k) {
            if (k == 300) continue;
            const double now = std::ceil((1000 + k * gap) / tick) * tick;
            rate.picture(now);
            const auto r2 = q.next(now, now + 8, 2, rate.interval());
            if (k == 301) hole = r2.front() - before;
            else for (double x : r2) { if (k > 100) worst = std::max(worst, std::abs(x - before - gap / 2)); before = x; }   // once the beat against the screen, 91 pictures, came round
            before = r2.back();
        }
        const bool ok = rate.told() && std::abs(hole - gap * 1.5) < 0.5 && worst < 0.5;
        std::printf("told 29.97, one picture dropped: frames off by %.2f ms at worst, the hole %.2f ms %s\n", worst, hole, ok ? "" : "WRONG");
        bad += !ok;
    }
    {   // The browser speaks of another video: believed for two seconds, then measured; the next word counts again
        nrv::Rate r; double t3 = 1000; int k = 0; r.tell(60);
        for (; k < 300 && r.told(); ++k) r.picture(t3 += 1000 / 24.0);
        if (r.told() || std::abs(k / 24.0 - 2) > 0.2 || std::abs(r.fps() - 24) > 0.01) { ++bad; std::printf("WRONG: a contradiction was believed for %.1f s\n", k / 24.0); }
        r.tell(24); for (int n = 0; n < 200; ++n) r.picture(t3 += 1000 / 24.0);
        if (!r.told()) { ++bad; std::printf("WRONG: a true rate was dropped\n"); }
        r.tell(0); if (r.told() || std::abs(r.fps() - 24) > 0.01) { ++bad; std::printf("WRONG: not back to the measured rate\n"); }
    }
    for (int times : {1, 2}) {   // Chrome on 165 Hz without a helper: nine gaps of 5 refreshes, then one of 10. Still an even 30
        nrv::Pacer q; nrv::Rate rate; const double tick = 1000 / 165.0; double now = 1000, before = 0, worst = 0; bool exact = true;
        for (int k = 1; k < 600; ++k) {
            now += (k % 10 ? 5 : 10) * tick; rate.picture(now);
            if (k > 40 && std::abs(rate.fps() - 30) > 0.05) exact = false;
            for (double x : q.next(now, now + 8, times, rate.interval())) { if (k > 220) worst = std::max(worst, std::abs(x - before - 1000 / 30.0 / times)); before = x; }
        }
        const bool ok = exact && worst < 1;
        std::printf("nine short gaps and a double one, %dx: read as %.3f, frames off by %.2f ms at worst %s\n", times, rate.fps(), worst, ok ? "" : "WRONG");
        bad += !ok;
    }
    // Which rate a run of gaps is taken for
    const auto read = [&](double lo, double hi, double want, int n = 200) {
        nrv::Rate r; double t = 1000; std::uniform_real_distribution<double> g(lo, hi);
        for (int k = 0; k < n; ++k) r.picture(t += g(rnd));
        if (std::abs(r.interval() - want) > 0.02) { ++bad; std::printf("WRONG: gaps of %.2f to %.2f ms read as %.3f ms, not %.3f\n", lo, hi, r.interval(), want); }
    };
    read(33.2, 33.5, 1000 / 30.0); read(41.5, 41.9, 1000 / 24.0); read(37, 37, 37); read(16.5, 16.8, 1000 / 60.0);
    read(1001 / 24.0, 1001 / 24.0, 1001 / 24.0, 1500); read(1001 / 30.0, 1001 / 30.0, 1001 / 30.0, 1500); read(1000 / 30.0, 1000 / 30.0, 1000 / 30.0, 1500);
    {   // another video: not before twelve pictures agree, and a few odd gaps change nothing
        nrv::Rate r; double t2 = 1000;
        for (int k = 0; k < 60; ++k) r.picture(t2 += 1000 / 24.0);
        for (int k = 0; k < 6; ++k) { r.picture(t2 += 1000 / 30.0); if (std::abs(r.fps() - 24) > 0.01) { ++bad; std::printf("WRONG: the rate changed too soon\n"); break; } }
        for (int k = 0; k < 60; ++k) r.picture(t2 += 1000 / 30.0);
        if (std::abs(r.fps() - 30) > 0.01) { ++bad; std::printf("WRONG: the new rate was not taken\n"); }
        r.picture(t2 += 3000); r.picture(t2 += 1000 / 30.0);
        if (std::abs(r.fps() - 30) > 0.01) { ++bad; std::printf("WRONG: a pause changed the rate\n"); }
    }
    {   // Work that takes 50 ms leaves every other picture of a 30 fps video out: there are still only 33 ms. A video that really is slower counts
        nrv::Rate r; nrv::Room m; double t3 = 1000;
        const auto run = [&](int n, double gap, double cost) { for (int k = 0; k < n; ++k) { r.picture(t3 += gap); m.picture(r.interval(), cost); } };
        const auto is = [&](double want, const char* when) { if (std::abs(m.ms() - want) > 0.1) { ++bad; std::printf("WRONG: %.1f ms for a picture %s, not %.1f\n", m.ms(), when, want); } };
        run(100, 1000 / 30.0, 20); is(1000 / 30.0, "at 30 fps");
        run(300, 2000 / 30.0, 50); is(1000 / 30.0, "while too slow");
        run(100, 1000 / 30.0, 25); is(1000 / 30.0, "after that");
        run(100, 1000 / 24.0, 25); is(1000 / 24.0, "at 24 fps");
        run(40, 1000 / 60.0, 25); is(1000 / 60.0, "at 60 fps");
    }
    // Aimed at the screen's refreshes: each frame at one of its own
    const double tick = 1000 / 165.0; nrv::Ticks ticks; ticks.seen(500, tick, 498);
    for (int k = 0; k < 100; ++k) { const double at = ticks.aim(1000 + k * 16.67) + ticks.lead(), n = (at - 500) / tick; if (std::abs(n - std::round(n)) > 1e-6 || std::abs(at - 1000 - k * 16.67) > tick / 2 + 1e-6) { ++bad; std::printf("WRONG: aimed beside a refresh\n"); break; } }
    // A desktop that starts to draw about 3 ms before the refresh, now a little sooner, now later: the lead moves clear of that
    for (double draws : {2.2, 3.1, 4.4}) {
        nrv::Ticks k; std::normal_distribution<double> wobble(0, 0.35); double at = 1000, due = 998; int off = 0;
        k.seen(at, tick, due);
        for (int n = 0; n < 3000; ++n) {
            due = k.aim(at + 16.67);
            const double target = due + k.lead();
            at = target - due > draws + wobble(rnd) ? target : target + tick;
            if (n >= 2000) off += at != target;
            k.seen(at, tick, due);
        }
        off = std::min(off, 1000 - off);
        std::printf("drawing starts %.1f ms ahead: lead %.0f ms, %d of 1000 beside the rest %s\n", draws, k.lead(), off, off < 40 ? "" : "WRONG");
        bad += off >= 40;
    }
    if (nrv::fitting(3, 60, 165) != 2 || nrv::fitting(3, 50, 165) != 3 || nrv::fitting(2, 30, 60) != 2 || nrv::fitting(3, 30, 60) != 2 || nrv::fitting(2, 60, 60) != 1) { ++bad; std::printf("WRONG: how many frames fit\n"); }
    return bad ? 1 : 0;
}
