#pragma once

// Extra HTTP request headers for the Book Orbit server, set by the user (web
// flasher, device web portal or config.json). They let the reader pass an
// authenticating reverse proxy in front of the server, e.g. Cloudflare Access
// service tokens (CF-Access-Client-Id / CF-Access-Client-Secret) or a Pangolin
// / oauth2-proxy header.
//
// Stored as one string of "Name: value" lines (\n or \r\n). Pure logic, host-
// tested in test/host/test_extra_headers.cpp; BookOrbitClient applies them.

#include <string>
#include <vector>

namespace ExtraHeaders {

// Limits keep the NVS entry and the request small (NVS strings may be ~4000 bytes).
constexpr size_t kMaxHeaders = 8;
constexpr size_t kMaxNameLen = 64;
constexpr size_t kMaxValueLen = 512;
constexpr size_t kMaxTotalLen = 2048;

struct Header {
    std::string name;
    std::string value;
};

enum class ParseError {
    None = 0,
    TooLong,       // the whole text is over kMaxTotalLen
    TooMany,       // more than kMaxHeaders lines
    NoColon,       // a non-empty line without "Name:"
    BadName,       // empty or not an RFC 9110 token, or over kMaxNameLen
    BadValue,      // a control character in the value, or over kMaxValueLen
    Reserved,      // a header the client sets itself (Authorization, Host, ...)
};

// Parses the stored text. Blank lines and lines starting with '#' are skipped;
// names and values are trimmed. On error `out` is left empty, so nothing half
// parsed is ever sent; `errorLine` (1-based) names the line at fault.
ParseError parse(const std::string& text, std::vector<Header>& out, int* errorLine = nullptr);

// Headers the client sets itself and that must not be overridden.
bool isReserved(const std::string& name);

// True when `requestUrl` goes to the same scheme, host and port as the
// configured `serverAddress` (an address without a scheme is http://). Extra
// headers are sent only then, so a credential never follows an OPDS link or a
// redirect to another host.
bool sameOrigin(const std::string& serverAddress, const std::string& requestUrl);

}  // namespace ExtraHeaders
