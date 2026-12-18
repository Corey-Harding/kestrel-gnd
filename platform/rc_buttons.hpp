#pragma once
// Keys from a radio: the front panel's keys, sent by the radio's own buttons
// down a wire into this box's UART RX pin (bsp::Board::remote). The radio
// (EdgeTX) runs the fpvOS Nav tool (fpvOS tools/edgetx/SCRIPTS/TOOLS/
// fpvnav.lua) and sends its channels out of its external module bay, in one
// of three forms; RcButtonSource finds which on its own:
//
//   PPM   the external module set to PPM, the bay's PPM pin to RX: pulses, a
//         channel every 1500 +- 512 us, then a gap (PpmParser: found by the
//         frame's rhythm, as it can be as short as a channel). Timed on the pin as a GPIO (its falling edges, so either
//         polarity), not by the UART - which makes it the form for a radio
//         whose bay inverts its serial forms (the Boxer: SBUS and CRSF both).
//         A frame carries the module's channel range; the nav channel is
//         taken as the setting's, or the last one when the frame is shorter
//         (CH13-CH16: CH16 last).
//
//   CRSF  the external module set to CRSF, the bay's S.Port pin to RX, where
//         the radio sends it non-inverted (not the Boxer's): 8N1, at
//         the module's baud rate (115200, 400000, 921600 or 1870000).
//   SBUS  the external module set to SBUS, the bay's PPM pin to RX: 100000
//         8E2, and only where the radio can send it non-inverted (its SBUS
//         polarity set to Normal); the box's UART cannot invert. A radio with
//         no such setting (the Boxer) sends it inverted: use PPM there.
//
// While the tool is open, each key press is a pulse on one channel, at a
// level of its own, then back to idle:
//
//   level  %     key           radio key
//    -4  -100    (none yet)
//    -3   -75    Back          RTN
//    -2   -50    Left          SCROLL LEFT
//    -1   -25    Down          PAGE LEFT
//     0     0    idle
//    +1   +25    Up            PAGE RIGHT
//    +2   +50    Right         SCROLL RIGHT
//    +3   +75    Ok            SCROLL PRESS
//    +4  +100    Rec           TELE
//
// EdgeTX writes a channel's output o (-1024..1024 for -100..100%) as
// 992 + o * 4/5 in both forms, so one level is 204.8 counts. A level counts
// once two frames in a row carry it; a key is a change from a steady idle to
// a steady key level, so a held level is one press and a channel stuck at a
// key level (as the tool left it, or a mix that is not the tool's) never is.
// SBUS frames the radio flags as lost or failsafe, and a silence, drop back
// to waiting for idle.
//
// Back the other way, the box's beeps go to the radio as haptics, on its TX
// pin to the bay's S.Port pin (the PPM module's telemetry set to S.Port): an
// S.Port frame per beep (sport_haptic_frame), which the tool takes with
// sportTelemetryPop() and plays with playHaptic(). EdgeTX reads S.Port
// inverted on the wire, as the Boxer's bay has it, and the box's UART cannot
// invert: so the pin is driven as a GPIO, the bits timed in software
// (uart_levels), and only while PPM is found (the pin is then the box's).
#include "platform/panel_logic.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace platform {

// Up to sixteen channels, 11 bits each (992 the middle), from any form.
struct ChannelFrame {
    uint16_t ch[16];
    bool lost;       // the radio says these are not live values (SBUS's flags)
    uint8_t count;   // channels in it: 16, but for PPM the module's range
};

// Sixteen 11-bit channels, LSB first, as both forms pack them in 22 bytes.
inline void unpack_channels(const uint8_t *p, uint16_t (&ch)[16]) {
    uint32_t bits = 0;
    int have = 0, n = 0;
    for (size_t b = 0; b < 22; ++b) {
        bits |= uint32_t(p[b]) << have;
        have += 8;
        while (have >= 11 && n < 16) {
            ch[n++] = uint16_t(bits & 0x7FF);
            bits >>= 11;
            have -= 11;
        }
    }
}

constexpr uint8_t kSbusFrameLost = 1 << 2, kSbusFailsafe = 1 << 3;
constexpr size_t kSbusFrameBytes = 25;   // 0x0F, 22 bytes of channels, flags, 0x00

