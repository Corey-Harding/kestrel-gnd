#pragma once
// DVR > USB Storage, the same on every receiver: OK shares the recordings
// card with the computer as a USB drive (the firmware's helper does it; the
// receiver lets go of its files on the card first), and a panel in the middle
// of the screen (ui/prompt.hpp) says so for as long as it lasts, ENTER on it
// giving the card back. Nothing records meanwhile. It ends too when the
// computer ejects the drive or USB is unplugged (the helper sees that), and
// at a reboot: it is never saved, so a receiver always starts recording.
//
// The helper's status line is followed twice a second whatever started it
// (the menu, or the helper by hand), and read at the start: a receiver
// restarted while the card is shared knows it is.
//
// Helper is what does it (dvr::usb_storage::Helper; a test's own): static
// check(), on(), off() -> {bool ok; std::string text}, status() -> the line,
// set_away(bool). on_card(false) is called before the card is asked for (the
// receiver closes its files: the SD log), on_card(true) once it is back.
#include "ui/backend_state.hpp"
#include "ui/prompt.hpp"

#include <cstdint>
#include <cstdio>
#include <functional>
#include <stdexcept>
#include <string>

namespace kestrel_ui {
template <class Helper>
class UsbStorageFlow {
public:
    enum class Phase { Off, Starting, On, Stopping };
    // What update() saw change.
    enum class Event { None, Away, Back };

    std::function<void(bool)> on_card;

    UsbStorageFlow() {
        read(Helper::status());
        Helper::set_away(phase_ != Phase::Off);
        // A line left from before this start (off, failed) is old news.
        said_.clear();
    }
    Phase phase() const { return phase_; }
    // The card is not the receiver's: no recording, playback, deleting or format.
    bool active() const { return phase_ != Phase::Off; }
    // How it last ended, or why it could not start ("" when nothing to say).
    const std::string& said() const { return said_; }

    // Each pass. tab_shown: the DVR tab is open (what would be shared is
    // checked as it opens).
    Event update(bool tab_shown, uint64_t now_us) {
        if (tab_shown && (!tab_was_ || !checked_) && phase_ == Phase::Off) { info_ = Helper::check(); checked_ = true; }
        tab_was_ = tab_shown;
        if (now_us < poll_us_) return Event::None;
        poll_us_ = now_us + 500000;
        const bool was = active();
        read(test_ ? test_line_ : Helper::status());
        if (was == active()) return Event::None;
        Helper::set_away(active());
        if (active()) {
            printf("menu: DVR > USB Storage: on (%s)\n", what_.c_str());
            return Event::Away;
        }
        printf("menu: DVR > USB Storage: %s\n", said_.empty() ? "off" : said_.c_str());
        checked_ = false;
        if (on_card) on_card(true);
        return Event::Back;
    }

    // OK on the row. busy: why it cannot be now (recording, armed), or "".
    std::string enter(const std::string& busy) {
        if (active()) return stop();
        if (!busy.empty()) { said_ = busy; throw std::runtime_error(busy); }
        info_ = Helper::check();
        checked_ = true;
        if (!info_.ok) { said_ = info_.text; throw std::runtime_error(info_.text); }
        // The card's own files closed first: the helper cannot unmount it
        // while one is open, and must not share it while one is.
        Helper::set_away(true);
        if (on_card) on_card(false);
        const auto r = Helper::on();
        if (!r.ok) {
            Helper::set_away(false);
            if (on_card) on_card(true);
            said_ = r.text;
            throw std::runtime_error(r.text);
        }
        said_.clear();
        phase_ = Phase::Starting;
        poll_us_ = 0;
        printf("menu: DVR > USB Storage: %s\n", r.text.c_str());
        return r.text;
    }

    // The card back: ENTER on the panel, OK on the row.
    std::string stop() {
        if (phase_ != Phase::On && phase_ != Phase::Starting) return "Giving the card back";
        const auto r = Helper::off();
        if (!r.ok) throw std::runtime_error(r.text);
        phase_ = Phase::Stopping;
        poll_us_ = 0;
        return r.text;
    }

    // The panel shows: the card away, or why it could not be shared.
    bool showing() const { return active() || !failed_.empty(); }

