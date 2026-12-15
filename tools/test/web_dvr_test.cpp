// Host test of the DVR recordings as the web server hands them out
// (web/webstream.cpp, web/cors.hpp): to the fpvOS Companion, a page on another
// origin that copies a recording and its HUD sidecar over the VRX Pro's USB
// network. web_cors's rules on their own, then the server itself on a
// loopback port with a DVR folder of its own: the sidecar with a range, the
// list's "telemetry" and the card's room, CORS for the Companion's origins
// only, the preflight, and DELETE from the Companion but no other origin.
//   ctest -R web_dvr_test (cmake -DKESTREL_TESTS=ON)
// WEB_DVR_TEST_DIR: an empty folder that is a mount of its own (a tmpfs) to
// check "free" and "total" too; otherwise a folder in /tmp, "card": false.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

#include "dvr/dvr_library.hpp"
#include "web/cors.hpp"
#include "web/webstream.hpp"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

namespace {

const int kPort = 18931;

// One request, the whole reply (the server closes after each).
std::string ask(const std::string& method, const std::string& path, const std::string& headers = "") {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(kPort);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (sockaddr*)&a, sizeof(a)) != 0) { close(fd); return ""; }
    const std::string req = method + " " + path + " HTTP/1.1\r\nHost: 127.0.0.1:" +
                            std::to_string(kPort) + "\r\n" + headers + "\r\n";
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
    r = ask("GET", "/api/theme", kOk);                                     // not the recordings
    CHECK(has(r, "HTTP/1.1 200") && !has(r, "Access-Control-") && !has(r, "Vary: Origin"));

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

} // namespace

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
    if (!WebStream::instance().start(kPort)) { std::printf("FAIL: cannot listen on %d\n", kPort); return 1; }
    server(dir, mounted);
    WebStream::instance().stop();
    if (!mounted && std::system(("rm -rf " + dir).c_str()) != 0) {}

    if (fails) { std::printf("web_dvr_test: %d failed\n", fails); return 1; }
    std::printf("web_dvr_test: ok\n");
    return 0;
}
