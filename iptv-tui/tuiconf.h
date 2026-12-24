// Settings of this terminal client: ~/.config/iptv-tui/iptv-tui.conf (UCL).
#pragma once

#include <string>

namespace iptv {

struct TuiConfig {
	std::string socket;                   // default: /var/run/iptvd/iptvd.sock
	std::string mpv_mode = "detached";    // detached | foreground
	std::string mpv_args;                 // extra options, split on spaces
	std::string poster_mode = "auto";     // auto | kitty | sixel | symbols | off

	static std::string default_path();
	// Missing file: defaults. Returns false with *err for a broken file.
	bool load(const std::string &path, std::string *err);
	bool save(const std::string &path, std::string *err) const;
};

} // namespace iptv
