#include <catch2/catch_test_macros.hpp>

#include <sys/stat.h>

#include <chrono>
#include <thread>

#include "fsutil.h"
#include "queue.h"
#include "testserver.h"
#include "xtream.h"

using namespace iptv;

static QueueEntry
entry(const std::string &kind, const std::string &id, const std::string &path, DlState st, int64_t done, int64_t total)
{
	QueueEntry e;
	e.kind = kind;
	e.stream_id = id;
	e.ext = "mp4";
	e.filepath = path;
	e.filename = base_name(path);
	e.state = st;
	e.done = done;
	e.total = total;
	return e;
}

TEST_CASE("queue file round trip", "[queue]")
{
	TempDir tmp;
	std::string a = tmp / "a.mp4";
	write_bytes(a + ".part", std::string(10, 'x'));
	std::string path = tmp / "queue.json";
	std::vector<QueueEntry> in = {
		entry("movie", "1", a, DlState::Downloading, 3, 100),
		entry("episode", "2", tmp / "b.mkv", DlState::Completed, 50, 50),
		entry("movie", "3", tmp / "c.mp4", DlState::Paused, 0, -1),
		entry("live", "4", tmp / "d.ts", DlState::Error, 0, -1),
	};
	std::string err;
	REQUIRE(DownloadQueue::save_entries(path, in, &err));
	struct stat st;
	REQUIRE(stat(path.c_str(), &st) == 0);
	CHECK((st.st_mode & 0777) == 0600);

	auto out = DownloadQueue::load_entries(path);
	REQUIRE(out.size() == 4);
	CHECK(out[0].state == DlState::Queued); // interrupted: continues on its own
	CHECK(out[0].done == 10);               // read from the .part on disk
	CHECK(out[0].total == 100);
	CHECK(out[1].state == DlState::Completed);
	CHECK(out[1].done == 50);
	CHECK(out[2].state == DlState::Paused); // paused by the user stays paused
	CHECK(out[2].total == -1);
	CHECK(out[3].state == DlState::Error);
	CHECK(out[3].kind == "live");
}

TEST_CASE("missing or corrupt queue files load as empty", "[queue]")
{
	TempDir tmp;
	CHECK(DownloadQueue::load_entries(tmp / "nope.json").empty());
	write_bytes(tmp / "bad.json", "{not json");
	CHECK(DownloadQueue::load_entries(tmp / "bad.json").empty());
	// The Python version's "cancelled" state and "series_episode" kind are understood.
	write_bytes(tmp / "py.json", R"({"version": 1, "downloads": [
	    {"kind": "series_episode", "stream_id": "9", "ext": "mkv", "filepath": "/x/y.mkv",
	     "filename": "y.mkv", "state": "cancelled", "done": 0, "total": null},
	    {"kind": "movie", "stream_id": "../evil", "filepath": "/x/z.mp4", "state": "queued"}]})");
	auto out = DownloadQueue::load_entries(tmp / "py.json");
	REQUIRE(out.size() == 1);
	CHECK(out[0].kind == "episode");
	CHECK(out[0].state == DlState::Paused);
}

static Json
wait_for_state(DownloadQueue &q, const std::string &state, int seconds = 20)
{
	auto until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
	while (std::chrono::steady_clock::now() < until) {
		Json l = q.list();
		Json d = l["downloads"].at(0);
		if (d["state"].as_string() == state)
			return d;
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
	return q.list()["downloads"].at(0);
}

TEST_CASE("queue downloads, pauses, resumes and deletes", "[queue]")
{
	const std::string data = random_bytes(2 * 1024 * 1024);
	TestServer srv(data);
	srv.delay_ms_per_chunk = 100;
	TempDir tmp;
	Paths paths;
	paths.state_dir = tmp / "state";
	paths.movies_dir = tmp / "movies";
	paths.series_dir = tmp / "series";
	paths.live_dir = tmp / "live";

	std::atomic<bool> stop{ false };
	XtreamClient xt(&stop);
	Credentials c;
	c.host = "http://127.0.0.1:" + std::to_string(srv.port());
	c.user = "u";
	c.password = "p";
	xt.set_credentials(c);

	DownloadQueue q(paths, &xt);
	q.set_limits(2, false);
	q.load();
	q.start();

	Json items = Json::array();
	Json it = Json::object();
	it.set("kind", "episode").set("id", "42").set("ext", "mkv");
	it.set("title", "[S01E01] Pilot").set("series_title", "My Show");
	items.push(it);
	Json r = q.enqueue(items);
	CHECK(r["added"].as_int() == 1);
	CHECK(q.enqueue(items)["already_listed"].as_int() == 1);

	const std::string dest = paths.series_dir + "/My Show/My Show - [S01E01] Pilot.mkv";
	Json d = wait_for_state(q, "downloading");
	int64_t id = d["id"].as_int();

	// Pause keeps the partial data.
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	Json ids = Json::array();
	ids.push(Json::num(id));
	CHECK(q.pause(ids)["changed"].as_int() == 1);
	d = wait_for_state(q, "paused");
	std::this_thread::sleep_for(std::chrono::milliseconds(300)); // let the worker exit
	CHECK(file_size(dest + ".part") > 0);

	srv.delay_ms_per_chunk = 0;
	CHECK(q.resume(ids)["changed"].as_int() == 1);
	d = wait_for_state(q, "completed");
	CHECK(d["state"].as_string() == "completed");
	CHECK(read_bytes(dest) == data);
	auto ranges = srv.ranges();
	REQUIRE(ranges.size() == 2);
	CHECK(ranges[1].rfind("bytes=", 0) == 0); // the second request resumed
	CHECK(srv.paths()[0] == "/series/u/p/42.mkv");

	// Already on disk.
	q.remove(ids);
	r = q.enqueue(items);
	CHECK(r["on_disk"].as_int() == 1);
	id = q.list()["downloads"].at(0)["id"].as_int();
	ids = Json::array();
	ids.push(Json::num(id));
	q.remove_and_delete(ids);
	CHECK_FALSE(file_exists(dest));
	CHECK_FALSE(is_dir(paths.series_dir + "/My Show")); // empty series folder removed
	CHECK(is_dir(paths.series_dir));
	q.stop();
}

TEST_CASE("interrupted downloads continue after a restart", "[queue]")
{
	const std::string data = random_bytes(1024 * 1024);
	TestServer srv(data);
	srv.delay_ms_per_chunk = 100;
	TempDir tmp;
	Paths paths;
	paths.state_dir = tmp / "state";
	paths.movies_dir = tmp / "movies";
	std::atomic<bool> stop{ false };
	XtreamClient xt(&stop);
	Credentials c{ "http://127.0.0.1:" + std::to_string(srv.port()), "u", "p" };
	xt.set_credentials(c);

	Json items = Json::array();
	Json it = Json::object();
	it.set("kind", "movie").set("id", "7").set("ext", "mp4").set("title", "Film");
	items.push(it);
	{
		DownloadQueue q(paths, &xt);
		q.load();
		q.start();
		q.enqueue(items);
		wait_for_state(q, "downloading");
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		q.stop(); // like the daemon stopping
	}
	CHECK(file_size(paths.movies_dir + "/Film.mp4.part") > 0);
	srv.delay_ms_per_chunk = 0;
	DownloadQueue q2(paths, &xt);
	q2.load();
	q2.start();
	Json d = wait_for_state(q2, "completed");
	CHECK(d["state"].as_string() == "completed");
	CHECK(read_bytes(paths.movies_dir + "/Film.mp4") == data);
	q2.stop();
}
