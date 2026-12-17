// Host test of display/ascent_calibration.hpp: Calibrate Screen on the AR9311s
// - its keys, the steps across session restarts, a stop, what it saves.
#include <cstdio>
#include "display/ascent_calibration.hpp"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

using namespace display;
using Phase = AscentCalibration::Phase;

int main() {
    CHECK(ascent_cal_key({720, 100}, true) == "1280x720@100");
    CHECK(ascent_cal_key({720, 100}, false) == "1280x720@100!");
    CHECK(key_unlisted(ascent_cal_key({720, 100}, false)) && !key_unlisted(ascent_cal_key({720, 100}, true)));
    CHECK(ascent_mode_of_key("1280x720@100!") == AscentMode(720, 100));
    CHECK(ascent_mode_of_key("1920x1080@60") == AscentMode(1080, 60));
    CHECK(!ascent_mode_of_key("1920x1080@120"));
    CHECK(ascent_cal_mode({720, 120}, false).label == "1280x720 @ 120 Hz, standard");

    // In 1080p60; tries 1080p60 (listed), 720p60 (listed, so before), then
    // 720p120 (not listed).
    auto plan = [] {
        return std::make_unique<CalibrationRun>(std::vector<CalMode>{ascent_cal_mode({1080, 60}, true),
                                                                     ascent_cal_mode({720, 120}, false),
                                                                     ascent_cal_mode({720, 60}, true)},
                                                std::string());
    };
    {
        Settings s;
        ModeTrial mode({1080, 60});
        AscentCalibration cal;
        cal.open(plan(), "ABC1234", mode.current, 0);
        CHECK(cal.phase == Phase::Intro && cal.showing() == AscentMode(1080, 60));
        cal.start(mode, 10);
        CHECK(cal.phase == Phase::Run && !mode.restart);   // the first is the one it is in
        cal.answer(true, mode, s, 20);
        CHECK(mode.current == AscentMode(720, 60) && mode.restart && mode.confirmed == AscentMode(1080, 60));
        mode.restart = false;
        cal.answer(true, mode, s, 30);
        CHECK(mode.current == AscentMode(720, 120) && mode.restart);
        mode.restart = false;
        cal.answer(false, mode, s, 40);   // no home set: no check, done
        CHECK(cal.phase == Phase::Result && !cal.stopped);
        CHECK(mode.current == AscentMode(1080, 60) && mode.restart && !mode.pending);   // back as it was
        const ScreenProfile p = ScreenProfile::load(s, "ABC1234");
        CHECK(p.seen("1920x1080@60") && p.seen("1280x720@60") && p.said_no("1280x720@120!"));
        CHECK(p.usable("1920x1080@60") && !p.usable("1280x720@120!") && p.usable("1280x720@50"));
        cal.close();
        CHECK(cal.phase == Phase::Off);
    }
    {
        Settings s;
        ModeTrial mode({1080, 60});
        AscentCalibration cal;
        cal.open(plan(), "ABC1234", mode.current, 0);
        cal.start(mode, 0);
        cal.answer(true, mode, s, 1);
        mode.restart = false;
        cal.answer(true, mode, s, 2);   // 720p60 shown
        mode.restart = false;
        cal.stop(mode, 3);
        CHECK(cal.phase == Phase::Result && cal.stopped && mode.current == AscentMode(1080, 60) && mode.restart);
        CHECK(!ScreenProfile::load(s, "ABC1234").calibrated());   // stopped: nothing saved
    }
    // With FOLLOW: after the modes, back in the mode it was in; its answer
    // kept with the profile, and Refresh Sync AUTO.
    for (const bool steady : {true, false}) {
        Settings s;
        s.set(display::setting::display_lock("ABC1234"), display::sync_verified::kOff);
        ModeTrial mode({1080, 60});
        AscentCalibration cal;
        cal.open(std::make_unique<CalibrationRun>(std::vector<CalMode>{ascent_cal_mode({1080, 60}, true),
                                                                       ascent_cal_mode({720, 120}, false)},
                                                  ascent_cal_key({1080, 60}, true)),
                 "ABC1234", mode.current, 0);
        cal.start(mode, 0);
        cal.answer(true, mode, s, 1);
        mode.restart = false;
        cal.answer(true, mode, s, 2);
        CHECK(cal.in_follow() && cal.phase == Phase::Run);
        CHECK(mode.current == AscentMode(1080, 60) && mode.restart);   // FOLLOW in the mode it was in
        CHECK(!cal.follow_ready(2 + 4999999) && cal.follow_ready(2 + 5000000));
        mode.restart = false;
        cal.answer(steady, mode, s, 3);
        CHECK(cal.phase == Phase::Result && cal.saved && !mode.restart);
        const ScreenProfile p = ScreenProfile::load(s, "ABC1234");
        CHECK(p.follow_ok() == steady && (p.sync & display::sync_verified::kFollowTried));
        CHECK(s.get(display::setting::display_lock("ABC1234")) == display::sync_verified::kAuto);
    }
    // A home (the mode it is in): after a no, back to it and asked. The
    // picture back: on, the no kept. Not back: stuck - nothing saved but
    // that mode skipped, the mode as it was, the stuck panel's facts.
    auto homed = [&] {
        auto r = plan();
        r->set_home(ascent_cal_key({1080, 60}, true), AscentMode(1080, 60).label());
        return r;
    };
    {
        Settings s;
        ModeTrial mode({1080, 60});
        AscentCalibration cal;
        cal.open(homed(), "ABC1234", mode.current, 0);
        cal.start(mode, 0);
        cal.answer(true, mode, s, 1);                      // 1080p60 shown
        mode.restart = false;
        cal.answer(true, mode, s, 2);                      // 720p60 shown
        mode.restart = false;
        cal.answer(false, mode, s, 3);                     // 720p120: black
        CHECK(cal.run->stage() == CalibrationRun::Stage::Check && cal.phase == Phase::Run);
        CHECK(mode.current == AscentMode(1080, 60) && mode.restart);   // back home
        mode.restart = false;
        cal.answer(true, mode, s, 4);                      // the picture is back: done
        CHECK(cal.phase == Phase::Result && !cal.stuck && cal.saved);
        const ScreenProfile p = ScreenProfile::load(s, "ABC1234");
        CHECK(p.said_no("1280x720@120!") && p.seen("1280x720@60") && p.skip.empty());
    }
    {
        Settings s;
        ModeTrial mode({1080, 60});
        AscentCalibration cal;
        cal.open(homed(), "ABC1234", mode.current, 0);
        cal.start(mode, 0);
        cal.answer(true, mode, s, 1);
        mode.restart = false;
        cal.answer(true, mode, s, 2);                      // 720p60 (listed, asked second) shown
        mode.restart = false;
        cal.answer(false, mode, s, 3);                     // 720p120: black
        mode.restart = false;
        cal.answer(false, mode, s, 4);                     // still black back home: stuck
        CHECK(cal.phase == Phase::Result && cal.stuck && cal.stopped && !cal.saved && cal.stuck_skipped);
        CHECK(cal.stuck_after == "1280x720 @ 120 Hz, standard");
        CHECK(mode.current == AscentMode(1080, 60));
        const ScreenProfile p = ScreenProfile::load(s, "ABC1234");
        CHECK(!p.calibrated() && ScreenProfile::join(p.skip) == "1280x720@120!");
        // The next run: 720p120 skipped, the intro saying so; RIGHT tries it
        // too, and a run through clears it.
        AscentCalibration again;
        again.open(homed(), "ABC1234", mode.current, 10, p.skip);
        CHECK(again.skipped.size() == 1 && !again.retry && again.run->skipping().size() == 1);
        again.toggle_retry();
        CHECK(again.retry && again.run->skipping().empty());
        again.toggle_retry();
        CHECK(!again.retry && again.run->skipping().size() == 1);
        again.toggle_retry();
        again.start(mode, 11);
        again.toggle_retry();                               // not once it runs
        CHECK(again.retry);
        for (int i = 0; i < 3 && again.phase == Phase::Run; i++) {
            mode.restart = false;
            again.answer(true, mode, s, 12 + i);
        }
        CHECK(again.phase == Phase::Result && again.saved);
        CHECK(ScreenProfile::load(s, "ABC1234").skip.empty() && ScreenProfile::load(s, "ABC1234").seen("1280x720@120!"));
    }
    // A step's session reads another ID, or none: the run ends, nothing
    // saved; none is stuck, but skips nothing (one read is not a check).
    for (const char* id : {"XYZ9999", ""}) {
        Settings s;
        ModeTrial mode({1080, 60});
        AscentCalibration cal;
        cal.open(homed(), "ABC1234", mode.current, 0);
        CHECK(!cal.screen_now("", mode, s, 0));            // the intro: not watched
        cal.start(mode, 0);
        CHECK(!cal.screen_now("ABC1234", mode, s, 1));
        cal.answer(true, mode, s, 1);
        mode.restart = false;
        CHECK(cal.screen_now(id, mode, s, 2));
        CHECK(cal.phase == Phase::Result && cal.stopped && cal.stuck == (id[0] == 0) && !cal.stuck_skipped);
        CHECK(mode.current == AscentMode(1080, 60) && mode.restart);
        const ScreenProfile p = ScreenProfile::load(s, "ABC1234");
        CHECK(!p.calibrated() && p.skip.empty());
    }
    if (fails) return 1;
    std::printf("ascent calibration: ok\n");
    return 0;
}
