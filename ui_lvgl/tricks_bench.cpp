// HUD > Trick Score's cost on its own: a made-up flight drawn by the receiver's View offscreen at
// 60 Hz, as the app paces it - three tricks in a combo (one of each tier up to the stamp), the
// combo banking, the flight's card - over and over. Per phase: the frame's work (View::update and
// LVGL's refresh), the pixels repainted and the text rasterised. No framebuffer, radio or video:
// what the UI thread spends on the overlay alone, comparable from one build to the next.
//   kestrel-ui-tricks-bench ASSETS [SECONDS [verify]]
// verify: every few frames, the screen as drawn compared with the same frame drawn whole (the
// pixels the partial repaints got wrong; timing is meaningless then).
#include "display.hpp"
#include "view.hpp"
#include "ui/controller.hpp"
#include "ui/frame_cadence.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <sys/resource.h>
#include <unistd.h>
#include <vector>

namespace {
uint32_t tick() { return uint32_t(kestrel_ui::monotonic_us() / 1000); }
double cpu_us() {
    rusage u{}; getrusage(RUSAGE_SELF, &u);
    return (u.ru_utime.tv_sec + u.ru_stime.tv_sec) * 1000000.0 + u.ru_utime.tv_usec + u.ru_stime.tv_usec;
}
// The flight's timeline, ms into each 12 s loop.
constexpr int64_t kLoopMs = 12000;
struct Pick { const char* name; int points; int64_t at; };
const Pick kPicks[3] = { { "BACKFLIP", 100, 500 }, { "DOUBLE ROLL", 300, 1700 }, { "DOUBLE TRIPPY SPIN", 900, 2900 } };
constexpr int64_t kBankMs = 2900 + 2500, kCardMs = 8000;
enum Phase { kQuiet, kPopup, kCallout, kCard, kPhases };
const char* const kPhaseName[kPhases] = { "quiet", "trick", "banked", "card" };

// The tricks' state at `ms` into loop `loop` (its clock t0 + ms).
Phase state(kestrel_ui::TrickState& ts, int64_t t0, int64_t ms, int loop) {
    ts = {};
    ts.on = true;
    ts.now_ms = t0 + ms;
    ts.best = 1500;
    const int base = loop * 6000;    // the score so far, each loop's combo banked on it
    if (ms < kCardMs) {
        ts.flying = true;
        ts.score = ts.score_before = base;
        int n = 0, pts = 0;
        for (const auto& p : kPicks)
            if (ms >= p.at) { n++; pts += p.points * n; ts.have_last = true; ts.last_name = p.name; ts.last_points = p.points * n; ts.last_ms = t0 + p.at; }
        ts.tricks = n;
        if (ms < kBankMs) {
            ts.combo_n = n; ts.combo_points = pts; ts.combo_mult = std::max(1, n);
            ts.combo_until_ms = ts.last_ms + ts.combo_ms;
        } else {
            ts.banked_n = n; ts.banked_mult = n; ts.banked_points = pts * n; ts.banked_ms = t0 + kBankMs;
            ts.score = base + pts * n;
        }
        if (ms >= kBankMs && ms < kBankMs + 2200) return kCallout;
        if (ts.have_last && ms - (ts.last_ms - t0) < 1450 + 900) return kPopup;
        return kQuiet;
    }
    ts.summary = true; ts.summary_ms = t0 + kCardMs; ts.new_best = loop % 2 == 0;
    ts.ended_score = base + 6000; ts.ended_tricks = 3; ts.ended_best_combo = 3900; ts.best_trick = "DOUBLE TRIPPY SPIN";
    return kCard;
}
}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2 || argc > 4) throw std::runtime_error("Usage: kestrel-ui-tricks-bench ASSETS [SECONDS [verify]]");
        const bool verify = argc == 4 && std::string(argv[3]) == "verify";
        uint64_t checked = 0, wrong_frames = 0, wrong_px = 0;
        int worst_level = 0;
        const int seconds = argc == 3 ? std::stoi(argv[2]) : 24;
        lv_init(); lv_tick_set_cb(tick);
        {
            kestrel_ui::Display display(1920, 1080, "", 0, 2);
            kestrel_ui::Model model;
            kestrel_ui::Controller controller(model);
            model.menu_open = false; model.show_hud = false;
            kestrel_ui::View view(controller, 1920, 1080, argv[1]);
            struct Acc { std::vector<uint64_t> costs; uint64_t px = 0, painted = 0, rasters = 0; } acc[kPhases];
            if (const char* frames = std::getenv("TRICKS_FRAMES")) {
                // Unpaced, for counting instructions (valgrind): frames 60 Hz steps from TRICKS_FROM ms
                // into the first loop, after a second of frames from its start to load what it draws.
                const int64_t from = std::getenv("TRICKS_FROM") ? std::atoi(std::getenv("TRICKS_FROM")) : 0;
                auto run = [&](int64_t ms) {
                    state(model.backend.tricks, 1000000, ms, 0);
                    const uint64_t now = kestrel_ui::monotonic_us();
                    controller.tick(now); view.update(now); lv_timer_handler(); lv_refr_now(display.lv_display());
                    display.take_damage();
                };
                for (int i = 0; i < 60; i++) run(i * 1000 / 60);
                const bool print = std::getenv("TRICKS_PRINT");
                for (int i = 0, n = std::atoi(frames); i < n; i++) {
                    const uint64_t t0 = kestrel_ui::monotonic_us();
                    run(from + i * 1000 / 60);
                    if (print) std::printf("%lld %llu\n", (long long)(from + i * 1000 / 60), (unsigned long long)(kestrel_ui::monotonic_us() - t0));
                }
                std::fflush(stdout);
                std::_Exit(0);   // as it is: the View's teardown is not what is measured
            }
            const uint64_t period = 1000000 / 60;
            const uint64_t started = kestrel_ui::monotonic_us();
            uint64_t next = started, missed = 0;
            const double cpu_start = cpu_us();
            const int64_t t0 = 1000000;
            while (kestrel_ui::monotonic_us() - started < uint64_t(seconds) * 1000000) {
                const uint64_t now = kestrel_ui::monotonic_us();
                if (now < next) { usleep(unsigned(std::min<uint64_t>(2000, next - now))); continue; }
                // The flight's own clock: one 60 Hz frame a step, whatever the frame took.
                const int64_t step = int64_t((next - started) / period) * 1000 / 60;
                const int loop = int(step / kLoopMs);
                const Phase ph = state(model.backend.tricks, t0 + loop * kLoopMs, step % kLoopMs, loop);
                const uint64_t before = display.presentations, rasters = view.text_rasterizations();
                controller.tick(now); view.update(now);
                lv_timer_handler();
                lv_refr_now(display.lv_display());
                const uint64_t finished = kestrel_ui::monotonic_us();
                if (verify && step / 17 % 7 == 0) {
                    const std::vector<uint32_t> drawn(display.pixels().begin(), display.pixels().end());
                    lv_obj_invalidate(lv_screen_active());
                    lv_refr_now(display.lv_display());
                    uint64_t bad = 0;
                    const auto& whole = display.pixels();
                    size_t first = 0;
                    int level = 0;   // the most a channel is off by
                    for (size_t i = 0; i < drawn.size(); i++) {
                        if (drawn[i] == whole[i]) continue;
                        if (!bad++) first = i;
                        for (int c = 0; c < 32; c += 8) level = std::max(level, std::abs(int(drawn[i] >> c & 255) - int(whole[i] >> c & 255)));
                    }
                    worst_level = std::max(worst_level, level);
                    if (bad) std::printf("verify: first at %zu,%zu drawn %08x whole %08x\n", first % 1920, first / 1920, drawn[first], whole[first]);
                    ++checked; wrong_frames += bad > 0; wrong_px = std::max(wrong_px, bad);
                    if (bad) std::printf("verify: %llu px differ, by up to %d, at %lld ms (loop %d)\n", (unsigned long long)bad, level,
                                         (long long)(step % kLoopMs), loop);
                }
                uint64_t damaged = 0;
                for (const auto& d : display.take_damage()) damaged += uint64_t(d.width) * d.height;
                if (now - started > 1000000) {
                    auto& a = acc[ph];
                    a.costs.push_back(finished - now);
                    if (std::getenv("TRICKS_SLOW") && finished - now > uint64_t(std::atoi(std::getenv("TRICKS_SLOW"))))
                        std::printf("slow: %llu us at %lld ms (loop %d, %s)\n", (unsigned long long)(finished - now),
                                    (long long)(step % kLoopMs), loop, kPhaseName[ph]);
                    a.px += damaged;
                    a.painted += display.presentations != before;
                    a.rasters += view.text_rasterizations() - rasters;
                }
                const uint64_t following = kestrel_ui::next_frame_deadline(next, finished, period);
                missed += (following - next) / period - 1;
                next = following;
            }
            const double wall = double(kestrel_ui::monotonic_us() - started);
            std::printf("TRICKS cpu_one_core_pct=%.1f skipped_frames=%llu text_cache_kib=%zu\n", (cpu_us() - cpu_start) / wall * 100,
                        (unsigned long long)missed, view.text_cache_bytes() / 1024);
            if (verify) std::printf("VERIFY checked=%llu wrong_frames=%llu worst_px=%llu worst_level=%d\n", (unsigned long long)checked,
                                    (unsigned long long)wrong_frames, (unsigned long long)wrong_px, worst_level);
            for (int p = 0; p < kPhases; p++) {
                auto& a = acc[p];
                if (a.costs.empty()) continue;
                std::sort(a.costs.begin(), a.costs.end());
                uint64_t sum = 0; for (auto c : a.costs) sum += c;
                const size_t n = a.costs.size();
                std::printf("  %-7s frames=%zu avg_us=%llu p95_us=%llu max_us=%llu painted=%llu damage_kpx=%llu rasters=%llu\n",
                            kPhaseName[p], n, (unsigned long long)(sum / n), (unsigned long long)a.costs[(n - 1) * 95 / 100],
                            (unsigned long long)a.costs.back(), (unsigned long long)a.painted,
                            (unsigned long long)(a.px / n / 1000), (unsigned long long)a.rasters);
            }
        }
        lv_deinit(); return 0;
    } catch (const std::exception& e) { std::fprintf(stderr, "%s\n", e.what()); return 1; }
}
