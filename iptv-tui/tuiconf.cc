#include "tuiconf.h"

#include <cstdlib>

#include "fsutil.h"
#include "json.h"
#include "proto.h"

namespace iptv {

std::string
TuiConfig::default_path()
{
	const char *xdg = getenv("XDG_CONFIG_HOME");
	std::string base;
	if (xdg && *xdg) {
		base = xdg;
	} else {
		const char *home = getenv("HOME");
		base = std::string(home && *home ? home : ".") + "/.config";
	}
	return base + "/iptv-tui/iptv-tui.conf";
}

static bool
one_of(const std::string &v, std::initializer_list<const char *> allowed)
{
	for (const char *a : allowed)
		if (v == a)
			return true;
	return false;
}

bool
TuiConfig::load(const std::string &path, std::string *err)
{
	*this = TuiConfig();
	if (!file_exists(path))
		return true;
	std::string perr;
	Json j = Json::parse_file(path, &perr);
	if (!j.is_object()) {
		std::string data;
		if (read_file(path, data) && data.find_first_not_of(" \t\r\n") == std::string::npos)
			return true;
		if (err)
			*err = path + ": " + perr;
		return false;
	}
	socket = j["socket"].as_string();
	std::string m = j["mpv_mode"].as_string(mpv_mode);
	if (one_of(m, { "detached", "foreground" }))
		mpv_mode = m;
	mpv_args = j["mpv_args"].as_string();
	std::string p = j["poster_mode"].as_string(poster_mode);
	if (one_of(p, { "auto", "kitty", "sixel", "symbols", "off" }))
		poster_mode = p;
	return true;
}

bool
TuiConfig::save(const std::string &path, std::string *err) const
{
	Json j = Json::object();
	if (!socket.empty())
		j.set("socket", socket);
	j.set("mpv_mode", mpv_mode);
	j.set("mpv_args", mpv_args);
	j.set("poster_mode", poster_mode);
	return write_file_atomic(path, "# iptv-tui settings, see iptv-tui(1).\n" + j.dump_ucl(), 0644, err);
}

} // namespace iptv
