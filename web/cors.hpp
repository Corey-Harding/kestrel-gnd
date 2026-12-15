#ifndef WEB_CORS_HPP
#define WEB_CORS_HPP

// Who else may read the DVR recordings: the fpvOS Companion, a web page that
// copies a recording (and its HUD sidecar) to the computer over the VRX Pro's
// USB network (192.168.3.1, fpvOS S30usbgadget). It is served from another
// origin, so the browser lets it read /api/recordings and /dvr/<name> only
// when the reply names its origin. Only its origins, never "*": any website
// open on a computer plugged into the goggle could otherwise read them.
//
//   http://localhost[:port], http://127.0.0.1[:port]   the Companion in development
//   https://gehee.github.io                             the Companion published
//
// GET and HEAD, and on /dvr/ DELETE too (the Companion's gallery deletes
// recordings); a page on any other origin is refused all of them.
// Header only, so tools/test/web_cors_test.cpp checks it without the server.

#include <algorithm>
#include <cctype>
#include <string>

namespace web_cors {

// A request header's value ("" when it has none), its name lower-case.
// `req` is the request as read, request line and headers.
inline std::string header(const std::string& req, const char* lname) {
    std::string low = req;
    std::transform(low.begin(), low.end(), low.begin(), [](unsigned char ch) { return (char)tolower(ch); });
    const std::string key = std::string("\r\n") + lname + ":";
    const size_t eoh = low.find("\r\n\r\n");
    size_t p = low.find(key);
    if (p == std::string::npos || (eoh != std::string::npos && p >= eoh)) return "";
    p += key.size();
    size_t e = req.find("\r\n", p);
    if (e == std::string::npos) e = req.size();
    while (p < e && (req[p] == ' ' || req[p] == '\t')) p++;
    while (e > p && (req[e - 1] == ' ' || req[e - 1] == '\t')) e--;
    return req.substr(p, e - p);
}

// One of the Companion's origins, exactly (the scheme and host as browsers
// send them, lower-case; a port only on the local two).
inline bool companion_origin(const std::string& o) {
    if (o == "https://gehee.github.io") return true;
    for (const char* h : {"http://localhost", "http://127.0.0.1"}) {
        const std::string b = h;
        if (o.compare(0, b.size(), b) != 0) continue;
        if (o.size() == b.size()) return true;
        if (o[b.size()] != ':' || o.size() == b.size() + 1 || o.size() > b.size() + 6) return false;
        for (size_t i = b.size() + 1; i < o.size(); i++)
            if (!isdigit((unsigned char)o[i])) return false;
        return true;
    }
    return false;
}

// The headers a reply to a GET or HEAD of the recordings carries (each ending
// "\r\n"): the request's own origin when it is the Companion's. Vary: Origin
// always - the reply depends on it.
inline std::string reply_headers(const std::string& req) {
    std::string h = "Vary: Origin\r\n";
    const std::string o = header(req, "origin");
    if (companion_origin(o))
        h += "Access-Control-Allow-Origin: " + o +
             "\r\nAccess-Control-Expose-Headers: Content-Range, Content-Length, Accept-Ranges\r\n";
    return h;
}

// The whole reply to an OPTIONS preflight of the recordings: 204, allowing
// `methods` ("GET, HEAD", or with DELETE on /dvr/) with a Range header to the
// Companion's origins (a foreign one gets the 204 without them, which the
// browser takes as a no). Chrome's private network access asks too (the
// goggle is on a private address), with Access-Control-Request-Private-Network.
inline std::string preflight(const std::string& req, const char* methods) {
    std::string r = "HTTP/1.1 204 No Content\r\n" + reply_headers(req);
    if (companion_origin(header(req, "origin"))) {
        r += std::string("Access-Control-Allow-Methods: ") + methods + "\r\n"
             "Access-Control-Allow-Headers: Range\r\n"
             "Access-Control-Max-Age: 600\r\n";
        if (header(req, "access-control-request-private-network") == "true")
            r += "Access-Control-Allow-Private-Network: true\r\n";
    }
    return r + "Content-Length: 0\r\nConnection: close\r\n\r\n";
}

// A request from this server's own pages, or not from a page at all: no
// Origin, or one naming the host it was sent to.
inline bool same_origin(const std::string& req) {
    const std::string o = header(req, "origin");
    if (o.empty()) return true;
    const std::string host = header(req, "host");
    return !host.empty() && (o == "http://" + host || o == "https://" + host);
}

// Who may DELETE a recording: this server's own pages and the Companion. A
// browser preflights a cross-origin DELETE (allowed above to the Companion
// only) anyway; this refuses one from anything that skips that.
inline bool may_delete(const std::string& req) {
    return same_origin(req) || companion_origin(header(req, "origin"));
}

} // namespace web_cors

#endif
