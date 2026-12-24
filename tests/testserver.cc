#include "testserver.h"

#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <poll.h>
#include <random>
#include <sstream>
#include <stdexcept>
#include <unistd.h>

TestServer::TestServer(std::string d) : data(std::move(d))
{
	listen_fd_ = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	int on = 1;
	setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
	struct sockaddr_in sin;
	memset(&sin, 0, sizeof(sin));
	sin.sin_family = AF_INET;
	sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	sin.sin_port = 0;
	if (bind(listen_fd_, reinterpret_cast<struct sockaddr *>(&sin), sizeof(sin)) != 0 || listen(listen_fd_, 16) != 0)
		throw std::runtime_error("test server: bind/listen failed");
	socklen_t len = sizeof(sin);
	getsockname(listen_fd_, reinterpret_cast<struct sockaddr *>(&sin), &len);
	port_ = ntohs(sin.sin_port);
	thread_ = std::thread(&TestServer::accept_loop, this);
}

TestServer::~TestServer()
{
	stop_ = true;
	thread_.join();
	close(listen_fd_);
	for (auto &t : conns_)
		t.join();
}

std::string
TestServer::url(const std::string &path) const
{
	return "http://127.0.0.1:" + std::to_string(port_) + path;
}

std::vector<std::string>
TestServer::ranges()
{
	std::lock_guard<std::mutex> lk(mu_);
	return ranges_;
}

std::vector<std::string>
TestServer::paths()
{
	std::lock_guard<std::mutex> lk(mu_);
	return paths_;
}

void
TestServer::accept_loop()
{
	while (!stop_) {
		struct pollfd p = { listen_fd_, POLLIN, 0 };
		if (poll(&p, 1, 100) <= 0)
			continue;
		int fd = accept(listen_fd_, nullptr, nullptr);
		if (fd < 0)
			continue;
		std::lock_guard<std::mutex> lk(mu_);
		conns_.emplace_back(&TestServer::handle, this, fd);
	}
}

static bool
send_all(int fd, const char *p, size_t n)
{
	while (n > 0) {
		ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
		if (w <= 0)
			return false;
		p += w;
		n -= static_cast<size_t>(w);
	}
	return true;
}

void
TestServer::handle(int fd)
{
	// Read the request head.
	std::string req;
	char buf[4096];
	while (req.find("\r\n\r\n") == std::string::npos) {
		ssize_t n = recv(fd, buf, sizeof(buf), 0);
		if (n <= 0) {
			close(fd);
			return;
		}
		req.append(buf, static_cast<size_t>(n));
	}
	std::string path, range;
	{
		std::istringstream in(req);
		std::string line;
		std::getline(in, line);
		std::istringstream rl(line);
		std::string method;
		rl >> method >> path;
		while (std::getline(in, line)) {
			if (!line.empty() && line.back() == '\r')
				line.pop_back();
			std::string lower = line;
			for (auto &c : lower)
				c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
			if (lower.rfind("range:", 0) == 0) {
				range = line.substr(6);
				while (!range.empty() && range.front() == ' ')
					range.erase(0, 1);
			}
		}
	}
	{
		std::lock_guard<std::mutex> lk(mu_);
		ranges_.push_back(range);
		paths_.push_back(path);
	}
	const std::string &content = body_override.empty() ? data : body_override;
	std::string head;
	if (status != 0) {
		head = "HTTP/1.1 " + std::to_string(status.load()) + " Forced\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
		send_all(fd, head.data(), head.size());
		close(fd);
		return;
	}
	size_t start = 0;
	if (!range.empty() && support_range) {
		start = std::strtoull(range.c_str() + range.find('=') + 1, nullptr, 10);
		if (start >= content.size()) {
			head = "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */" + std::to_string(content.size()) +
			    "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
			send_all(fd, head.data(), head.size());
			close(fd);
			return;
		}
		head = "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes " + std::to_string(start) + "-" +
		    std::to_string(content.size() - 1) + "/" + std::to_string(content.size()) + "\r\n";
	} else {
		head = "HTTP/1.1 200 OK\r\n";
	}
	head += "Content-Length: " + std::to_string(content.size() - start) + "\r\nConnection: close\r\n\r\n";
	send_all(fd, head.data(), head.size());
	size_t end = content.size();
	long long cut = cut_first_after.exchange(-1);
	if (cut >= 0)
		end = std::min(end, start + static_cast<size_t>(cut));
	const size_t chunk = 64 * 1024;
	for (size_t off = start; off < end; off += chunk) {
		if (stop_)
			break;
		if (!send_all(fd, content.data() + off, std::min(chunk, end - off)))
			break;
		if (delay_ms_per_chunk)
			std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms_per_chunk.load()));
	}
	if (cut >= 0)
		shutdown(fd, SHUT_RDWR);
	close(fd);
}

std::string
random_bytes(size_t n)
{
	std::mt19937 rng(12345);
	std::string s(n, '\0');
	for (auto &c : s)
		c = static_cast<char>(rng() & 0xFF);
	return s;
}

TempDir::TempDir()
{
	const char *base = getenv("TMPDIR");
	std::string tmpl = std::string(base && *base ? base : "/tmp") + "/iptv-test-XXXXXX";
	if (mkdtemp(tmpl.data()) == nullptr)
		throw std::runtime_error("mkdtemp failed");
	path_ = tmpl;
}

TempDir::~TempDir()
{
	std::string cmd = "rm -rf '" + path_ + "'";
	if (system(cmd.c_str()) != 0) {
		// best effort
	}
}

void
write_bytes(const std::string &path, const std::string &d)
{
	std::ofstream f(path, std::ios::binary | std::ios::trunc);
	f.write(d.data(), static_cast<std::streamsize>(d.size()));
}

std::string
read_bytes(const std::string &path)
{
	std::ifstream f(path, std::ios::binary);
	std::ostringstream ss;
	ss << f.rdbuf();
	return ss.str();
}