// SBUS bytes into frames: 0x0F, the channels, the flags (only the low four
// bits used), 0x00. Bytes that do not make one are dropped until a start
// byte lines up with a frame again.
class SbusParser {
  public:
    template <class Out>
    void feed(const uint8_t *p, size_t n, Out &&out) {
        for (size_t i = 0; i < n; ++i) {
            if (len_ == 0 && p[i] != 0x0F) continue;
            buf_[len_++] = p[i];
            if (len_ < kSbusFrameBytes) continue;
            if (buf_[24] == 0x00 && (buf_[23] & 0xF0) == 0) {
                ChannelFrame f{};
                unpack_channels(buf_ + 1, f.ch);
                f.lost = (buf_[23] & (kSbusFrameLost | kSbusFailsafe)) != 0;
                f.count = 16;
                len_ = 0;
                out(f);
            } else {
                retry(out);
            }
        }
    }

  private:
    // Not a frame: feed again what came after its first byte.
    template <class Out>
    void retry(Out &out) {
        uint8_t again[kSbusFrameBytes];
        const size_t keep = len_ - 1;
        for (size_t i = 0; i < keep; ++i) again[i] = buf_[i + 1];
        len_ = 0;
        feed(again, keep, out);
    }
    uint8_t buf_[kSbusFrameBytes];
    size_t len_ = 0;
};

// CRSF's CRC: CRC-8, polynomial 0xD5, over the type and the payload.
inline uint8_t crsf_crc8(const uint8_t *p, size_t n) {
    uint8_t crc = 0;
    for (size_t i = 0; i < n; ++i) {
        crc ^= p[i];
        for (int b = 0; b < 8; ++b) crc = (crc & 0x80) ? uint8_t((crc << 1) ^ 0xD5) : uint8_t(crc << 1);
    }
    return crc;
}

constexpr uint8_t kCrsfChannelsType = 0x16;
constexpr size_t kCrsfMaxFrame = 64;

// CRSF bytes into frames: an address (0xEE to a module; 0xC8, 0xEA), a length
// (counting the type, the payload and the CRC, 2..62), the type, the payload,
// the CRC. Only the channels frame (type 0x16, its first 22 payload bytes the
// channels; EdgeTX's has a status byte after them) comes out. A bad length or
// CRC drops the first byte and looks again.
class CrsfParser {
  public:
    template <class Out>
    void feed(const uint8_t *p, size_t n, Out &&out) {
        for (size_t i = 0; i < n; ++i) {
            if (len_ == 0 && !address(p[i])) continue;
            buf_[len_++] = p[i];
            if (len_ == 2 && (buf_[1] < 2 || buf_[1] > kCrsfMaxFrame - 2)) {
                retry(out);
                continue;
            }
            if (len_ < 2 || len_ < size_t(buf_[1]) + 2) continue;
            const size_t body = size_t(buf_[1]) - 1;   // the type and the payload
            if (crsf_crc8(buf_ + 2, body) != buf_[2 + body]) {
                retry(out);
                continue;
            }
            ++good_;
            const bool channels = buf_[2] == kCrsfChannelsType && body >= 23;
            ChannelFrame f{};
            if (channels) unpack_channels(buf_ + 3, f.ch);
            f.count = 16;
            len_ = 0;
            if (channels) out(f);
        }
    }
    // Frames with a good CRC so far, of any type.
    unsigned good() const { return good_; }

  private:
    static bool address(uint8_t b) { return b == 0xEE || b == 0xC8 || b == 0xEA; }
    template <class Out>
    void retry(Out &out) {
        uint8_t again[kCrsfMaxFrame];
        const size_t keep = len_ - 1;
        for (size_t i = 0; i < keep; ++i) again[i] = buf_[i + 1];
        len_ = 0;
        feed(again, keep, out);
    }
    uint8_t buf_[kCrsfMaxFrame];
    size_t len_ = 0;
    unsigned good_ = 0;
};

// PPM's falling edges (their times, in ns) into frames. Between two falling
// edges is one channel (EdgeTX: 1500 us + output / 2, so 988-2012 us at
// +-100%, its 300 us pulse inside), or the gap that ends the frame. EdgeTX
// ends a frame with a 3 ms tail, but starts the next one when its mixer runs
// again: with an internal module setting the mixer's pace (the Boxer's runs
// every 8 ms), the gap is what is left of that, 2 ms or less, no longer
// than a channel. So a frame is found by its rhythm, not its gap's length:
//
//   - two gaps of 2.7 ms or more, 4-16 channels apart (a radio whose frames
//     have room for the tail), or
//   - the same N intervals three times over, within 200 us each (the tool's
//     channel at idle, and the rest of the range steady), the longest of
//     them standing 150 us clear of the others: that one is the gap.
//
// From then on the frame is counted off edge by edge: N - 1 channels, then
// the gap, and the N intervals together as long as the frame found (within
// 300 us); not, or an edge missed, and it is looked for again. A channel
// held long when the frame was found (the tool's, mid-press) can pass for
// the gap: so while counting, 40 frames alike (longer than any of the
// tool's presses, 50 ms) whose longest interval stands clear somewhere else
// move the frame's start there, and a frame marked lost goes out (the keys
// wait for idle again). Each channel comes
// out as SBUS/CRSF would carry it.
class PpmParser {
  public:
    template <class Out>
    void edge(uint64_t ns, Out &&out) {
        if (last_ == 0) {
            last_ = ns;
            return;
        }
        const int us = int((ns - last_) / 1000 > 100000 ? 100000 : (ns - last_) / 1000);
        last_ = ns;
        if (n_ > 0) {
            track(us, out);
        } else {
            search(us);
        }
    }
    // An edge was missed (the kernel's buffer overflowed): look again.
    void missed() { lose(); }
    // The frame's channels, while found (0: looking).
    int channels() const { return n_ > 0 ? n_ - 1 : 0; }

