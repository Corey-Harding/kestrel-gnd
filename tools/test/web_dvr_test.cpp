// Host test of the DVR recordings as every receiver's web server hands them
// out (httpd/server.cpp, httpd/cors.hpp; the VRX Pro's and the AR9311s' builds
// both run it): to the fpvOS Companion, a page on another
// origin that copies a recording and its HUD sidecar over the VRX Pro's USB
// network. web_cors's rules on their own, then the server itself on a
// loopback port with a DVR folder of its own: the sidecar with a range, the
// list's "telemetry" and the card's room, CORS for the Companion's origins
// only, the preflight, DELETE from the Companion but no other origin, the
// recording being written refused, and thumbnails both ways (made on asking,
// the VRX Pro's; only as found, the AR9311s').
//   ctest -R web_dvr_test (cmake -DKESTREL_TESTS=ON)
// WEB_DVR_TEST_DIR: an empty folder on a block device's filesystem other than
// the root's (in Docker: a named volume, the root being overlay), to check
// "free" and "total" too; otherwise a folder in /tmp, "card": false where /tmp
// is the root's or a RAM filesystem's.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <utime.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <thread>
#include <vector>
#include <string>

#include "dvr/dvr_library.hpp"
#include "httpd/cors.hpp"
#include "httpd/server.hpp"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

namespace {

const int kPort = 18931;

// The thumbnails the second server (the VRX Pro's way) was asked to make.
std::mutex made_m;
std::vector<std::string> made;

// One request, the whole reply (the server closes after each).
std::string ask(const std::string& method, const std::string& path, const std::string& headers = "",
                int port = kPort) {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (sockaddr*)&a, sizeof(a)) != 0) { close(fd); return ""; }
    const std::string req = method + " " + path + " HTTP/1.1\r\nHost: 127.0.0.1:" +
                            std::to_string(port) + "\r\n" + headers + "\r\n";
    if (send(fd, req.data(), req.size(), 0) < 0) {}
    std::string r;
    char buf[4096];
    ssize_t n;
    while ((n = recv(fd, buf, sizeof(buf), 0)) > 0) r.append(buf, (size_t)n);
    close(fd);
    return r;
}

bool has(const std::string& r, const std::string& s) { return r.find(s) != std::string::npos; }
std::string body(const std::string& r) {
    const size_t p = r.find("\r\n\r\n");
    return p == std::string::npos ? "" : r.substr(p + 4);
}

void rules() {
    using namespace web_cors;
    CHECK(companion_origin("https://gehee.github.io"));
    CHECK(companion_origin("http://localhost"));
    CHECK(companion_origin("http://localhost:5173"));
    CHECK(companion_origin("http://127.0.0.1:8080"));
    CHECK(!companion_origin(""));
    CHECK(!companion_origin("null"));
    CHECK(!companion_origin("*"));
    CHECK(!companion_origin("http://gehee.github.io"));
    CHECK(!companion_origin("https://gehee.github.io.evil.example"));
    CHECK(!companion_origin("https://evil.github.io"));
    CHECK(!companion_origin("https://localhost"));
    CHECK(!companion_origin("http://localhost.evil.example"));
    CHECK(!companion_origin("http://localhost:"));
    CHECK(!companion_origin("http://localhost:80x"));
    CHECK(!companion_origin("http://localhost:123456"));
    CHECK(!companion_origin("http://127.0.0.1.evil.example"));
    CHECK(!companion_origin("http://192.168.3.1"));

    const std::string req = "GET / HTTP/1.1\r\nHost: 192.168.3.1\r\norigin:  http://localhost:3000 \r\n\r\n";
    CHECK(header(req, "origin") == "http://localhost:3000");
    CHECK(header(req, "range").empty());
    CHECK(header("GET / HTTP/1.1\r\nX: 1\r\n\r\nOrigin: http://localhost\r\n", "origin").empty());   // body, not headers
    CHECK(same_origin("DELETE /dvr/a.mp4 HTTP/1.1\r\nHost: 192.168.3.1\r\n\r\n"));
    CHECK(same_origin("DELETE /dvr/a.mp4 HTTP/1.1\r\nHost: 192.168.3.1\r\nOrigin: http://192.168.3.1\r\n\r\n"));
    CHECK(!same_origin("DELETE /dvr/a.mp4 HTTP/1.1\r\nHost: 192.168.3.1\r\nOrigin: http://localhost\r\n\r\n"));
    CHECK(may_delete("DELETE /dvr/a.mp4 HTTP/1.1\r\nHost: 192.168.3.1\r\nOrigin: http://localhost:8781\r\n\r\n"));
    CHECK(may_delete("DELETE /dvr/a.mp4 HTTP/1.1\r\nHost: 192.168.3.1\r\n\r\n"));
    CHECK(!may_delete("DELETE /dvr/a.mp4 HTTP/1.1\r\nHost: 192.168.3.1\r\nOrigin: https://evil.example\r\n\r\n"));
}

