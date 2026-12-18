// The UI simulator's check and sheet (tools/ui_sim.sh): each scene of
// ui/sim_scenes.hpp as both HUD engines drew it - the VRX Pro's (hud_shot,
// GLES) and the AR9311s' (kestrel-ui-shot, LVGL) - at 1080p and 720p, and
// every place they differ.
//
//   ui_sim_sheet DIR EXCEPTIONS [--check]
//
// reads DIR/{vrxpro,ar9311}/{1080,720}/sim_<scene>.pam, writes DIR/index.html
// and its pictures in DIR/png/, and prints each difference. With --check it
// exits 1 if any difference is not excused by EXCEPTIONS
// (tools/ui_sim_exceptions.txt, its format there).
//
// A difference: both pictures over a mid grey, as over video (the VRX Pro's
// as its live screen shows it, its alpha-0 pixels gone), a pixel of one with
// nothing within kShift pixels of the other's within kTol of it, both
// lightly blurred first (blur3: stroke weight is the text renderers') - so
// anti-aliasing and a glyph a pixel over are not differences, a word moved
// by three pixels is. Differing pixels near each other are one region; a
// region of fewer than kMinPixels is let go (single stray pixels of edge
// rounding). Also a difference: VRX Pro pixels of alpha 0 carrying colour
// (an additive glow), which its screen recording shows and its live screen
// over video drops; and a picture missing on either side.
//
// The VRX Pro's frames are premultiplied (what GLES hands the display); the
// AR9311's straight alpha (LVGL's ARGB8888). Both shown over black, as each
// screen recording shows them.
#include <cairo.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fnmatch.h>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "ui/sim_scenes.hpp"

