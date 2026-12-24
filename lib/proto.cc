#include "proto.h"

#include <sys/socket.h>
#include <sys/un.h>

#include <cerrno>
#include <cstring>
#include <unistd.h>

namespace iptv::proto {

bool
write_all(int fd, const void *buf, size_t len)
{
	const char *p = static_cast<const char *>(buf);
	while (len > 0) {
		ssize_t n = ::send(fd, p, len, MSG_NOSIGNAL);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			if (errno == ENOTSOCK)
				n = ::write(fd, p, len);
			if (n < 0)
				return false;
		}
		p += n;
		len -= static_cast<size_t>(n);
	}
	return true;
}

bool
read_all(int fd, void *buf, size_t len, bool *eof)
{
	char *p = static_cast<char *>(buf);
	size_t got = 0;
	if (eof)
		*eof = false;
	while (got < len) {
		ssize_t n = ::read(fd, p + got, len - got);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return false;
		}
		if (n == 0) {
			if (eof && got == 0)
				*eof = true;
			return false;
		}
		got += static_cast<size_t>(n);
	}
	return true;
}

static void
put_be32(unsigned char *p, uint32_t v)
{
	p[0] = static_cast<unsigned char>(v >> 24);
	p[1] = static_cast<unsigned char>(v >> 16);
	p[2] = static_cast<unsigned char>(v >> 8);
	p[3] = static_cast<unsigned char>(v);
}

static uint32_t
get_be32(const unsigned char *p)
{
	return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
	    (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

bool
send(int fd, const Json &header, std::string_view payload)
{
	std::string h = header.dump();
	if (h.size() > kMaxHeader || payload.size() > kMaxPayload)
		return false;
	unsigned char lens[8];
	put_be32(lens, static_cast<uint32_t>(h.size()));
	put_be32(lens + 4, static_cast<uint32_t>(payload.size()));
	return write_all(fd, lens, sizeof(lens)) && write_all(fd, h.data(), h.size()) &&
	    (payload.empty() || write_all(fd, payload.data(), payload.size()));
}

bool
recv(int fd, Json &header, std::string &payload, std::string *err)
{
	unsigned char lens[8];
	bool eof = false;
	if (err)
		err->clear();
	if (!read_all(fd, lens, sizeof(lens), &eof)) {
		if (err && !eof)
			*err = errno == EAGAIN ? "timed out" : (errno ? strerror(errno) : "connection closed");
		return false;
	}
	uint32_t hlen = get_be32(lens), plen = get_be32(lens + 4);
	if (hlen == 0 || hlen > kMaxHeader || plen > kMaxPayload) {
		if (err)
			*err = "bad message size";
		return false;
	}
	std::string h(hlen, '\0');
	payload.assign(plen, '\0');
	if (!read_all(fd, h.data(), hlen) || (plen && !read_all(fd, payload.data(), plen))) {
		if (err)
			*err = "connection closed";
		return false;
	}
	std::string perr;
	header = Json::parse(h, &perr);
	if (!header.is_object()) {
		if (err)
			*err = "bad message: " + perr;
		return false;
	}
	return true;
}

int
connect_unix(const std::string &path, std::string *err)
{
	struct sockaddr_un sun;
	memset(&sun, 0, sizeof(sun));
	if (path.size() >= sizeof(sun.sun_path)) {
		if (err)
			*err = "socket path too long";
		return -1;
	}
	sun.sun_family = AF_UNIX;
	memcpy(sun.sun_path, path.c_str(), path.size() + 1);
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0) {
		if (err)
			*err = strerror(errno);
		return -1;
	}
	if (connect(fd, reinterpret_cast<struct sockaddr *>(&sun), sizeof(sun)) != 0) {
		if (err)
			*err = path + ": " + strerror(errno);
		close(fd);
		return -1;
	}
	return fd;
}

} // namespace iptv::proto
