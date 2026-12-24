#include <catch2/catch_test_macros.hpp>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>

#include <algorithm>
#include <dirent.h>
#include <unistd.h>

#include "config.h"
#include "fsutil.h"
#include "json.h"
#include "posters.h"
#include "proto.h"
#include "testserver.h"
#include "text.h"

using namespace iptv;

static mode_t
file_mode(const std::string &p)
{
	struct stat st;
	REQUIRE(stat(p.c_str(), &st) == 0);
	return st.st_mode & 0777;
}

TEST_CASE("sanitize_filename", "[text]")
{
	CHECK(sanitize_filename("The Matrix (1999)") == "The Matrix _1999_");
	CHECK(sanitize_filename("a/b\\c:d") == "a_b_c_d");
	CHECK(sanitize_filename("  [S01E02] x.y-z  ") == "[S01E02] x.y-z");
	CHECK(sanitize_filename("مسلسل عربي") == "مسلسل عربي"); // letters of any script are kept
	CHECK(sanitize_filename("") == "Untitled");
	CHECK(sanitize_filename("..") == "Untitled");
	CHECK(sanitize_filename("/") == "_");
	CHECK(sanitize_filename(std::string("bad\xff" "byte")) == "bad_byte");
	std::string long_name(400, 'x');
	CHECK(sanitize_filename(long_name).size() <= 180);
	std::string long_arabic;
	for (int i = 0; i < 150; i++)
		long_arabic += "ع";
	std::string cut = sanitize_filename(long_arabic);
	CHECK(cut.size() <= 180);
	CHECK(cut.size() % 2 == 0); // never cut inside a 2-byte character
}

TEST_CASE("sizes and case folding", "[text]")
{
	CHECK(fmt_size(-1) == "?");
	CHECK(fmt_size(0) == "0.0 MB");
	CHECK(fmt_size(1536LL * 1024) == "1.5 MB");
	CHECK(fmt_size(3LL * 1024 * 1024 * 1024) == "3.00 GB");
	CHECK(contains_ci("The MATRIX", "matrix"));
	CHECK(contains_ci("anything", ""));
	CHECK_FALSE(contains_ci("abc", "abd"));
	CHECK(to_lower("ÉCOLE") == "école");
	CHECK(display_width("abc") == 3);
	CHECK(display_width("日本") == 4);
}

TEST_CASE("json wrapper", "[json]")
{
	std::string err;
	Json j = Json::parse(R"({"a": 1, "b": "2", "c": [1, 2, 3], "d": null, "e": 1.5, "f": true})", &err);
	REQUIRE(j.is_object());
	CHECK(j["a"].as_int() == 1);
	CHECK(j["b"].as_int() == 2);
	CHECK(j["b"].as_string() == "2");
	CHECK(j["c"].size() == 3);
	CHECK(j["c"].at(2).as_int() == 3);
	CHECK(j["d"].is_null());
	CHECK(j["e"].as_string() == "1.5");
	CHECK(j["f"].as_bool());
	CHECK_FALSE(j["missing"].valid());
	CHECK(j["missing"]["deeper"].as_string("x") == "x");
	CHECK_FALSE(Json::parse("{not json", &err).valid());
	CHECK_FALSE(Json::parse("", &err).valid());

	// Macros must not be able to read files from untrusted input.
	Json m = Json::parse(R"(.include "/etc/passwd"
	    {"a": 1})", &err);
	CHECK((!m.valid() || !m.has("root")));

	Json o = Json::object();
	o.set("name", "x\"y\n").set("n", 5).set("list", Json::array().push(Json::str("é")));
	Json back = Json::parse(o.dump());
	CHECK(back["name"].as_string() == "x\"y\n");
	CHECK(back["n"].as_int() == 5);
	CHECK(back["list"].at(0).as_string() == "é");
	o.set("n", 6);
	CHECK(o["n"].as_int() == 6);
	CHECK(o.size() == 3);
}

