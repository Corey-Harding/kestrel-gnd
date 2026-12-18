// The analog channel page: RADIO > Channel while the receiver is ANALOG. The
// canopy's right blade unfolds into a dark panel over most of the picture, as
// dark as the side panels, so its words read against it and not against the
// picture behind.
//
// Two views of the same 88 channels, VIEW at the bottom right switching them
// (kept: gnd::kOptChannelView):
//
// GRID - AnalogAscention's own layout: a row per band (11 bands
// of 8, system/gnd/analog_channels.hpp), its eight channels across in a cell
// each, the frequency written in it. The last SCAN's level is a bar along the
// cell's foot (the accent where a picture was found), the tuned channel's
// frequency is in the accent with a mark in its corner, and a channel the
// country's rules refuse (or keep indoors) is hatched.
//
// SPECTRUM (the default) - everything on one frequency axis, as the HD page shows its
// channels. The bands overlap, so each gets a lane: a thin row with a dot at
// each of its channels' true frequency. Channels of different bands that sit
// on top of each other line up vertically, so a clash is plain to see. Above
// the lanes, the spectrum as the last SCAN measured it: each channel's level
// drawn as the hump an FM video carrier makes, about 20 MHz wide. The tuned
// channel adds its own while a picture is locked. Above that, the rule rail of
// SYSTEM > Time Zone's country, as on the HD page (an indicator only). Band X
// (4990-5200 MHz) sits on its own short stretch of the axis, left of a break,
// so the rest keeps a readable scale. A 20 MHz strip follows the cursor
// through the curve and the lanes, so what a channel would share is in view.
//
// In both, the SCAN row is above band A: SCAN itself, then each picture the
// last search found, and the header says what the cursor is on, what it would
// share (other bands' channels within 10 MHz), and what is tuned.
//
// Keys: left/right along the band (GRID: by its channel number; SPECTRUM: by
// frequency; on the SCAN row: SCAN, then the pictures found; LEFT on SCAN
// itself switches what it measures, ALL 88 channels or the COMMON 48 of bands
// A B E F R L - gnd::kOptSearchBands); up/down between bands (GRID: in the same
// column; SPECTRUM: landing on the channel nearest in frequency; up from band
// A: the SCAN row; down from the last band: VIEW); OK tunes (on SCAN: starts or
// stops the search; on a picture found: tunes it; on VIEW: switches the view,
// as LEFT and RIGHT do there); Back closes the page.
//
// Cheap to draw: every shape in one batch, then the words (each px_text ends
// the batch before it).
#include "hud/osd_detail.hpp"
#include "ui/hud_theme.hpp"
#include "system/gnd/analog_channels.hpp"
#include "region/rule_label.hpp"
#include "region/zones.hpp"
#include "base/time_util.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace {

const float kAmber[3]  = { 0.95f, 0.79f, 0.30f };
const float kDanger[3] = { 0.93f, 0.33f, 0.28f };

constexpr int kChans = gnd::kAnalogBandCount * 8;
// The axis: band X's stretch, a break, then the rest.
constexpr int kXLo = 4980, kXHi = 5210, kLo = 5310, kHi = 5960;
constexpr float kHumpMHz = 7.0f;   // the hump's 1/e half-width: about 20 MHz across

bool aglide(float& v, float target, float dt, float tau) {
    v += (target - v) * (1.0f - std::exp(-dt / tau));
    if (std::fabs(target - v) < 0.004f) v = target;
    return v != target;
}

int chan_mhz(int i) { return gnd::kAnalogBands[i / 8].mhz[i % 8]; }

// A band's channels by frequency: order[k] is the k-th lowest's channel index (0..7).
void band_order(int band, int order[8]) {
    for (int k = 0; k < 8; k++) order[k] = k;
    std::sort(order, order + 8, [&](int x, int y) {
        return gnd::kAnalogBands[band].mhz[x] < gnd::kAnalogBands[band].mhz[y];
    });
}

int pos_in_band(int band, int ch) {
    int o[8];
    band_order(band, o);
    for (int k = 0; k < 8; k++) if (o[k] == ch) return k;
    return 0;
}

int nearest_in_band(int band, int mhz) {
    int best = 0, bd = 1 << 30;
    for (int ch = 0; ch < 8; ch++) {
        const int d = std::abs(gnd::kAnalogBands[band].mhz[ch] - mhz);
        if (d < bd) { bd = d; best = ch; }
    }
    return best;
}

// The pictures the last search found, by frequency (channel indices).
int found_pictures(const gnd::AnalogState& a, int out[kChans]) {
    int n = 0;
    for (int i = 0; i < kChans && i < gnd::kAnalogSearchMax; i++) {
        if (!a.picture[i]) continue;
        bool dup = false;   // the same frequency in two bands: once
        for (int k = 0; k < n; k++) if (std::abs(chan_mhz(out[k]) - chan_mhz(i)) <= 1) dup = true;
        if (!dup) out[n++] = i;
    }
    std::sort(out, out + n, [](int x, int y) { return chan_mhz(x) < chan_mhz(y); });
    return n;
}

bool is_grid(int view) { return view != gnd::kChannelViewSpectrum; }

void chan_name(int i, char* b, size_t n) {
    snprintf(b, n, "%c%d", gnd::kAnalogBands[i / 8].letter, i % 8 + 1);
}

}  // namespace