namespace {

constexpr int kShift = 2;        // px either way a pixel may have moved
constexpr int kTol = 40;         // 0..255, its worst channel
constexpr int kMinPixels = 12;   // a region smaller is let go
constexpr int kCell = 8;         // regions: differing pixels within a cell or two of each other
constexpr int kGrey = 90;        // the "video" behind both when compared

struct Image {
    int w = 0, h = 0;
    std::vector<uint8_t> px;   // RGBA
    bool ok() const { return w > 0; }
};

Image read_pam(const std::string& path) {
    Image im;
    std::ifstream f(path, std::ios::binary);
    if (!f) return im;
    std::string line;
    int w = 0, h = 0, depth = 0;
    while (std::getline(f, line)) {
        if (line == "ENDHDR") break;
        std::istringstream ss(line);
        std::string key;
        ss >> key;
        if (key == "WIDTH") ss >> w;
        else if (key == "HEIGHT") ss >> h;
        else if (key == "DEPTH") ss >> depth;
    }
    if (w <= 0 || h <= 0 || depth != 4) return im;
    im.px.resize((size_t)w * h * 4);
    f.read((char*)im.px.data(), (std::streamsize)im.px.size());
    if (!f) return Image{};
    im.w = w; im.h = h;
    return im;
}

void over(const Image& im, bool premult, int bg, bool drop_zero_alpha, std::vector<uint8_t>& rgb) {
    rgb.resize((size_t)im.w * im.h * 3);
    for (size_t i = 0, n = (size_t)im.w * im.h; i < n; i++) {
        const uint8_t* p = &im.px[i * 4];
        const int a = p[3];
        for (int c = 0; c < 3; c++) {
            int v;
            if (drop_zero_alpha && a == 0) v = bg;
            else if (premult) v = p[c] + bg * (255 - a) / 255;
            else v = (p[c] * a + bg * (255 - a)) / 255;
            rgb[i * 3 + c] = (uint8_t)(v > 255 ? 255 : v);
        }
    }
}

void write_png(const std::string& path, int w, int h, const std::vector<uint8_t>& rgb) {
    const int stride = cairo_format_stride_for_width(CAIRO_FORMAT_RGB24, w);
    std::vector<uint8_t> buf((size_t)stride * h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const uint8_t* p = &rgb[((size_t)y * w + x) * 3];
            uint8_t* q = &buf[(size_t)y * stride + x * 4];
            q[0] = p[2]; q[1] = p[1]; q[2] = p[0]; q[3] = 255;
        }
    cairo_surface_t* s = cairo_image_surface_create_for_data(buf.data(), CAIRO_FORMAT_RGB24, w, h, stride);
    cairo_surface_write_to_png(s, path.c_str());
    cairo_surface_destroy(s);
}

// A crop, scaled by k (nearest), with a margin.
void write_crop(const std::string& path, int w, int h, const std::vector<uint8_t>& rgb,
                int x0, int y0, int x1, int y1, int k) {
    x0 = std::max(0, x0); y0 = std::max(0, y0); x1 = std::min(w, x1); y1 = std::min(h, y1);
    const int cw = x1 - x0, ch = y1 - y0;
    if (cw <= 0 || ch <= 0) return;
    std::vector<uint8_t> out((size_t)cw * k * ch * k * 3);
    for (int y = 0; y < ch * k; y++)
        for (int x = 0; x < cw * k; x++)
            memcpy(&out[((size_t)y * cw * k + x) * 3], &rgb[((size_t)(y0 + y / k) * w + x0 + x / k) * 3], 3);
    write_png(path, cw * k, ch * k, out);
}

struct Rect { float x0, y0, x1, y1; };   // fractions of the screen

struct Exception {
    std::string scenes, res;   // globs
    Rect r;
    bool all = false;
    std::string reason;
    int line = 0;
    mutable int used = 0;
};

std::vector<Exception> read_exceptions(const std::string& path, bool& ok) {
    std::vector<Exception> v;
    ok = true;
    std::ifstream f(path);
    if (!f) { fprintf(stderr, "no exceptions file %s\n", path.c_str()); return v; }
    std::string line;
    int n = 0;
    while (std::getline(f, line)) {
        n++;
        const size_t hash = line.find_first_not_of(" \t");
        if (hash == std::string::npos || line[hash] == '#') continue;
        std::istringstream ss(line);
        Exception e;
        std::string where;
        ss >> e.scenes >> e.res >> where;
        std::getline(ss, e.reason);
        e.reason.erase(0, e.reason.find_first_not_of(" \t"));
        e.line = n;
        if (where == "all") e.all = true;
        else if (sscanf(where.c_str(), "%f,%f,%f,%f", &e.r.x0, &e.r.y0, &e.r.x1, &e.r.y1) != 4) {
            fprintf(stderr, "%s:%d: the region is x0,y0,x1,y1 (fractions of the screen) or all\n", path.c_str(), n);
            ok = false;
            continue;
        }
        if (e.reason.size() < 10) {
            fprintf(stderr, "%s:%d: an exception needs its reason\n", path.c_str(), n);
            ok = false;
            continue;
        }
        v.push_back(e);
    }
    return v;
}

struct Region {
    int x0, y0, x1, y1;   // px, x1/y1 past the end
    long pixels = 0;
    bool vrx_more = true;   // the VRX Pro's picture the brighter there
    const Exception* why = nullptr;
    std::string crop_vrx, crop_ar;
};

struct Result {
    bool have_vrx = false, have_ar = false, size_mismatch = false;
    int w = 0, h = 0;
    long zero_alpha = 0;
    const Exception* zero_alpha_why = nullptr;
    const Exception* missing_why = nullptr;
    std::vector<Region> regions;
    std::string vrx_png, ar_png, za_png;
    int unexcused() const {
        int n = 0;
        for (const auto& r : regions) n += !r.why;
        if (zero_alpha && !zero_alpha_why) n++;
        if ((!have_vrx || !have_ar || size_mismatch) && !missing_why) n++;
        return n;
    }
};

const Exception* excuse(const std::vector<Exception>& ex, const std::string& scene, const std::string& res,
                        const Rect* r, const char* kind) {
    for (const auto& e : ex) {
        if (fnmatch(e.scenes.c_str(), scene.c_str(), 0) != 0) continue;
        if (fnmatch(e.res.c_str(), res.c_str(), 0) != 0) continue;
        if (kind) {   // alpha-0, missing: only an exception naming it
            if (e.reason.find(kind) == std::string::npos) continue;
        } else if (!e.all) {
            if (r->x0 < e.r.x0 - 0.002f || r->y0 < e.r.y0 - 0.002f || r->x1 > e.r.x1 + 0.002f || r->y1 > e.r.y1 + 0.002f)
                continue;
        }
        __atomic_fetch_add(&e.used, 1, __ATOMIC_RELAXED);
        return &e;
    }
    return nullptr;
}

// A 3x3 box blur: the two engines' text renderers weigh a stroke
// differently (the VRX Pro's a cairo texture scaled by the GPU, the AR9311's
// a font baked at its size), the same glyph a pixel wider on one; blurred,
// the stroke is the same, a glyph that is not there or moved is not.
void blur3(std::vector<uint8_t>& rgb, int w, int h) {
    std::vector<uint8_t> src = rgb;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            for (int c = 0; c < 3; c++) {
                int sum = 0, n = 0;
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++) {
                        const int xx = x + dx, yy = y + dy;
                        if (xx < 0 || yy < 0 || xx >= w || yy >= h) continue;
                        sum += src[((size_t)yy * w + xx) * 3 + c];
                        n++;
                    }
                rgb[((size_t)y * w + x) * 3 + c] = (uint8_t)(sum / n);
            }
}

