#include "client.h"

#include <sys/socket.h>
#include <sys/time.h>

#include <cerrno>
#include <cstring>
#include <unistd.h>

#include "proto.h"

namespace iptv {

Connection::Connection(std::string socket_path, int timeout_seconds) : path_(std::move(socket_path)), timeout_(timeout_seconds)
{
}

Connection::~Connection()
{
	close_fd();
}

void
Connection::interrupt()
{
	interrupted_ = true;
	std::lock_guard<std::mutex> lk(fd_mu_);
	if (fd_ >= 0)
		shutdown(fd_, SHUT_RDWR);
}

void
Connection::close_fd()
{
	std::lock_guard<std::mutex> lk(fd_mu_);
	if (fd_ >= 0) {
		close(fd_);
		fd_ = -1;
	}
}

bool
Connection::ensure(std::string *err)
{
	if (fd_ >= 0)
		return true;
	std::string e;
	int fd = proto::connect_unix(path_, &e);
	{
		std::lock_guard<std::mutex> lk(fd_mu_);
		fd_ = fd;
	}
	if (fd_ < 0) {
		if (err) {
			*err = "Cannot reach iptvd: " + e;
			if (e.find("Permission denied") != std::string::npos)
				*err += " (is your user in the iptv group?)";
			else if (e.find("No such file") != std::string::npos || e.find("Connection refused") != std::string::npos)
				*err += " (is the service running? service iptvd status)";
		}
		return false;
	}
	struct timeval tv = { timeout_, 0 };
	setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	int on = 1;
	setsockopt(fd_, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
	return true;
}

bool
Connection::request(const Json &req, Json &reply, std::string *payload, std::string *err)
{
	std::string pl, e;
	for (int attempt = 0; attempt < 2; attempt++) {
		if (!ensure(err))
			return false;
		bool sent = proto::send(fd_, req);
		if (sent && proto::recv(fd_, reply, pl, &e)) {
			if (payload)
				*payload = std::move(pl);
			if (!reply["ok"].as_bool(false)) {
				if (err)
					*err = reply["error"].as_string("request failed");
				return false;
			}
			return true;
		}
		close_fd();
		// The daemon may have restarted: try once more on a fresh connection,
		// but not after a timeout (the request may still be running).
		if (e == "timed out" || interrupted_)
			break;
	}
	if (err)
		*err = e == "timed out" ? "iptvd did not answer in time" : "Lost the connection to iptvd" + (e.empty() ? "" : ": " + e);
	return false;
}

AsyncChannel::AsyncChannel(const std::string &socket_path, int timeout_seconds, bool decode_images)
    : conn_(socket_path, timeout_seconds), decode_images_(decode_images)
{
	thread_ = std::thread(&AsyncChannel::loop, this);
}

AsyncChannel::~AsyncChannel()
{
	{
		std::lock_guard<std::mutex> lk(mu_);
		stop_ = true;
	}
	cv_.notify_all();
	conn_.interrupt(); // don't wait for a slow request to finish
	thread_.join();
}

uint64_t
AsyncChannel::submit(const Json &req)
{
	std::lock_guard<std::mutex> lk(mu_);
	uint64_t gen = next_gen_++;
	pending_ = std::make_pair(gen, req);
	cv_.notify_all();
	return gen;
}

std::vector<AsyncResult>
AsyncChannel::take()
{
	std::lock_guard<std::mutex> lk(mu_);
	std::vector<AsyncResult> out(std::make_move_iterator(results_.begin()), std::make_move_iterator(results_.end()));
	results_.clear();
	return out;
}

bool
AsyncChannel::busy() const
{
	std::lock_guard<std::mutex> lk(mu_);
	return running_ || pending_.has_value();
}

void
AsyncChannel::loop()
{
	for (;;) {
		std::pair<uint64_t, Json> job;
		{
			std::unique_lock<std::mutex> lk(mu_);
			cv_.wait(lk, [&] { return stop_ || pending_.has_value(); });
			if (stop_)
				return;
			job = std::move(*pending_);
			pending_.reset();
			running_ = true;
		}
		AsyncResult r;
		r.gen = job.first;
		r.request = job.second;
		std::string payload;
		if (conn_.request(job.second, r.reply, &payload, &r.error) && decode_images_ && !payload.empty()) {
			std::string derr;
			if (!decode_image(payload, r.image, &derr))
				r.error = derr;
		}
		std::lock_guard<std::mutex> lk(mu_);
		running_ = false;
		if (stop_)
			return;
		results_.push_back(std::move(r));
	}
}

} // namespace iptv
