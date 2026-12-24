#include "config.h"

#include <cerrno>

#include "fsutil.h"
#include "text.h"

namespace iptv {

static const char *const kKnownKeys[] = {
	"server", "username", "password", "max_parallel", "auto_retry", "poster_cache_mb",
};

bool
Config::has_account() const
{
	return !server.empty() && !username.empty() && !password.empty();
}

bool
Config::validate(std::string *err)
{
	server = trim(server);
	while (!server.empty() && server.back() == '/')
		server.pop_back();
	username = trim(username);
	password = trim(password);
	if (!server.empty() && server.rfind("http://", 0) != 0 && server.rfind("https://", 0) != 0) {
		if (err)
			*err = "server must start with http:// or https://";
		return false;
	}
	for (const std::string *s : { &server, &username, &password }) {
		if (s->find_first_of(" \t\r\n") != std::string::npos) {
			if (err)
				*err = "server, username and password can't contain spaces";
			return false;
		}
	}
	if (username.find_first_of("/?#") != std::string::npos ||
	    password.find_first_of("/?#") != std::string::npos) {
		if (err)
			*err = "username and password can't contain '/', '?' or '#' (they are part of stream URLs)";
		return false;
	}
	if (max_parallel < 1 || max_parallel > 10) {
		if (err)
			*err = "max_parallel must be between 1 and 10";
		return false;
	}
	if (poster_cache_mb < 10 || poster_cache_mb > 100000) {
		if (err)
			*err = "poster_cache_mb must be between 10 and 100000";
		return false;
	}
	return true;
}

bool
Config::apply(const Json &changes, std::string *err)
{
	if (!changes.is_object()) {
		if (err)
			*err = "settings must be an object";
		return false;
	}
	Config next = *this;
	for (const auto &[key, value] : changes.entries()) {
		bool known = false;
		for (const char *k : kKnownKeys)
			known = known || key == k;
		if (!known) {
			if (err)
				*err = "unknown setting: " + key;
			return false;
		}
		if (key == "server")
			next.server = value.as_string();
		else if (key == "username")
			next.username = value.as_string();
		else if (key == "password")
			next.password = value.as_string();
		else if (key == "max_parallel")
			next.max_parallel = static_cast<int>(value.as_int(-1));
		else if (key == "auto_retry")
			next.auto_retry = value.as_bool(next.auto_retry);
		else if (key == "poster_cache_mb")
			next.poster_cache_mb = static_cast<int>(value.as_int(-1));
	}
	if (!next.validate(err))
		return false;
	*this = next;
	return true;
}

Json
Config::public_json() const
{
	Json j = Json::object();
	j.set("server", server);
	j.set("username", username);
	j.set("password_set", !password.empty());
	j.set("max_parallel", max_parallel);
	j.set("auto_retry", auto_retry);
	j.set("poster_cache_mb", poster_cache_mb);
	return j;
}

std::string
Config::to_ucl() const
{
	Json j = Json::object();
	j.set("server", server);
	j.set("username", username);
	j.set("password", password);
	j.set("max_parallel", max_parallel);
	j.set("auto_retry", auto_retry);
	j.set("poster_cache_mb", poster_cache_mb);
	return "# iptvd configuration. Rewritten by iptvd when settings change in iptv-tui.\n"
	       "# See iptvd.conf(5).\n" +
	    j.dump_ucl();
}

bool
load_config(const std::string &path, Config &cfg, std::string *err)
{
	cfg = Config();
	if (!file_exists(path))
		return true;
	std::string perr;
	Json j = Json::parse_file(path, &perr);
	if (!j.is_object()) {
		// An empty file is fine; anything else unreadable is an error.
		std::string data;
		if (read_file(path, data) && trim(data).empty())
			return true;
		if (err)
			*err = path + ": " + (perr.empty() ? "not an object" : perr);
		return false;
	}
	Config c;
	if (!c.apply(j, err)) {
		if (err)
			*err = path + ": " + *err;
		return false;
	}
	cfg = c;
	return true;
}

bool
save_config(const std::string &path, const Config &cfg, std::string *err)
{
	return write_file_atomic(path, cfg.to_ucl(), 0600, err);
}

} // namespace iptv
