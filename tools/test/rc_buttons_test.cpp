// platform/rc_buttons.hpp: SBUS, CRSF and PPM frames as EdgeTX writes them
// (its radio/src/pulses/sbus.cpp, crossfire.cpp and ppm.cpp, ported below),
// the levels of the fpvOS Nav tool, and the presses they make. Every case
// runs in all three.
#include "platform/rc_buttons.hpp"

#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace platform;

static void check(bool ok, const char *message) {
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", message);
        exit(1);
    }
}

// Both forms: each output o (-1024..1024) as 992 + o * 4/5, 11 bits LSB first.
static void pack(std::vector<uint8_t> &f, const int (&out)[16]) {
    uint32_t bits = 0;
    int have = 0;
    for (int i = 0; i < 16; ++i) {
        int v = 992 + out[i] * 4 / 5;
        v = v < 0 ? 0 : v > 1984 ? 1984 : v;
        bits |= uint32_t(v) << have;
        have += 11;
        while (have >= 8) {
            f.push_back(uint8_t(bits & 0xFF));
            bits >>= 8;
            have -= 8;
        }
    }
}

static std::vector<uint8_t> sbus_frame(const int (&out)[16], uint8_t flags) {
    std::vector<uint8_t> f{0x0F};
    pack(f, out);
    f.push_back(flags);
    f.push_back(0x00);
    return f;
}

// EdgeTX's createCrossfireChannelsFrame: to the module (0xEE), length 25, the
// channels type, the channels, its arming status byte, the CRC.
static std::vector<uint8_t> crsf_frame(const int (&out)[16]) {
    std::vector<uint8_t> f{0xEE, 25, kCrsfChannelsType};
    pack(f, out);
    f.push_back(0x02);
    f.push_back(crsf_crc8(f.data() + 2, 24));
    return f;
}

// Another frame EdgeTX sends a CRSF module now and then: a ping (0x28) to
// everyone (0x00) from the radio (0xEA).
static std::vector<uint8_t> crsf_ping() {
    std::vector<uint8_t> f{0xEE, 4, 0x28, 0x00, 0xEA};
    f.push_back(crsf_crc8(f.data() + 2, 3));
    return f;
}

static int pct(int p) { return p * 1024 / 100; }

// PPM twice: frames with room for EdgeTX's 3 ms tail (12.5 ms, its range
// CH13-CH16), and frames cut short by an internal module's mixer pace, as the
// Boxer sends them (every 8 ms: a gap of 2 ms or less, CH13-CH15 at 0%).
enum Form { kSbus, kCrsf, kPpm, kPpmShort };

// A radio sending the nav channel (CH16) at `percent`, a frame every 9 ms
// (PPM: every 12.5 ms, its range CH13-CH16, so CH16 is the frame's last),
// in one form.
struct Link {
    Form form;
    bool crsf;
    SbusParser sbus;
    CrsfParser crsf_parser;
    PpmParser ppm;
    NavDecoder nav;
    int ch = 15;
    uint64_t now = 0;
    uint64_t ns = 1000000000;   // PPM's edge clock
    unsigned jitter = 0;
    std::vector<PanelEvent> events;
    int frames = 0;
    explicit Link(Form f) : form(f), crsf(f == kCrsf) {}
    bool ppm_form() const { return form == kPpm || form == kPpmShort; }
    void out(const ChannelFrame &fr) {
        ++frames;
        if (auto e = nav.frame(fr, ch, now)) events.push_back(*e);
    }
    void bytes(const uint8_t *p, size_t n) {
        auto o = [&](const ChannelFrame &fr) { out(fr); };
        if (crsf)
            crsf_parser.feed(p, n, o);
        else
            sbus.feed(p, n, o);
    }
    void edge(uint64_t at) {
        ppm.edge(at, [&](const ChannelFrame &fr) { out(fr); });
    }
    // EdgeTX's PPM frame: four channels of 1500 us + o / 2 (each a falling
    // edge at its start), then the rest of 12.5 ms. The edges a few us off,
    // as a busy box stamps them (up to +-20 us each, so +-40 us on a channel).
    void ppm_frame(const int (&o)[4]) {
        const uint64_t start = ns;
        uint64_t t = ns;
        for (int i = 0; i < 5; ++i) {
            jitter = jitter * 1103515245u + 12345u;
            const int off = int((jitter >> 16) % 41) - 20;
            edge(t + uint64_t(int64_t(off) * 1000));
            if (i < 4) t += uint64_t(1500 + o[i] / 2) * 1000;
        }
        ns = start + (form == kPpmShort ? 8000000 : 12500000);
    }
    void send(int percent, int count, uint8_t flags = 0, size_t chunk = 7) {
        int out[16] = {};
        out[0] = pct(30);   // other channels busy, as sticks are
        out[ch] = pct(percent);
        if (ppm_form()) {
            int o[4] = {pct(-40), pct(10), pct(30), pct(percent)};
            if (form == kPpmShort) o[0] = o[1] = o[2] = 0;
            for (int i = 0; i < count; ++i, now += form == kPpmShort ? 8 : 12) ppm_frame(o);
            return;
        }
        for (int i = 0; i < count; ++i, now += 9) {
            std::vector<uint8_t> f = crsf ? crsf_frame(out) : sbus_frame(out, flags);
            if (crsf && i % 4 == 3) {   // a ping in between, now and then
                const std::vector<uint8_t> p = crsf_ping();
                f.insert(f.end(), p.begin(), p.end());
            }
            for (size_t at = 0; at < f.size(); at += chunk)
                bytes(f.data() + at, at + chunk < f.size() ? chunk : f.size() - at);
        }
    }
    // The tool's pulse: HOLD then GAP, 50 ms each.
    void press(int percent) {
        send(percent, 6);
        send(0, 6);
    }
};