void server(const std::string& dir, bool mounted) {
    const std::string kOk = "Origin: http://localhost:5173\r\n";
    const std::string kPages = "Origin: https://gehee.github.io\r\n";
    const std::string kEvil = "Origin: https://evil.example\r\n";

    // The list: each recording's sidecar size, 0 with none.
    std::string r = ask("GET", "/api/recordings", kOk);
    CHECK(has(r, "HTTP/1.1 200"));
    CHECK(has(r, "\"name\":\"rec_b.mp4\",") && has(r, "\"telemetry\":30"));
    CHECK(has(r, "\"name\":\"rec_a.mp4\","));
    {
        // The card's room: a mount of its own, or none.
        const std::string b = body(r);
        unsigned long long fr = 0, tot = 0;
        if (mounted) {
            CHECK(b.rfind("{\"card\":true,\"free\":", 0) == 0);
            CHECK(std::sscanf(b.c_str(), "{\"card\":true,\"free\":%llu,\"total\":%llu,", &fr, &tot) == 2);
            CHECK(tot > 0 && fr > 0 && fr <= tot);
        } else {
            CHECK(b.rfind("{\"card\":false,\"free\":0,\"total\":0,\"recordings\":[", 0) == 0);
        }
    }
    {
        const size_t a = r.find("\"name\":\"rec_a.mp4\"");
        CHECK(a != std::string::npos && r.compare(r.find("\"telemetry\":", a), 14, "\"telemetry\":0,") == 0);
    }
    CHECK(has(r, "Access-Control-Allow-Origin: http://localhost:5173\r\n"));
    CHECK(has(r, "Vary: Origin\r\n"));
    CHECK(has(r, "Access-Control-Expose-Headers: Content-Range, Content-Length, Accept-Ranges\r\n"));
    r = ask("GET", "/api/recordings", kEvil);
    CHECK(has(r, "HTTP/1.1 200") && !has(r, "Access-Control-Allow-Origin") && has(r, "Vary: Origin"));
    r = ask("GET", "/api/recordings");
    CHECK(has(r, "HTTP/1.1 200") && !has(r, "Access-Control-Allow-Origin"));

    // The sidecar, whole and a range of it.
    r = ask("GET", "/dvr/rec_b.mp4.telemetry.jsonl", kPages);
    CHECK(has(r, "HTTP/1.1 200") && has(r, "Content-Type: application/x-ndjson\r\n"));
    CHECK(has(r, "Access-Control-Allow-Origin: https://gehee.github.io\r\n"));
    CHECK(body(r) == "{\"t\":0}\n{\"t\":1}\n{\"t\":2,\"x\":3}\n");
    r = ask("GET", "/dvr/rec_b.mp4.telemetry.jsonl", kOk + "Range: bytes=8-15\r\n");
    CHECK(has(r, "HTTP/1.1 206") && has(r, "Content-Range: bytes 8-15/30\r\n") && body(r) == "{\"t\":1}\n");
    CHECK(has(r, "Access-Control-Allow-Origin: http://localhost:5173\r\n"));
    r = ask("HEAD", "/dvr/rec_b.mp4.telemetry.jsonl", kOk);
    CHECK(has(r, "HTTP/1.1 200") && has(r, "Content-Length: 30\r\n") && body(r).empty());
    r = ask("GET", "/dvr/rec_b.mp4.telemetry.jsonl", kOk + "Range: bytes=100-\r\n");
    CHECK(has(r, "HTTP/1.1 416") && has(r, "Access-Control-Allow-Origin: http://localhost:5173"));
    r = ask("GET", "/dvr/rec_a.mp4.telemetry.jsonl", kOk);                  // none
    CHECK(has(r, "HTTP/1.1 404") && has(r, "Access-Control-Allow-Origin: http://localhost:5173"));
    r = ask("GET", "/dvr/sd.log.telemetry.jsonl", kOk);                    // not a recording's
    CHECK(has(r, "HTTP/1.1 404") && has(r, "Access-Control-Allow-Origin: http://localhost:5173"));
    r = ask("DELETE", "/dvr/rec_b.mp4.telemetry.jsonl");
    CHECK(has(r, "HTTP/1.1 404"));
    struct stat st;
    CHECK(stat((dir + "/rec_b.mp4.telemetry.jsonl").c_str(), &st) == 0);

    // The video, a range of it.
    r = ask("GET", "/dvr/rec_b.mp4", kOk + "Range: bytes=0-3\r\n");
    CHECK(has(r, "HTTP/1.1 206") && has(r, "Content-Type: video/mp4") && body(r) == "0123");
    CHECK(has(r, "Accept-Ranges: bytes") && has(r, "Access-Control-Allow-Origin: http://localhost:5173"));
    r = ask("GET", "/dvr/rec_b.mp4", kEvil + "Range: bytes=0-3\r\n");
    CHECK(has(r, "HTTP/1.1 206") && !has(r, "Access-Control-Allow-Origin"));

    // Preflights.
    r = ask("OPTIONS", "/dvr/rec_b.mp4", kOk + "Access-Control-Request-Method: GET\r\n"
                                                "Access-Control-Request-Headers: range\r\n"
                                                "Access-Control-Request-Private-Network: true\r\n");
    CHECK(has(r, "HTTP/1.1 204"));
    CHECK(has(r, "Access-Control-Allow-Origin: http://localhost:5173\r\n"));
    CHECK(has(r, "Access-Control-Allow-Methods: GET, HEAD, DELETE\r\n"));
    CHECK(has(r, "Access-Control-Allow-Headers: Range\r\n"));
    CHECK(has(r, "Access-Control-Max-Age: 600\r\n"));
    CHECK(has(r, "Access-Control-Allow-Private-Network: true\r\n"));
    r = ask("OPTIONS", "/api/recordings", kPages + "Access-Control-Request-Method: GET\r\n");
    CHECK(has(r, "HTTP/1.1 204") && has(r, "Access-Control-Allow-Origin: https://gehee.github.io"));
    CHECK(!has(r, "Private-Network"));
    CHECK(has(r, "Access-Control-Allow-Methods: GET, HEAD\r\n"));   // nothing to delete there
    r = ask("OPTIONS", "/dvr/rec_b.mp4", kEvil + "Access-Control-Request-Method: GET\r\n");
    CHECK(has(r, "HTTP/1.1 204") && !has(r, "Access-Control-Allow-"));
    r = ask("GET", "/", kOk);                                              // not the recordings (no Extension)
    CHECK(has(r, "HTTP/1.1 404") && !has(r, "Access-Control-") && !has(r, "Vary: Origin"));

    // The recording being written: listed, never handed out or deleted.
    r = ask("GET", "/api/recordings", kOk);
    {
        const size_t a = r.find("\"name\":\"rec_c.mp4\"");
        CHECK(a != std::string::npos && r.find("\"telemetry\":0,\"recording\":true,\"playable\":false}", a) != std::string::npos);
    }
    for (const char* m : {"GET", "HEAD", "DELETE"}) {
        r = ask(m, "/dvr/rec_c.mp4", kOk);
        CHECK(has(r, "HTTP/1.1 409") && has(r, "Access-Control-Allow-Origin: http://localhost:5173\r\n"));
    }
    r = ask("GET", "/dvr/rec_c.mp4.telemetry.jsonl", kOk + "Range: bytes=0-3\r\n");
    CHECK(has(r, "HTTP/1.1 409"));
    r = ask("GET", "/thumb/rec_c.mp4");
    CHECK(has(r, "HTTP/1.1 404"));
    CHECK(stat((dir + "/rec_c.mp4").c_str(), &st) == 0);

    // DELETE: from a foreign origin refused; the Companion's and the goggle's
    // own page's done, their replies (errors too) with the CORS headers.
    r = ask("OPTIONS", "/dvr/rec_b.mp4", kOk + "Access-Control-Request-Method: DELETE\r\n");
    CHECK(has(r, "HTTP/1.1 204") && has(r, "Access-Control-Allow-Methods: GET, HEAD, DELETE\r\n"));
    r = ask("OPTIONS", "/dvr/rec_b.mp4", kEvil + "Access-Control-Request-Method: DELETE\r\n");
    CHECK(has(r, "HTTP/1.1 204") && !has(r, "Access-Control-Allow-"));
    r = ask("DELETE", "/dvr/rec_b.mp4", kEvil);
    CHECK(has(r, "HTTP/1.1 403") && !has(r, "Access-Control-Allow-Origin"));
    CHECK(stat((dir + "/rec_b.mp4").c_str(), &st) == 0);
    r = ask("DELETE", "/dvr/rec_b.mp4", kOk);
    CHECK(has(r, "HTTP/1.1 200") && has(r, "{\"deleted\":\"rec_b.mp4\"}"));
    CHECK(has(r, "Access-Control-Allow-Origin: http://localhost:5173\r\n") && has(r, "Vary: Origin\r\n"));
    CHECK(stat((dir + "/rec_b.mp4").c_str(), &st) != 0 && stat((dir + "/rec_b.mp4.telemetry.jsonl").c_str(), &st) != 0);
    r = ask("DELETE", "/dvr/rec_b.mp4", kPages);                           // gone already
    CHECK(has(r, "HTTP/1.1 404") && has(r, "Access-Control-Allow-Origin: https://gehee.github.io\r\n"));
    r = ask("DELETE", "/dvr/sd.log", kOk);                                 // not a recording
    CHECK(has(r, "HTTP/1.1 404") && has(r, "Access-Control-Allow-Origin: http://localhost:5173\r\n"));
    CHECK(stat((dir + "/sd.log").c_str(), &st) == 0);
    r = ask("DELETE", "/dvr/rec_a.mp4", "Origin: http://127.0.0.1:" + std::to_string(kPort) + "\r\n");
    CHECK(has(r, "HTTP/1.1 200"));
    CHECK(stat((dir + "/rec_a.mp4").c_str(), &st) != 0);
}