// Open the page, on the channel tuned, in the view last chosen.
void OSD::achan_open() {
    static_assert(kAchanViewRow == gnd::kAnalogBandCount, "VIEW is the row below the last band");
    achan_open_ = true;
    achan_band_ = 0;
    achan_ch_ = 0;
    achan_scan_sel_ = 0;
    int b = 0, c = 0;
    if (gnd::find_analog_channel(analog_.freq_mhz, b, c)) { achan_band_ = b; achan_ch_ = c; }
    achan_mhz_ = gnd::analog_channel_mhz(achan_band_, achan_ch_);
    achan_view_ = analog_.opt[gnd::kOptChannelView];
    achan_x_ = achan_y_ = -1.0f;
    achan_anim_us_ = 0;
}

// A key while the page is open. Called under osd_mutex.
void OSD::achan_key(int key) {
    const bool up    = (key == 'w' || key == 'W' || key == KEY_UP    || key == 0x101);
    const bool down  = (key == 's' || key == 'S' || key == KEY_DOWN  || key == 0x102);
    const bool left  = (key == 'a' || key == 'A' || key == KEY_LEFT  || key == 0x104);
    const bool right = (key == 'd' || key == 'D' || key == KEY_RIGHT || key == 0x103);
    const bool enter = (key == 13 || key == '\n');
    const bool back  = (key == kKeyBack || key == 27 || key == 'm' || key == 'M');
    if (!parts_.analog) return;
    if (back) {
        if (analog_.search_active) parts_.analog->search_cancel();
        achan_open_ = false;
        return;
    }
    const bool grid = is_grid(achan_view_);
    const int last = gnd::kAnalogBandCount - 1;
    // The band the cursor moves to: GRID keeps its column, SPECTRUM its frequency.
    auto land = [&](int band) {
        achan_band_ = band;
        if (!grid) achan_ch_ = nearest_in_band(band, achan_mhz_);
        achan_mhz_ = gnd::analog_channel_mhz(achan_band_, achan_ch_);
    };
    if (achan_band_ == kAchanViewRow) {   // VIEW: any of LEFT, RIGHT, OK switches it
        if (up) land(last);
        else if (left || right || enter) {
            // Saved by the receiver (the next start opens on it), and in the
            // HUD's copy at once: the page reopened before the receiver's
            // state comes back opens on it too.
            achan_view_ = grid ? gnd::kChannelViewSpectrum : gnd::kChannelViewGrid;
            analog_.opt[gnd::kOptChannelView] = achan_view_;
            parts_.analog->set_option(gnd::kOptChannelView, achan_view_);
        }
        return;
    }
    int found[kChans];
    const int nf = found_pictures(analog_, found);
    if (achan_scan_sel_ > nf) achan_scan_sel_ = nf;
    if (up) {
        if (achan_band_ == 0) { achan_band_ = -1; achan_scan_sel_ = 0; }
        else if (achan_band_ > 0) land(achan_band_ - 1);
        return;
    }
    if (down) {
        if (achan_band_ < 0) {
            if (achan_scan_sel_ > 0) {   // from a picture found: GRID onto its cell, SPECTRUM band A's nearest
                const int i = found[achan_scan_sel_ - 1];
                achan_mhz_ = chan_mhz(i);
                if (grid) { achan_band_ = i / 8; achan_ch_ = i % 8; return; }
            }
            land(0);
        } else if (achan_band_ < last) land(achan_band_ + 1);
        else achan_band_ = kAchanViewRow;
        return;
    }
    if (left || right) {
        if (achan_band_ < 0) {
            if (left && achan_scan_sel_ == 0) {   // SCAN's bands: ALL 88 or COMMON 48
                if (!analog_.search_active)
                    parts_.analog->set_option(gnd::kOptSearchBands, analog_.opt[gnd::kOptSearchBands] ? 0 : 1);
                return;
            }
            achan_scan_sel_ = std::clamp(achan_scan_sel_ + (right ? 1 : -1), 0, nf);
            return;
        }
        if (grid) {
            achan_ch_ = std::clamp(achan_ch_ + (right ? 1 : -1), 0, 7);
        } else {
            int o[8];
            band_order(achan_band_, o);
            achan_ch_ = o[std::clamp(pos_in_band(achan_band_, achan_ch_) + (right ? 1 : -1), 0, 7)];
        }
        achan_mhz_ = gnd::analog_channel_mhz(achan_band_, achan_ch_);
        return;
    }
    if (!enter) return;
    int mhz = 0;
    if (achan_band_ < 0) {
        if (achan_scan_sel_ == 0) {
            if (analog_.search_active) parts_.analog->search_cancel();
            else parts_.analog->search();
            return;
        }
        mhz = chan_mhz(found[achan_scan_sel_ - 1]);
    } else {
        mhz = gnd::analog_channel_mhz(achan_band_, achan_ch_);
    }
    if (mhz <= 0) return;
    if (analog_.search_active) parts_.analog->search_cancel();
    printf("analog channel page: tuning %d MHz\n", mhz);
    parts_.analog->tune(mhz);
}

