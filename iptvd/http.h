// libcurl wrapper: small GETs into memory (API, posters) and streaming GETs
// with access to the status and headers before the body (downloads).
#pragma once

#include <atomic>
#include <functional>
#include <map>
#include <string>
#include <string_view>

namespace iptv {

constexpr const char *kUserAgent = "IPTVSmartersPro";

void http_global_init();
void http_global_cleanup();

struct HttpOptions {
	long connect_timeout = 15; // seconds
	long read_timeout = 60;    // seconds without receiving any byte
	int retries = 0;           // extra attempts on connect errors and 429/5xx
	size_t max_body = 0;       // 0 = unlimited; larger bodies fail
	bool compressed = true;    // accept gzip/deflate (never for downloads)
};

struct HttpResponse {
	long status = 0;
	std::string body;
	std::string error; // empty on transport success (status may still be >= 400)
	bool ok() const { return error.empty() && status >= 200 && status < 300; }
	// "HTTP 404", "Timed out", ... for messages.
	std::string describe() const;
};

// `cancel` (optional) aborts the transfer and any retry wait when set.
HttpResponse http_get(const std::string &url, const HttpOptions &opt,
    const std::atomic<bool> *cancel = nullptr);

using HeaderMap = std::map<std::string, std::string>; // lower-case names

struct StreamHandlers {
	// Called once with the final response's status and headers, before the
	// first body byte (or after the transfer if there is no body). Return
	// false to abort.
	std::function<bool(long status, const HeaderMap &headers)> on_headers;
	// Return false to abort.
	std::function<bool(const char *data, size_t len)> on_data;
	// Polled about once a second even when no data arrives; true aborts.
	std::function<bool()> should_abort;
};

struct StreamResult {
	long status = 0;
	bool aborted = false;  // a handler asked to stop
	bool transport_ok = true;
	bool partial = false;  // the connection ended before the announced length
	std::string error;     // short description when !transport_ok
};

// GET `url`, asking for bytes from `range_from` onwards when it is >= 0.
// Never sends Accept-Encoding other than identity, so byte counts are file offsets.
StreamResult http_stream(const std::string &url, long long range_from, const HttpOptions &opt,
    const StreamHandlers &handlers);

std::string url_escape(std::string_view s);

} // namespace iptv