TEST_CASE("config: save, load, validate", "[config]")
{
	TempDir tmp;
	std::string path = tmp / "etc/iptvd.conf";
	Config c;
	std::string err;
	REQUIRE(load_config(path, c, &err)); // missing file: defaults
	CHECK(c.max_parallel == 2);
	CHECK_FALSE(c.has_account());

	Json changes = Json::parse(R"({"server": " http://h:1/ ", "username": "u", "password": "p",
	    "max_parallel": 4, "auto_retry": false, "poster_cache_mb": 50})");
	REQUIRE(c.apply(changes, &err));
	CHECK(c.server == "http://h:1");
	REQUIRE(save_config(path, c, &err));
	CHECK(file_mode(path) == 0600);

	Config d;
	REQUIRE(load_config(path, d, &err));
	CHECK(d.server == "http://h:1");
	CHECK(d.password == "p");
	CHECK(d.max_parallel == 4);
	CHECK_FALSE(d.auto_retry);
	CHECK(d.poster_cache_mb == 50);
	CHECK_FALSE(d.public_json().has("password"));
	CHECK(d.public_json()["password_set"].as_bool());

	Config e = d;
	CHECK_FALSE(e.apply(Json::parse(R"({"max_parallel": 11})"), &err));
	CHECK(e.max_parallel == 4); // unchanged on failure
	CHECK_FALSE(e.apply(Json::parse(R"({"server": "ftp://x"})"), &err));
	CHECK_FALSE(e.apply(Json::parse(R"({"password": "a/b"})"), &err));
	CHECK_FALSE(e.apply(Json::parse(R"({"colour": "red"})"), &err));

	write_bytes(path, "server = ");
	CHECK_FALSE(load_config(path, d, &err));
}

TEST_CASE("atomic file writes", "[fs]")
{
	TempDir tmp;
	std::string p = tmp / "a/b/c.json";
	std::string err;
	REQUIRE(write_file_atomic(p, "hello", 0600, &err));
	CHECK(read_bytes(p) == "hello");
	CHECK(file_mode(p) == 0600);
	REQUIRE(write_file_atomic(p, "again", 0644, &err));
	CHECK(read_bytes(p) == "again");
	CHECK(dir_name("/a/b/c") == "/a/b");
	CHECK(dir_name("c") == ".");
	CHECK(base_name("/a/b/c") == "c");
	CHECK(path_join("/a/", "b") == "/a/b");
}

TEST_CASE("IPC framing", "[proto]")
{
	int sv[2];
	REQUIRE(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
	Json h = Json::object();
	h.set("op", "poster").set("n", 3);
	std::string payload("\0\x01\x02 binary", 10);
	REQUIRE(proto::send(sv[0], h, payload));
	Json got;
	std::string gp, err;
	REQUIRE(proto::recv(sv[1], got, gp, &err));
	CHECK(got["op"].as_string() == "poster");
	CHECK(got["n"].as_int() == 3);
	CHECK(gp == payload);

	// A bogus length is rejected instead of allocating gigabytes.
	unsigned char bad[8] = { 0xFF, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0 };
	REQUIRE(write(sv[0], bad, sizeof(bad)) == 8);
	CHECK_FALSE(proto::recv(sv[1], got, gp, &err));
	CHECK(err == "bad message size");

	close(sv[0]);
	CHECK_FALSE(proto::recv(sv[1], got, gp, &err));
	close(sv[1]);
}

TEST_CASE("poster cache pruning removes the oldest files", "[posters]")
{
	TempDir tmp;
	time_t now = time(nullptr);
	for (int i = 0; i < 5; i++) {
		std::string p = tmp / ("f" + std::to_string(i));
		write_bytes(p, std::string(100, 'x'));
		struct timeval tv[2] = { { now - 100 + i, 0 }, { now - 100 + i, 0 } };
		utimes(p.c_str(), tv);
	}
	prune_cache(tmp.path(), 250);
	std::vector<std::string> left;
	DIR *d = opendir(tmp.path().c_str());
	while (struct dirent *e = readdir(d))
		if (e->d_name[0] != '.')
			left.push_back(e->d_name);
	closedir(d);
	std::sort(left.begin(), left.end());
	CHECK(left == std::vector<std::string>{ "f3", "f4" });
}

TEST_CASE("image formats are recognised", "[posters]")
{
	CHECK(image_format("\xFF\xD8\xFF\xE0....") == "jpeg");
	CHECK(image_format("\x89PNG\r\n\x1A\n....") == "png");
	CHECK(image_format("RIFF\0\0\0\0WEBPVP8 ") == "");  // embedded NULs cut the literal
	CHECK(image_format(std::string("RIFF\0\0\0\0WEBPVP8 ", 16)) == "webp");
	CHECK(image_format("<html>") == "");
}

TEST_CASE("poster cache serves from disk the second time", "[posters]")
{
	std::string png = std::string("\x89PNG\r\n\x1A\n", 8) + "rest-of-image";
	TestServer srv(png);
	TempDir tmp;
	std::atomic<bool> stop{ false };
	PosterCache cache(tmp / "posters", &stop);
	std::string data, err;
	REQUIRE(cache.get(srv.url("/p.png"), data, &err));
	CHECK(data == png);
	REQUIRE(cache.get(srv.url("/p.png"), data, &err));
	CHECK(data == png);
	CHECK(srv.paths().size() == 1);
	CHECK_FALSE(cache.get("file:///etc/passwd", data, &err));
}

TEST_CASE("poster cache rejects non-images", "[posters]")
{
	TestServer srv("<html>error page</html>");
	TempDir tmp;
	std::atomic<bool> stop{ false };
	PosterCache cache(tmp / "posters", &stop);
	std::string data, err;
	CHECK_FALSE(cache.get(srv.url("/p.jpg"), data, &err));
	CHECK(err.find("not an image") != std::string::npos);
}