static void run(Form form) {
    const bool crsf = form == kCrsf;
    // The tool's keys, in its order: RTN, PAGE<, PAGE>, ENTER, wheel <, wheel >, TELE.
    {
        Link l(form);
        l.send(0, 10);
        const int keys[] = {-75, -25, 25, 75, -50, 50, 100};
        for (int k : keys) l.press(k);
        const PanelKey want[] = {PanelKey::Back, PanelKey::Down, PanelKey::Up, PanelKey::Ok,
                                 PanelKey::Left, PanelKey::Right, PanelKey::Rec};
        check(l.events.size() == 7, "seven presses, seven keys");
        for (int i = 0; i < 7; ++i) check(l.events[i].key == want[i] && !l.events[i].repeat, "each key as sent");
        // PPM's frames count once found (two to three frames in), the last
        // one when the next starts.
        if (l.ppm_form())
            check(l.frames >= 10 + 7 * 12 - 4 && l.frames <= 10 + 7 * 12, "every PPM frame parsed once found");
        else
            check(l.frames == 10 + 7 * 12, "every frame parsed");
    }
    // The same key twice is two presses; a held level is one.
    {
        Link l(form);
        l.send(0, 5);
        l.press(25);
        l.press(25);
        l.send(25, 100);
        check(l.events.size() == 3 && l.events[2].key == PanelKey::Up, "two UPs, then a held UP once");
    }
    // A channel already at a key level when frames start (the tool closed by a
    // long RTN mid-pulse, or not the tool's mix) is no press until idle.
    {
        Link l(form);
        l.send(75, 30);
        check(l.events.empty(), "no press without idle first");
        // PPM cut short took the held channel for the gap: idle for longer
        // than a press puts the frame's start right again.
        l.send(0, form == kPpmShort ? 45 : 3);
        l.press(75);
        check(l.events.size() == 1 && l.events[0].key == PanelKey::Ok, "then presses as usual");
    }
    // One frame at a level is a glitch, not a press.
    {
        Link l(form);
        l.send(0, 5);
        l.send(50, 1);
        l.send(0, 5);
        check(l.events.empty(), "a single frame is no press");
    }
    // SBUS's failsafe and lost frames: back to waiting for idle.
    if (form == kSbus) {
        Link l(form);
        l.send(0, 5);
        l.send(100, 5, kSbusFailsafe);
        check(l.events.empty(), "nothing from failsafe frames");
        l.send(100, 5);
        check(l.events.empty(), "after failsafe, a key level needs idle first");
        l.send(0, 3);
        l.press(-75);
        check(l.events.size() == 1 && l.events[0].key == PanelKey::Back, "and then works");
    }
    // Noise on the wire, start and address bytes in it: the frames found again.
    {
        Link l(form);
        const uint8_t noise[] = {0x0F, 0x12, 0x0F, 0x00, 0xFF, 0x0F, 0x0F, 0x55, 0x00, 0x00, 0x0F,
                                 0xEE, 0x19, 0x16, 0x01, 0xEE, 0x3F, 0xC8, 0x02, 0xEA, 0xEE};
        if (l.ppm_form()) {   // edges at no PPM spacing
            for (int i = 0; i < 40; ++i) l.edge(l.ns += uint64_t(37 + i * 53 % 4100) * 1000);
            l.ns += 5000000;
        } else {
            l.bytes(noise, sizeof(noise));
        }
        l.send(0, 5, 0, 1);
        l.press(50);
        check(l.events.size() == 1 && l.events[0].key == PanelKey::Right, "frames found after noise, byte by byte");
    }
    // A CRSF frame with a bit flipped is dropped, and the next one taken.
    if (crsf) {
        Link l(form);
        l.send(0, 5);
        int out[16] = {};
        out[l.ch] = pct(25);
        for (int i = 0; i < 3; ++i) {
            std::vector<uint8_t> f = crsf_frame(out);
            f[10] ^= 0x10;
            l.bytes(f.data(), f.size());
        }
        check(l.events.empty() && l.frames == 5, "frames with a bad CRC never count");
        l.press(25);
        check(l.events.size() == 1 && l.events[0].key == PanelKey::Up, "and good ones after them do");
    }
    // -100% is no key yet.
    {
        Link l(form);
        l.send(0, 5);
        l.press(-100);
        check(l.events.empty(), "the free level is no key");
    }
    // PPM: an edge missed, and the frame is found again.
    if (form == kPpm || form == kPpmShort) {
        Link l(form);
        l.send(0, 8);
        const int before = l.frames;
        l.ppm.missed();
        l.send(0, 1);
        check(l.frames == before, "no frame across an edge missed");
        l.send(0, 6);
        l.press(75);
        check(l.events.size() == 1 && l.events[0].key == PanelKey::Ok, "and the next ones do");
    }
    // PPM cut short: the tool's every level, its channel the longest of
    // them at +100% (2012 us against a 1.5 ms gap), still read right.
    if (form == kPpmShort) {
        Link l(form);
        l.send(0, 10);
        check(l.ppm.channels() == 4, "four channels found");
        const int keys[] = {100, -75, 100, 75, 100};
        for (int k : keys) l.press(k);
        check(l.events.size() == 5 && l.events[0].key == PanelKey::Rec && l.events[3].key == PanelKey::Ok,
              "a long key channel is never taken for the gap");
    }
    // The Boxer's own PPM, CH13-CH16 at idle, as the VRX Pro timed it (us
    // between falling edges, from the middle of a frame).
    if (form == kPpmShort) {
        const int boxer[] = {1500, 1498, 1500, 1499, 2003, 1480, 1531, 1489, 1466, 2087, 1468, 1533, 1467,
                             1537, 1988, 1509, 1463, 1537, 1463, 1977, 1500, 1500, 1464, 1537, 1990, 1509,
                             1499, 1501, 1491, 2006, 1492, 1510, 1498, 1492, 2063, 1492, 1509, 1491, 1509,
                             1989, 1508, 1500, 1491, 1510, 1930, 1509, 1493, 1507, 1493, 2004, 1492, 1508,
                             1492, 1508, 1997, 1492, 1510, 1490, 1508, 2055};
        Link l(form);
        l.edge(l.ns);
        for (int us : boxer) l.edge(l.ns += uint64_t(us) * 1000);
        check(l.ppm.channels() == 4, "the Boxer's frame found: four channels");
        check(l.frames >= 8, "and its frames read");
    }
    const char *names[] = {"SBUS", "CRSF", "PPM", "PPM cut short"};
    printf("rc_buttons_test: %s ok\n", names[form]);
}

