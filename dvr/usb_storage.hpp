#pragma once
// DVR > USB Storage: the firmware's fpvos-usb-storage shares the recordings
// card (the AR9311s' whole card, the VRX Pro's recordings partition) as a USB
// drive and gives it back. kestrel-gnd only asks, lets go of its files on the
// card first, and follows the helper's one status line - the helper's worker
// also ends it by itself (the computer ejects it, USB is unplugged), and it
// outlives a restart of kestrel-gnd.
#include "base/shell.hpp"

#include <atomic>
#include <cstdio>
#include <string>
#include <unistd.h>

namespace dvr::usb_storage {

inline constexpr const char* kHelper = "/usr/sbin/fpvos-usb-storage";
inline constexpr const char* kStatus = "/run/fpvos-usb-storage.status";
inline constexpr const char* kOutput = "/run/fpvos-usb-storage.out";

// True while the card is not the receiver's (shared, or on its way there or
// back): the recorders refuse to start on it. Set by the menu's flow.
inline std::atomic<bool>& card_away() {
    static std::atomic<bool> away{false};
    return away;
}
inline constexpr const char* kRefusal = "USB Storage is on: the card is on the computer";

struct Result {
    bool ok = false;
    std::string text;   // what would be shared, or why it cannot be
};

namespace detail {
inline Result run(const char* verb) {
    Result r;
    if (access(kHelper, X_OK) != 0) { r.text = "Needs updated fpvOS firmware"; return r; }
    // run_shell, not popen: the helper's worker outlives this call and must
    // hold none of our descriptors (a file on the card it is about to unmount).
    const std::string command = std::string(kHelper) + " " + verb + " >" + kOutput + " 2>/dev/null";
    const int status = run_shell(command.c_str());
    char line[160] = {};
    if (FILE* f = fopen(kOutput, "re")) {
        if (!fgets(line, sizeof(line), f)) line[0] = '\0';
        fclose(f);
    }
    unlink(kOutput);
    r.text = line;
    while (!r.text.empty() && (r.text.back() == '\n' || r.text.back() == '\r')) r.text.pop_back();
    r.ok = status == 0;
    if (r.text.empty()) r.text = r.ok ? "Ready" : "Not available";
    return r;
}
} // namespace detail

// The helper's status line ("on SD card, 63.9 GB", "off ejected on the
// computer"...), "" when it has never run. A plain read: twice a second is fine.
inline std::string status() {
    FILE* f = fopen(kStatus, "re");
    if (!f) return {};
    char line[200] = {};
    if (!fgets(line, sizeof(line), f)) line[0] = '\0';
    fclose(f);
    std::string s = line;
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
}

// The helper as the menu's flow takes it (ui/usb_storage_flow.hpp).
struct Helper {
    // What would be shared, or why it cannot be: runs a short script, call it
    // when the DVR tab opens, not every frame.
    static Result check() { return detail::run("check"); }
    static Result on() { return detail::run("on"); }
    static Result off() { return detail::run("off"); }
    static std::string status() { return usb_storage::status(); }
    static void set_away(bool away) { card_away() = away; }
};

} // namespace dvr::usb_storage