// Where a, b differ: each pixel of each with nothing near it in the other.
void diff_mask(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, int w, int h, std::vector<uint8_t>& m,
               std::vector<uint8_t>& vrx_more) {
    m.assign((size_t)w * h, 0);
    vrx_more.assign((size_t)w * h, 0);
    auto far = [&](const std::vector<uint8_t>& p, const std::vector<uint8_t>& q, int x, int y) {
        const uint8_t* pv = &p[((size_t)y * w + x) * 3];
        for (int dy = -kShift; dy <= kShift; dy++) {
            const int yy = y + dy;
            if (yy < 0 || yy >= h) continue;
            for (int dx = -kShift; dx <= kShift; dx++) {
                const int xx = x + dx;
                if (xx < 0 || xx >= w) continue;
                const uint8_t* qv = &q[((size_t)yy * w + xx) * 3];
                if (std::abs(pv[0] - qv[0]) <= kTol && std::abs(pv[1] - qv[1]) <= kTol && std::abs(pv[2] - qv[2]) <= kTol)
                    return false;
            }
        }
        return true;
    };
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const size_t i = (size_t)y * w + x;
            const uint8_t* pa = &a[i * 3];
            const uint8_t* pb = &b[i * 3];
            if (std::abs(pa[0] - pb[0]) <= kTol && std::abs(pa[1] - pb[1]) <= kTol && std::abs(pa[2] - pb[2]) <= kTol)
                continue;
            if (far(a, b, x, y) || far(b, a, x, y)) {
                m[i] = 1;
                vrx_more[i] = (pa[0] + pa[1] + pa[2]) >= (pb[0] + pb[1] + pb[2]);
            }
        }
}

