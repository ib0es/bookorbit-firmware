// Host unit tests for user-configured extra HTTP headers.  Run: test/host/run.sh
#include "core/extra_headers.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace ExtraHeaders;

static int g_failed = 0, g_checks = 0;
#define CHECK(cond)                                                  \
    do {                                                             \
        g_checks++;                                                  \
        if (!(cond)) {                                               \
            g_failed++;                                              \
            printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                            \
    } while (0)

static void testParse() {
    printf("parse\n");
    std::vector<Header> h;
    int line = -1;

    CHECK(parse("", h, &line) == ParseError::None && h.empty() && line == 0);

    // Cloudflare Access service token, CRLF, blank and comment lines, padding.
    CHECK(parse("# Cloudflare Access\r\nCF-Access-Client-Id:  abc.access \r\n\r\n  CF-Access-Client-Secret: s3cr:et\n",
                h, &line) == ParseError::None);
    CHECK(h.size() == 2);
    CHECK(h[0].name == "CF-Access-Client-Id" && h[0].value == "abc.access");
    CHECK(h[1].name == "CF-Access-Client-Secret" && h[1].value == "s3cr:et");   // only the first ':' splits

    CHECK(parse("X-Empty:", h) == ParseError::None && h.size() == 1 && h[0].value.empty());

    CHECK(parse("A: 1\nno colon here\nB: 2", h, &line) == ParseError::NoColon && line == 2 && h.empty());
    CHECK(parse(": value", h, &line) == ParseError::BadName && line == 1);
    CHECK(parse("Bad Name: x", h) == ParseError::BadName);
    CHECK(parse("Bad(Name): x", h) == ParseError::BadName);
    CHECK(parse(std::string(kMaxNameLen + 1, 'a') + ": x", h) == ParseError::BadName);
    CHECK(parse(std::string(kMaxNameLen, 'a') + ": x", h) == ParseError::None);

    CHECK(parse(std::string("X: a\x01"
                            "b"),
                h) == ParseError::BadValue);
    CHECK(parse(std::string("X: a\x7f"), h) == ParseError::BadValue);
    CHECK(parse("X: a\tb", h) == ParseError::None && h[0].value == "a\tb");
    CHECK(parse("X: " + std::string(kMaxValueLen + 1, 'v'), h) == ParseError::BadValue);

    CHECK(parse("Authorization: Bearer x", h) == ParseError::Reserved);
    CHECK(parse("host: other", h) == ParseError::Reserved);
    CHECK(parse("Cookie: a=b", h) == ParseError::Reserved);

    std::string many;
    for (size_t i = 0; i <= kMaxHeaders; i++) many += "X-" + std::to_string(i) + ": v\n";
    CHECK(parse(many, h, &line) == ParseError::TooMany && line == (int)kMaxHeaders + 1 && h.empty());
    CHECK(parse(std::string(kMaxTotalLen + 1, '#'), h) == ParseError::TooLong);
}

static void testSameOrigin() {
    printf("sameOrigin\n");
    const std::string srv = "https://books.example.com";
    CHECK(sameOrigin(srv, "https://books.example.com/api/v1/health"));
    CHECK(sameOrigin(srv + "/", "https://BOOKS.example.com:443/api/v1/opds?x=1"));
    CHECK(sameOrigin("https://books.example.com:8443/", "https://books.example.com:8443/a"));
    CHECK(!sameOrigin(srv, "https://books.example.com:8443/a"));
    CHECK(!sameOrigin(srv, "http://books.example.com/a"));              // scheme change
    CHECK(!sameOrigin(srv, "https://cdn.example.com/cover.jpg"));        // another host
    CHECK(!sameOrigin(srv, "https://books.example.com.evil.net/a"));
    CHECK(!sameOrigin(srv, "https://user@evil.net/a"));
    CHECK(sameOrigin(srv, "https://user:pw@books.example.com/a"));       // userinfo is not the host
    CHECK(!sameOrigin(srv, "/api/v1/health"));                           // relative: caller builds the URL first
    CHECK(sameOrigin("192.168.1.10:3000", "http://192.168.1.10:3000/api"));   // no scheme = http
    CHECK(!sameOrigin("192.168.1.10:3000", "http://192.168.1.10/api"));
    CHECK(sameOrigin("http://[fd00::1]:3000", "http://[FD00::1]:3000/x"));
    CHECK(!sameOrigin("ftp://books.example.com", "ftp://books.example.com/x"));
    CHECK(!sameOrigin("", "https://books.example.com/"));
}

int main() {
    testParse();
    testSameOrigin();
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
