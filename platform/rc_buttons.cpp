// The RC button source's pin (platform/rc_buttons.hpp), as a GPIO or as its
// UART.
//
// As a GPIO it is a line request on its chip with falling-edge events: the
// kernel stamps each edge in its interrupt handler. That is near enough for
// PPM (a level is 128 us wide) only while the CPUs stay out of their deep
// idle state: waking from it (the VRX Pro's "cpu-sleep", 220 us) moved the
// stamps by up to 75 us, against 2-5 us held out of it. So while edges come
// in on the pin, the source holds /dev/cpu_dma_latency below that state's
// latency; a quiet pin lets go of it. Asking for the line also sets the pin's mux to
// GPIO, away from the UART; rebinding the UART's driver sets it back (its
// default pinctrl state), so the switch costs one unbind and bind.
//
// The haptics go out on the TX pin, also as a GPIO (an output, low: an
// inverted line's idle), each bit's edge set at its time by busy-waiting on
// the clock - 17.4 us a bit at 57600 baud, from this thread at its real-time
// priority, with the CPUs held out of deep idle as above. An edge more than
// a few us late can spoil a byte: the sender times its own edges and sends
// a frame again until a copy has gone out clean (at most four), and EdgeTX's
// checksum drops a spoiled one.
//
// As a UART, neither serial form runs at only standard rates (SBUS is 100000
// baud, CRSF 400000 or 1870000), so the rate is set with termios2 and BOTHER
// - which is why this file includes the kernel's <asm/termbits.h> and never
// <termios.h> (the two define the same names).
#include "platform/rc_buttons.hpp"

#include <asm/termbits.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/gpio.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <ctime>

namespace platform {
namespace {

struct Mode {
    const char *name;
    bool sbus;   // SBUS 8E2, else CRSF 8N1
    unsigned baud;
};

// CRSF at 400000 first: EdgeTX's default for an external module.
constexpr Mode kModes[] = {
    {"CRSF 400000", false, 400000},  {"SBUS", true, 100000},         {"CRSF 115200", false, 115200},
    {"CRSF 921600", false, 921600},  {"CRSF 1870000", false, 1870000},
};
constexpr size_t kModeCount = sizeof(kModes) / sizeof(kModes[0]);

constexpr uint64_t kTryMs = 300;         // a form, or a GPIO window, with nothing found: the next
constexpr uint64_t kSilenceMs = 250;     // found, then no frame this long: the link is gone
constexpr uint64_t kUartRetryMs = 10000; // a serial round found nothing: none again for this long
constexpr unsigned kLockFrames = 3;      // frames before a form counts as found
constexpr unsigned kBusyEdges = 50;      // edges in a GPIO window that are something: not idle
constexpr int32_t kWakeUs = 50;          // the CPU latency PPM's timing needs

void say(const char *fmt, const std::string &a, const char *b = "") {
    printf(fmt, a.c_str(), b);
    fflush(stdout);
}

// The UART set to a form; false if the driver cannot make its rate (within 3%).
bool configure(int fd, const Mode &m, std::string &why) {
    struct termios2 t {};
    if (ioctl(fd, TCGETS2, &t) < 0) {
        why = std::string("TCGETS2: ") + strerror(errno);
        return false;
    }
    t.c_cflag = BOTHER | CS8 | CREAD | CLOCAL | (m.sbus ? (CSTOPB | PARENB) : 0);
    t.c_iflag = INPCK | IGNPAR | IGNBRK;   // drop the bytes that fail parity or framing
    t.c_oflag = 0;
    t.c_lflag = 0;
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    t.c_ispeed = t.c_ospeed = m.baud;
    if (ioctl(fd, TCSETS2, &t) < 0) {
        why = std::string("TCSETS2: ") + strerror(errno);
        return false;
    }
    struct termios2 got {};
    if (ioctl(fd, TCGETS2, &got) == 0 && (got.c_ispeed < m.baud / 100 * 97 || got.c_ispeed > m.baud / 100 * 103)) {
        why = std::string(m.name) + ": the UART gives " + std::to_string(got.c_ispeed) + " baud";
        return false;
    }
    ioctl(fd, TCFLSH, TCIFLUSH);
    return true;
}

bool write_sysfs(const std::string &path, const char *value) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    const bool ok = ::write(fd, value, strlen(value)) == ssize_t(strlen(value));
    ::close(fd);
    return ok;
}

}  // namespace

