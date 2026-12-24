// Unix socket server: one thread per connected client, JSON requests.
#pragma once

#include <sys/types.h>

#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "config.h"
#include "json.h"

namespace iptv {

class XtreamClient;
class DownloadQueue;
class PosterCache;

class Server {
public:
	Server(const Paths &paths, const Config &cfg, XtreamClient &xtream, DownloadQueue &queue,
	    PosterCache &posters, std::atomic<bool> &shutdown);
	~Server();

	bool listen(std::string *err);
	// Accepts clients until shutdown is set.
	void run();
	// Disconnects every client and joins their threads.
	void stop();
	// SIGHUP: re-read iptvd.conf and apply it.
	void reload_config();

	// Applies a config to the running services (credentials, limits, cache size).
	void apply_config(const Config &cfg);

private:
	void client_loop(uint64_t key, int fd);
	Json handle(const Json &req, std::string &payload, uid_t peer);
	Json settings_set(const Json &req, uid_t peer);
	Config config() const;

	Paths paths_;
	mutable std::mutex cfg_mu_;
	Config cfg_;
	XtreamClient &xtream_;
	DownloadQueue &queue_;
	PosterCache &posters_;
	std::atomic<bool> &shutdown_;
	int listen_fd_ = -1;

	std::mutex clients_mu_;
	struct Client {
		int fd;
		std::thread thread;
	};
	std::map<uint64_t, Client> clients_;
	std::vector<uint64_t> finished_;
	uint64_t next_client_ = 1;
};

} // namespace iptv