  private:
    static constexpr int kHist = 3 * 17;
    static constexpr int kSettled = 40;   // frames alike before the gap is moved
    // Intervals this close are alike: the Boxer's gap wanders by up to 157 us
    // from frame to frame (its mixer's timing), its channels by 5 us.
    static constexpr int kAlikeUs = 200;
    template <class Out>
    void track(int us, Out &out) {
        if (at_ < n_ - 1) {
            begin(us);
            return;
        }
        sum_ += us;
        us_[n_ - 1] = us;
        // The gap: the frame is whole if it is as long as the one found.
        const int d = sum_ - period_;
        if (d < -300 || d > 300) {
            lose();
            return;
        }
        // Frames alike for longer than a press, and the longest is not where
        // the gap was taken.
        alike_ = alike(prev_, us_, n_) ? alike_ + 1 : 0;
        for (int i = 0; i < n_; ++i) prev_[i] = us_[i];
        const int gap = alike_ >= kSettled ? longest(us_, n_) : -1;
        if (gap >= 0 && gap != n_ - 1) {
            ChannelFrame f{};
            f.lost = true;
            f.count = uint8_t(n_ - 1);
            out(f);
            at_ = 0;
            sum_ = 0;
            ok_ = true;
            alike_ = 0;
            for (int i = gap + 1; i < n_; ++i) begin(us_[i]);
            return;
        }
        if (ok_) {
            ChannelFrame f{};
            for (int i = 0; i < n_ - 1; ++i) f.ch[i] = ch_[i];
            f.count = uint8_t(n_ - 1);
            out(f);
        }
        at_ = 0;
        sum_ = 0;
        ok_ = true;
    }
    static bool alike(const int *a, const int *b, int n) {
        for (int i = 0; i < n; ++i)
            if (a[i] - b[i] >= kAlikeUs || b[i] - a[i] >= kAlikeUs) return false;
        return true;
    }
    // The longest of n intervals if it stands 150 us clear of the rest, else -1.
    static int longest(const int *v, int n) {
        int top = -1, second = 0, at = -1;
        for (int i = 0; i < n; ++i) {
            if (v[i] > top) {
                second = top;
                top = v[i];
                at = i;
            } else if (v[i] > second) {
                second = v[i];
            }
        }
        return top - second >= 150 ? at : -1;
    }
    void search(int us) {
        h_[len_ < kHist ? len_++ : (shift(), kHist - 1)] = us;
        // Two long gaps 4-16 channels apart.
        if (us > 2700) {
            for (int k = len_ - 2, c = 0; k >= 0 && c <= 16; --k, ++c)
                if (h_[k] > 2700) {
                    if (c >= 4) lock(c + 1, len_ - 1 - (c + 1) + 1);
                    return;
                }
            return;
        }
        // The same N intervals three times over, one of them clearly the longest.
        for (int n = 5; n <= 17 && 3 * n <= len_; ++n) {
            const int base = len_ - 3 * n;
            bool same = true;
            for (int i = 0; i < n && same; ++i) {
                const int a = h_[base + i], b = h_[base + n + i], c = h_[base + 2 * n + i];
                same = a - b < kAlikeUs && b - a < kAlikeUs && b - c < kAlikeUs && c - b < kAlikeUs;
            }
            if (!same) continue;
            const int at = longest(h_ + base + 2 * n, n);
            if (at < 0) continue;   // no gap stands out at this length
            // The gap is the last n's `at`: the frame found is the n
            // intervals ending with it, and what came after it is the
            // start of the next one.
            const int gap = base + 2 * n + at;
            int after[17], k = 0;
            for (int i = gap + 1; i < len_; ++i) after[k++] = h_[i];
            lock(n, gap - n + 1);
            for (int i = 0; i < k; ++i) begin(after[i]);
            return;
        }
    }
    // A channel of the frame being read, taken in while it cannot end one.
    void begin(int us) {
        us_[at_] = us;
        sum_ += us;
        if (us < 600 || us > 2400) ok_ = false;
        const int raw = 992 + (us - 1500) * 8 / 5;
        ch_[at_++] = uint16_t(raw < 0 ? 0 : raw > 2047 ? 2047 : raw);
    }
    void lock(int n, int start) {
        n_ = n;
        period_ = 0;
        for (int i = 0; i < n; ++i) period_ += h_[start + i];
        at_ = 0;
        sum_ = 0;
        ok_ = true;
        alike_ = 0;
        len_ = 0;
    }
    void lose() {
        n_ = 0;
        len_ = 0;
        at_ = 0;
        sum_ = 0;
    }
    void shift() {
        for (int i = 1; i < kHist; ++i) h_[i - 1] = h_[i];
    }
    uint64_t last_ = 0;
    int h_[kHist];
    int len_ = 0;
    int n_ = 0, at_ = 0, sum_ = 0, period_ = 0;
    bool ok_ = true;
    uint16_t ch_[16];
    int us_[17], prev_[17] = {};   // this frame's intervals, and the last one's
    int alike_ = 0;                // frames in a row alike the one before
};

