#include "fsutil.h"

#include <sys/stat.h>

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

namespace iptv {

static void
set_err(std::string *err, const std::string &what)
{
	if (err)
		*err = what + ": " + strerror(errno);
}

bool
read_file(const std::string &path, std::string &out, std::string *err)
{
	int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		set_err(err, path);
		return false;
	}
	out.clear();
	char buf[65536];
	for (;;) {
		ssize_t n = read(fd, buf, sizeof(buf));
		if (n < 0) {
			if (errno == EINTR)
				continue;
			set_err(err, path);
			close(fd);
			return false;
		}
		if (n == 0)
			break;
		out.append(buf, static_cast<size_t>(n));
	}
	close(fd);
	return true;
}

bool
write_file_atomic(const std::string &path, std::string_view data, mode_t mode, std::string *err)
{
	std::string dir = dir_name(path);
	if (!make_dirs(dir, 0755, err))
		return false;
	std::string tmpl = path_join(dir, ".tmp-XXXXXX");
	int fd = mkstemp(tmpl.data());
	if (fd < 0) {
		set_err(err, tmpl);
		return false;
	}
	bool ok = fchmod(fd, mode) == 0;
	const char *p = data.data();
	size_t left = data.size();
	while (ok && left > 0) {
		ssize_t n = write(fd, p, left);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			ok = false;
			break;
		}
		p += n;
		left -= static_cast<size_t>(n);
	}
	if (ok)
		ok = fsync(fd) == 0;
	if (!ok)
		set_err(err, path);
	if (close(fd) != 0 && ok) {
		set_err(err, path);
		ok = false;
	}
	if (ok && rename(tmpl.c_str(), path.c_str()) != 0) {
		set_err(err, path);
		ok = false;
	}
	if (!ok)
		unlink(tmpl.c_str());
	return ok;
}

int64_t
file_size(const std::string &path)
{
	struct stat st;
	if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
		return -1;
	return st.st_size;
}

bool
file_exists(const std::string &path)
{
	struct stat st;
	return stat(path.c_str(), &st) == 0;
}

bool
is_dir(const std::string &path)
{
	struct stat st;
	return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool
remove_file(const std::string &path, std::string *err)
{
	if (unlink(path.c_str()) == 0 || errno == ENOENT)
		return true;
	set_err(err, path);
	return false;
}

bool
make_dirs(const std::string &path, mode_t mode, std::string *err)
{
	if (path.empty() || is_dir(path))
		return true;
	std::string parent = dir_name(path);
	if (parent != path && !make_dirs(parent, mode, err))
		return false;
	if (mkdir(path.c_str(), mode) != 0 && errno != EEXIST) {
		set_err(err, path);
		return false;
	}
	return true;
}

std::string
dir_name(const std::string &path)
{
	size_t end = path.size();
	while (end > 1 && path[end - 1] == '/')
		end--;
	size_t slash = path.rfind('/', end - 1);
	if (slash == std::string::npos)
		return ".";
	if (slash == 0)
		return "/";
	return path.substr(0, slash);
}

std::string
base_name(const std::string &path)
{
	size_t end = path.size();
	while (end > 1 && path[end - 1] == '/')
		end--;
	size_t slash = path.rfind('/', end - 1);
	size_t start = slash == std::string::npos ? 0 : slash + 1;
	return path.substr(start, end - start);
}

std::string
path_join(const std::string &a, const std::string &b)
{
	if (a.empty())
		return b;
	if (a.back() == '/')
		return a + b;
	return a + "/" + b;
}

} // namespace iptv
