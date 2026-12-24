#pragma once
// Copy to include/secrets.h (ignored by git) and fill in. Every value can also
// be set at runtime from /config.json on the SD card or in Settings.
#define DEFAULT_WIFI_SSID ""
#define DEFAULT_WIFI_PASSWORD ""
#define DEFAULT_BOOKORBIT_HOST ""   // e.g. "http://192.168.1.100:3000"
#define DEFAULT_BOOKORBIT_USER ""
#define DEFAULT_BOOKORBIT_PASS ""
#define DEFAULT_BOOKORBIT_TOKEN ""
// Extra request headers, "Name: value" lines, e.g. for Cloudflare Access:
// "CF-Access-Client-Id: <id>.access\nCF-Access-Client-Secret: <secret>"
#define DEFAULT_BOOKORBIT_HTTP_HEADERS ""