constexpr int kNoLevel = -128;

// The level a channel's raw value is (-4..4), or kNoLevel between levels.
inline int nav_level(uint16_t raw) {
    const int d10 = (int(raw) - 992) * 10;   // tenths of a count: a level is 2048
    const int level = d10 >= 0 ? (d10 + 1024) / 2048 : -((-d10 + 1024) / 2048);
    if (level < -4 || level > 4) return kNoLevel;
    const int off = d10 - level * 2048;
    // Within 90 counts (56 us of PPM): room for the edges' timing on a busy box.
    return (off < -900 || off > 900) ? kNoLevel : level;
}

inline PanelKey nav_key(int level) {
    switch (level) {
    case -3: return PanelKey::Back;
    case -2: return PanelKey::Left;
    case -1: return PanelKey::Down;
    case 1: return PanelKey::Up;
    case 2: return PanelKey::Right;
    case 3: return PanelKey::Ok;
    case 4: return PanelKey::Rec;
    default: return PanelKey::None;
    }
}

// One channel's levels into key presses (see the top of the file).
class NavDecoder {
  public:
    std::optional<PanelEvent> frame(const ChannelFrame &f, int channel, uint64_t now) {
        if (f.lost) {
            reset();
            return {};
        }
        if (f.count == 0) return {};
        const int level = nav_level(f.ch[channel < f.count ? channel : f.count - 1]);
        if (level == kNoLevel) {   // between levels: moving, or not ours
            seen_ = 0;
            return {};
        }
        if (seen_ == 0 || level != pending_) {
            pending_ = level;
            seen_ = 1;
            return {};
        }
        if (seen_ == 2) return {};   // already counted
        seen_ = 2;
        if (level == 0) {
            idle_ = true;
            return {};
        }
        if (!idle_) return {};
        idle_ = false;
        const PanelKey key = nav_key(level);
        if (key == PanelKey::None) return {};
        return PanelEvent{key, false, now};
    }
    void reset() {
        seen_ = 0;
        idle_ = false;
    }

  private:
    int pending_ = 0, seen_ = 0;
    bool idle_ = false;
};

// S.Port, as EdgeTX reads it (radio/src/telemetry/frsky*.cpp): 0x7E, then
// nine bytes - a sensor ID, the frame ID, a 16-bit data ID, a 32-bit value
// (both little-endian), a checksum - with 0x7E and 0x7D inside sent as 0x7D
// and the byte XOR 0x20. Frame ID 0x32 goes to a Lua script's
// sportTelemetryPop() as it is, with no sensor set up.
constexpr uint8_t kSportStart = 0x7E, kSportStuff = 0x7D;
constexpr uint8_t kHapticSensor = 0x1B;     // any: EdgeTX hands it on
constexpr uint8_t kHapticFrame = 0x32;
constexpr uint16_t kHapticDataId = 0x5F01;  // fpvOS haptic: the tool looks for this
constexpr unsigned kSportBaud = 57600;