bool OSD::draw_analog_band(int W, int H, float band_x, float band_y, float band_w, float band_hp, float t) {
    if (t <= 0.003f) return false;
    const HudTheme& T = hud_theme_current();
    pthread_mutex_lock(&osd_mutex);
    const gnd::AnalogState a = analog_;
    const int cb = achan_band_, cc = achan_ch_, view = achan_view_;
    int ssel = achan_scan_sel_;
    pthread_mutex_unlock(&osd_mutex);
    int found[kChans];
    const int nf = found_pictures(a, found);
    if (ssel > nf) ssel = nf;
    const bool grid = is_grid(view);
    const bool on_view = cb == kAchanViewRow, on_lane = cb >= 0 && !on_view;

    px_begin(W, H, band_x + band_w * 0.5f, band_y + band_hp * 0.5f, 1.0f, t);
    const float c = band_w / 100.0f;
    auto X = [&](float v) { return band_x + v * c; };
    auto Y = [&](float v) { return band_y + v * c; };
    auto txt = [&](const char* s, float x, float top, float size, const float* col, int align = 0, float al = 1.0f) {
        return px_text(s, X(x), Y(top + size * 0.87f), size * c, align, col, al) / c;
    };
    // The same, made smaller where it would be wider than maxw.
    auto txt_fit = [&](const char* s, float x, float top, float size, const float* col, float maxw, int align = 0) {
        const float w = px_text_w(s, size * c) / c;
        if (maxw > 1.0f && w > maxw) size *= maxw / w;
        return txt(s, x, top, size, col, align);
    };
    auto tw = [&](const char* s, float size) { return px_text_w(s, size * c) / c; };
    char b[200];
    const float band_h = band_hp / c;
    // DISPLAY > UI Scale: the words and marks grow with it; the lanes keep
    // the panel's height between them, so their words stop growing where
    // the lanes would run into each other.
    const float uis = std::clamp(osd_vars.ui_scale, 0.5f, 2.0f);

    // ---- vertical layout, both views ----
    // (The panel is 95 % of the picture each way: sized for a goggle, read at a glance.)
    const float h1 = 2.3f * uis, h1y = 0.8f * uis, h2 = 1.6f * uis, h2y = 1.35f * uis;   // header: line one,
    const float h3 = 1.4f * uis, h3y = h1y + h1 + 0.65f * uis;                            // line two
    const float head_y = h3y + h3 + 0.85f * uis;                // the header's rule
    const float foot_h = 3.0f * uis;                            // the keys' line and VIEW at the bottom
    const bool have_levels = a.search_finished || a.search_active;
    const int cur_mhz = on_lane ? gnd::analog_channel_mhz(cb, cc) : (cb < 0 && ssel > 0 ? chan_mhz(found[ssel - 1]) : 0);

    // The cursor glides; it is placed at once on opening and on a switch of view.
    const uint64_t now_us = get_time_us();
    const bool first = achan_anim_us_ == 0 || achan_view_drawn_ != view;
    float dt = first ? 1.0f / 60.0f : (float)(now_us - achan_anim_us_) / 1e6f;
    achan_anim_us_ = now_us;
    achan_view_drawn_ = view;
    dt = std::clamp(dt, 0.0f, 1.0f / 30.0f);
    bool moving = a.search_active;
    auto glide_to = [&](float tx, float ty) {
        if (first || achan_x_ < 0.0f) { achan_x_ = tx; achan_y_ = ty; }
        moving |= aglide(achan_x_, tx, dt, 0.05f);
        moving |= aglide(achan_y_, ty, dt, 0.05f);
    };

    // The country's rules, for the rail (SPECTRUM) and the cells (GRID).
    const int cty = zones::selected_country();
    const bool rules = zones::has_rules(cty);
    const bool lic = zones::licensed();

    // The header: the cursor's channel (what it would share), and what is tuned.
    auto header = [&]() {
        px_fill(X(2.0f), Y(head_y), 96.0f * c, 0.14f * c, T.text, 0.85f);
        // Header: the channel on the first line (what is tuned on its right), what
        // it would share, or SCAN's explanation, on the second.
        {
            // What is tuned, on the right of line one, first: the left part ends where it starts.
            int tb = -1, tc = -1;
            if (gnd::find_analog_channel(a.freq_mhz, tb, tc))
                snprintf(b, sizeof(b), "TUNED %c%d %d MHz   %s", gnd::kAnalogBands[tb].letter, tc + 1, a.freq_mhz,
                         a.locked ? (a.pal ? "PAL" : "NTSC") : "NO SIGNAL");
            else
                snprintf(b, sizeof(b), "TUNED %d MHz   %s", a.freq_mhz, a.locked ? (a.pal ? "PAL" : "NTSC") : "NO SIGNAL");
            float rx = 97.8f;
            if (a.locked) {
                char q[48];
                snprintf(q, sizeof(q), "%.0f dB  ANT %c", a.cn_db, a.antenna ? 'B' : 'A');
                rx -= txt(q, rx, h2y, h2, a.quality < 25 ? kAmber : T.data, 2) + 1.4f * uis;
            }
            rx -= txt(b, rx, h2y, h2, a.locked ? T.text : T.quiet, 2) + 1.6f * uis;
            const float line2_w = 95.6f;
            auto fits = [&](const char* s_, float x_, float size) { return x_ + tw(s_, size) <= rx; };
            float x = 2.2f;
            if (cb < 0 && ssel == 0) {
                const bool common = a.opt[gnd::kOptSearchBands] == 1;
                x += txt("SCAN", x, h1y, h1, T.text) + 1.4f * uis;
                if (!a.search_active) x += txt(common ? "COMMON 48" : "ALL 88", x, h2y, h2, T.data) + 1.4f * uis;
                if (a.search_active) {
                    snprintf(b, sizeof(b), "MEASURING %d OF %d", a.search_done, a.search_total);
                    if (fits(b, x, h2)) txt(b, x, h2y, h2, T.data);
                    txt_fit("The picture goes while it runs. OK: stop", 2.2f, h3y, h3, T.quiet, line2_w);
                } else if (a.search_finished) {
                    snprintf(b, sizeof(b), "%d PICTURE%s FOUND", nf, nf == 1 ? "" : "S");
                    if (fits(b, x, h2)) txt(b, x, h2y, h2, nf ? T.accent : T.quiet);
                    txt_fit(nf ? "RIGHT: step through them.  OK: scan again" : "OK: scan again", 2.2f, h3y, h3, T.quiet, line2_w);
                } else {
                    txt_fit(common ? "OK: measure bands A B E F R L and find the pictures.  LEFT: all 88"
                                   : "OK: measure every channel and find the pictures.  LEFT: the common 48",
                            2.2f, h3y, h3, T.quiet, line2_w);
                }
            } else if (on_view) {
                x += txt("VIEW", x, h1y, h1, T.text) + 1.4f * uis;
                if (fits(grid ? "GRID" : "SPECTRUM", x, h2)) txt(grid ? "GRID" : "SPECTRUM", x, h2y, h2, T.data);
                txt_fit(grid ? "A row per band, its channels across.  OK: SPECTRUM, every channel on one frequency axis"
                             : "Every channel on one frequency axis, a lane per band.  OK: GRID, a row per band",
                        2.2f, h3y, h3, T.quiet, line2_w);
            } else {
                const int i = cb >= 0 ? cb * 8 + cc : found[ssel - 1];
                char nm[8];
                chan_name(i, nm, sizeof(nm));
                snprintf(b, sizeof(b), "%s  %d MHz", nm, cur_mhz);
                x += txt_fit(b, x, h1y, h1, T.text, rx - x) + 1.4f * uis;
                // Then as much as fits before what is tuned.
                if (fits(gnd::kAnalogBands[i / 8].name, x, h2))
                    x += txt(gnd::kAnalogBands[i / 8].name, x, h2y, h2, T.quiet) + 1.4f * uis;
                if (a.picture[i]) { if (fits("PICTURE FOUND", x, h2)) x += txt("PICTURE FOUND", x, h2y, h2, T.accent) + 1.4f * uis; }
                else if (a.search_finished || a.search_active) {
                    snprintf(b, sizeof(b), "LEVEL %d", a.level[i]);
                    if (fits(b, x, h2)) x += txt(b, x, h2y, h2, T.quiet) + 1.4f * uis;
                }
                // What it would share: other bands' channels within 10 MHz.
                int len = 0, k = 0;
                for (int j = 0; j < kChans && k < 3; j++) {
                    if (j == i || j / 8 == i / 8 || std::abs(chan_mhz(j) - cur_mhz) > 10) continue;
                    char jn[8];
                    chan_name(j, jn, sizeof(jn));
                    len += snprintf(b + len, sizeof(b) - len, "%s%s %d", k ? ", " : "NEAR ", jn, chan_mhz(j));
                    k++;
                }
                if (k) txt_fit(b, 2.2f, h3y, h3, T.quiet, line2_w);
                else txt("NO OTHER BAND WITHIN 10 MHz", 2.2f, h3y, h3, T.quiet, 0, 0.7f);
            }
        }
    };

    // The keys along the bottom on the left; VIEW on the right, its two
    // views as pills, the one shown filled.
    auto footer = [&](const char* keys) {
        const float fs = 1.3f * uis, ph = fs * 1.7f, pad = 0.5f * fs;
        const float top = band_h - foot_h + (foot_h - ph) * 0.5f, ttop = top + 0.34f * fs;
        const float w0 = tw("GRID", fs) + 2.0f * pad, w1 = tw("SPECTRUM", fs) + 2.0f * pad;
        const float x1 = 97.8f - w1, x0 = x1 - 0.5f * uis - w0;
        const float lx = x0 - 1.0f * uis - tw("VIEW", fs);
        txt_fit(on_view ? "LEFT / RIGHT / OK  SWITCH      UP  BANDS      BACK  CLOSE" : keys, 2.2f, ttop, fs, T.quiet,
                lx - 2.2f - 2.0f * uis);
        txt("VIEW", lx, ttop, fs, on_view ? T.text : T.quiet);
        px_pill("GRID", X(x0), Y(top), fs * c, grid ? T.text : T.quiet, T.ground, 1.0f, !grid);
        px_pill("SPECTRUM", X(x1), Y(top), fs * c, grid ? T.quiet : T.text, T.ground, 1.0f, grid);
        if (on_view)
            px_frame(X(x0 - 0.45f * uis), Y(top - 0.45f * uis), (97.8f - x0 + 0.9f * uis) * c, (ph + 0.9f * uis) * c,
                     0.22f * c, T.text, 1.0f);
        px_flush();
    };

    // ================= GRID =================
    if (grid) {
        // ---- layout: the SCAN row, the channel numbers, a row per band ----
        const float top = head_y + 1.3f * uis;
        const float srh = 3.0f * uis;                               // the SCAN row
        const float colh = 2.0f * uis;                              // the channel numbers
        const float rows_top = top + srh + 0.5f * uis + colh;
        const float rows_bot = band_h - foot_h - 0.5f * uis;
        const float rh = (rows_bot - rows_top) / (float)gnd::kAnalogBandCount;
        const float fsL = std::min(2.1f * uis, rh * 0.62f);         // a band's letter
        const float fsN = std::min(1.25f * uis, rh * 0.38f);        // its name
        float lw = 0.0f, nw = 0.0f;
        for (int bnd = 0; bnd < gnd::kAnalogBandCount; bnd++) {
            const char l[2] = { gnd::kAnalogBands[bnd].letter, 0 };
            lw = std::max(lw, tw(l, fsL));
            nw = std::max(nw, tw(gnd::kAnalogBands[bnd].name, fsN));
        }
        const float lx0 = 2.2f, nx0 = lx0 + lw + 1.0f * uis;
        const float gx0 = std::min(nx0 + nw + 1.6f * uis, 34.0f), gx1 = 97.8f;
        const float cgap = 0.45f * uis, cw = (gx1 - gx0 + cgap) / 8.0f;   // a column, its gap included
        const float cellw = cw - cgap, cellh = rh - std::min(0.45f * uis, rh * 0.15f);
        const float fsF = std::min({ 1.9f * uis, cellh * 0.5f, cellw * 0.21f });   // the frequency in a cell
        const float barh = std::max(0.25f, cellh * 0.1f);           // the level's bar along a cell's foot
        auto cell_x = [&](float col) { return gx0 + col * cw; };
        auto row_y  = [&](float row) { return rows_top + row * rh; };
        const float sbw = gx0 - lx0 - 1.6f * uis;                   // SCAN's button, over the band names
        const float fsS = std::min(1.6f * uis, srh * 0.5f);
        const float fsC = 1.2f * uis;                               // the channel numbers and the legend

        // The legend, at the right of the SCAN row; the pictures found stop short of it.
        const float lg_w = tw("TUNED", fsC) + tw("LEVEL", fsC) + tw("PICTURE", fsC) + 3.0f * 1.4f * uis + 2.0f * 2.0f * uis;
        const float lg_x = gx1 - lg_w, lg_y = top + srh * 0.5f;

        // ---- the cursor, gliding (column, row) ----
        glide_to((float)cc, on_lane ? (float)cb : cb < 0 ? -1.0f : (float)gnd::kAnalogBandCount);

        header();

        // ---- shapes, all in one batch ----
        // SCAN, a button over the band names; its progress along the row while it runs.
        const bool on_scan = cb < 0 && ssel == 0;
        px_fill(X(lx0), Y(top), sbw * c, srh * c, T.text, on_scan ? 0.18f : 0.08f);
        if (a.search_active && a.search_total > 0) {
            px_fill(X(gx0), Y(top + srh - barh), (lg_x - 1.5f * uis - gx0) * c, barh * c, T.quiet, 0.35f);
            px_fill(X(gx0), Y(top + srh - barh), (lg_x - 1.5f * uis - gx0) * c * (float)a.search_done / (float)a.search_total,
                    barh * c, T.data, 0.9f);
        }
        if (on_scan) px_frame(X(lx0), Y(top), sbw * c, srh * c, 0.22f * c, T.text, 1.0f);
        // The legend's marks.
        {
            float x = lg_x;
            const float m = 0.8f * uis;
            px_fill(X(x), Y(lg_y - m * 0.5f), m * c, m * c, T.accent, 1.0f);
            x += 1.4f * uis + tw("TUNED", fsC) + 2.0f * uis;
            px_fill(X(x), Y(lg_y - barh * 0.5f), 1.0f * uis * c, barh * c, T.data, 0.9f);
            x += 1.4f * uis + tw("LEVEL", fsC) + 2.0f * uis;
            px_fill(X(x), Y(lg_y - barh * 0.5f), 1.0f * uis * c, barh * c, T.accent, 1.0f);
        }
        // The cells: a darker plate each, hatched where the rules refuse or keep it
        // indoors, the level along its foot, the tuned one's mark in its corner.
        for (int bnd = 0; bnd < gnd::kAnalogBandCount; bnd++) {
            const bool common = bnd < gnd::kAnalogCommonBands;
            for (int ch = 0; ch < 8; ch++) {
                const int i = bnd * 8 + ch, mhz = gnd::kAnalogBands[bnd].mhz[ch];
                const float x = cell_x((float)ch), y = row_y((float)bnd);
                const bool tuned = std::abs(mhz - a.freq_mhz) <= 1;
                px_fill(X(x), Y(y), cellw * c, cellh * c, T.text, common ? 0.09f : 0.06f);
                if (rules) {
                    const zones::Verdict v = zones::judge(cty, mhz, 20, lic);
                    if (v.state == zones::kNotAllowed || v.state == zones::kIndoor)
                        px_hatch(X(x), Y(y), cellw * c, cellh * c, v.state == zones::kNotAllowed ? kDanger : kAmber,
                                 0.30f, 0.55f * c, 0.2f * c);
                }
                if (have_levels && a.level[i] > 0) {
                    const float lv = std::min(100, (int)a.level[i]) / 100.0f;
                    px_fill(X(x), Y(y + cellh - barh), cellw * lv * c, barh * c, a.picture[i] ? T.accent : T.data,
                            a.picture[i] ? 1.0f : 0.9f);
                }
                if (tuned) {
                    const float m = std::min(0.8f * uis, cellh * 0.22f);
                    px_fill(X(x + cellw - m - 0.35f * uis), Y(y + 0.3f * uis), m * c, m * c, T.accent, 1.0f);
                }
            }
        }
        // The cursor: the cell lit and framed.
        if (on_lane) {
            const float x = cell_x(achan_x_), y = row_y(achan_y_);
            px_fill(X(x), Y(y), cellw * c, cellh * c, T.text, 0.16f);
            px_frame(X(x - 0.2f * uis), Y(y - 0.2f * uis), (cellw + 0.4f * uis) * c, (cellh + 0.4f * uis) * c, 0.22f * c,
                     T.text, 1.0f);
        }
        px_flush();

        // ---- words ----
        txt("SCAN", lx0 + sbw * 0.5f, top + (srh - fsS) * 0.5f, fsS, T.text, 1);
        {
            // The SCAN row: what it measures and how far it is, or the pictures it found as pills.
            const float ty = top + (srh - fsS * 0.85f) * 0.5f;
            float x = gx0;
            if (a.search_active) {
                snprintf(b, sizeof(b), "MEASURING %d OF %d", a.search_done, a.search_total);
                txt(b, x, ty - barh * 0.5f, fsS * 0.85f, T.data);
            } else if (nf == 0) {
                txt(a.search_finished ? "NO PICTURE FOUND  -  OK ON SCAN TO SCAN AGAIN"
                                      : "NOT MEASURED YET  -  OK ON SCAN MEASURES EVERY CHANNEL",
                    x, ty, fsS * 0.85f, T.quiet);
            } else {
                const float ps = fsS * 0.85f, ph = ps * 1.7f;
                for (int k = 0; k < nf; k++) {
                    char nm[8];
                    chan_name(found[k], nm, sizeof(nm));
                    snprintf(b, sizeof(b), "%s  %d", nm, chan_mhz(found[k]));
                    const float pw = (px_text_w(b, ps * c) + ps * c) / c;
                    if (x + pw > lg_x - 1.5f * uis) {   // no room for the rest: how many more
                        snprintf(b, sizeof(b), "+%d", nf - k);
                        txt(b, x, ty, ps, T.accent);
                        break;
                    }
                    const bool sel = cb < 0 && ssel == k + 1;
                    px_pill(b, X(x), Y(top + (srh - ph) * 0.5f), ps * c, sel ? T.text : T.accent, T.ground, 1.0f, !sel);
                    x += pw + 0.8f * uis;
                }
            }
            float lx = lg_x + 1.4f * uis;
            lx += txt("TUNED", lx, lg_y - fsC * 0.5f, fsC, T.quiet) + 2.0f * uis + 1.4f * uis;
            lx += txt("LEVEL", lx, lg_y - fsC * 0.5f, fsC, T.quiet) + 2.0f * uis + 1.4f * uis;
            txt("PICTURE", lx, lg_y - fsC * 0.5f, fsC, T.quiet);
        }
        for (int ch = 0; ch < 8; ch++) {
            snprintf(b, sizeof(b), "%d", ch + 1);
            txt(b, cell_x((float)ch) + cellw * 0.5f, rows_top - colh + (colh - fsC) * 0.5f, fsC,
                on_lane && ch == cc ? T.text : T.quiet, 1);
        }
        for (int bnd = 0; bnd < gnd::kAnalogBandCount; bnd++) {
            const bool common = bnd < gnd::kAnalogCommonBands, cur = on_lane && bnd == cb;
            const float y = row_y((float)bnd);
            const char l[2] = { gnd::kAnalogBands[bnd].letter, 0 };
            txt(l, lx0, y + (cellh - fsL) * 0.5f, fsL, cur ? T.accent : common ? T.text : T.quiet);
            txt(gnd::kAnalogBands[bnd].name, nx0, y + (cellh - fsN) * 0.5f, fsN, cur ? T.text : T.quiet, 0,
                cur || common ? 1.0f : 0.75f);
            for (int ch = 0; ch < 8; ch++) {
                const int mhz = gnd::kAnalogBands[bnd].mhz[ch];
                const bool tuned = std::abs(mhz - a.freq_mhz) <= 1;
                snprintf(b, sizeof(b), "%d", mhz);
                txt(b, cell_x((float)ch) + cellw * 0.5f, y + (cellh - barh - fsF) * 0.5f, fsF,
                    tuned ? T.accent : T.text, 1, tuned || common || cur ? 1.0f : 0.8f);
            }
        }
        footer(cb >= 0 ? "LEFT / RIGHT  CHANNEL      UP / DOWN  BAND      OK  TUNE      BACK  CLOSE"
               : ssel > 0 ? "LEFT / RIGHT  PICTURES FOUND      DOWN  ITS CHANNEL      OK  TUNE      BACK  CLOSE"
               : "OK  SCAN      LEFT  ALL / COMMON      RIGHT  PICTURES FOUND      DOWN  BANDS      BACK  CLOSE");
        return moving;
    }

    // ================= SPECTRUM =================
    // ---- vertical layout ----
    const float rail_y = head_y + 1.6f * uis, rail_h = 2.0f * uis;
    const float cy0 = rail_y + rail_h + 1.4f * uis;
    const float avail = band_h - cy0 - foot_h;
    const float curve_h = avail * 0.20f;
    const int rows = gnd::kAnalogBandCount + 1;                 // SCAN (with the axis numbers), the lanes
    const float rh = (avail - curve_h - 0.8f) / (float)rows;
    const float base_y = cy0 + curve_h;                         // the curve's floor
    auto lane_y = [&](float lane) { return base_y + 0.8f + (lane + 1.0f) * rh + rh * 0.5f; };   // -1: SCAN
    const float fs = std::min(1.7f * uis, rh * 0.62f);
    const float dot = std::min(1.25f * uis, rh * 0.42f);

    // ---- the axis ----
    // Lane names, then the plot: as wide as the longest name needs.
    float name_w = tw("SCAN", fs);
    for (int bnd = 0; bnd < gnd::kAnalogBandCount; bnd++) {
        snprintf(b, sizeof(b), "%c  %s", gnd::kAnalogBands[bnd].letter, gnd::kAnalogBands[bnd].name);
        name_w = std::max(name_w, tw(b, fs));
    }
    const float lx0 = 2.2f, px0 = std::clamp(lx0 + name_w + 1.2f, 10.0f, 32.0f), px1 = 97.8f;
    const float xw = 7.5f, gap = 1.6f;                          // band X's stretch and the break
    auto fx = [&](float mhz) {
        if (mhz <= (float)kXHi) return px0 + std::clamp((mhz - kXLo) / (float)(kXHi - kXLo), 0.0f, 1.0f) * xw;
        return px0 + xw + gap + std::clamp((mhz - kLo) / (float)(kHi - kLo), 0.0f, 1.0f) * (px1 - px0 - xw - gap);
    };
    const float mhz_w = (px1 - px0 - xw - gap) / (float)(kHi - kLo);   // units per MHz on the main stretch


    // ---- the cursor, gliding (along the axis, between the lanes) ----
    if (on_view) glide_to(achan_x_ >= 0.0f ? achan_x_ : fx((float)achan_mhz_), (float)gnd::kAnalogBandCount - 1);
    else glide_to(cur_mhz > 0 ? fx((float)cur_mhz) : (lx0 + px0) * 0.5f, (float)cb);

    header();

    // ---- shapes, all in one batch ----
    // The rule rail: runs of 5 MHz steps that share a verdict, at a 20 MHz width.
    struct Run { float xa, xb; zones::Verdict v; };
    Run runs[64];
    int nrun = 0;
    if (rules) {
        for (int seg = 0; seg < 2; seg++) {
            const int lo = seg ? kLo : kXLo, hi = seg ? kHi : kXHi;
            int f = lo;
            while (f < hi && nrun < 64) {
                const zones::Verdict v = zones::judge(cty, f + 2, 20, lic);
                int e = f + 5;
                for (; e < hi; e += 5) {
                    const zones::Verdict w = zones::judge(cty, e + 2, 20, lic);
                    if (w.state != v.state || w.cap_mw != v.cap_mw || w.amateur != v.amateur) break;
                }
                runs[nrun++] = { fx((float)f) + 0.08f, fx((float)std::min(e, hi)) - 0.08f, v };
                f = e;
            }
        }
        for (int r = 0; r < nrun; r++) {
            const Run& u = runs[r];
            const float* col = u.v.state == zones::kNotAllowed ? kDanger : u.v.state == zones::kIndoor ? kAmber :
                               u.v.state == zones::kLicence ? T.data : T.quiet;
            if (u.v.state == zones::kAllowed)
                px_fill(X(u.xa), Y(rail_y + rail_h * 0.5f), (u.xb - u.xa) * c, 0.14f * c, u.v.amateur ? T.data : T.text, 0.45f);
            else
                px_hatch(X(u.xa), Y(rail_y), (u.xb - u.xa) * c, rail_h * c, col, 0.42f, 0.55f * c, 0.2f * c);
        }
    } else {
        px_frame(X(px0), Y(rail_y), (px1 - px0) * c, rail_h * c, 0.1f * c, T.quiet, 0.6f);
    }

    // The 20 MHz strips: the tuned channel's, and the cursor's.
    const float strip_y0 = cy0, strip_y1 = lane_y((float)gnd::kAnalogBandCount - 1) + rh * 0.5f;
    if (a.freq_mhz > 0) {
        const float x = fx((float)a.freq_mhz), w = 20.0f * (a.freq_mhz <= kXHi ? xw / (kXHi - kXLo) : mhz_w);
        px_fill(X(x - w * 0.5f), Y(strip_y0), w * c, (strip_y1 - strip_y0) * c, T.accent, 0.10f);
    }
    if (cur_mhz > 0) {
        const float w = 20.0f * (cur_mhz <= kXHi ? xw / (kXHi - kXLo) : mhz_w);
        px_fill(X(achan_x_ - w * 0.5f), Y(strip_y0), w * c, (strip_y1 - strip_y0) * c, T.text, 0.07f);
    }

    // The spectrum: each measured channel's level as a ~20 MHz hump, the tuned
    // channel's own while locked; the upper envelope, in thin columns.
    {
        const float col_w = 0.32f;
        for (float x = px0; x < px1; x += col_w) {
            if (x > px0 + xw && x < px0 + xw + gap) continue;
            float mhz;
            if (x <= px0 + xw) mhz = kXLo + (x - px0) / xw * (kXHi - kXLo);
            else mhz = kLo + (x - px0 - xw - gap) / (px1 - px0 - xw - gap) * (kHi - kLo);
            float v = 0.0f;
            if (have_levels)
                for (int i = 0; i < kChans && i < gnd::kAnalogSearchMax; i++) {
                    if (!a.level[i]) continue;
                    const float z = (mhz - (float)chan_mhz(i)) / kHumpMHz;
                    if (z > 3.0f || z < -3.0f) continue;
                    v = std::max(v, (float)a.level[i] * std::exp(-z * z));
                }
            if (a.locked && a.freq_mhz > 0) {
                const float z = (mhz - (float)a.freq_mhz) / kHumpMHz;
                v = std::max(v, (float)a.quality * std::exp(-z * z));
            }
            const float h = std::max(0.08f, v / 100.0f * curve_h);
            px_fill(X(x), Y(base_y - h), col_w * 0.9f * c, h * c, T.data, 0.30f);
            px_fill(X(x), Y(base_y - h), col_w * 0.9f * c, 0.22f * c, T.data, 0.95f);
        }
        px_fill(X(px0), Y(base_y), (px1 - px0) * c, 0.08f * c, T.quiet, 0.5f);
        // the break before the main stretch
        px_fill(X(px0 + xw + gap * 0.35f), Y(cy0), 0.1f * c, (strip_y1 - cy0) * c, T.quiet, 0.35f);
        px_fill(X(px0 + xw + gap * 0.65f), Y(cy0), 0.1f * c, (strip_y1 - cy0) * c, T.quiet, 0.35f);
    }

    // The SCAN row: progress while it runs, and a marker at each picture found.
    {
        const float y = lane_y(-1.0f);
        if (a.search_active && a.search_total > 0)
            px_fill(X(px0), Y(y - rh * 0.12f), (px1 - px0) * c * (float)a.search_done / (float)a.search_total,
                    rh * 0.24f * c, T.data, 0.5f);
        for (int k = 0; k < nf; k++) {
            const float x = fx((float)chan_mhz(found[k]));
            px_fill(X(x - dot * 0.5f), Y(y - dot * 0.5f), dot * c, dot * c, T.accent, 1.0f);
        }
    }

    // The lanes: a hairline each, and a dot at every channel.
    for (int bnd = 0; bnd < gnd::kAnalogBandCount; bnd++) {
        const float y = lane_y((float)bnd);
        px_fill(X(bnd == gnd::kAnalogBandCount - 1 ? px0 : px0 + xw + gap), Y(y - 0.04f),
                ((bnd == gnd::kAnalogBandCount - 1 ? px0 + xw : px1) - (bnd == gnd::kAnalogBandCount - 1 ? px0 : px0 + xw + gap)) * c,
                0.12f * c, T.quiet, bnd == cb ? 0.5f : 0.2f);
        for (int ch = 0; ch < 8; ch++) {
            const int i = bnd * 8 + ch, mhz = gnd::kAnalogBands[bnd].mhz[ch];
            const float x = fx((float)mhz);
            const bool tuned = std::abs(mhz - a.freq_mhz) <= 1;
            const float* col = tuned || a.picture[i] ? T.accent : T.text;
            float al = bnd == cb ? 0.9f : 0.5f;
            if (have_levels && !a.picture[i] && !tuned) al = 0.25f + 0.7f * (float)a.level[i] / 100.0f;
            const float d = tuned ? dot * 1.35f : dot;
            px_fill(X(x - d * 0.5f), Y(y - d * 0.5f), d * c, d * c, col, tuned || a.picture[i] ? 1.0f : al);
        }
    }

    // The cursor: a frame round the dot (or round SCAN's name).
    {
        const float y = lane_y(achan_y_);
        if (cb < 0 && ssel == 0)
            px_frame(X(lx0 - 0.5f), Y(y - rh * 0.5f), (px0 - lx0) * c, rh * c, 0.22f * c, T.text, 1.0f);
        else if (!on_view) {
            const float s = dot * 2.1f;
            px_frame(X(achan_x_ - s * 0.5f), Y(y - s * 0.5f), s * c, s * c, 0.22f * c, T.text, 1.0f);
        }
    }
    px_flush();

    // ---- words ----
    if (rules) {
        for (int r = 0; r < nrun; r++) {
            const Run& u = runs[r];
            if (u.xb - u.xa < 13.0f * uis) continue;
            snprintf(b, sizeof(b), "%s", zones::rule_label(u.v, "  -  ").c_str());
            const float* col = u.v.state == zones::kNotAllowed ? kDanger : u.v.state == zones::kIndoor ? kAmber :
                               u.v.state == zones::kAllowed && u.v.amateur ? T.data :
                               u.v.state == zones::kLicence ? T.data : T.text;
            txt(b, (u.xa + u.xb) * 0.5f, rail_y - 0.1f * uis, 1.2f * uis, col, 1);
        }
    } else {
        if (cty < 0) snprintf(b, sizeof(b), "TIME ZONE NOT SET  -  SYSTEM > TIME ZONE");
        else snprintf(b, sizeof(b), "NO RULES KNOWN FOR %s", zones::country(cty).name);
        txt(b, (px0 + px1) * 0.5f, rail_y + 0.3f * uis, 1.2f * uis, kAmber, 1);
    }
    if (!have_levels && !a.locked)
        txt("NOT MEASURED YET  -  SCAN MEASURES EVERY CHANNEL", (px0 + px1) * 0.5f, cy0 + curve_h * 0.35f, std::min(1.5f * uis, curve_h * 0.4f), T.quiet, 1);
    txt("SCAN", lx0, lane_y(-1.0f) - fs * 0.5f, fs, cb < 0 ? T.text : T.quiet);
    for (int k = 0; k < nf; k++) {
        char nm[8];
        chan_name(found[k], nm, sizeof(nm));
        txt(nm, fx((float)chan_mhz(found[k])) + dot * 0.9f, lane_y(-1.0f) - fs * 0.45f, fs * 0.85f, T.accent);
    }
    for (int bnd = 0; bnd < gnd::kAnalogBandCount; bnd++) {
        snprintf(b, sizeof(b), "%c  %s", gnd::kAnalogBands[bnd].letter, gnd::kAnalogBands[bnd].name);
        txt(b, lx0, lane_y((float)bnd) - fs * 0.5f, fs,
            bnd == cb ? T.text : bnd < gnd::kAnalogCommonBands ? T.text : T.quiet, 0, bnd == cb ? 1.0f : 0.7f);
    }
    if (on_lane) {   // the cursor's channel and frequency, beside its frame, on a pill of its own (it sits on other dots)
        snprintf(b, sizeof(b), "%c%d  %d", gnd::kAnalogBands[cb].letter, cc + 1, cur_mhz);
        const float ps = fs * 1.05f, pw = (px_text_w(b, ps * c) + ps * c) / c, ph = ps * 1.7f;
        const float gapx = dot * 1.05f + 0.35f;
        float pxl = achan_x_ - gapx - pw;               // on the left; on the right where the left has no room
        if (pxl < px0) pxl = achan_x_ + gapx;
        px_pill(b, X(pxl), Y(lane_y(achan_y_) - ph * 0.5f), ps * c, T.text, T.ground, 1.0f, false);
    }
    const float ay = lane_y(-1.0f) - fs * 0.4f;                 // the axis numbers: in the SCAN row
    for (int f = 5400; f <= 5900; f += 100) {
        snprintf(b, sizeof(b), "%d", f);
        txt(b, fx((float)f), ay, fs * 0.8f, T.quiet, 1);
    }
    txt("X 4990-5200", px0 + xw * 0.5f, ay, fs * 0.8f, T.quiet, 1);
    footer(cb >= 0 ? "LEFT / RIGHT  CHANNEL      UP / DOWN  BAND      OK  TUNE      BACK  CLOSE"
           : ssel > 0 ? "LEFT / RIGHT  PICTURES FOUND      DOWN  BANDS      OK  TUNE      BACK  CLOSE"
           : "OK  SCAN      LEFT  ALL / COMMON      RIGHT  PICTURES FOUND      DOWN  BANDS      BACK  CLOSE");
    return moving;
}
