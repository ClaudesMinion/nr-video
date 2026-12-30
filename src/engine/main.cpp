#include <filesystem>
// nr-video-engine: captures one full-screen window, enhances it, shows it on top. Driven by lines on standard input:
//   set <name> <value>      upscaler fsr4|spatial|off, super 1..2 or auto, video <rows> (0: as shown), sharpness, nr 0|1, quality 1 (native) | 6 (performance), network efficient|full,
//                           strength, steady 0|1, quiet 0|1 (the GPU no faster than the video needs), compare 0..1, frames 1|2|3 (times the video's own; more than 1 needs --frames at the start),
//                           hdr 0|1, peak <nits>, paper <nits>
//   show <window uuid> <output name>     hide     quit     shot <file.ppm>
//   place <x> <y> <w> <h>                where the window is on its output, desktop units
//   cuts <x> <y> <w> <h> ...             what lies on top of it, the same units; none: nothing
//   area full | auto | view <pw> <ph> <x> <y> <w> <h>
//                                        the video in the window: all of it, found by its changes, or known, inside a page of pw x ph real
//                                        pixels that sits at the bottom of the window
//        inner <x> <y> <w> <h>         known, in desktop units from the window's corner
//   video <w> <h>                        the video's own size when it is known; 0 0: not
//   rate <fps>                           the video's frame rate when the browser knows it; 0: read it from the pictures
//   sound <pid>                          hold the sound of this program back by the picture's delay; 0: none
//   game 0|1                             a game is running: the GPU's clock is left alone
//   pause 0|1                            clear the overlay, while the window is being moved
// and answers with lines: ready, hdr 0|1 (whether a screen has it switched on), quiet 0|1 (whether the GPU's clock can be set), state idle|starting|on, stats ..., problem ..., error ...
#include "audio.hpp"
#include "capture.hpp"
#include "clock.hpp"
#include "finder.hpp"
#include "overlay.hpp"
#include "pacer.hpp"
#include "pipeline.hpp"
#include "presenter.hpp"
#include "rate.hpp"
#include "repeat.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <poll.h>
#include <sstream>
#include <unistd.h>

using namespace nrv;
using Clock = std::chrono::steady_clock;

static volatile std::sig_atomic_t g_quit = 0;
static void say(const std::string& s) { const std::string l = s + '\n'; std::fwrite(l.data(), 1, l.size(), stdout); std::fflush(stdout);   /* in one piece: the NR library writes there too, from its own thread */ }

struct Engine {
    Gpu gpu;
    Wayland wl;
    std::unique_ptr<Capture> capture;
    std::unique_ptr<Overlay> overlay;
    std::unique_ptr<Pipeline> pipe;
    std::unique_ptr<Finder> finder;
    std::unique_ptr<RepeatCheck> check;
    Rate rate;
    Room room;                                // for one picture
    Ticks ticks;                              // the screen's refreshes
    double hz = 0;
    Clock::time_point last_new{};             // when the video's last new picture came
    bool resting = true;                      // nothing new for a while: what comes next starts afresh
    Image* drawn = nullptr;                   // the last result
    std::unique_ptr<FrameGen> framegen;       // frames in between
    std::unique_ptr<Presenter> presenter;
    Pacer pacer;
    bool may_generate = false;                // started with --frames
    int times = 1, made = 0;
    Clock::time_point last_due{};
    std::vector<int> placed;                  // where the last picture went, and what lay on top
    int repeats = 0;                          // since the last stats
    double seen_last = 0, due_last = 0, beat = 0, uneven = 0; int beats = 0;   // how evenly the frames really reached the screen
    WindowStream stream;
    std::unique_ptr<AudioHold> sound;
    double delay = -1, held = 0;   // ms: the picture's delay, smoothed, and what the sound was last told
    int heard = 0;
    Settings set;
    int video_rows = 1080;
    bool auto_super = true;
    float super_wanted = 1.5f;
    int own_w = 0, own_h = 0;
    enum { Full, Auto, Known, Inner } area = Full;
    Rect known;
    float page_w = 0, page_h = 0;
    double px = 0, py = 0, pw = 0, ph = 0;
    std::vector<double> cuts;
    bool enlarged = false, paused = false, blank = true;
    uint32_t part_w = 0, part_h = 0;
    std::string output, problem, shot, fg_problem;
    bool on = false, dirty = true;
    Clock::time_point last_frame{}, last_stats{};
    float cost = 0, worst = 0;
    int warm = 0;            // frames since something was rebuilt: the time it took says nothing about the frames after it
    Clock::time_point settled{};   // when the video's new size counts as final
    bool waiting = false;
    int shown = 0, seen = 0, late = 0, steady = 0;
    std::unique_ptr<GpuClock> clock;
    QuietPace quiet;
    bool want_quiet = false, game = false;
    int networks = 0;                         // put to work so far
    uint64_t passes = 0;                      // of NR, when this video started
    bool want_hdr = false; float peak = 600, paper = 203;