// /thumb/: as found when the box makes them itself (the AR9311s', port kPort),
// made on asking otherwise (the VRX Pro's, kPort + 1).
void thumbs(const std::string& dir) {
    const std::string td = dir + "/.thumbs";
    mkdir(td.c_str(), 0755);
    std::ofstream(td + "/rec_a.mp4.jpg") << "JPEGA";
    utimbuf old{1000, 1000};                       // older than its recording
    utime((td + "/rec_a.mp4.jpg").c_str(), &old);

    std::string r = ask("GET", "/thumb/rec_a.mp4");
    CHECK(has(r, "HTTP/1.1 200") && has(r, "Content-Type: image/jpeg") && body(r) == "JPEGA");
    r = ask("GET", "/thumb/rec_b.mp4");                                   // none: no 202
    CHECK(has(r, "HTTP/1.1 404"));
    r = ask("GET", "/thumb/sd.log");
    CHECK(has(r, "HTTP/1.1 404"));
    {
        std::lock_guard<std::mutex> lk(made_m);
        CHECK(made.empty());
    }

    r = ask("GET", "/thumb/rec_b.mp4", "", kPort + 1);                    // none yet: made, come back
    CHECK(has(r, "HTTP/1.1 202") && has(r, "Retry-After: 1\r\n"));
    r = ask("GET", "/thumb/rec_a.mp4", "", kPort + 1);                    // older than its recording
    CHECK(has(r, "HTTP/1.1 202"));
    {
        std::lock_guard<std::mutex> lk(made_m);
        CHECK(made.size() == 2 && made[0] == "rec_b.mp4" && made[1] == "rec_a.mp4");
    }
    utime((td + "/rec_a.mp4.jpg").c_str(), nullptr);                       // remade
    r = ask("GET", "/thumb/rec_a.mp4", "", kPort + 1);
    CHECK(has(r, "HTTP/1.1 200") && body(r) == "JPEGA" && has(r, "Cache-Control: max-age=3600"));
    r = ask("GET", "/api/recordings", "", kPort + 1);                      // the same list on both
    CHECK(has(r, "HTTP/1.1 200") && has(r, "\"name\":\"rec_b.mp4\","));
}

} // namespace

