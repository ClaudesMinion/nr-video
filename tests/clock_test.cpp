// Quiet's clock control on a made-up GPU (files in a folder of its own), and which clock it settles on.
#include "clock.hpp"
#include <random>
namespace fs = std::filesystem;
static int bad = 0, done = 0;
static void expect(bool ok, const std::string& what) { ++done; if (!ok) { ++bad; std::printf("WRONG: %s\n", what.c_str()); } }

int main() {
    char own[] = "/tmp/nrv-clock-XXXXXX"; const fs::path root = mkdtemp(own), dev = root / "card1/device"; fs::create_directories(dev);
    const std::string note = root / "note";
    const auto put = [&](const char* f, const std::string& v) { std::ofstream(dev / f) << v; };
    const auto get = [&](const char* f) { std::ifstream i(dev / f); std::string s; std::getline(i, s); return s; };
    const auto set = [&](const std::string& level, int lo, int hi) { put("power_dpm_force_performance_level", level + "\n"); put("pp_od_clk_voltage", "OD_SCLK:\n0:        " + std::to_string(lo) + "Mhz\n1:        " + std::to_string(hi) + "Mhz\nOD_RANGE:\nSCLK:     600Mhz       3000Mhz\n"); };
    put("vendor", "0x1002\n"); put("device", "0x1586\n");
    {
        set("auto", 600, 3000); nrv::GpuClock c(0x1586, root, note);
        expect(c.usable() && c.most() == 3000 && c.least() == 600, "reads the range");
        expect(!nrv::GpuClock(0x1234, root, note).usable(), "another GPU is not touched");
        expect(c.state() == nrv::GpuClock::State{"auto", 600, 3000}, "reads the state");
        expect(c.cap(1200) && c.capped() == 1200 && get("power_dpm_force_performance_level") == "manual" && get("pp_od_clk_voltage") == "c" && fs::exists(note), "caps, and notes what was before");
        set("manual", 600, 1200); c.release();
        expect(get("power_dpm_force_performance_level") == "auto" && !fs::exists(note), "puts automatic back");
    }
    {
        set("low", 600, 600); nrv::GpuClock c(0, root, note);
        expect(!c.cap(1200) && get("power_dpm_force_performance_level") == "low" && !fs::exists(note), "lowest clocks stay");
    }
    {
        set("manual", 600, 1500); nrv::GpuClock c(0, root, note);
        expect(c.cap(2000) && !c.capped() && get("pp_od_clk_voltage") == "OD_SCLK:", "never above the user's own range");
        c.cap(1000); set("auto", 600, 3000); c.release();
        expect(get("power_dpm_force_performance_level") == "auto" && get("pp_od_clk_voltage") == "OD_SCLK:", "a power mode set meanwhile stays");
    }
    {
        set("auto", 600, 3000); std::ofstream(note) << "auto 600 3000 1100\n"; set("manual", 600, 1100);
        nrv::GpuClock c(0, root, note);
        expect(get("power_dpm_force_performance_level") == "auto" && !fs::exists(note), "after a crash the next start puts it back");
    }
    // Work that takes ms at 2800 MHz, a part of it waiting for memory at any clock
    std::mt19937 rnd(1); std::normal_distribution<double> wobble(1, 0.05);
    for (auto [ms, fps] : {std::pair{7.0, 24.0}, {10.0, 30.0}, {20.0, 30.0}, {7.0, 60.0}, {13.0, 60.0}, {3.0, 30.0}}) {
        nrv::QuietPace p; p.reset(3000, 600);
        const double gap = 1000 / fps; int late = 0, changes = 0, n = 0, settled = 0;
        for (; n < int(fps) * 60; ++n) {
            const double t = ms * (0.2 + 0.8 * 2800 / std::min(2800, p.clock())) * wobble(rnd);
            late += t > gap;
            if (p.picture(t, gap)) { ++changes; settled = n; }
        }
        const double load = ms * (0.2 + 0.8 * 2800 / std::min(2800, p.clock())) / gap;
        std::printf("%.0f ms of work, %.0f fps: %d MHz after %.1f s, busy %.0f %% of the time, %d late of %d, %d changes\n", ms, fps, p.clock(), settled / fps, load * 100, late, n, changes);
        expect(late <= 2 && load < 0.85 && changes < 12, "settles in time");
        expect(ms / gap > 0.6 || p.clock() < 2800, "gets slower when there is time");
    }
    {   // suddenly twice the work: back up at once
        nrv::QuietPace p; p.reset(3000, 600);
        for (int k = 0; k < 400; ++k) p.picture(8.0 * 2800 / std::min(2800, p.clock()), 33.3);
        const int low = p.clock(); int k = 0, late = 0;
        for (; k < 60; ++k) { const double t = 20.0 * 2800 / std::min(2800, p.clock()); late += t > 33.3; p.picture(t, 33.3); }
        expect(low < 1500 && late <= 4, "more work: " + std::to_string(late) + " late from " + std::to_string(low) + " MHz");
    }
    fs::remove_all(root);
    std::printf("%d checks, %d wrong\n", done, bad);
    return bad ? 1 : 0;
}