    void tell_hdr() { overlay->hdr(want_hdr && wl.hdr(output), paper, peak, set.compare); }
    void begin() {
        wl.connect();
        std::string why = may_generate ? FrameGen::prepare("nr-video-engine") : "";
        gpu.create(true, may_generate && why.empty());
        capture = std::make_unique<Capture>(gpu);
        overlay = std::make_unique<Overlay>(gpu, wl);
        pipe = std::make_unique<Pipeline>(gpu, everlit_data() + "/weights/310.9.16", everlit_data() + "/root", Fsr4::find());
        finder = std::make_unique<Finder>(gpu);
        check = std::make_unique<RepeatCheck>(gpu);
        if (may_generate && why.empty()) {
            framegen = std::make_unique<FrameGen>(gpu);
            why = framegen->problem();
            if (why.empty()) presenter = std::make_unique<Presenter>(*overlay); else framegen.reset();
        }
        fg_problem = why;
        capture->on_error = [this](const std::string& e) { say("error " + e); hide(); };
        stream.created = [this](uint32_t node) { capture->start(node); };
        stream.ended = [this](std::string e) { if (!e.empty()) say("error KWin: " + e); hide(); };
        say("ready");
        say(wl.hdr() ? "hdr 1" : "hdr 0");
        VkPhysicalDeviceProperties about; vkGetPhysicalDeviceProperties(gpu.physical, &about);
        clock = std::make_unique<GpuClock>(about.deviceID);
        say(clock->usable() ? "quiet 1" : "quiet 0");
        restless();
    }
    // The work is another now: from the full clock down again.
    void restless() { clock->release(); quiet.reset(clock->most(), clock->least()); }
    void hush() { if (want_quiet && !game && !blank && !quiet.full()) clock->cap(quiet.clock()); }
    // Nothing more comes from the other thread. again: the next picture has nothing to do with the last.
    void still(bool again) {
        if (!presenter) return;
        presenter->flush();
        last_due = {}; due_last = 0;
        if (again) { framegen->restart(); pacer.reset(); }
    }
    void hide() {
        still(true);
        capture->stop();
        stream.close();
        overlay->hide();
        on = false; blank = true; delay = -1; hold(0); restless();
        say("state idle");
    }
    void hold(double ms) { if (ms != held) { held = ms; if (sound) sound->aim(ms / 1000); } }
    // One frame's delay: from when the player's own picture would have been on the screen to when ours was.
    void measured(double ms) {
        if (blank || ms < 0 || ms > 300) return;
        if (warm < 15) return;                                       // the first frames build things and say nothing
        if (delay < 0) heard = 0;
        ++heard;
        delay = delay < 0 ? ms : delay + (ms - delay) * std::max(0.05, 1.0 / heard);   // plain mean first, then a slow follow
        if (heard > 20 && std::abs(delay - held) > 2) hold(delay);   // less is not worth moving the sound for
    }
    void show(const std::string& uuid, const std::string& out) {
        if (stream.handle) hide();
        output = out;
        pipe->restart(); finder->reset(); check->reset(); rate.reset(); room.reset(); ticks.forget(); hz = 0; still(true);
        last_frame = last_new = {}; resting = true; repeats = 0; shown = seen = late = steady = made = 0; worst = 0;
        if (auto_super) set.super = super_wanted;
        set.nr_spread = 1; warm = 0; waiting = false; part_w = part_h = 0;
        passes = pipe->nr_passes();
        dirty = true;
        stream.open(wl, uuid);
        say("state starting");
    }
    // Automatic super resolution: as large as the video's own frame rate leaves time for.
    void pace() {
        if (!auto_super || clock->capped() || ++steady < 45) return;   // first the full clock, then less work
        steady = 0;
        static const float steps[] = {1.0f, 1.25f, 1.5f};
        if (cost <= float(room.ms()) * 0.85f) return;
        if (set.nr && set.nr_spread == 1) { set.nr_spread = 2; dirty = true; }   // hardly visible, and saves the most
        else if (set.super > 1.01f) {
            for (int k = 2; k >= 0; --k) if (steps[k] < set.super - 0.01f) { set.super = steps[k]; dirty = true; break; }
        }
    }
    // The video has fewer pictures a second than was thought: more time for each, so automatic super resolution starts from the top again.
    void slower_than(double before) {
        if (room.ms() < before * 1.1 || !auto_super || (set.super == super_wanted && set.nr_spread == 1)) return;
        set.super = super_wanted; set.nr_spread = 1; steady = 0; dirty = true;
    }
    // again: look at the picture that was kept, once the size has settled
    void frame(bool again = false) {
        uint32_t w = 0, h = 0;
        Image* in = again ? capture->held() : capture->take(w, h);
        if (!in) return;
        w = in->w; h = in->h;
        const auto t0 = Clock::now();
        if (!overlay->exists()) { tell_hdr(); overlay->show(wl.output(output)); wl_display_roundtrip(wl.display); wl_display_roundtrip(wl.display); for (auto& [id, o] : wl.outputs) if (o.name == output) hz = o.hz; }
        if (!overlay->ready()) { capture->release(); return; }
        // The video's rectangle in the window, whole pixels.
        Rect r{0, 0, float(w), float(h)};
        if (area == Auto) { finder->look(*in); r = finder->area(); }
        else if (area == Known) {
            const float ax = known.x + std::round((float(w) - page_w) / 2), ay = known.y + float(h) - page_h;
            const float x0 = std::max(0.0f, ax), y0 = std::max(std::max(0.0f, float(h) - page_h), ay);
            r = {x0, y0, std::min(float(w), ax + known.w) - x0, std::min(float(h), ay + known.h) - y0};
        }
        else if (area == Inner && pw > 0) {
            const float k = float(w) / float(pw);
            r = {std::round(known.x * k), std::round(known.y * k), 0, 0};
            r.w = std::min(float(w), std::round((known.x + known.w) * k)) - r.x; r.h = std::min(float(h), std::round((known.y + known.h) * k)) - r.y;
        }
        if (paused || r.w < 160 || r.h < 90) { capture->release(); clear(); return; }
        const uint32_t ow = uint32_t(r.w), oh = uint32_t(r.h);
        if (ow != part_w || oh != part_h) {   // a new size takes most of a second to get ready for: the player's own picture until then
            const bool first = part_w == 0;
            part_w = ow; part_h = oh; dirty = true; pipe->restart(); clear();
            if (auto_super) { set.super = super_wanted; set.nr_spread = 1; steady = 0; }
            waiting = true; settled = t0 + std::chrono::milliseconds(first ? 0 : 250);
        }
        if (waiting && t0 < settled) return;   // the picture is kept for when it is time
        const double k = overlay->scale();
        const int wx = int(std::lround(px * k)), wy = int(std::lround(py * k)), x = wx + int(r.x), y = wy + int(r.y);
        const Overlay::Box clip{wx, wy, wx + int(w), wy + int(h)};
        std::vector<Overlay::Box> holes;
        for (size_t i = 0; i + 3 < cuts.size(); i += 4)
            holes.push_back({int(std::floor(cuts[i] * k)), int(std::floor(cuts[i + 1] * k)), int(std::ceil((cuts[i] + cuts[i + 2]) * k)), int(std::ceil((cuts[i + 1] + cuts[i + 3]) * k))});
        std::vector<int> at{x, y, clip.x0, clip.y0, clip.x1, clip.y1};
        for (const auto& b : holes) at.insert(at.end(), {b.x0, b.y0, b.x1, b.y1});
        const bool moved = at != placed;
        placed = std::move(at);
        const int64_t meant = again ? 0 : capture->meant();
        // The same picture of the video again: nothing to work on. Only what lies around it may have changed.
        if (const bool fresh = check->fresh(*in, r); !again && !fresh) {
            ++repeats;
            if (!waiting && !blank && drawn && !(dirty && t0 - last_new > std::chrono::milliseconds(250))) {
                capture->release();
                if (moved) { still(false); overlay->present(drawn, x, y, clip, holes); }
                return;
            }
            again = true;   // worked on all the same: something else than the video is new
        }
        waiting = false;
        if (!again) {
            const double before = room.ms();
            if (last_frame != Clock::time_point{} && t0 - last_frame > std::chrono::seconds(1)) pipe->restart();
            if (!clock->capped()) hush();     // it had been paused
            last_frame = last_new = t0; resting = false; ++seen;
            rate.picture(meant > 0 ? double(meant) * 1e-6 : since(t0));
            room.picture(rate.interval(), cost);
            slower_than(before);
        }
        const float interval = float(rate.interval());
        if (dirty) {
            still(false);
            Settings s = set;
            // How far the player stretched the video: from its own size if known, else as if 16:9 with the chosen number of rows.
            const double vh = own_h > 0 ? own_h : video_rows, vw = own_w > 0 ? own_w : video_rows * 16.0 / 9.0;
            // Partly scrolled out of sight, the rectangle is smaller than the player's: the known one counts.
            const double fw = area == Known ? known.w : ow, fh = area == Known ? known.h : oh;
            const double stretch = vh > 0 ? std::min(fw / vw, fh / vh) : 0;
            s.source_height = stretch > 1.02 ? uint32_t(std::lround(oh / stretch)) : 0;
            enlarged = s.source_height != 0;
            // Not enlarged by the player: super resolution all the same. That alone softens (82 % of the detail left), so FSR 4 sharpens
            // too (0.8: 98 -> 117 %, compressed video 82 -> about 100 %). With nothing beyond the screen's size FSR 4 has no work here.
            if (!enlarged && s.upscaler == Upscaler::Fsr4) {
                if (s.super > 1.01f) s.sharpness = std::max(s.sharpness, 0.8f);
                else s.upscaler = Upscaler::Off;
            }
            pipe->set(s);
            dirty = false; warm = 0; restless();
        }
        Image& out = pipe->run(*in, r, ow, oh, interval);
        drawn = &out;
        capture->release();
        Overlay::Seen seen_at;
        if (!again && meant > 0) seen_at = [this, meant](int64_t at, uint32_t) { measured(double(at - meant) * 1e-6); };
        if (again || !generate(out, meant, t0, x, y, clip, holes, seen_at)) { still(false); if (overlay->present(&out, x, y, clip, holes, seen_at)) ++shown; }
        blank = false;
        if (!shot.empty()) { save(out); shot.clear(); }
        const float ms = std::chrono::duration<float, std::milli>(Clock::now() - t0).count();
        if (pipe->networks() != networks) { networks = pipe->networks(); warm = std::min(warm, 2); steady = 0; restless(); }   // another network, another amount of work
        if (++warm > 3) { cost += (ms - cost) * 0.1f; worst = std::max(worst, ms); late += ms > interval; } else cost = ms;
        if (want_quiet && !game && !again && warm > 15 && clock->usable() && quiet.picture(ms, room.ms())) { if (quiet.full()) clock->release(); else hush(); cost = ms; steady = 0; }
        if (!on) { on = true; say("state on"); }
        std::string p = pipe->problem();
        if (times > 1 && !fg_problem.empty()) p += (p.empty() ? "" : ". ") + fg_problem;
        if (p != problem) { problem = p; say("problem " + problem); }
        pace();
        if (warm > 3 && t0 - last_stats > std::chrono::seconds(1)) {
            last_stats = t0;
            const auto& t = pipe->timing();
            uint32_t sw, sh, bw, bh;
            pipe->source_size(sw, sh); pipe->super_size(bw, bh);
            std::ostringstream o;
            o.precision(1); o << std::fixed;
            o << "stats fps=" << rate.fps() << " rate=" << (rate.told() ? "browser" : "measured") << " repeats=" << repeats << " total=" << cost << " worst=" << worst << " prepare=" << t.prepare << " upscale=" << t.upscale << " nr=" << t.nr
              << " source=" << sw << "x" << sh << " super=" << bw << "x" << bh << " video=" << ow << "x" << oh << "+" << int(r.x) << "+" << int(r.y) << " captured=" << w << "x" << h
              << " spread=" << set.nr_spread << " network=" << pipe->network() << " making=" << pipe->making() << " passes=" << pipe->nr_passes() - passes << " clock=" << clock->capped() << " enlarged=" << enlarged << " seen=" << seen << " shown=" << shown << " made=" << made << " hdr=" << overlay->in_hdr() << " times=" << (presenter && fg_problem.empty() ? now_times() : 1) << " asked=" << (presenter && fg_problem.empty() ? times : 1) << " hz=" << hz << " between=" << (times > 1 && framegen ? framegen->ms() : 0.f) << " beat=" << (beats ? beat / beats : 0) << " uneven=" << (beats ? uneven / beats : 0) << " lead=" << ticks.lead() << " lag=" << pacer.lag() << " put=" << (presenter ? presenter->shown() : 0) << " late=" << late << " delay=" << delay << " sound=" << (sound ? sound->now() * 1000 : 0) << " held=" << (sound ? sound->streams() : 0);
            say(o.str());
            worst = 0; beat = uneven = 0; beats = repeats = 0;
        }
    }
    static double since(Clock::time_point t) { return std::chrono::duration<double, std::milli>(t.time_since_epoch()).count(); }
    int now_times() const { return fitting(times, rate.fps(), hz); }
    // A frame was seen; due: when it was handed over. Even: as far from the one before it as they were meant to be.
    void reached(int64_t ns, uint32_t refresh, double due) {
        const double at = double(ns) * 1e-6, gap = at - seen_last;
        if (seen_last > 0 && due_last > 0 && due > due_last && gap < 100) { beat += gap; uneven += std::abs(gap - (due - due_last)); ++beats; }
        seen_last = at; due_last = due;
        ticks.seen(at, refresh * 1e-6, due);
    }
    // The picture with frames in between, each at its time. False: show the picture alone, now.
    bool generate(Image& out, int64_t meant, Clock::time_point came, int x, int y, Overlay::Box clip, const std::vector<Overlay::Box>& holes, const Overlay::Seen& seen_at) {
        const int n = now_times();
        if (!presenter || n < 2 || warm < 3) return false;
        if (const std::string e = presenter->error(); !e.empty()) throw std::runtime_error(e);
        const auto got = framegen->make(out, n);
        if (!framegen->problem().empty()) { fg_problem = framegen->problem(); return false; }
        if (got.empty()) return false;
        auto due = pacer.next(meant > 0 ? double(meant) * 1e-6 : since(came), since(Clock::now()), n, rate.interval(), ticks.length() > 0 ? ticks.length() / 2 + ticks.lead() : 0);
        for (double& t : due) t = ticks.aim(t);
        if (pipe->timing().cut || int(got.size()) != n) due = {due.back()};   // nothing lies between two scenes
        const size_t skip = got.size() - std::min(got.size(), due.size());
        for (size_t k = 0; k < skip; ++k) got[k]->busy = false;
        for (size_t k = skip; k < got.size(); ++k) {
            const auto one = std::chrono::duration<double, std::milli>(ticks.length());   // never two for the same refresh
            const auto t = std::max(last_due + std::chrono::duration_cast<Clock::duration>(one), Clock::time_point(std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(due[k - skip]))));
            presenter->add({t, got[k], got.back(), x, y, clip, holes, [this, due = since(t), last = k + 1 == got.size() ? seen_at : nullptr](int64_t at, uint32_t refresh) { reached(at, refresh, due); if (last) last(at, refresh); }});
            last_due = t;
        }
        ++shown; made += int(got.size() - skip) - 1;
        return true;
    }
    void clear() {
        still(true);
        if (!blank && overlay->ready()) overlay->present(nullptr, 0, 0, {0, 0, 0, 0}, {});
        blank = true; clock->release();
    }
    void save(Image& i) {
        Buffer b = gpu.buffer(VkDeviceSize(i.w) * i.h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0, gpu.family};
        VkCommandPool pool; NRV_CHECK(vkCreateCommandPool(gpu.device, &pc, nullptr, &pool));
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        VkCommandBuffer cmd; NRV_CHECK(vkAllocateCommandBuffers(gpu.device, &ai, &cmd));
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        vkBeginCommandBuffer(cmd, &bi);
        VkBufferImageCopy c{}; c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; c.imageExtent = {i.w, i.h, 1};
        vkCmdCopyImageToBuffer(cmd, i.handle, i.layout, b.handle, 1, &c);
        barrier(cmd);
        vkEndCommandBuffer(cmd);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &cmd;
        gpu.submit(si, nullptr); gpu.idle();
        if (FILE* f = fopen(shot.c_str(), "wb")) {
            fprintf(f, "P6\n%u %u\n255\n", i.w, i.h);
            const auto* p = static_cast<const uint32_t*>(b.mapped);
            for (size_t k = 0; k < size_t(i.w) * i.h; ++k) for (int s = 0; s < 3; ++s) fputc(int((p[k] >> (10 * s) & 1023) >> 2), f);
            fclose(f);
            say("saved " + shot);
        }
        vkDestroyCommandPool(gpu.device, pool, nullptr);
        gpu.free(b);
    }
    bool command(const std::string& line) {
        std::istringstream in(line);
        std::string c, a, b;
        in >> c >> a; std::getline(in >> std::ws, b);
        const auto num = [&](float lo, float hi) { return std::clamp(float(std::atof(b.c_str())), lo, hi); };
        if (c == "quit") return false;
        if (c == "show") show(a, b);
        else if (c == "hide") { if (stream.handle) hide(); }
        else if (c == "shot") shot = a;
        else if (c == "place") { std::istringstream n(line.substr(6)); n >> px >> py >> pw >> ph; }
        else if (c == "cuts") { cuts.clear(); std::istringstream n(line.substr(4)); for (double v; n >> v;) cuts.push_back(v); }
        else if (c == "video") { const int nw = std::atoi(a.c_str()), nh = std::atoi(b.c_str()); if (nw != own_w || nh != own_h) { own_w = nw; own_h = nh; dirty = true; } }
        else if (c == "rate") { const double f = std::atof(a.c_str()); rate.tell(f >= 5 && f <= 250 ? f : 0); }
        else if (c == "sound") {
            const int pid = std::atoi(a.c_str());
            if (pid && !sound) { sound = std::make_unique<AudioHold>(); sound->aim(held / 1000); }
            if (sound) sound->follow(pid);
        }
        else if (c == "game") { game = a == "1"; restless(); }
        else if (c == "pause") { paused = a == "1"; if (paused) clear(); }
        else if (c == "area") {
            const auto was = area;
            area = a == "full" ? Full : a == "auto" ? Auto : a == "inner" ? Inner : Known;
            if (area == Inner) { std::istringstream n(line.substr(11)); n >> known.x >> known.y >> known.w >> known.h; }
            if (area == Known) { std::istringstream n(line.substr(10)); n >> page_w >> page_h >> known.x >> known.y >> known.w >> known.h; }
            if (area == Auto && was != Auto) finder->reset();
        }
        else if (c == "set") {
            dirty = true;
            if (a == "frames") { const int n = std::clamp(std::atoi(b.c_str()), 1, 3); if (n != times) { still(true); times = n; steady = 0; } }
            else if (a == "upscaler") set.upscaler = b == "fsr4" ? Upscaler::Fsr4 : b == "spatial" ? Upscaler::Spatial : Upscaler::Off;
            else if (a == "super") { auto_super = b == "auto"; super_wanted = auto_super ? 1.5f : num(1, 2); set.super = super_wanted; set.nr_spread = 1; steady = 0; }
            else if (a == "video") video_rows = std::max(0, std::atoi(b.c_str()));
            else if (a == "sharpness") set.sharpness = num(0, 1);
            else if (a == "nr") set.nr = b == "1", steady = 0;
            else if (a == "quality") set.nr_quality = b == "1" ? AMDNR_PRESET_NATIVE : AMDNR_PRESET_FASTER, steady = 0;
            else if (a == "network") set.nr_full = b == "full", steady = 0;
            else if (a == "strength") set.nr_strength = num(0, 1);
            else if (a == "quiet") { want_quiet = b == "1"; restless(); }
            else if (a == "steady") set.nr_steady = b == "1";
            else if (a == "compare") { set.compare = num(0, 1); tell_hdr(); }
            else if (a == "hdr") { want_hdr = b == "1"; tell_hdr(); }
            else if (a == "peak") { peak = num(100, 10000); tell_hdr(); }
            else if (a == "paper") { paper = num(50, 1000); tell_hdr(); }
        }
        return true;
    }
    void loop() {
        std::string pending;
        for (;;) {
            while (wl_display_prepare_read(wl.display)) wl_display_dispatch_pending(wl.display);
            wl_display_flush(wl.display);
            pollfd p[3] = {{wl_display_get_fd(wl.display), POLLIN, 0}, {capture->fd(), POLLIN, 0}, {0, POLLIN, 0}};
            int wait = -1;
            if (waiting) wait = std::max(0, int(std::chrono::duration_cast<std::chrono::milliseconds>(settled - Clock::now()).count()) + 1);
            if (presenter && !resting && capture->running()) {   // paused, perhaps: say so once it is certain
                const int left = std::max(0, int(std::chrono::duration_cast<std::chrono::milliseconds>(last_new + std::chrono::milliseconds(250) - Clock::now()).count()) + 1);
                wait = wait < 0 ? left : std::min(wait, left);
            }
            if (clock->capped()) {                     // no new picture for a second: paused, the clock goes back
                const int left = std::max(0, int(std::chrono::duration_cast<std::chrono::milliseconds>(last_new + std::chrono::seconds(1) - Clock::now()).count()) + 1);
                wait = wait < 0 ? left : std::min(wait, left);
            }
            const int events = ::poll(p, 3, wait);
            if (events < 0) { wl_display_cancel_read(wl.display); if (errno == EINTR && !g_quit) continue; return; }
            if (p[0].revents & POLLIN) wl_display_read_events(wl.display); else wl_display_cancel_read(wl.display);
            if (p[0].revents & (POLLHUP | POLLERR)) return;
            if (wl_display_dispatch_pending(wl.display) < 0) return;
            if (p[1].revents) capture->dispatch();
            if (p[2].revents) {
                char buf[1024];
                const ssize_t n = read(0, buf, sizeof buf);
                if (n <= 0) return;   // the program that started this is gone
                pending.append(buf, size_t(n));
                for (size_t e; (e = pending.find('\n')) != std::string::npos; pending.erase(0, e + 1)) if (!command(pending.substr(0, e))) return;
            }
            if (wl.look()) { say(wl.hdr() ? "hdr 1" : "hdr 0"); tell_hdr(); dirty = true; }   // switched in the display settings
            if (overlay->closed) { overlay->closed = false; hide(); }
            if (presenter && !resting && Clock::now() - last_new > std::chrono::milliseconds(250)) { resting = true; still(true); }
            if (clock->capped() && Clock::now() - last_new > std::chrono::seconds(1)) clock->release();
            if (capture->running()) { frame(); if (waiting && Clock::now() >= settled) frame(true); }
        }
    }
};