// A connection asking for path, its request sent: the caller reads.
int open_ask(const std::string& path, const std::string& headers = "", int port = kPort) {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const int small = 16 << 10;   // a slow reader's: the server's socket fills soon
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &small, sizeof(small));
    if (connect(fd, (sockaddr*)&a, sizeof(a)) != 0) { close(fd); return -1; }
    const std::string req = "GET " + path + " HTTP/1.1\r\nHost: x\r\n" + headers + "\r\n";
    if (send(fd, req.data(), req.size(), 0) < 0) {}
    return fd;
}
// Up to n bytes from fd (fewer at its end).
std::string take(int fd, size_t n) {
    std::string r;
    char buf[4096];
    while (r.size() < n) {
        const ssize_t k = recv(fd, buf, std::min(sizeof(buf), n - r.size()), 0);
        if (k <= 0) break;
        r.append(buf, (size_t)k);
    }
    return r;
}
std::string pattern(size_t n) {
    std::string b(n, '\0');
    for (size_t i = 0; i < n; i++) b[i] = (char)(i * 13 + i / 4093);
    return b;
}

// File bodies on the sender thread (sendfile): several at once, a slow
// reader holding up nobody, a recording deleted mid-transfer still sent
// whole, a stop with a transfer held, and the chunked path (read_ahead 0) the
// same bytes.
void transfers(const std::string& dir, httpd::Options opt) {
    const std::string big = pattern(6u << 20);
    std::ofstream(dir + "/many.mp4", std::ios::binary) << big;
    {
        // Six ranges at once (the Companion's reads, a browser's six), and
        // the list asked meanwhile.
        std::vector<std::string> got(6);
        std::vector<std::thread> ts;
        for (int i = 0; i < 6; i++)
            ts.emplace_back([&, i] {
                const size_t a = (size_t)i << 20;
                got[i] = ask("GET", "/dvr/many.mp4",
                             "Range: bytes=" + std::to_string(a) + "-" + std::to_string(a + (1u << 20) - 1) + "\r\n");
            });
        const std::string list = ask("GET", "/api/recordings");
        for (auto& t : ts) t.join();
        CHECK(has(list, "\"many.mp4\""));
        for (int i = 0; i < 6; i++)
            CHECK(has(got[i], "HTTP/1.1 206") && body(got[i]) == big.substr((size_t)i << 20, 1u << 20));
    }
    {
        // A reader that stops reading: another transfer goes by meanwhile.
        const int slow = open_ask("/dvr/many.mp4");
        const std::string head = take(slow, 70000);
        CHECK(has(head, "HTTP/1.1 200") && has(head, "Content-Length: 6291456\r\n"));
        const auto t0 = std::chrono::steady_clock::now();
        const std::string r = ask("GET", "/dvr/many.mp4", "Range: bytes=-2000000\r\n");
        CHECK(body(r) == big.substr(big.size() - 2000000));
        CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5));
        // Deleted while it is sent: the open file goes on to its end.
        unlink((dir + "/many.mp4").c_str());
        const std::string rest = head + take(slow, big.size() * 2);
        close(slow);
        CHECK(body(rest) == big);
    }
    {
        // Stopped with a transfer held: stop() returns, the client sees the end.
        httpd::Server s;
        std::ofstream(dir + "/held.mp4", std::ios::binary) << big;
        CHECK(s.start(kPort + 2, httpd::Dvr(), nullptr, opt));
        const int fd = open_ask("/dvr/held.mp4", "", kPort + 2);
        CHECK(has(take(fd, 30000), "HTTP/1.1 200"));
        const auto t0 = std::chrono::steady_clock::now();
        s.stop();
        CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(3));
        CHECK(take(fd, big.size() * 2).size() < big.size());
        close(fd);
        unlink((dir + "/held.mp4").c_str());
    }
}

