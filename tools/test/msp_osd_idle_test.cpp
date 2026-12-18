// Host test of MspOsd::set_idle: the idle screen clears Betaflight's canvas,
// nothing is drawn while it is up, and the canvas comes back with the picture
// as the flight controller redraws it - never with the last flight's
// characters.
//   g++ -std=c++17 -I. -o msp_osd_idle_test tools/test/msp_osd_idle_test.cpp msp/msp_osd.cpp msp/msp_telem.cpp motion/imu_stream.cpp motion/tricks.cpp -lpthread && ./msp_osd_idle_test
#include <cstdio>
#include <string>
#include <vector>
#include "msp/msp_osd.hpp"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

// What draw_region draws, every row joined into one string.
static std::string drawn(MspOsd& o) {
    std::string out;
    o.set_cell_size(1.0f, 1.0f);
    o.draw_region(0, 0, MspOsd::grid_h(), MspOsd::grid_w(), 0.0f, 0.0f,
                  [&](float, float, const std::vector<uint16_t>& span) {
                      for (uint16_t g : span) out += g < 128 ? (char)g : '#';
                  });
    return out;
}

// The stock DisplayPort, one subcommand a frame (function 182).
static void dp(MspOsd& o, std::vector<uint8_t> p) { o.handle_msp_frame(182, p.data(), p.size()); }
static void write(MspOsd& o, int r, int c, const std::string& s, uint8_t attr = 0) {
    std::vector<uint8_t> p = {3, (uint8_t)r, (uint8_t)c, attr};
    p.insert(p.end(), s.begin(), s.end());
    dp(o, p);
}
// The air unit's batched screen: one record, the whole screen.
static void batched(MspOsd& o, int r, int c, const std::string& s) {
    std::vector<uint8_t> p = {0x35, 0, 0, (uint8_t)(4 + s.size()), (uint8_t)r, (uint8_t)c, 0};
    p.insert(p.end(), s.begin(), s.end());
    dp(o, p);
}

int main() {
    MspOsd o;

    // A flight's screen, and an MSP_ANALOG reading (16.8 V) beside it.
    const uint8_t analog[] = {168, 0, 0, 0, 2, 0xd2, 0x04, 0x90, 0x06};
    o.handle_msp_frame(110, analog, sizeof analog);
    batched(o, 8, 2, "DISARMED");
    CHECK(drawn(o) == "DISARMED");
    CHECK(!o.idle());

    // The idle screen: the canvas is gone, and the version says so (the LVGL
    // engine rebuilds its copy on a new one).
    uint32_t v = o.content_version();
    o.set_idle(true);
    CHECK(o.idle());
    CHECK(drawn(o).empty());
    CHECK(o.content_version() != v);
    // Called every frame: no change, no new version.
    v = o.content_version();
    o.set_idle(true);
    CHECK(o.content_version() == v);
    // The readings stay: the canopy holds the last ones in IDLE.
    BfTelem t = o.get_telem();
    CHECK(t.have_pack_v && t.pack_v > 16.7f && t.pack_v < 16.9f);

    // The picture back before the flight controller has redrawn: nothing
    // stale comes back with it, and the version moves again.
    v = o.content_version();
    o.set_idle(false);
    CHECK(!o.idle());
    CHECK(drawn(o).empty());
    CHECK(o.content_version() != v);
    // Then its next screen is drawn.
    batched(o, 8, 2, "ARMED");
    CHECK(drawn(o) == "ARMED");

    // The stock DisplayPort: characters written but not yet committed when
    // the idle screen came up are not committed by a DRAW after it (no CLEAR
    // in between) - both buffers were cleared.
    dp(o, {2});
    write(o, 1, 1, "OLD");
    dp(o, {4});
    write(o, 2, 1, "PENDING");
    o.set_idle(true);
    o.set_idle(false);
    dp(o, {4});
    CHECK(drawn(o).empty());

    // A screen arriving while the idle screen is up (the link up, the picture
    // stalled) is kept but not drawn, then shown with the picture.
    o.set_idle(true);
    batched(o, 5, 5, "NEW");
    CHECK(drawn(o).empty());
    o.set_idle(false);
    CHECK(drawn(o) == "NEW");

    // A blinking cell keeps the HUD redrawing - but not over the idle screen.
    dp(o, {2});
    write(o, 3, 3, "LAND NOW", MspOsd::kAttrBlink);
    dp(o, {4});
    CHECK(o.has_blink());
    o.set_idle(true);
    CHECK(!o.has_blink());
    write(o, 3, 3, "LAND NOW", MspOsd::kAttrBlink);
    dp(o, {4});
    CHECK(!o.has_blink());

    std::printf(fails ? "%d failures\n" : "all passed\n", fails);
    return fails != 0;
}