std::vector<Region> regions_of(const std::vector<uint8_t>& m, const std::vector<uint8_t>& vm, int w, int h) {
    const int cw = (w + kCell - 1) / kCell, ch = (h + kCell - 1) / kCell;
    std::vector<int> cnt((size_t)cw * ch, 0), more((size_t)cw * ch, 0);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (m[(size_t)y * w + x]) {
                cnt[(size_t)(y / kCell) * cw + x / kCell]++;
                more[(size_t)(y / kCell) * cw + x / kCell] += vm[(size_t)y * w + x] ? 1 : -1;
            }
    // Cells joined to any lit cell within two cells: one region.
    std::vector<int> label((size_t)cw * ch, -1);
    std::vector<Region> out;
    std::vector<int> stack;
    for (int c0 = 0; c0 < cw * ch; c0++) {
        if (!cnt[c0] || label[c0] >= 0) continue;
        Region r{w, h, 0, 0};
        long bal = 0;
        stack.assign(1, c0);
        label[c0] = (int)out.size();
        while (!stack.empty()) {
            const int c = stack.back();
            stack.pop_back();
            const int cx = c % cw, cy = c / cw;
            r.x0 = std::min(r.x0, cx * kCell); r.y0 = std::min(r.y0, cy * kCell);
            r.x1 = std::max(r.x1, std::min(w, (cx + 1) * kCell)); r.y1 = std::max(r.y1, std::min(h, (cy + 1) * kCell));
            r.pixels += cnt[c];
            bal += more[c];
            for (int dy = -2; dy <= 2; dy++)
                for (int dx = -2; dx <= 2; dx++) {
                    const int nx = cx + dx, ny = cy + dy;
                    if (nx < 0 || ny < 0 || nx >= cw || ny >= ch) continue;
                    const int n = ny * cw + nx;
                    if (cnt[n] && label[n] < 0) { label[n] = (int)out.size(); stack.push_back(n); }
                }
        }
        r.vrx_more = bal >= 0;
        if (r.pixels >= kMinPixels) out.push_back(r);
        else out.push_back(Region{0, 0, 0, 0, 0});   // keeps the labels' numbering; dropped below
    }
    out.erase(std::remove_if(out.begin(), out.end(), [](const Region& r) { return r.pixels == 0; }), out.end());
    std::sort(out.begin(), out.end(), [](const Region& a, const Region& b) { return a.pixels > b.pixels; });
    return out;
}

// A picture with its regions boxed: red not excused, amber excused.
void boxed(std::vector<uint8_t>& rgb, int w, int h, const std::vector<Region>& rs) {
    for (const auto& r : rs) {
        const uint8_t col[3] = {uint8_t(r.why ? 255 : 255), uint8_t(r.why ? 190 : 40), uint8_t(r.why ? 0 : 40)};
        const int pad = 3, t = std::max(2, w / 640);
        const int x0 = std::max(0, r.x0 - pad), y0 = std::max(0, r.y0 - pad);
        const int x1 = std::min(w - 1, r.x1 + pad), y1 = std::min(h - 1, r.y1 + pad);
        for (int y = y0; y <= y1; y++)
            for (int x = x0; x <= x1; x++) {
                if (x - x0 >= t && x1 - x >= t && y - y0 >= t && y1 - y >= t) continue;
                memcpy(&rgb[((size_t)y * w + x) * 3], col, 3);
            }
    }
}

std::string html_escape(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c == '<') o += "&lt;";
        else if (c == '>') o += "&gt;";
        else if (c == '&') o += "&amp;";
        else if (c == '"') o += "&quot;";
        else o += c;
    }
    return o;
}

