// A tiny HTTP/1.1 server on 127.0.0.1 for testing the download engine. It can
// drop the connection mid-body, ignore Range requests, or force a status.
#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class TestServer {
public:
	explicit TestServer(std::string data);
	~TestServer();

	std::string url(const std::string &path = "/movie/u/p/1.mp4") const;
	int port() const { return port_; }

	// Behaviour, set before a request.
	std::atomic<bool> support_range{ true };
	std::atomic<long long> cut_first_after{ -1 }; // drop after N body bytes, once
	std::atomic<int> status{ 0 };                 // force a status code
	std::atomic<int> delay_ms_per_chunk{ 0 };     // slow the body down
	std::string body_override;                    // serve this instead of data (e.g. JSON)

	// The Range header ("" if none) of each request, in order.
	std::vector<std::string> ranges();
	std::vector<std::string> paths();

	const std::string data;

private:
	void accept_loop();
	void handle(int fd);

	int listen_fd_ = -1;
	int port_ = 0;
	std::atomic<bool> stop_{ false };
	std::thread thread_;
	std::mutex mu_;
	std::vector<std::string> ranges_;
	std::vector<std::string> paths_;
	std::vector<std::thread> conns_;
};

std::string random_bytes(size_t n);

// A fresh empty directory under the system temp dir, removed by the destructor.
class TempDir {
public:
	TempDir();
	~TempDir();
	const std::string &path() const { return path_; }
	std::string operator/(const std::string &name) const { return path_ + "/" + name; }

private:
	std::string path_;
};

void write_bytes(const std::string &path, const std::string &data);
std::string read_bytes(const std::string &path);