int main(int argc, char** argv) {
    {   // the FSR library writes its log into the current folder: give it one of ours
        const char *c = std::getenv("XDG_CACHE_HOME"), *h = std::getenv("HOME");
        const std::filesystem::path dir = (c && *c ? std::filesystem::path(c) : std::filesystem::path(h ? h : "/tmp") / ".cache") / "nr-video";
        std::error_code e;
        std::filesystem::create_directories(dir, e);
        std::filesystem::current_path(dir, e);
    }
    std::signal(SIGPIPE, SIG_IGN);
    setenv("EVERLIT_DISABLE", "1", 1);   // Everlit's layer for games: here NR runs in the pipeline, once per picture of the video, never on LSFG's
    if (argc > 1 && std::string(argv[1]) == "--restore-clock") { GpuClock c; return 0; }   // after a crash
    struct sigaction end{}; end.sa_handler = [](int) { g_quit = 1; };                         // no SA_RESTART: poll has to come back
    sigaction(SIGTERM, &end, nullptr); sigaction(SIGINT, &end, nullptr);
    int result = 0;
    {
        Engine e;
        for (int i = 1; i < argc; ++i) if (std::string(argv[i]) == "--frames") e.may_generate = true;
        try { e.begin(); e.loop(); }
        catch (const std::exception& x) { say(std::string("error ") + x.what()); result = 1; }
        e.clock.reset();
        if (e.pipe && e.pipe->making()) { e.sound.reset(); std::_Exit(result); }   // a network being compiled can take many seconds: the system cleans up
        // in this order: each needs the ones after it
        e.presenter.reset();
        if (e.gpu.device) e.gpu.idle();
        e.framegen.reset();
        e.sound.reset(); e.capture.reset(); e.stream.close(); e.overlay.reset(); e.finder.reset(); e.check.reset(); e.pipe.reset();
        e.gpu.destroy();
    }
    return result;
}
