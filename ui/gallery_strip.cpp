#include "ui/gallery_strip.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>

namespace kestrel_ui::gallery {

float follow(float v, float target, float dt, float tau) {
    v += (target - v) * (1.0f - std::exp(-dt / tau));
    return std::fabs(target - v) < 0.002f ? target : v;
}

Rect lerp(const Rect& a, const Rect& b, float t) {
    return { a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
             a.w + (b.w - a.w) * t, a.h + (b.h - a.h) * t };
}

float frame_dt(uint64_t now_us, uint64_t last_us) {
    if (!last_us) return 1.0f / 60.0f;
    const float dt = now_us > last_us ? (float)(now_us - last_us) / 1e6f : 0.0f;
    return std::min(dt, 1.0f / 30.0f);
}

void strip_geometry(int w, int h, float& tile_w, float& tile_h, float& pitch, float& centre_y) {
    tile_w = 0.60f * (float)w;
    tile_h = tile_w * (float)h / (float)w;
    pitch = 0.66f * (float)w;
    centre_y = 0.42f * (float)h;
}

Rect tile_rect(const Place& p, int i, bool live, int w, int h, const Rect& full) {
    float tw, th, pitch, cy;
    strip_geometry(w, h, tw, th, pitch, cy);
    const float shift = (p.gap > 0 && i >= p.gap_from) ? p.gap : 0.0f;
    Rect r{ (float)w * 0.5f + ((float)i - p.scroll + shift) * pitch, cy, tw, th };
    if (live) r = lerp(full, r, p.k);
    if (i == p.sel && p.play_t > 0)
        r = lerp(r, Rect{ (float)w * 0.5f, (float)h * 0.5f, (float)w, (float)h }, p.play_t);
    return r;
}

float tile_alpha(float scroll, int i) {
    return 1.0f - 0.45f * std::min(1.0f, std::fabs((float)i - scroll));
}

// "YYYY-MM-DD  HH:MM:SS" from the time in a recording's name. One made with
// no clock (a time before 2024 and "_nNNNNNN" in the name, see
// dvr_lib::next_number) shows its number instead: that time is only since a
// boot.
std::string stamp_label(const std::string& name) {
    for (size_t i = 0; i + 15 <= name.size(); i++) {
        bool ok = name[i + 8] == '_';
        for (size_t k = 0; ok && k < 15; k++)
            if (k != 8 && !isdigit((unsigned char)name[i + k])) ok = false;
        if (!ok) continue;
        const size_t at = name.rfind("_n");
        if (name.compare(i, 4, "2024") < 0 && at != std::string::npos && at >= i + 15) {
            size_t e = at + 2;
            while (e < name.size() && isdigit((unsigned char)name[e]) && e - at < 14) ++e;
            if (e > at + 2 && e < name.size() && name[e] == '.')
                return "RECORDING " + std::to_string(std::stoll(name.substr(at + 2, e - at - 2)));
        }
        const char* p = name.c_str() + i;
        char b[40];
        snprintf(b, sizeof(b), "%.4s-%.2s-%.2s  %.2s:%.2s:%.2s", p, p + 4, p + 6, p + 9, p + 11, p + 13);
        return b;
    }
    return "";
}

std::string duration_label(double seconds) {
    const long t = seconds < 0 ? 0 : (long)(seconds + 0.5);
    char b[24];
    if (t >= 3600) snprintf(b, sizeof(b), "%ld:%02ld:%02ld", t / 3600, (t / 60) % 60, t % 60);
    else           snprintf(b, sizeof(b), "%ld:%02ld", t / 60, t % 60);
    return b;
}

std::string size_label(uint64_t bytes) {
    char b[32];
    snprintf(b, sizeof(b), "%.0f MB", (double)bytes / 1048576.0);
    return b;
}

} // namespace kestrel_ui::gallery
