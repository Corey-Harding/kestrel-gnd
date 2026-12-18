#pragma once

#include <cstdint>
#include <string>

// The gallery's strip, as both receivers show it: Back on the live picture
// puts it on a strip of the card's recordings, oldest on the left, the newest
// next to the live tile, and right of that the STATS tile. Where each tile
// sits, how the motion eases and the words on a tile, with no drawing: the
// VRX Pro's Gallery (hud/gallery.cpp, drawn on GLES) and the AR9311s'
// Controller (drawn on LVGL) both take them from here.
namespace kestrel_ui::gallery {

struct Rect { float x, y, w, h; };   // centre-based pixels

// How the motion settles: each value closes the gap to its target by
// 1 - e^(-dt/tau) a frame, so it is quick to start and eases in, whatever the
// frame rate.
constexpr float kTauZoom   = 0.09f;   // the live picture shrinking into / filling from its tile
constexpr float kTauScroll = 0.07f;   // the strip following the selection
constexpr float kTauPlay   = 0.10f;   // a recording growing to the full screen
constexpr float kTauDialog = 0.05f;   // a question fading in
constexpr float kTauGap    = 0.07f;   // the strip closing up after a deletion

float follow(float v, float target, float dt, float tau);
Rect lerp(const Rect& a, const Rect& b, float t);
// Seconds since `last_us` (0: none yet, a 60 Hz frame), at most a 30 Hz
// frame: a stall is not a leap.
float frame_dt(uint64_t now_us, uint64_t last_us);

// Tiles are 60% of the screen's width, so the picture only shrinks to a
// little over half its size, and 66% apart: the neighbours either side of
// the selected one show 14% of the screen's width at its edges, which says
// there is more to scroll to.
void strip_geometry(int w, int h, float& tile_w, float& tile_h, float& pitch, float& centre_y);

// The strip at one instant, as tile_rect needs it.
struct Place {
    float scroll = 0;     // the strip's position, in tiles (follows the selection)
    float k = 0;          // 0: the live picture fills the screen, 1: the strip
    float play_t = 0;     // 0: the strip, 1: the selected tile fills the screen
    float gap = 0;        // tiles from gap_from on are this many places to the right,
    int   gap_from = 0;   //   closing up after a deletion
    int   sel = 0;
};
// Tile `i` for a screen of w x h. `live`: it is the live picture's, which
// fills `full` (normally the whole screen) as k goes to 0.
Rect tile_rect(const Place& p, int i, bool live, int w, int h, const Rect& full);
// Its fade on the strip: the selected one whole, its neighbours dimmer.
float tile_alpha(float scroll, int i);

// "2026-10-03  16:40:12" from a name like fpvOS_20261003_164012.mp4;
// "RECORDING 12" from fpvOS_19700101_000312_n000012.mp4, made with no clock;
// "" when the name carries no time.
std::string stamp_label(const std::string& name);
// "1:07", "12:34", "1:02:03".
std::string duration_label(double seconds);
// "41 MB".
std::string size_label(uint64_t bytes);

} // namespace kestrel_ui::gallery
