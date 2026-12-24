// Connections to iptvd: a synchronous one for quick requests, and background
// channels for slow ones (catalog lists, info, posters) so the UI never blocks.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "image.h"
#include "json.h"

namespace iptv {

class Connection {
public:
	Connection(std::string socket_path, int timeout_seconds);
	~Connection();
	Connection(const Connection &) = delete;
	Connection &operator=(const Connection &) = delete;

	// Sends a request and waits for the reply. On a reply with ok=false,
	// *err gets its error text and false is returned.
	bool request(const Json &req, Json &reply, std::string *payload, std::string *err);
	void close_fd();
	// Unblocks a request in progress from another thread (it then fails).
	void interrupt();

private:
	bool ensure(std::string *err);

	std::string path_;
	int timeout_;
	int fd_ = -1;
	std::mutex fd_mu_; // guards fd_ changes against interrupt()
	std::atomic<bool> interrupted_{ false };
};

struct AsyncResult {
	uint64_t gen = 0;
	Json request;
	Json reply;
	std::string error;  // empty on success
	Image image;        // for poster requests on an image channel
};

class AsyncChannel {
public:
	AsyncChannel(const std::string &socket_path, int timeout_seconds, bool decode_images);
	~AsyncChannel();

	// Queues a request; a request still waiting is replaced (latest wins).
	uint64_t submit(const Json &req);
	std::vector<AsyncResult> take();
	bool busy() const;

private:
	void loop();

	Connection conn_;
	bool decode_images_;
	mutable std::mutex mu_;
	std::condition_variable cv_;
	std::optional<std::pair<uint64_t, Json>> pending_;
	std::deque<AsyncResult> results_;
	uint64_t next_gen_ = 1;
	bool running_ = false; // a request is being processed
	bool stop_ = false;
	std::thread thread_;
};

} // namespace iptv
