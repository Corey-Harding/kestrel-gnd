#include "hud/analog_rows.hpp"

#include "system/gnd/analog_channels.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace hud {

namespace {
using kestrel_ui::ReceiverChoice;
using kestrel_ui::ReceiverControl;
using Choices = std::vector<ReceiverChoice>;

ReceiverControl& setting(kestrel_ui::BackendState& b, const char* id, int value, Choices choices, bool live) {
    ReceiverControl& c = b.controls[id];
    c = {};
    c.known = c.enabled = true;
    c.value = value;
    c.live = live;
    c.choices = std::move(choices);
    for (const auto& x : c.choices) if (x.value == value) c.text = x.label;
    return c;
}
void reading(kestrel_ui::BackendState& b, const char* id, const char* text) {
    ReceiverControl& c = b.controls[id];
    c = {};
    c.known = c.enabled = true;
    c.text = text;
}
// An option's value as the menu shows it, without analog_opt_text's "< >".
std::string opt_label(int id, int v) {
    char buf[48];
    gnd::analog_opt_text(id, v, buf, sizeof buf);
    std::string s = buf;
    if (s.size() >= 4 && s.compare(0, 2, "< ") == 0 && s.compare(s.size() - 2, 2, " >") == 0) s = s.substr(2, s.size() - 4);
    return s;
}
// The option whose settings key is `id`, or -1.
int option_of(const std::string& id) {
    for (int i = 0; i < gnd::kAnalogOptCount; i++)
        if (id == gnd::kAnalogOpts[i].key) return i;
    return -1;
}
}  // namespace

void analog_controls(kestrel_ui::BackendState& b, const gnd::AnalogState& s) {
    const bool on = s.mode != gnd::ANALOG_OFF;
    // Receiver: applied on OK (not live); the OSD adds why a switch was refused.
    setting(b, "analog_rx", s.mode == gnd::ANALOG_ON || s.mode == gnd::ANALOG_ENTERING ? 1 : 0,
            {{0, "HD"}, {1, "ANALOG"}}, false);
    if (!on) return;
    setting(b, "analog_ant", s.ant_mode, {{0, "AUTO"}, {1, "A"}, {2, "B"}}, true);
    setting(b, "analog_std", s.standard, {{0, "AUTO"}, {1, "NTSC"}, {2, "PAL"}}, true);
    setting(b, "analog_sharp", s.sharpness, {{0, "SOFT"}, {1, "MEDIUM"}, {2, "SHARP"}, {3, "CRISP"}}, true);
    setting(b, "analog_nr", s.noise_reduction ? 1 : 0, {{0, "OFF"}, {1, "ON"}}, true);
    setting(b, "analog_colour", s.colour ? 1 : 0, {{0, "OFF"}, {1, "ON"}}, true);
    {
        Choices f;
        f.reserve(kAnalogFreqMax - kAnalogFreqMin + 1);
        for (int mhz = kAnalogFreqMin; mhz <= kAnalogFreqMax; mhz++) f.push_back({mhz, std::to_string(mhz) + " MHz"});
        setting(b, "analog_freq", std::clamp(s.freq_mhz, kAnalogFreqMin, kAnalogFreqMax), std::move(f), true);
    }
    for (int i = 0; i < gnd::kAnalogOptCount; i++) {
        const gnd::AnalogOptInfo& o = gnd::kAnalogOpts[i];
        Choices c;
        for (int v = o.min; v <= o.max; v += o.step) c.push_back({v, opt_label(i, v)});
        setting(b, o.key, s.opt[i], std::move(c), true);
    }
    // Channel: the page (the OSD's); its value the tuned channel, by its name where it has one.
    {
        ReceiverControl& c = b.controls["analog_channel"];
        c = {};
        c.known = c.enabled = c.action = true;
        c.hint = "ENTER: OPEN";
        char t[32];
        int band = 0, ch = 0;
        if (gnd::find_analog_channel(s.freq_mhz, band, ch))
            snprintf(t, sizeof t, "%c%d  %d MHz", gnd::kAnalogBands[band].letter, ch + 1, s.freq_mhz);
        else snprintf(t, sizeof t, "%d MHz", s.freq_mhz);
        c.text = t;
        c.reason = s.locked ? std::string(s.pal ? "PAL" : "NTSC") + " picture." : "No picture there now.";
    }
    char t[64];
    if (s.locked) snprintf(t, sizeof t, "%.0f dB  GAIN %d", s.cn_db, s.gain_now);
    else snprintf(t, sizeof t, "NO PICTURE  GAIN %d", s.gain_now);
    reading(b, "analog_signal", t);
    if (s.ant_a_pct < 0) snprintf(t, sizeof t, "--");
    else snprintf(t, sizeof t, "A %d %%  B %d %%", s.ant_a_pct, 100 - s.ant_a_pct);
    reading(b, "analog_ant_use", t);
    snprintf(t, sizeof t, "%llu FRAMES  %llu LOCKS  %llu BLOCKS", (unsigned long long)s.frames_lost,
             (unsigned long long)s.lock_losses, (unsigned long long)s.blocks_dropped);
    reading(b, "analog_drops", t);
    if (!s.locked) snprintf(t, sizeof t, "--");
    else if (s.burst_locked) snprintf(t, sizeof t, "LOCKED  %+.0f Hz", s.sc_off_hz);
    else snprintf(t, sizeof t, "NO BURST");
    reading(b, "analog_burst", t);
}

bool analog_apply(const std::string& id, int value, gnd::Analog& a) {
    if (id == "analog_ant") a.set_antenna(std::clamp(value, 0, 2));
    else if (id == "analog_std") a.set_standard(std::clamp(value, 0, 2));
    else if (id == "analog_sharp") a.set_sharpness(std::clamp(value, 0, 3));
    else if (id == "analog_nr") a.set_noise_reduction(value != 0);
    else if (id == "analog_colour") a.set_colour(value != 0);
    else if (id == "analog_freq") a.tune(std::clamp(value, kAnalogFreqMin, kAnalogFreqMax));
    else if (const int i = option_of(id); i >= 0) {
        const gnd::AnalogOptInfo& o = gnd::kAnalogOpts[i];
        a.set_option(i, std::clamp(value, o.min, o.max));
    } else return false;
    return true;
}

}  // namespace hud