RcButtonSource::RcButtonSource(const RcButtonsPort &port, int channel) : port_(port) {
    if (!port.uart && !port.gpiochip) {
        what_ = "no pin on this box";
        return;
    }
    if (channel < 1 || channel > 16) {
        what_ = "off";
        return;
    }
    channel_ = channel - 1;
    if (!to_gpio(0)) {
        what_ = std::string(port.gpiochip ? port.gpiochip : "(no GPIO)") + " line " + std::to_string(port.gpio_line) +
                " unavailable: " + strerror(errno);
        return;
    }
    on_ = true;
    what_ = std::string(port.uart ? port.uart : "") + " / " + port.gpiochip + " line " +
            std::to_string(port.gpio_line) + ", channel " + std::to_string(channel) + ", PPM, CRSF or SBUS found on its own";
}

RcButtonSource::~RcButtonSource() {
    const bool was_gpio = line_ >= 0;
    release();
    // Leave the pin to its UART, as the box had it.
    if (was_gpio && port_.uart_device && port_.uart_driver) {
        const std::string d = std::string("/sys/bus/platform/drivers/") + port_.uart_driver;
        write_sysfs(d + "/unbind", port_.uart_device);
        write_sysfs(d + "/bind", port_.uart_device);
    }
}

void RcButtonSource::hold_cpus(bool on) {
    if (on && qos_ < 0) {
        qos_ = ::open("/dev/cpu_dma_latency", O_WRONLY | O_CLOEXEC);
        if (qos_ >= 0 && ::write(qos_, &kWakeUs, sizeof kWakeUs) != ssize_t(sizeof kWakeUs)) {
            ::close(qos_);
            qos_ = -1;
        }
    } else if (!on && qos_ >= 0) {
        ::close(qos_);   // closing it drops the request
        qos_ = -1;
    }
}

void RcButtonSource::release() {
    hold_cpus(false);
    if (tx_ >= 0) ::close(tx_);
    tx_ = -1;
    buzz_.clear();
    if (tty_ >= 0) ::close(tty_);
    if (line_ >= 0) ::close(line_);
    tty_ = line_ = -1;
}

bool RcButtonSource::to_gpio(uint64_t now) {
    if (!port_.gpiochip) return false;
    release();
    const int chip = ::open(port_.gpiochip, O_RDWR | O_CLOEXEC);
    if (chip < 0) return false;
    struct gpio_v2_line_request r {};
    r.offsets[0] = unsigned(port_.gpio_line);
    r.num_lines = 1;
    snprintf(r.consumer, sizeof r.consumer, "radio-keys");
    // The pull-up keeps an unplugged pin quiet.
    r.config.flags = GPIO_V2_LINE_FLAG_INPUT | GPIO_V2_LINE_FLAG_EDGE_FALLING | GPIO_V2_LINE_FLAG_BIAS_PULL_UP;
    r.event_buffer_size = 256;
    const int rc = ioctl(chip, GPIO_V2_GET_LINE_IOCTL, &r);
    const int err = errno;
    ::close(chip);
    if (rc < 0) {
        errno = err;
        return false;
    }
    line_ = r.fd;
    fcntl(line_, F_SETFL, fcntl(line_, F_GETFL) | O_NONBLOCK);
    // TX too, for the haptics: an output, low (an inverted line at rest).
    if (port_.gpio_tx_line >= 0) {
        const int c = ::open(port_.gpiochip, O_RDWR | O_CLOEXEC);
        if (c >= 0) {
            struct gpio_v2_line_request t {};
            t.offsets[0] = unsigned(port_.gpio_tx_line);
            t.num_lines = 1;
            snprintf(t.consumer, sizeof t.consumer, "radio-haptics");
            t.config.flags = GPIO_V2_LINE_FLAG_OUTPUT;
            t.config.num_attrs = 1;
            t.config.attrs[0].attr.id = GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES;
            t.config.attrs[0].attr.values = 0;
            t.config.attrs[0].mask = 1;
            if (ioctl(c, GPIO_V2_GET_LINE_IOCTL, &t) == 0) tx_ = t.fd;
            ::close(c);
        }
    }
    since_ = now;
    frames_ = edges_ = 0;
    seqno_ = 0;
    ppm_ = PpmParser{};
    nav_.reset();
    return true;
}