// EdgeTX's S.Port reader (pushFrskyTelemetryData's S.Port path and
// checkSportPacket): the packet it would hand on, or none.
struct SportReader {
    enum { Idle, Start, InFrame, Xor } state = Idle;
    uint8_t buf[9];
    int len = 0;
    bool push(uint8_t d) {
        switch (state) {
        case Start:
            if (d == 0x7E) {
                state = InFrame;
                len = 0;
            } else {
                buf[len++] = d;
                state = InFrame;
            }
            break;
        case InFrame:
            if (d == 0x7D) {
                state = Xor;
            } else if (d == 0x7E) {
                state = InFrame;
                len = 0;
            } else if (len < 9) {
                buf[len++] = d;
            }
            break;
        case Xor:
            if (len < 9) buf[len++] = d ^ 0x20;
            state = InFrame;
            break;
        case Idle:
            if (d == 0x7E) {
                len = 0;
                state = Start;
            }
            break;
        }
        if (len >= 9) {
            state = Idle;
            int crc = 0;
            for (int i = 1; i < 9; ++i) {
                crc += buf[i];
                crc += crc >> 8;
                crc &= 0xFF;
            }
            len = 0;
            return crc == 0xFF;
        }
        return false;
    }
};

// A UART's levels back to bytes, 8N1, the line inverted or not.
static std::vector<uint8_t> uart_bytes(const std::vector<uint8_t> &levels, bool inverted) {
    std::vector<uint8_t> out;
    for (size_t i = 0; i + 10 <= levels.size(); i += 10) {
        auto bit = [&](size_t k) { return inverted ? !levels[k] : levels[k]; };
        check(!bit(i) && bit(i + 9), "a start bit and a stop bit around each byte");
        uint8_t b = 0;
        for (int k = 0; k < 8; ++k) b |= uint8_t(bit(i + 1 + size_t(k))) << k;
        out.push_back(b);
    }
    return out;
}

