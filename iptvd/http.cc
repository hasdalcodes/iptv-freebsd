#include "http.h"

#include <curl/curl.h>

#include <chrono>
#include <cstring>
#include <memory>
#include <thread>

namespace iptv {

void
http_global_init()
{
	curl_global_init(CURL_GLOBAL_DEFAULT);
}

void
http_global_cleanup()
{
	curl_global_cleanup();
}

namespace {

struct CurlDeleter {
	void operator()(CURL *c) const { curl_easy_cleanup(c); }
};
struct SlistDeleter {
	void operator()(curl_slist *l) const { curl_slist_free_all(l); }
};
using CurlPtr = std::unique_ptr<CURL, CurlDeleter>;
using SlistPtr = std::unique_ptr<curl_slist, SlistDeleter>;

std::string
short_error(CURLcode code)
{
	switch (code) {
	case CURLE_OPERATION_TIMEDOUT:
		return "Timed out";
	case CURLE_PARTIAL_FILE:
	case CURLE_RECV_ERROR:
	case CURLE_SEND_ERROR:
	case CURLE_GOT_NOTHING:
		return "Connection dropped";
	case CURLE_COULDNT_CONNECT:
	case CURLE_COULDNT_RESOLVE_HOST:
	case CURLE_COULDNT_RESOLVE_PROXY:
		return "Connection error";
	default:
		return curl_easy_strerror(code);
	}
}

bool
is_retryable(CURLcode code, long status)
{
	if (code == CURLE_COULDNT_CONNECT || code == CURLE_COULDNT_RESOLVE_HOST || code == CURLE_GOT_NOTHING)
		return true;
	return code == CURLE_OK && (status == 429 || status == 500 || status == 502 || status == 503 || status == 504);
}

void
common_setup(CURL *c, const std::string &url, const HttpOptions &opt)
{
	curl_easy_setopt(c, CURLOPT_URL, url.c_str());
	curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
	curl_easy_setopt(c, CURLOPT_MAXREDIRS, 10L);
	curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "http,https");
	curl_easy_setopt(c, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
	curl_easy_setopt(c, CURLOPT_USERAGENT, kUserAgent);
	curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, opt.connect_timeout);
	// A read timeout: fail when fewer than 1 byte/s arrive for read_timeout seconds.
	curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1L);
	curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, opt.read_timeout);
	curl_easy_setopt(c, CURLOPT_TCP_KEEPALIVE, 1L);
}

bool
sleep_unless_cancelled(int seconds, const std::atomic<bool> *cancel)
{
	auto until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
	while (std::chrono::steady_clock::now() < until) {
		if (cancel && cancel->load())
			return false;
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
	}
	return true;
}

struct MemCtx {
	std::string *body;
	size_t max;
	bool too_big = false;
	const std::atomic<bool> *cancel;
};

size_t
mem_write(char *ptr, size_t size, size_t nmemb, void *ud)
{
	auto *ctx = static_cast<MemCtx *>(ud);
	size_t n = size * nmemb;
	if (ctx->max && ctx->body->size() + n > ctx->max) {
		ctx->too_big = true;
		return 0;
	}
	ctx->body->append(ptr, n);
	return n;
}

int
mem_progress(void *ud, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
	auto *ctx = static_cast<MemCtx *>(ud);
	return (ctx->cancel && ctx->cancel->load()) ? 1 : 0;
}

} // namespace

std::string
HttpResponse::describe() const
{
	if (!error.empty())
		return error;
	if (status < 200 || status >= 300)
		return "HTTP " + std::to_string(status);
	return "OK";
}

HttpResponse
http_get(const std::string &url, const HttpOptions &opt, const std::atomic<bool> *cancel)
{
	HttpResponse resp;
	for (int attempt = 0;; attempt++) {
		resp = HttpResponse();
		CurlPtr c(curl_easy_init());
		if (!c) {
			resp.error = "curl init failed";
			return resp;
		}
		common_setup(c.get(), url, opt);
		SlistPtr headers(curl_slist_append(nullptr, "Accept: */*"));
		curl_easy_setopt(c.get(), CURLOPT_HTTPHEADER, headers.get());
		if (opt.compressed)
			curl_easy_setopt(c.get(), CURLOPT_ACCEPT_ENCODING, "");
		MemCtx ctx{ &resp.body, opt.max_body, false, cancel };
		curl_easy_setopt(c.get(), CURLOPT_WRITEFUNCTION, mem_write);
		curl_easy_setopt(c.get(), CURLOPT_WRITEDATA, &ctx);
		curl_easy_setopt(c.get(), CURLOPT_XFERINFOFUNCTION, mem_progress);
		curl_easy_setopt(c.get(), CURLOPT_XFERINFODATA, &ctx);
		curl_easy_setopt(c.get(), CURLOPT_NOPROGRESS, 0L);
		CURLcode code = curl_easy_perform(c.get());
		curl_easy_getinfo(c.get(), CURLINFO_RESPONSE_CODE, &resp.status);
		if (ctx.too_big)
			resp.error = "Response too large";
		else if (code == CURLE_ABORTED_BY_CALLBACK)
			resp.error = "Cancelled";
		else if (code != CURLE_OK)
			resp.error = short_error(code);
		if (resp.error.empty() && resp.status >= 200 && resp.status < 300)
			return resp;
		if (attempt >= opt.retries || ctx.too_big || !is_retryable(code, resp.status))
			return resp;
		if (!sleep_unless_cancelled(1 << attempt, cancel))
			return resp;
	}
}

