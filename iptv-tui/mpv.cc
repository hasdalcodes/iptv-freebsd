#include "mpv.h"

#include <sys/wait.h>

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <paths.h>
#include <unistd.h>

#include "fsutil.h"

namespace iptv {

namespace {

bool
write_playlist(const std::string &url, const std::string &title, std::string &path, std::string *err)
{
	const char *dir = getenv("XDG_RUNTIME_DIR");
	if (!dir || !*dir)
		dir = getenv("TMPDIR");
	if (!dir || !*dir)
		dir = "/tmp";
	std::string tmpl = std::string(dir) + "/iptv-tui-XXXXXX.m3u";
	int fd = mkstemps(tmpl.data(), 4); // created 0600
	if (fd < 0) {
		if (err)
			*err = std::string("cannot create a playlist: ") + strerror(errno);
		return false;
	}
	std::string clean_title = title;
	for (char &c : clean_title)
		if (c == '\n' || c == '\r')
			c = ' ';
	std::string body = "#EXTM3U\n#EXTINF:-1," + clean_title + "\n" + url + "\n";
	bool ok = write(fd, body.data(), body.size()) == static_cast<ssize_t>(body.size());
	close(fd);
	if (!ok) {
		unlink(tmpl.c_str());
		if (err)
			*err = "cannot write the playlist";
		return false;
	}
	path = tmpl;
	return true;
}

std::vector<std::string>
build_args(const std::string &playlist, const std::string &title, const std::string &extra)
{
	std::vector<std::string> args{ "mpv", "--title=" + title };
	size_t i = 0;
	while (i < extra.size()) {
		while (i < extra.size() && extra[i] == ' ')
			i++;
		size_t j = extra.find(' ', i);
		if (j == std::string::npos)
			j = extra.size();
		if (j > i)
			args.push_back(extra.substr(i, j - i));
		i = j;
	}
	args.push_back("--playlist=" + playlist);
	return args;
}

// Forks and execs mpv. Everything the child needs is prepared before fork(),
// so the child only makes async-signal-safe calls.
pid_t
spawn(const std::vector<std::string> &args, bool detached, int err_pipe)
{
	std::vector<char *> argv;
	for (const std::string &a : args)
		argv.push_back(const_cast<char *>(a.c_str()));
	argv.push_back(nullptr);
	pid_t pid = fork();
	if (pid != 0)
		return pid;
	// child
	signal(SIGINT, SIG_DFL);
	signal(SIGPIPE, SIG_DFL);
	if (detached) {
		setsid();
		int devnull = open(_PATH_DEVNULL, O_RDWR);
		if (devnull >= 0) {
			dup2(devnull, 0);
			dup2(devnull, 1);
			dup2(devnull, 2);
		}
	}
	execvp(argv[0], argv.data());
	int e = errno;
	(void)!write(err_pipe, &e, sizeof(e));
	_exit(127);
}

// Runs spawn() and reports exec failures (e.g. mpv not installed).
pid_t
spawn_checked(const std::vector<std::string> &args, bool detached, std::string *err)
{
	int p[2];
	if (pipe2(p, O_CLOEXEC) != 0) {
		if (err)
			*err = strerror(errno);
		return -1;
	}
	pid_t pid = spawn(args, detached, p[1]);
	close(p[1]);
	if (pid < 0) {
		close(p[0]);
		if (err)
			*err = strerror(errno);
		return -1;
	}
	int e = 0;
	ssize_t n = read(p[0], &e, sizeof(e)); // EOF when exec succeeded (close-on-exec)
	close(p[0]);
	if (n == static_cast<ssize_t>(sizeof(e))) {
		waitpid(pid, nullptr, 0);
		if (err)
			*err = e == ENOENT ? "mpv not found: install it (pkg install mpv) and make sure it is on your PATH" :
					     std::string("cannot start mpv: ") + strerror(e);
		return -1;
	}
	return pid;
}

} // namespace

MpvLauncher::~MpvLauncher()
{
	for (const Child &c : children_)
		unlink(c.playlist.c_str());
}

bool
MpvLauncher::start_detached(const std::string &url, const std::string &title, const std::string &extra,
    std::string *err)
{
	std::string playlist;
	if (!write_playlist(url, title, playlist, err))
		return false;
	pid_t pid = spawn_checked(build_args(playlist, title, extra), true, err);
	if (pid < 0) {
		unlink(playlist.c_str());
		return false;
	}
	children_.push_back({ pid, playlist });
	return true;
}

bool
MpvLauncher::run_foreground(const std::string &url, const std::string &title, const std::string &extra,
    std::string *err)
{
	std::string playlist;
	if (!write_playlist(url, title, playlist, err))
		return false;
	pid_t pid = spawn_checked(build_args(playlist, title, extra), false, err);
	if (pid < 0) {
		unlink(playlist.c_str());
		return false;
	}
	int status = 0;
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
	}
	unlink(playlist.c_str());
	if (WIFEXITED(status) && WEXITSTATUS(status) != 0 && err)
		*err = "mpv exited with status " + std::to_string(WEXITSTATUS(status));
	return true;
}

void
MpvLauncher::reap()
{
	for (auto it = children_.begin(); it != children_.end();) {
		if (waitpid(it->pid, nullptr, WNOHANG) == it->pid) {
			unlink(it->playlist.c_str());
			it = children_.erase(it);
		} else {
			++it;
		}
	}
}

} // namespace iptv