static void haptics() {
    // Every tone, and sequence numbers that need escaping (0x7E, 0x7D).
    for (int kind = 1; kind <= 6; ++kind)
        for (int seq : {1, 0x7D, 0x7E, 0xFF}) {
            const std::vector<uint8_t> frame = sport_haptic_frame(uint8_t(kind), uint8_t(seq));
            const std::vector<uint8_t> levels = uart_levels(frame, true);
            check(levels.size() == frame.size() * 10, "ten bit times a byte");
            check(levels.front() == 1 && levels.back() == 0, "inverted: the start bit high, the stop bit low");
            const std::vector<uint8_t> bytes = uart_bytes(levels, true);
            check(bytes == frame, "the levels carry the frame");
            SportReader r;
            int got = 0;
            for (uint8_t b : bytes)
                if (r.push(b)) {
                    ++got;
                    check(r.buf[0] == kHapticSensor && r.buf[1] == kHapticFrame, "its sensor and frame ID");
                    check((r.buf[2] | r.buf[3] << 8) == kHapticDataId, "its data ID");
                    const uint32_t v = uint32_t(r.buf[4]) | uint32_t(r.buf[5]) << 8 | uint32_t(r.buf[6]) << 16 |
                                       uint32_t(r.buf[7]) << 24;
                    check(v == (uint32_t(seq) << 8 | uint32_t(kind)), "its value: seq and kind");
                }
            check(got == 1, "EdgeTX takes the frame, checksum and all");
            // A bit flipped: the checksum drops it.
            std::vector<uint8_t> bad = frame;
            bad[bad.size() - 3] ^= 0x04;
            SportReader r2;
            int got2 = 0;
            for (uint8_t b : bad) got2 += r2.push(b);
            check(got2 == 0 || bad[bad.size() - 3] == 0x7E || bad[bad.size() - 3] == 0x7D,
                  "a spoiled frame never passes");
        }
    printf("rc_buttons_test: haptics ok\n");
}

int main() {
    // Every level the tool sends lands on its own, with EdgeTX's rounding.
    const int levels[] = {-100, -75, -50, -25, 0, 25, 50, 75, 100};
    for (int i = 0; i < 9; ++i) {
        const int raw = 992 + pct(levels[i]) * 4 / 5;
        check(nav_level(uint16_t(raw)) == i - 4, "each tool level decodes to its own level");
        check(nav_level(uint16_t(raw + 50)) == i - 4 && nav_level(uint16_t(raw - 50)) == i - 4,
              "a level holds within 50 counts (sub-trim, rounding)");
    }
    check(nav_level(992 + 102) == kNoLevel, "halfway between two levels is none");
    check(nav_level(0) == kNoLevel && nav_level(2047) == kNoLevel, "past the ends is none");
    run(kSbus);
    run(kCrsf);
    run(kPpm);
    run(kPpmShort);
    haptics();
    printf("rc_buttons_test: ok\n");
    return 0;
}
