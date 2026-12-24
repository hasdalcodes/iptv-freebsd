// iptvd.conf (UCL): account and tunables. Folder locations come from rc.conf
// through command line options, see Paths.
#pragma once

#include <string>

#include "json.h"

namespace iptv {

struct Config {
	std::string server;    // http://host:port
	std::string username;
	std::string password;
	int max_parallel = 2;  // 1..10 simultaneous downloads
	bool auto_retry = true; // retry failed downloads 3 times (5/10/20 s)
	int poster_cache_mb = 200;

	bool has_account() const;
	// Normalises (trims, drops trailing '/') and checks ranges. Returns false
	// and sets *err for values that can't be used.
	bool validate(std::string *err);
	// Applies a settings_set request; unknown keys are rejected.
	bool apply(const Json &changes, std::string *err);
	// For settings_get: never includes the password itself.
	Json public_json() const;
	std::string to_ucl() const;
};

struct Paths {
	std::string config = "/usr/local/etc/iptvd/iptvd.conf";
	std::string socket = "/var/run/iptvd/iptvd.sock";
	std::string state_dir = "/var/db/iptvd";
	std::string cache_dir = "/var/cache/iptvd";
	std::string movies_dir;
	std::string series_dir;
	std::string live_dir;

	std::string queue_file() const { return state_dir + "/queue.json"; }
	std::string poster_dir() const { return cache_dir + "/posters"; }
};

// A missing file gives the defaults and succeeds.
bool load_config(const std::string &path, Config &cfg, std::string *err);
bool save_config(const std::string &path, const Config &cfg, std::string *err);

} // namespace iptv
