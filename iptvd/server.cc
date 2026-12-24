#include "server.h"

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

#include <cerrno>
#include <cstring>
#include <poll.h>
#include <syslog.h>
#include <unistd.h>

#include "fsutil.h"
#include "posters.h"
#include "preview.h"
#include "proto.h"
#include "queue.h"
#include "version.h"
#include "xtream.h"

namespace iptv {

constexpr size_t kMaxClients = 32;

Server::Server(const Paths &paths, const Config &cfg, XtreamClient &xtream, DownloadQueue &queue, PosterCache &posters,
    std::atomic<bool> &shutdown)
    : paths_(paths), cfg_(cfg), xtream_(xtream), queue_(queue), posters_(posters), shutdown_(shutdown)
{
}

Server::~Server()
{
	stop();
}

Config
Server::config() const
{
	std::lock_guard<std::mutex> lk(cfg_mu_);
	return cfg_;
}

void
Server::apply_config(const Config &cfg)
{
	{
		std::lock_guard<std::mutex> lk(cfg_mu_);
		cfg_ = cfg;
	}
	Credentials old = xtream_.credentials();
	Credentials next = Credentials::from(cfg);
	if (old.host != next.host || old.user != next.user || old.password != next.password)
		xtream_.set_credentials(next);
	queue_.set_limits(cfg.max_parallel, cfg.auto_retry);
	posters_.set_max_bytes(static_cast<int64_t>(cfg.poster_cache_mb) * 1024 * 1024);
	queue_.wake();
}

void
Server::reload_config()
{
	Config c;
	std::string err;
	if (!load_config(paths_.config, c, &err) || !c.validate(&err)) {
		syslog(LOG_ERR, "reload failed, keeping the current settings: %s", err.c_str());
		return;
	}
	apply_config(c);
	syslog(LOG_INFO, "configuration reloaded");
}

bool
Server::listen(std::string *err)
{
	struct sockaddr_un sun;
	memset(&sun, 0, sizeof(sun));
	if (paths_.socket.size() >= sizeof(sun.sun_path)) {
		*err = "socket path too long";
		return false;
	}
	sun.sun_family = AF_UNIX;
	memcpy(sun.sun_path, paths_.socket.c_str(), paths_.socket.size() + 1);

	struct stat st;
	if (lstat(paths_.socket.c_str(), &st) == 0) {
		if (!S_ISSOCK(st.st_mode)) {
			*err = paths_.socket + " exists and is not a socket";
			return false;
		}
		// Refuse to steal the socket of a running daemon.
		std::string cerr;
		int probe = proto::connect_unix(paths_.socket, &cerr);
		if (probe >= 0) {
			close(probe);
			*err = "another iptvd is already listening on " + paths_.socket;
			return false;
		}
		unlink(paths_.socket.c_str());
	}
	listen_fd_ = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (listen_fd_ < 0) {
		*err = std::string("socket: ") + strerror(errno);
		return false;
	}
	mode_t old = umask(0117);
	int rc = bind(listen_fd_, reinterpret_cast<struct sockaddr *>(&sun), sizeof(sun));
	umask(old);
	if (rc != 0) {
		*err = paths_.socket + ": " + strerror(errno);
		return false;
	}
	chmod(paths_.socket.c_str(), 0660);
	if (::listen(listen_fd_, 16) != 0) {
		*err = std::string("listen: ") + strerror(errno);
		return false;
	}
	return true;
}

void
Server::run()
{
	while (!shutdown_) {
		struct pollfd pfd = { listen_fd_, POLLIN, 0 };
		int n = poll(&pfd, 1, 500);
		{
			std::vector<Client> done;
			{
				std::lock_guard<std::mutex> lk(clients_mu_);
				for (uint64_t key : finished_) {
					auto it = clients_.find(key);
					if (it != clients_.end()) {
						done.push_back(std::move(it->second));
						clients_.erase(it);
					}
				}
				finished_.clear();
			}
			for (Client &c : done) {
				c.thread.join();
				close(c.fd); // closed only after the join, so the number can't be reused early
			}
		}
		if (n <= 0)
			continue;
		int fd = accept4(listen_fd_, nullptr, nullptr, SOCK_CLOEXEC);
		if (fd < 0)
			continue;
		std::lock_guard<std::mutex> lk(clients_mu_);
		if (clients_.size() >= kMaxClients) {
			Json r = Json::object();
			r.set("ok", false).set("error", "too many clients");
			proto::send(fd, r);
			close(fd);
			continue;
		}
		int on = 1;
		setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
		uint64_t key = next_client_++;
		clients_[key] = Client{ fd, std::thread(&Server::client_loop, this, key, fd) };
	}
}

void
Server::stop()
{
	if (listen_fd_ >= 0) {
		close(listen_fd_);
		listen_fd_ = -1;
		unlink(paths_.socket.c_str());
	}
	std::map<uint64_t, Client> clients;
	{
		std::lock_guard<std::mutex> lk(clients_mu_);
		for (auto &[key, c] : clients_)
			::shutdown(c.fd, SHUT_RDWR); // unblocks the client's read
		clients.swap(clients_);
		finished_.clear();
	}
	for (auto &[key, c] : clients) {
		if (c.thread.joinable())
			c.thread.join();
		close(c.fd);
	}
}

void
Server::client_loop(uint64_t key, int fd)
{
	uid_t uid = static_cast<uid_t>(-1);
	gid_t gid;
	getpeereid(fd, &uid, &gid);
	for (;;) {
		Json req;
		std::string payload, err;
		if (!proto::recv(fd, req, payload, &err)) {
			if (!err.empty() && !shutdown_)
				syslog(LOG_DEBUG, "client uid %d: %s", static_cast<int>(uid), err.c_str());
			break;
		}
		std::string out_payload;
		Json reply;
		try {
			reply = handle(req, out_payload, uid);
		} catch (const std::exception &e) {
			reply = Json::object();
			reply.set("ok", false).set("error", std::string("internal error: ") + e.what());
		}
		if (req.has("tag"))
			reply.set("tag", req["tag"]);
		if (!proto::send(fd, reply, out_payload))
			break;
	}
	std::lock_guard<std::mutex> lk(clients_mu_);
	finished_.push_back(key);
}

static Json
error_reply(const std::string &msg)
{
	Json r = Json::object();
	r.set("ok", false).set("error", msg.empty() ? "failed" : msg);
	return r;
}

static bool
valid_mode(const std::string &m)
{
	return m == "movies" || m == "series" || m == "live";
}

Json
Server::handle(const Json &req, std::string &payload, uid_t peer)
{
	std::string op = req["op"].as_string();
	Json r = Json::object();
	r.set("ok", true);
	std::string err;

	if (op == "status") {
		Config c = config();
		r.set("version", IPTV_VERSION);
		r.set("configured", c.has_account());
		r.set("server", c.server).set("username", c.username);
		Json dirs = Json::object();
		dirs.set("movies", paths_.movies_dir).set("series", paths_.series_dir).set("live", paths_.live_dir);
		r.set("dirs", dirs);
		if (req["check"].as_bool() && c.has_account()) {
			Json acc = xtream_.account(&err);
			if (acc.valid())
				r.set("account", acc);
			else
				r.set("account_error", err);
		}
		return r;
	}
	if (op == "categories") {
		std::string mode = req["mode"].as_string();
		if (!valid_mode(mode))
			return error_reply("unknown mode");
		Json list = xtream_.categories(mode, &err);
		if (!list.valid())
			return error_reply(err);
		r.set("categories", list);
		return r;
	}
	if (op == "items") {
		std::string mode = req["mode"].as_string();
		if (!valid_mode(mode))
			return error_reply("unknown mode");
		Json list = xtream_.items(mode, req["category_id"].as_string(), &err);
		if (!list.valid())
			return error_reply(err);
		r.set("items", list);
		return r;
	}
	if (op == "series_info") {
		std::string id = req["id"].as_string();
		if (!valid_id(id))
			return error_reply("bad id");
		Json info = xtream_.series_info(id, req["title"].as_string(), Preview::from_json(req["preview"]), &err);
		if (!info.valid())
			return error_reply(err);
		r.set("preview", info["preview"]).set("episodes", info["episodes"]);
		return r;
	}
	if (op == "vod_info") {
		std::string id = req["id"].as_string();
		if (!valid_id(id))
			return error_reply("bad id");
		Json p = xtream_.vod_info(id, Preview::from_json(req["preview"]), &err);
		if (!p.valid())
			return error_reply(err);
		r.set("preview", p);
		return r;
	}
	if (op == "poster") {
		std::string url = req["url"].as_string();
		if (!posters_.get(url, payload, &err)) {
			payload.clear();
			return error_reply(err);
		}
		r.set("format", image_format(payload));
		return r;
	}
	if (op == "stream_url") {
		std::string id = req["id"].as_string(), kind = req["kind"].as_string();
		if (!valid_id(id) || (kind != "movie" && kind != "episode" && kind != "live"))
			return error_reply("bad stream");
		Credentials c = xtream_.credentials();
		if (!c.valid())
			return error_reply("No account set up. Enter the server login in Settings (F2).");
		std::string ext = safe_ext(req["ext"].as_string(), kind == "live" ? "ts" : "mp4");
		r.set("url", build_stream_url(c, id, ext, kind));
		return r;
	}
	if (op == "enqueue")
		return queue_.enqueue(req["items"]);
	if (op == "queue_list")
		return queue_.list();
	if (op == "queue_pause")
		return queue_.pause(req["ids"]);
	if (op == "queue_resume")
		return queue_.resume(req["ids"]);
	if (op == "queue_restart")
		return queue_.restart(req["ids"]);
	if (op == "queue_remove")
		return queue_.remove(req["ids"]);
	if (op == "queue_delete")
		return queue_.remove_and_delete(req["ids"]);
	if (op == "settings_get") {
		r.set("settings", config().public_json());
		r.set("config_path", paths_.config);
		return r;
	}
	if (op == "settings_set")
		return settings_set(req, peer);
	return error_reply("unknown request: " + op);
}

Json
Server::settings_set(const Json &req, uid_t peer)
{
	// Serialise writers so two clients can't interleave read-modify-write.
	static std::mutex write_mu;
	std::lock_guard<std::mutex> wl(write_mu);
	Config next = config();
	std::string err;
	Json changes = req["settings"];
	// An empty password field in the TUI means "keep the current one".
	if (changes.is_object() && changes.has("password") && changes["password"].as_string().empty()) {
		Json copy = Json::object();
		for (const auto &[k, v] : changes.entries())
			if (k != "password")
				copy.set(k, v);
		changes = copy;
	}
	if (!next.apply(changes, &err))
		return error_reply(err);
	if (!save_config(paths_.config, next, &err))
		return error_reply("could not save settings: " + err);
	apply_config(next);
	syslog(LOG_NOTICE, "settings changed by uid %d", static_cast<int>(peer));
	Json r = Json::object();
	r.set("ok", true);
	r.set("settings", next.public_json());
	return r;
}

} // namespace iptv