int main() {
    rules();

    char tmpl[] = "/tmp/web_dvr_test.XXXXXX";
    const char* env = std::getenv("WEB_DVR_TEST_DIR");
    const bool mounted = env && *env;
    const std::string dir = mounted ? env : mkdtemp(tmpl);
    dvr_lib::set_dir(dir);
    std::ofstream(dir + "/rec_a.mp4") << "abcdefgh";
    std::ofstream(dir + "/rec_b.mp4") << "0123456789";
    std::ofstream(dir + "/rec_b.mp4.telemetry.jsonl") << "{\"t\":0}\n{\"t\":1}\n{\"t\":2,\"x\":3}\n";
    std::ofstream(dir + "/sd.log") << "log";
    std::ofstream(dir + "/rec_c.mp4") << "being written";
    std::ofstream(dir + "/rec_c.mp4.telemetry.jsonl") << "{\"t\":0}\n";
    httpd::Dvr found;                                  // an AR9311's: thumbnails as found
    found.active = [] { return std::string("rec_c.mp4"); };
    httpd::Dvr asked = found;                          // the VRX Pro's: made on asking
    asked.make_thumbnail = [](const std::string& n) { std::lock_guard<std::mutex> lk(made_m); made.push_back(n); };
    httpd::Options small;                              // the AR9311s' sizes
    small.max_clients = 8;
    small.file_chunk = 64u << 10;
    small.sndbuf = 128 << 10;
    small.send_budget = 1 << 20;
    httpd::Server s1, s2;
    if (!s1.start(kPort, found, nullptr, small) || !s2.start(kPort + 1, asked)) {
        std::printf("FAIL: cannot listen on %d, %d\n", kPort, kPort + 1);
        return 1;
    }
    {
        // Bigger than the AR9311s' chunks (64 KiB): whole, and a range across them.
        std::string big(300000, '\0');
        for (size_t i = 0; i < big.size(); i++) big[i] = (char)(i * 7 + i / 251);
        std::ofstream(dir + "/big.mp4", std::ios::binary) << big;
        std::string r = ask("GET", "/dvr/big.mp4");
        CHECK(has(r, "HTTP/1.1 200") && has(r, "Content-Length: 300000\r\n") && body(r) == big);
        r = ask("GET", "/dvr/big.mp4", "Range: bytes=60000-200000\r\n");
        CHECK(has(r, "HTTP/1.1 206") && body(r) == big.substr(60000, 140001));
        unlink((dir + "/big.mp4").c_str());
    }
    transfers(dir, small);
    {
        // The chunked path (no sender thread): the same bytes.
        httpd::Options chunked = small;
        chunked.read_ahead = 0;
        httpd::Server s3;
        CHECK(s3.start(kPort + 3, found, nullptr, chunked));
        const std::string big = pattern(1000000);
        std::ofstream(dir + "/chunked.mp4", std::ios::binary) << big;
        std::string r = ask("GET", "/dvr/chunked.mp4", "", kPort + 3);
        CHECK(has(r, "HTTP/1.1 200") && body(r) == big);
        r = ask("GET", "/dvr/chunked.mp4", "Range: bytes=70000-899999\r\n", kPort + 3);
        CHECK(has(r, "HTTP/1.1 206") && body(r) == big.substr(70000, 830000));
        s3.stop();
        unlink((dir + "/chunked.mp4").c_str());
    }
    thumbs(dir);
    server(dir, mounted);
    s1.stop();
    s2.stop();
    if (!mounted && std::system(("rm -rf " + dir).c_str()) != 0) {}

    if (fails) { std::printf("web_dvr_test: %d failed\n", fails); return 1; }
    std::printf("web_dvr_test: ok\n");
    return 0;
}
