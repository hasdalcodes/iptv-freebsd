// End to end: a real Server on a Unix socket, talking to a fake Xtream server.
#include <catch2/catch_test_macros.hpp>

#include <sys/stat.h>

#include <thread>
#include <unistd.h>

#include "config.h"
#include "fsutil.h"
#include "posters.h"
#include "proto.h"
#include "queue.h"
#include "server.h"
#include "testserver.h"
#include "xtream.h"

using namespace iptv;

namespace {

struct Daemon {
	TempDir tmp;
	Paths paths;
	std::atomic<bool> shutdown{ false };
	XtreamClient xtream{ &shutdown };
	std::unique_ptr<PosterCache> posters;
	std::unique_ptr<DownloadQueue> queue;
	std::unique_ptr<Server> server;
	std::thread accept;

	explicit Daemon(const Config &cfg)
	{
		paths.config = tmp / "etc/iptvd.conf";
		// Unix socket paths are limited to 104 bytes; temp dirs can be longer.
		static int n = 0;
		paths.socket = "/tmp/iptvd-test-" + std::to_string(getpid()) + "-" + std::to_string(n++) + ".sock";
		paths.state_dir = tmp / "db";
		paths.cache_dir = tmp / "cache";
		paths.movies_dir = tmp / "movies";
		paths.series_dir = tmp / "series";
		paths.live_dir = tmp / "live";
		xtream.set_credentials(Credentials::from(cfg));
		posters = std::make_unique<PosterCache>(paths.poster_dir(), &shutdown);
		queue = std::make_unique<DownloadQueue>(paths, &xtream);
		server = std::make_unique<Server>(paths, cfg, xtream, *queue, *posters, shutdown);
		server->apply_config(cfg);
		std::string err;
		if (!server->listen(&err))
			FAIL(err);
		queue->load();
		queue->start();
		accept = std::thread([this] { server->run(); });
	}
	~Daemon()
	{
		shutdown = true;
		accept.join();
		server->stop();
		queue->stop();
	}

	Json call(const Json &req, std::string *payload = nullptr)
	{
		std::string err;
		int fd = proto::connect_unix(paths.socket, &err);
		REQUIRE(fd >= 0);
		REQUIRE(proto::send(fd, req));
		Json reply;
		std::string pl;
		REQUIRE(proto::recv(fd, reply, pl, &err));
		close(fd);
		if (payload)
			*payload = pl;
		return reply;
	}
};

Json
op(const char *name)
{
	Json j = Json::object();
	j.set("op", name);
	return j;
}

} // namespace

TEST_CASE("server: status, settings and the socket mode", "[server]")
{
	Daemon d(Config{});
	struct stat st;
	REQUIRE(stat(d.paths.socket.c_str(), &st) == 0);
	CHECK((st.st_mode & 0777) == 0660);

	Json s = d.call(op("status"));
	CHECK(s["ok"].as_bool());
	CHECK_FALSE(s["configured"].as_bool());

	Json set = op("settings_set");
	Json changes = Json::object();
	changes.set("server", "http://127.0.0.1:1").set("username", "u").set("password", "secret");
	changes.set("max_parallel", 3);
	set.set("settings", changes);
	Json r = d.call(set);
	REQUIRE(r["ok"].as_bool());
	CHECK(file_size(d.paths.config) > 0);
	REQUIRE(stat(d.paths.config.c_str(), &st) == 0);
	CHECK((st.st_mode & 0777) == 0600);

	Json g = d.call(op("settings_get"));
	CHECK(g["settings"]["username"].as_string() == "u");
	CHECK(g["settings"]["max_parallel"].as_int() == 3);
	CHECK(g["settings"]["password_set"].as_bool());
	CHECK(g.dump().find("secret") == std::string::npos); // the password never goes back out

	// An empty password keeps the current one.
	Json keep = op("settings_set");
	Json c2 = Json::object();
	c2.set("password", "").set("auto_retry", false);
	keep.set("settings", c2);
	REQUIRE(d.call(keep)["ok"].as_bool());
	Config saved;
	std::string err;
	REQUIRE(load_config(d.paths.config, saved, &err));
	CHECK(saved.password == "secret");
	CHECK_FALSE(saved.auto_retry);

	Json bad = op("settings_set");
	Json c3 = Json::object();
	c3.set("max_parallel", 99);
	bad.set("settings", c3);
	Json br = d.call(bad);
	CHECK_FALSE(br["ok"].as_bool());
	CHECK(br["error"].as_string().find("max_parallel") != std::string::npos);

	CHECK_FALSE(d.call(op("no_such_op"))["ok"].as_bool());
}

TEST_CASE("server: browsing through a fake Xtream server", "[server]")
{
	TestServer fake("");
	fake.body_override = R"([{"category_id": "1", "category_name": "Action"},
	    {"category_id": 2, "category_name": "Drama"}])";
	Config cfg;
	cfg.server = "http://127.0.0.1:" + std::to_string(fake.port());
	cfg.username = "u";
	cfg.password = "p";
	Daemon d(cfg);

	Json req = op("categories");
	req.set("mode", "movies");
	Json r = d.call(req);
	REQUIRE(r["ok"].as_bool());
	REQUIRE(r["categories"].size() == 2);
	CHECK(r["categories"].at(1)["id"].as_string() == "2");
	CHECK(r["categories"].at(1)["name"].as_string() == "Drama");
	CHECK(fake.paths().back().find("action=get_vod_categories") != std::string::npos);
	CHECK(fake.paths().back().find("username=u") != std::string::npos);

	Json bad = op("categories");
	bad.set("mode", "nope");
	CHECK_FALSE(d.call(bad)["ok"].as_bool());

	Json su = op("stream_url");
	su.set("kind", "episode").set("id", "5").set("ext", "mkv");
	CHECK(d.call(su)["url"].as_string() == cfg.server + "/series/u/p/5.mkv");
	su.set("id", "../5");
	CHECK_FALSE(d.call(su)["ok"].as_bool());
}

TEST_CASE("server: enqueue, list and delete", "[server]")
{
	const std::string data = random_bytes(200000);
	TestServer fake(data);
	Config cfg;
	cfg.server = "http://127.0.0.1:" + std::to_string(fake.port());
	cfg.username = "u";
	cfg.password = "p";
	Daemon d(cfg);

	Json items = Json::array();
	Json it = Json::object();
	it.set("kind", "movie").set("id", "11").set("ext", "mkv").set("title", "Some Movie: The Return");
	items.push(it);
	Json req = op("enqueue");
	req.set("items", items);
	Json r = d.call(req);
	REQUIRE(r["ok"].as_bool());
	CHECK(r["added"].as_int() == 1);

	std::string dest = d.paths.movies_dir + "/Some Movie_ The Return.mkv";
	Json last;
	for (int i = 0; i < 200; i++) {
		last = d.call(op("queue_list"));
		if (last["downloads"].at(0)["state"].as_string() == "completed")
			break;
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
	CHECK(last["downloads"].at(0)["state"].as_string() == "completed");
	CHECK(last["summary"]["completed"].as_int() == 1);
	CHECK(read_bytes(dest) == data);

	Json del = op("queue_delete");
	Json ids = Json::array();
	ids.push(last["downloads"].at(0)["id"]);
	del.set("ids", ids);
	CHECK(d.call(del)["changed"].as_int() == 1);
	CHECK_FALSE(file_exists(dest));
	CHECK(d.call(op("queue_list"))["downloads"].size() == 0);
}