// The frame for one haptic: value = seq << 8 | kind (the tool plays each seq
// once, so a frame sent twice buzzes once). kind is a PanelTone's number + 1.
inline std::vector<uint8_t> sport_haptic_frame(uint8_t kind, uint8_t seq) {
    const uint32_t value = uint32_t(seq) << 8 | kind;
    const uint8_t body[8] = {kHapticSensor, kHapticFrame, uint8_t(kHapticDataId & 0xFF), uint8_t(kHapticDataId >> 8),
                             uint8_t(value), uint8_t(value >> 8), uint8_t(value >> 16), uint8_t(value >> 24)};
    // EdgeTX's check: bytes 1-8 summed with the carry folded in make 0xFF.
    unsigned crc = 0;
    for (int i = 1; i < 8; ++i) {
        crc += body[i];
        crc += crc >> 8;
        crc &= 0xFF;
    }
    std::vector<uint8_t> out{kSportStart};
    auto put = [&](uint8_t b) {
        if (b == kSportStart || b == kSportStuff) {
            out.push_back(kSportStuff);
            out.push_back(b ^ 0x20);
        } else {
            out.push_back(b);
        }
    };
    for (uint8_t b : body) put(b);
    put(uint8_t(0xFF - crc));
    return out;
}

// Bytes as a UART sends them, 8N1, one level per bit time: a start bit, the
// bits LSB first, a stop bit. inverted: the levels as an inverted line has
// them (idle low, start high, a 1 low), as EdgeTX reads S.Port.
inline std::vector<uint8_t> uart_levels(const std::vector<uint8_t> &bytes, bool inverted) {
    std::vector<uint8_t> v;
    v.reserve(bytes.size() * 10);
    const uint8_t one = inverted ? 0 : 1;
    for (uint8_t b : bytes) {
        v.push_back(uint8_t(!one));
        for (int i = 0; i < 8; ++i) v.push_back((b >> i & 1) ? one : uint8_t(!one));
        v.push_back(one);
    }
    return v;
}

// The pin, as the box gives it (bsp::RemotePort).
struct RcButtonsPort {
    const char *uart, *uart_device, *uart_driver, *gpiochip;
    int gpio_line;      // RX as a GPIO
    int gpio_tx_line;   // TX as a GPIO, for the haptics; -1 for none
};

// The pin, the form found on it, and the decoding: keys as the front panel's
// (PanelEvent). The pin starts as a GPIO, watching for PPM; edges that are
// not PPM send it to its UART, to try the serial forms in turn; none of them
// found, it goes back to being a GPIO for a while.
class RcButtonSource {
  public:
    // channel: the channel the tool's mix is on, 1-16; 0, or no pin, is none.
    RcButtonSource(const RcButtonsPort &port, int channel);
    ~RcButtonSource();
    RcButtonSource(const RcButtonSource &) = delete;
    RcButtonSource &operator=(const RcButtonSource &) = delete;
    bool available() const { return on_; }
    // What has come in since the last call; now in ms (steady clock).
    std::vector<PanelEvent> take(uint64_t now);
    const std::string &describe() const { return what_; }
    // A haptic on the radio for this tone (PanelTone's number): sent on the
    // next take(), while PPM is found; dropped otherwise. Same thread as take().
    void buzz(int tone);

  private:
    void send_haptics(uint64_t now);
    bool to_gpio(uint64_t now);
    bool to_uart(uint64_t now);
    bool set_mode(size_t mode, uint64_t now);
    void release();
    void hold_cpus(bool on);
    void frame(const ChannelFrame &f, const char *form, uint64_t now, std::vector<PanelEvent> &out);
    RcButtonsPort port_{};
    bool on_ = false;
    int tty_ = -1, line_ = -1;   // the pin as the UART, or as a GPIO line
    int qos_ = -1;               // /dev/cpu_dma_latency, held while PPM is found
    int tx_ = -1;                // the TX pin as a GPIO line, driven while PPM is found
    std::vector<uint8_t> buzz_;  // haptics to send (PanelTone + 1)
    uint8_t seq_ = 0;
    int channel_ = 0;            // 0-based
    std::string what_;
    size_t mode_ = 0;            // the serial form being tried (kModes in the .cpp)
    size_t tried_ = 0;           // serial forms tried in this round
    bool locked_ = false;        // a form found: frames keep coming in it
    uint64_t since_ = 0;         // this form, or this GPIO window, since
    uint64_t last_frame_ = 0;
    uint64_t uart_after_ = 0;    // no serial round before this (after one found nothing)
    unsigned frames_ = 0;        // frames since since_
    unsigned edges_ = 0;         // GPIO edges since since_
    uint64_t seqno_ = 0;         // the GPIO line's last event number
    SbusParser sbus_;
    CrsfParser crsf_;
    PpmParser ppm_;
    NavDecoder nav_;
};

}  // namespace platform
