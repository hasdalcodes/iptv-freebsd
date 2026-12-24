// Xtream Codes API client (port of xtream.py and the browsing parts of app.py).
// Responses are normalised into small JSON lists for the TUI.
#pragma once

#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "config.h"
#include "json.h"
#include "preview.h"

namespace iptv {

struct Credentials {
	std::string host, user, password;
	static Credentials from(const Config &cfg);
	std::string endpoint() const { return host + "/player_api.php"; }
	bool valid() const { return !host.empty() && !user.empty() && !password.empty(); }
};

// kind: "movie", "episode" (or "series_episode") or "live".
std::string build_stream_url(const Credentials &c, const std::string &stream_id, const std::string &ext,
    const std::string &kind);

// Ids end up in URLs and file names: only [A-Za-z0-9_-] are accepted.
bool valid_id(const std::string &id);
// Container extensions: 1-8 letters/digits, otherwise `def`.
std::string safe_ext(const std::string &ext, const std::string &def);

// Normalisation of API lists, exposed for tests.
Json normalize_items(const std::string &mode, const Json &list);
Json normalize_series_info(const Json &res, const std::string &series_title, const Preview &base);

class XtreamClient {
public:
	explicit XtreamClient(const std::atomic<bool> *shutdown) : shutdown_(shutdown) {}

	void set_credentials(const Credentials &c);
	Credentials credentials() const;

	// The parsed reply of player_api.php, or an invalid Json with *err set.
	Json api(const Credentials &c, const std::string &action,
	    const std::vector<std::pair<std::string, std::string>> &params, long connect_timeout,
	    long read_timeout, std::string *err) const;

	// mode: "movies", "series" or "live".
	Json account(std::string *err) const;
	Json categories(const std::string &mode, std::string *err) const;
	Json items(const std::string &mode, const std::string &category_id, std::string *err);
	Json series_info(const std::string &series_id, const std::string &title, const Preview &base,
	    std::string *err) const;
	Json vod_info(const std::string &vod_id, const Preview &base, std::string *err) const;

private:
	const std::atomic<bool> *shutdown_;
	mutable std::mutex mu_;
	Credentials creds_;
	uint64_t generation_ = 0;
	// Full catalog per mode, fetched once when a category query times out.
	std::map<std::string, Json> full_catalog_;
};

} // namespace iptv