bool RcButtonSource::to_uart(uint64_t now) {
    if (!port_.uart || !port_.uart_device || !port_.uart_driver) return false;
    release();
    // The pin back to the UART: its driver bound again sets its mux.
    const std::string d = std::string("/sys/bus/platform/drivers/") + port_.uart_driver;
    write_sysfs(d + "/unbind", port_.uart_device);
    if (!write_sysfs(d + "/bind", port_.uart_device)) return false;
    tty_ = ::open(port_.uart, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (tty_ < 0) return false;
    tried_ = 0;
    for (size_t step = 0; step < kModeCount; ++step)
        if (set_mode((mode_ + step) % kModeCount, now)) return true;
    release();
    return false;
}

bool RcButtonSource::set_mode(size_t mode, uint64_t now) {
    std::string why;
    if (!configure(tty_, kModes[mode], why)) return false;
    mode_ = mode;
    since_ = now;
    frames_ = 0;
    sbus_ = SbusParser{};
    crsf_ = CrsfParser{};
    nav_.reset();
    return true;
}

void RcButtonSource::frame(const ChannelFrame &f, const char *form, uint64_t now, std::vector<PanelEvent> &out) {
    last_frame_ = now;
    if (!locked_ && ++frames_ >= kLockFrames) {
        locked_ = true;
        if (line_ >= 0) hold_cpus(true);
        const int at = channel_ < f.count ? channel_ : f.count - 1;
        say("rc buttons: receiving %s%s\n", form,
            (" (" + std::to_string(f.count) + " channels; the keys' channel, its " + std::to_string(at + 1) +
             ", at " + std::to_string((int(f.ch[at]) - 992) * 100 / 819) + "%)").c_str());
    }
    if (locked_)
        if (auto e = nav_.frame(f, channel_, now)) out.push_back(*e);
}

void RcButtonSource::buzz(int tone) {
    if (tx_ >= 0 && line_ >= 0 && locked_ && buzz_.size() < 8) buzz_.push_back(uint8_t(tone + 1));
}

namespace {
uint64_t mono_ns() {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000000000u + uint64_t(t.tv_nsec);
}
}  // namespace

void RcButtonSource::send_haptics(uint64_t now) {
    (void)now;
    const uint64_t bit_ns = (1000000000u + kSportBaud / 2) / kSportBaud;
    const uint64_t clean_ns = 6000;   // every edge this close to its time: the copy is good
    // Warm the path up (the clock, the ioctl, their pages): the first edges
    // of a cold one came 20 us late.
    struct gpio_v2_line_values rest {};
    rest.mask = 1;
    for (int i = 0; i < 4; ++i) {
        ioctl(tx_, GPIO_V2_LINE_SET_VALUES_IOCTL, &rest);
        (void)mono_ns();
    }
    for (uint8_t kind : buzz_) {
        const std::vector<uint8_t> levels = uart_levels(sport_haptic_frame(kind, ++seq_), true);
        // Copies until one goes out clean (the tool plays a sequence number
        // once), at most four.
        int copies = 0;
        uint64_t best = ~0ull;
        while (copies < 4 && best > clean_ns) {
            ++copies;
            uint64_t worst = 0;
            int level = 0;   // the line at rest
            const uint64_t t0 = mono_ns() + 50000;   // resting 50 us first
            for (size_t i = 0; i <= levels.size(); ++i) {
                const int want = i < levels.size() ? levels[i] : 0;
                const uint64_t at = t0 + i * bit_ns;
                uint64_t t;
                while ((t = mono_ns()) < at) {}
                if (t - at > worst) worst = t - at;
                if (want != level) {
                    struct gpio_v2_line_values v {};
                    v.bits = uint64_t(want);
                    v.mask = 1;
                    ioctl(tx_, GPIO_V2_LINE_SET_VALUES_IOCTL, &v);
                    level = want;
                }
            }
            if (worst < best) best = worst;
        }
        printf("rc buttons: haptic %u sent in %d cop%s, the best with every edge within %llu us\n", unsigned(kind),
               copies, copies == 1 ? "y" : "ies", (unsigned long long)(best / 1000));
        fflush(stdout);
    }
    buzz_.clear();
}

std::vector<PanelEvent> RcButtonSource::take(uint64_t now) {
    std::vector<PanelEvent> out;
    if (!on_) return out;
    if (!buzz_.empty()) send_haptics(now);
    if (since_ == 0) since_ = now;

    if (line_ >= 0) {   // the pin as a GPIO: PPM
        struct gpio_v2_line_event ev[64];
        for (;;) {
            const ssize_t n = ::read(line_, ev, sizeof ev);
            if (n <= 0) break;
            for (ssize_t i = 0; i < n / ssize_t(sizeof ev[0]); ++i) {
                if (seqno_ && ev[i].line_seqno != seqno_ + 1) ppm_.missed();
                seqno_ = ev[i].line_seqno;
                ++edges_;
                ppm_.edge(ev[i].timestamp_ns, [&](const ChannelFrame &f) { frame(f, "PPM", now, out); });
            }
        }
        // Edges coming: the CPUs held out of deep idle, so their stamps are
        // good enough to find the frame by (see the top of the file).
        if (edges_ > 0) hold_cpus(true);
        if (locked_) {
            if (now - last_frame_ > kSilenceMs) {
                locked_ = false;
                say("rc buttons: no PPM frames%s%s\n", "");
                if (!to_gpio(now)) on_ = false;
            }
        } else if (now - since_ > kTryMs) {
            // Busy but not PPM: a serial form, if a round is due.
            if (edges_ >= kBusyEdges && now >= uart_after_) {
                if (to_uart(now)) return out;
                uart_after_ = now + kUartRetryMs;
                if (!to_gpio(now)) on_ = false;
                return out;
            }
            if (edges_ == 0) hold_cpus(false);   // a quiet pin: let them sleep
            since_ = now;
            frames_ = edges_ = 0;
        }
        return out;
    }

    // The pin as its UART: CRSF or SBUS.
    uint8_t buf[512];
    const char *form = kModes[mode_].name;
    for (;;) {
        const ssize_t n = ::read(tty_, buf, sizeof(buf));
        if (n <= 0) break;
        auto f = [&](const ChannelFrame &fr) { frame(fr, form, now, out); };
        if (kModes[mode_].sbus)
            sbus_.feed(buf, size_t(n), f);
        else
            crsf_.feed(buf, size_t(n), f);
    }
    if (locked_) {
        if (now - last_frame_ > kSilenceMs) {
            locked_ = false;
            say("rc buttons: no %s frames%s\n", form);
            tried_ = 0;
            set_mode(mode_, now);   // the same form first when it comes back
        }
    } else if (now - since_ > kTryMs) {
        if (++tried_ >= kModeCount) {
            // No serial form: back to watching for PPM, and no round for a while.
            uart_after_ = now + kUartRetryMs;
            if (!to_gpio(now)) on_ = false;
            return out;
        }
        for (size_t step = 1; step <= kModeCount; ++step)
            if (set_mode((mode_ + step) % kModeCount, now)) break;
    }
    return out;
}

}  // namespace platform
