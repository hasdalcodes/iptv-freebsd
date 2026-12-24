// Starts mpv for a stream. The stream URL contains the account password, so it
// is passed in a private (0600) temporary playlist instead of on the command
// line, where every user could read it with ps(1).
#pragma once

#include <string>
#include <sys/types.h>
#include <vector>

namespace iptv {

class MpvLauncher {
public:
	~MpvLauncher();

	// Detached: mpv runs in its own session with no terminal; returns at once.
	bool start_detached(const std::string &url, const std::string &title, const std::string &extra_args,
	    std::string *err);
	// Foreground: the caller has left curses; waits until mpv exits.
	bool run_foreground(const std::string &url, const std::string &title, const std::string &extra_args,
	    std::string *err);
	// Reaps finished players and removes their playlists. Call regularly.
	void reap();

private:
	struct Child {
		pid_t pid;
		std::string playlist;
	};
	std::vector<Child> children_;
};

} // namespace iptv