Result compare(const std::string& dir, const std::string& res, const std::string& name,
               const std::vector<Exception>& ex) {
    Result r;
    const Image vrx = read_pam(dir + "/vrxpro/" + res + "/sim_" + name + ".pam");
    const Image ar = read_pam(dir + "/ar9311/" + res + "/sim_" + name + ".pam");
    r.have_vrx = vrx.ok();
    r.have_ar = ar.ok();
    const std::string stem = "png/" + res + "_" + name;
    if (!r.have_vrx || !r.have_ar || vrx.w != ar.w || vrx.h != ar.h) {
        r.size_mismatch = r.have_vrx && r.have_ar;
        r.missing_why = excuse(ex, name, res, nullptr, "missing");
        std::vector<uint8_t> rgb;
        if (r.have_vrx) { over(vrx, true, 0, false, rgb); r.vrx_png = stem + "_vrxpro.png"; write_png(dir + "/" + r.vrx_png, vrx.w, vrx.h, rgb); }
        if (r.have_ar) { over(ar, false, 0, false, rgb); r.ar_png = stem + "_ar9311.png"; write_png(dir + "/" + r.ar_png, ar.w, ar.h, rgb); }
        return r;
    }
    const int w = vrx.w, h = vrx.h;
    r.w = w; r.h = h;
    std::vector<uint8_t> a, b, m, vm;
    over(vrx, true, kGrey, true, a);
    over(ar, false, kGrey, false, b);
    blur3(a, w, h);
    blur3(b, w, h);
    diff_mask(a, b, w, h, m, vm);
    r.regions = regions_of(m, vm, w, h);
    for (auto& g : r.regions) {
        const Rect fr{(float)g.x0 / w, (float)g.y0 / h, (float)g.x1 / w, (float)g.y1 / h};
        g.why = excuse(ex, name, res, &fr, nullptr);
    }
    // Alpha 0 with colour on the VRX Pro.
    std::vector<uint8_t> shown_vrx, shown_ar;
    over(vrx, true, 0, false, shown_vrx);
    over(ar, false, 0, false, shown_ar);
    std::vector<uint8_t> za(shown_vrx.size());
    for (size_t i = 0, n = (size_t)w * h; i < n; i++) {
        const uint8_t* p = &vrx.px[i * 4];
        const bool hit = p[3] == 0 && (p[0] > 8 || p[1] > 8 || p[2] > 8);
        if (hit) r.zero_alpha++;
        for (int c = 0; c < 3; c++) za[i * 3 + c] = hit ? (c == 1 ? 0 : 255) : shown_vrx[i * 3 + c] / 3;
    }
    if (r.zero_alpha) {
        r.zero_alpha_why = excuse(ex, name, res, nullptr, "alpha 0");
        r.za_png = stem + "_zero_alpha.png";
        write_png(dir + "/" + r.za_png, w, h, za);
    }
    // Crops of each region, both sides, before the boxes go on.
    int k = 0;
    for (auto& g : r.regions) {
        if (k >= 12) break;   // the largest twelve
        const int pad = 24, zoom = (g.x1 - g.x0) < 300 ? 2 : 1;
        char nm[64];
        snprintf(nm, sizeof(nm), "_r%02d", k++);
        g.crop_vrx = stem + nm + "_vrxpro.png";
        g.crop_ar = stem + nm + "_ar9311.png";
        write_crop(dir + "/" + g.crop_vrx, w, h, shown_vrx, g.x0 - pad, g.y0 - pad, g.x1 + pad, g.y1 + pad, zoom);
        write_crop(dir + "/" + g.crop_ar, w, h, shown_ar, g.x0 - pad, g.y0 - pad, g.x1 + pad, g.y1 + pad, zoom);
    }
    boxed(shown_vrx, w, h, r.regions);
    boxed(shown_ar, w, h, r.regions);
    r.vrx_png = stem + "_vrxpro.png";
    r.ar_png = stem + "_ar9311.png";
    write_png(dir + "/" + r.vrx_png, w, h, shown_vrx);
    write_png(dir + "/" + r.ar_png, w, h, shown_ar);
    return r;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3 || argc > 4 || (argc == 4 && strcmp(argv[3], "--check"))) {
        fprintf(stderr, "usage: %s DIR EXCEPTIONS [--check]\n", argv[0]);
        return 2;
    }
    const std::string dir = argv[1];
    const bool check = argc == 4;
    bool ex_ok = true;
    const std::vector<Exception> ex = read_exceptions(argv[2], ex_ok);
    const char* res_list[] = {"1080", "720"};
    const auto& scenes = kestrel_ui::sim::pictures();
    const size_t n = scenes.size();
    std::vector<Result> results(n * 2);
    {
        std::atomic<size_t> next{0};
        const unsigned nt = std::max(1u, std::thread::hardware_concurrency());
        std::vector<std::thread> ts;
        for (unsigned t = 0; t < nt; t++)
            ts.emplace_back([&] {
                for (size_t i; (i = next++) < n * 2;)
                    results[i] = compare(dir, res_list[i % 2], scenes[i / 2].name.c_str(), ex);
            });
        for (auto& t : ts) t.join();
    }
    std::ostringstream body, summary;
    int bad_scenes = 0, unexcused_total = 0, excused_total = 0;
    for (size_t s = 0; s < n; s++) {
        const auto& sc = scenes[s];
        const Result* rr = &results[s * 2];
        const int un = rr[0].unexcused() + rr[1].unexcused();
        int exd = 0;
        for (int k = 0; k < 2; k++)
            for (const auto& g : rr[k].regions) exd += g.why != nullptr;
        unexcused_total += un;
        excused_total += exd;
        if (un) bad_scenes++;
        const char* cls = un ? "bad" : exd ? "excused" : "good";
        for (int k = 0; k < 2; k++) {
            const Result& r = rr[k];
            for (const auto& g : r.regions)
                if (!g.why || !check)
                    printf("%s %-28s %4sp  %4d,%4d %4dx%-4d %6ld px  %s%s\n", g.why ? "excused " : "DIFFERS ", sc.name.c_str(),
                           res_list[k], g.x0, g.y0, g.x1 - g.x0, g.y1 - g.y0, g.pixels,
                           g.vrx_more ? "more on the VRX Pro" : "more on the AR9311",
                           g.why ? (" - " + g.why->reason).c_str() : "");
            if (r.zero_alpha && !r.zero_alpha_why)
                printf("DIFFERS  %-28s %4sp  %ld VRX Pro pixels of alpha 0 with colour\n", sc.name.c_str(), res_list[k], r.zero_alpha);
            if ((!r.have_vrx || !r.have_ar || r.size_mismatch) && !r.missing_why)
                printf("DIFFERS  %-28s %4sp  picture missing or of another size\n", sc.name.c_str(), res_list[k]);
        }
        summary << "<tr class='" << cls << "'><td><a href='#" << sc.name << "'>" << sc.name << "</a></td><td>"
                << html_escape(sc.title) << "</td><td>" << un << "</td><td>" << exd << "</td></tr>\n";
        body << "<section id='" << sc.name << "' class='" << cls << "'>\n<h2>" << html_escape(sc.title)
             << " <small>sim_" << sc.name << "</small></h2>\n";
        for (int k = 0; k < 2; k++) {
            const Result& r = rr[k];
            body << "<h3>" << res_list[k] << "p</h3>\n";
            if (!r.have_vrx || !r.have_ar) body << "<p class='why'>a picture is missing</p>";
            if (r.size_mismatch) body << "<p class='why'>the pictures are of different sizes</p>";
            body << "<div class='pair'>";
            auto img = [&](const std::string& src, const char* label) {
                body << "<figure><figcaption>" << label << "</figcaption>";
                if (src.empty()) body << "<div class='missing'>missing</div>";
                else body << "<a href='" << src << "'><img loading='lazy' src='" << src << "'></a>";
                body << "</figure>";
            };
            img(r.vrx_png, "VRX Pro (GLES, hud_shot on llvmpipe)");
            img(r.ar_png, "AR9311 (LVGL, kestrel-ui-shot)");
            body << "</div>\n";
            if (r.zero_alpha) {
                body << "<p class='" << (r.zero_alpha_why ? "exc" : "why") << "'>" << r.zero_alpha
                     << " VRX Pro pixels of alpha 0 carry colour: on its screen recording, gone on its live screen"
                     << (r.zero_alpha_why ? " - excused: " + html_escape(r.zero_alpha_why->reason) : std::string())
                     << " <a href='" << r.za_png << "'>where (magenta)</a></p>\n";
            }
            if (!r.regions.empty()) {
                body << "<table class='regions'><tr><th>#</th><th>where (px)</th><th>pixels</th><th>VRX Pro</th>"
                        "<th>AR9311</th><th>excused?</th></tr>\n";
                int k2 = 0;
                for (const auto& g : r.regions) {
                    body << "<tr class='" << (g.why ? "exc" : "why") << "'><td>" << k2++ << "</td><td>" << g.x0 << ","
                         << g.y0 << " " << (g.x1 - g.x0) << "x" << (g.y1 - g.y0) << "</td><td>" << g.pixels
                         << (g.vrx_more ? "<br>more on VRX Pro" : "<br>more on AR9311") << "</td>";
                    if (!g.crop_vrx.empty())
                        body << "<td><img class='crop' src='" << g.crop_vrx << "'></td><td><img class='crop' src='"
                             << g.crop_ar << "'></td>";
                    else
                        body << "<td colspan=2>(smaller regions: see the boxes above)</td>";
                    body << "<td>" << (g.why ? html_escape(g.why->reason) + " <small>(line " +
                                                   std::to_string(g.why->line) + ")</small>"
                                             : std::string("<b>no</b>"))
                         << "</td></tr>\n";
                }
                body << "</table>\n";
            }
        }
        body << "</section>\n";
    }
    std::string stale;
    for (const auto& e : ex)
        if (!e.used) {
            stale += "<li>line " + std::to_string(e.line) + ": " + html_escape(e.scenes + " " + e.res + " - " + e.reason) + "</li>";
            printf("unused exception, line %d: %s %s - %s\n", e.line, e.scenes.c_str(), e.res.c_str(), e.reason.c_str());
        }
    std::ofstream out(dir + "/index.html");
    out << "<!DOCTYPE html><html><head><meta charset='utf-8'><title>UI parity: VRX Pro vs AR9311</title>\n"
           "<style>\n"
           "body{background:#111;color:#ddd;font:14px/1.4 system-ui,sans-serif;margin:24px}\n"
           "h1{font-size:20px}h2{font-size:16px;margin:0 0 6px}h2 small{color:#888;font-weight:normal}\n"
           "h3{margin:10px 0 4px;font-size:13px;color:#aaa}\n"
           "section{border-left:4px solid #3a3;padding:8px 12px;margin:18px 0;background:#181818}\n"
           "section.bad{border-color:#e44}section.excused{border-color:#db3}\n"
           ".why{color:#f77}.exc{color:#db3}\n"
           ".pair{display:grid;grid-template-columns:1fr 1fr;gap:12px}\n"
           "figure{margin:0}figcaption{font-size:12px;color:#999}\n"
           "img{width:100%;display:block;border:1px solid #333}img.crop{width:auto;max-width:520px}\n"
           ".missing{padding:40px;text-align:center;border:1px dashed #a44;color:#a44}\n"
           "table{border-collapse:collapse;font-size:13px;margin-top:6px}td,th{padding:3px 8px;border-bottom:1px solid #2a2a2a;text-align:left;vertical-align:top}\n"
           "tr.bad td:first-child a{color:#f77}tr.excused td:first-child a{color:#db3}tr.good td:first-child a{color:#7c7}\n"
           "a{color:#8bf}label{margin-right:16px}\n"
           "body.only-bad section:not(.bad),body.only-bad #summary tr.good,body.only-bad #summary tr.excused{display:none}\n"
           "</style></head><body>\n"
           "<h1>UI parity: the VRX Pro's HUD (GLES) and the AR9311s' (LVGL), the same "
        << n << " scenes</h1>\n<p><b>" << unexcused_total << "</b> differences not excused, in " << bad_scenes
        << " scenes; " << excused_total
        << " excused (tools/ui_sim_exceptions.txt). Boxes on the pictures: <span class='why'>red, not excused</span>, "
           "<span class='exc'>amber, excused</span>. A difference is a pixel with nothing within "
        << kShift << " px of the other picture within " << kTol
        << "/255 of it, both over a mid grey; regions under " << kMinPixels
        << " pixels are let go. The VRX Pro's pictures are Mesa llvmpipe's, close to its Mali's but not "
           "pixel-identical, and what its screen recording shows, not its live panel (alpha-0 pixels flagged on their "
           "own).</p>\n";
    if (!stale.empty()) out << "<p class='exc'>Exceptions that excused nothing (stale?):</p><ul>" << stale << "</ul>\n";
    out << "<p><label><input type='checkbox' onchange=\"document.body.classList.toggle('only-bad',this.checked)\"> "
           "only scenes with differences not excused</label></p>\n"
           "<table id='summary'><tr><th>scene</th><th>what</th><th>not excused</th><th>excused</th></tr>\n"
        << summary.str() << "</table>\n" << body.str() << "</body></html>\n";
    printf("%d differences not excused in %d of %zu scenes, %d excused: %s/index.html\n", unexcused_total, bad_scenes, n,
           excused_total, dir.c_str());
    if (!ex_ok) return 2;
    return check && unexcused_total ? 1 : 0;
}
