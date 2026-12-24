#include "extra_headers.h"

#include <cctype>

namespace ExtraHeaders {
namespace {

std::string trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t')) b++;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t')) e--;
    return s.substr(b, e - b);
}

std::string lower(const std::string& s) {
    std::string out(s);
    for (char& c : out) c = (char)std::tolower((unsigned char)c);
    return out;
}

// RFC 9110 token characters.
bool isTokenChar(char c) {
    if (std::isalnum((unsigned char)c)) return true;
    switch (c) {
        case '!':
        case '#':
        case '$':
        case '%':
        case '&':
        case '\'':
        case '*':
        case '+':
        case '-':
        case '.':
        case '^':
        case '_':
        case '`':
        case '|':
        case '~':
            return true;
        default:
            return false;
    }
}

struct Origin {
    std::string scheme, host;
    int port = 0;
    bool ok = false;
};

Origin parseOrigin(const std::string& raw, bool defaultHttp) {
    Origin o;
    std::string s = trim(raw);
    size_t p = s.find("://");
    if (p == std::string::npos) {
        if (!defaultHttp) return o;
        o.scheme = "http";
        p = 0;
    } else {
        o.scheme = lower(s.substr(0, p));
        p += 3;
    }
    if (o.scheme != "http" && o.scheme != "https") return o;
    size_t end = s.find_first_of("/?#", p);
    std::string authority = s.substr(p, end == std::string::npos ? std::string::npos : end - p);
    // Userinfo ("user:pass@host") is never part of the origin.
    size_t at = authority.rfind('@');
    if (at != std::string::npos) authority = authority.substr(at + 1);
    std::string host = authority;
    std::string port;
    if (!authority.empty() && authority[0] == '[') {   // [IPv6]:port
        size_t close = authority.find(']');
        if (close == std::string::npos) return o;
        host = authority.substr(0, close + 1);
        if (close + 1 < authority.size()) {
            if (authority[close + 1] != ':') return o;
            port = authority.substr(close + 2);
        }
    } else {
        size_t colon = authority.rfind(':');
        if (colon != std::string::npos) {
            host = authority.substr(0, colon);
            port = authority.substr(colon + 1);
        }
    }
    if (host.empty()) return o;
    o.host = lower(host);
    if (port.empty()) {
        o.port = o.scheme == "https" ? 443 : 80;
    } else {
        int n = 0;
        for (char c : port) {
            if (!std::isdigit((unsigned char)c)) return o;
            n = n * 10 + (c - '0');
            if (n > 65535) return o;
        }
        o.port = n;
    }
    o.ok = true;
    return o;
}

}  // namespace

bool isReserved(const std::string& name) {
    static const char* kReserved[] = {"authorization",   "host",       "content-length",
                                      "content-type",    "connection", "transfer-encoding",
                                      "accept-encoding", "cookie",     "user-agent"};
    const std::string n = lower(name);
    for (const char* r : kReserved)
        if (n == r) return true;
    return false;
}

ParseError parse(const std::string& text, std::vector<Header>& out, int* errorLine) {
    out.clear();
    if (errorLine) *errorLine = 0;
    if (text.size() > kMaxTotalLen) return ParseError::TooLong;

    std::vector<Header> parsed;
    size_t pos = 0;
    int lineNo = 0;
    while (pos <= text.size()) {
        size_t nl = text.find('\n', pos);
        std::string line = text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        pos = nl == std::string::npos ? text.size() + 1 : nl + 1;
        lineNo++;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::string t = trim(line);
        if (t.empty() || t[0] == '#') continue;

        auto fail = [&](ParseError e) {
            if (errorLine) *errorLine = lineNo;
            out.clear();
            return e;
        };
        size_t colon = t.find(':');
        if (colon == std::string::npos) return fail(ParseError::NoColon);
        Header h{trim(t.substr(0, colon)), trim(t.substr(colon + 1))};
        if (h.name.empty() || h.name.size() > kMaxNameLen) return fail(ParseError::BadName);
        for (char c : h.name)
            if (!isTokenChar(c)) return fail(ParseError::BadName);
        if (h.value.size() > kMaxValueLen) return fail(ParseError::BadValue);
        for (char c : h.value) {
            const unsigned char u = (unsigned char)c;
            if ((u < 0x20 && c != '\t') || u == 0x7f) return fail(ParseError::BadValue);
        }
        if (isReserved(h.name)) return fail(ParseError::Reserved);
        if (parsed.size() >= kMaxHeaders) return fail(ParseError::TooMany);
        parsed.push_back(std::move(h));
    }
    out = std::move(parsed);
    return ParseError::None;
}

bool sameOrigin(const std::string& serverAddress, const std::string& requestUrl) {
    const Origin server = parseOrigin(serverAddress, true);
    const Origin req = parseOrigin(requestUrl, false);
    return server.ok && req.ok && server.scheme == req.scheme && server.host == req.host && server.port == req.port;
}

}  // namespace ExtraHeaders