    // A key while the panel shows: it takes them all. ENTER gives the card
    // back; on a failure, ENTER or BACK puts it away.
    bool key(bool enter, bool back = false) {
        if (!active()) {
            if (failed_.empty()) return false;
            if (enter || back) failed_.clear();
            return true;
        }
        if (enter && phase_ == Phase::On) {
            try { stop(); } catch (const std::exception& e) { said_ = e.what(); }
        }
        return true;
    }

    // The UI simulator's (tools/ui_sim.sh): this status line in place of the
    // helper's, from the next update on.
    void test_status(const std::string& line) { test_ = true; test_line_ = line; poll_us_ = 0; }

    // The panel, while the card is away; empty otherwise.
    Prompt prompt() const {
        Prompt p;
        if (!active() && failed_.empty()) return p;
        p.title = "USB STORAGE";
        if (!active()) {
            p.subject = "Not shared";
            p.lines = {failed_};
            p.keys = {{"ENTER", "OK"}};
            return p;
        }
        p.min_lines = 3;
        if (phase_ == Phase::Starting) {
            p.subject = "Sharing the card";
            p.lines = {"Recording is off while the card is on the computer."};
        } else if (phase_ == Phase::Stopping) {
            p.subject = "Checking the card";
            p.lines = {"It is back for recording in a moment."};
        } else {
            p.subject = what_.empty() ? "SD card" : what_;
            p.lines = {"Copy or delete recordings on the computer.",
                       "Nothing is recorded until the card is back."};
            p.keys = {{"ENTER", "Back to recording"}};
            p.footer = "Eject it on the computer first. Ejecting or unplugging also brings it back.";
        }
        return p;
    }

    // The row: what OK does, and what would be shared or how it went.
    void control(BackendState& b) const {
        ReceiverControl& c = b.controls["usb_storage"];
        c = {};
        c.known = c.action = true;
        const bool ok = !checked_ || info_.ok;   // not looked at yet: OK checks it
        c.enabled = active() || ok;
        c.text = phase_ == Phase::Starting ? "STARTING" : phase_ == Phase::Stopping ? "STOPPING"
               : phase_ == Phase::On ? "ON" : "OFF";
        c.hint = phase_ == Phase::On ? "ENTER: TURN OFF" : active() || !ok ? "" : "ENTER: TURN ON";
        c.reason = active() ? "The card is on the computer: nothing is recorded."
                 : !said_.empty() ? said_
                 : !checked_ ? std::string()
                 : info_.ok ? "This card: " + info_.text + "." : info_.text + ".";
    }

private:
    // The helper's line: starting | on <what> | stopping | off <why> | failed <why>.
    void read(const std::string& s) {
        auto rest = [&](size_t n) { return s.size() > n ? s.substr(n) : std::string(); };
        if (s.rfind("starting", 0) == 0) phase_ = Phase::Starting;
        else if (s.rfind("on ", 0) == 0 || s == "on") { phase_ = Phase::On; what_ = rest(3); }
        else if (s.rfind("stopping", 0) == 0) phase_ = Phase::Stopping;
        else {
            if (phase_ != Phase::Off) {
                // Turned off from here: nothing to say. Anything else is news.
                if (s == "off turned off") said_.clear();
                else if (s.rfind("off ", 0) == 0) said_ = "USB Storage off: " + rest(4) + ".";
                else if (s.rfind("failed ", 0) == 0) said_ = "USB Storage failed: " + rest(7) + ".";
                // Said on the panel until a key: the card never went, or did
                // not come back.
                if (s.rfind("failed ", 0) == 0) failed_ = "The card could not be shared: " + rest(7) + ".";
                else if (s.find("did not mount") != std::string::npos) failed_ = "The card is back but did not mount: nothing records. Check it on a computer.";
            }
            phase_ = Phase::Off;
        }
    }

    Phase phase_ = Phase::Off;
    std::string what_, said_, failed_;
    decltype(Helper::check()) info_{};
    bool tab_was_ = false, checked_ = false, test_ = false;
    std::string test_line_;
    uint64_t poll_us_ = 0;
};
}  // namespace kestrel_ui