namespace {

struct StreamCtx {
	CURL *curl;
	const StreamHandlers *h;
	HeaderMap headers;
	bool headers_done = false;
	bool aborted = false;

	bool deliver_headers()
	{
		if (headers_done)
			return !aborted;
		headers_done = true;
		long status = 0;
		curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
		if (h->on_headers && !h->on_headers(status, headers))
			aborted = true;
		return !aborted;
	}
};

size_t
stream_header(char *buf, size_t size, size_t nitems, void *ud)
{
	auto *ctx = static_cast<StreamCtx *>(ud);
	size_t n = size * nitems;
	std::string_view line(buf, n);
	while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
		line.remove_suffix(1);
	if (line.rfind("HTTP/", 0) == 0) {
		ctx->headers.clear(); // a new response (redirect or final)
		return n;
	}
	size_t colon = line.find(':');
	if (colon == std::string_view::npos)
		return n;
	std::string name(line.substr(0, colon));
	for (auto &ch : name)
		ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
	std::string_view value = line.substr(colon + 1);
	while (!value.empty() && (value.front() == ' ' || value.front() == '\t'))
		value.remove_prefix(1);
	ctx->headers[name] = std::string(value);
	return n;
}

size_t
stream_write(char *ptr, size_t size, size_t nmemb, void *ud)
{
	auto *ctx = static_cast<StreamCtx *>(ud);
	size_t n = size * nmemb;
	if (!ctx->deliver_headers())
		return 0;
	if (ctx->h->on_data && !ctx->h->on_data(ptr, n)) {
		ctx->aborted = true;
		return 0;
	}
	return n;
}

int
stream_progress(void *ud, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
	auto *ctx = static_cast<StreamCtx *>(ud);
	if (ctx->h->should_abort && ctx->h->should_abort()) {
		ctx->aborted = true;
		return 1;
	}
	return 0;
}

} // namespace

StreamResult
http_stream(const std::string &url, long long range_from, const HttpOptions &opt, const StreamHandlers &handlers)
{
	StreamResult res;
	CurlPtr c(curl_easy_init());
	if (!c) {
		res.transport_ok = false;
		res.error = "curl init failed";
		return res;
	}
	common_setup(c.get(), url, opt);
	SlistPtr headers(curl_slist_append(nullptr, "Accept: */*"));
	// identity: byte offsets must refer to the file itself, not a gzip stream of it.
	headers.reset(curl_slist_append(headers.release(), "Accept-Encoding: identity"));
	curl_easy_setopt(c.get(), CURLOPT_HTTPHEADER, headers.get());
	std::string range;
	if (range_from >= 0) {
		range = std::to_string(range_from) + "-";
		curl_easy_setopt(c.get(), CURLOPT_RANGE, range.c_str());
	}
	StreamCtx ctx{ c.get(), &handlers, {}, false, false };
	curl_easy_setopt(c.get(), CURLOPT_HEADERFUNCTION, stream_header);
	curl_easy_setopt(c.get(), CURLOPT_HEADERDATA, &ctx);
	curl_easy_setopt(c.get(), CURLOPT_WRITEFUNCTION, stream_write);
	curl_easy_setopt(c.get(), CURLOPT_WRITEDATA, &ctx);
	curl_easy_setopt(c.get(), CURLOPT_XFERINFOFUNCTION, stream_progress);
	curl_easy_setopt(c.get(), CURLOPT_XFERINFODATA, &ctx);
	curl_easy_setopt(c.get(), CURLOPT_NOPROGRESS, 0L);
	curl_easy_setopt(c.get(), CURLOPT_BUFFERSIZE, 256L * 1024L);

	CURLcode code = curl_easy_perform(c.get());
	curl_easy_getinfo(c.get(), CURLINFO_RESPONSE_CODE, &res.status);
	if (code == CURLE_OK) {
		ctx.deliver_headers(); // responses without a body
		res.aborted = ctx.aborted;
		return res;
	}
	if (ctx.aborted) {
		res.aborted = true;
		return res;
	}
	res.transport_ok = false;
	res.partial = code == CURLE_PARTIAL_FILE;
	res.error = short_error(code);
	return res;
}

std::string
url_escape(std::string_view s)
{
	char *e = curl_easy_escape(nullptr, s.data(), static_cast<int>(s.size()));
	if (e == nullptr)
		return std::string(s);
	std::string out(e);
	curl_free(e);
	return out;
}

} // namespace iptv
