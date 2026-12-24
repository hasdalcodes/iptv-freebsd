#include <catch2/catch_test_macros.hpp>

#include <sys/stat.h>

#include "downloader.h"
#include "fsutil.h"
#include "http.h"
#include "testserver.h"

using namespace iptv;

static const std::string DATA = random_bytes(3 * 1024 * 1024 + 123);

namespace {
struct CurlInit {
	CurlInit() { http_global_init(); }
} curl_init;
} // namespace

TEST_CASE("fresh download", "[downloader]")
{
	TestServer srv(DATA);
	TempDir tmp;
	std::string dest = tmp / "movie.mp4";
	DownloadResult r = download(srv.url(), dest, {});
	CHECK(r.status == DlStatus::Completed);
	CHECK(read_bytes(dest) == DATA);
	CHECK_FALSE(file_exists(dest + ".part"));
	CHECK(srv.ranges() == std::vector<std::string>{ "" });
	struct stat st;
	REQUIRE(stat(dest.c_str(), &st) == 0);
	mode_t mask = umask(0);
	umask(mask);
	CHECK((st.st_mode & 0777) == (0644 & ~mask));
}

TEST_CASE("dropped connection then resume", "[downloader]")
{
	TestServer srv(DATA);
	srv.cut_first_after = 1024 * 1024;
	TempDir tmp;
	std::string dest = tmp / "movie.mp4";

	DownloadResult first = download(srv.url(), dest, {});
	CHECK((first.status == DlStatus::Incomplete || first.status == DlStatus::Error));
	CHECK_FALSE(file_exists(dest));
	int64_t part = file_size(dest + ".part");
	CHECK(part > 0);
	CHECK(part <= 1024 * 1024);

	std::vector<Progress> progress;
	DownloadOptions o;
	o.on_progress = [&](const Progress &p) { progress.push_back(p); };
	DownloadResult second = download(srv.url(), dest, o);
	CHECK(second.status == DlStatus::Completed);
	CHECK(second.resumed_from == part);
	CHECK(read_bytes(dest) == DATA);
	CHECK(srv.ranges() == std::vector<std::string>{ "", "bytes=" + std::to_string(part) + "-" });
	REQUIRE_FALSE(progress.empty());
	CHECK(progress[0].done == part);
	CHECK(progress[0].total == static_cast<int64_t>(DATA.size()));
}

TEST_CASE("server ignores Range: restarts cleanly", "[downloader]")
{
	TestServer srv(DATA);
	srv.support_range = false;
	TempDir tmp;
	std::string dest = tmp / "movie.mp4";
	write_bytes(dest + ".part", "garbage that must not end up in the file");
	DownloadResult r = download(srv.url(), dest, {});
	CHECK(r.status == DlStatus::Completed);
	CHECK(r.restarted);
	CHECK(read_bytes(dest) == DATA);
}

TEST_CASE("416 on an already complete .part", "[downloader]")
{
	TestServer srv(DATA);
	TempDir tmp;
	std::string dest = tmp / "movie.mp4";
	write_bytes(dest + ".part", DATA);
	DownloadResult r = download(srv.url(), dest, {});
	CHECK(r.status == DlStatus::Completed);
	CHECK(read_bytes(dest) == DATA);
	CHECK_FALSE(file_exists(dest + ".part"));
}

TEST_CASE("416 with an oversized .part restarts", "[downloader]")
{
	TestServer srv(DATA);
	TempDir tmp;
	std::string dest = tmp / "movie.mp4";
	write_bytes(dest + ".part", DATA + "extra");
	DownloadResult r = download(srv.url(), dest, {});
	CHECK(r.status == DlStatus::Completed);
	CHECK(r.restarted);
	CHECK(read_bytes(dest) == DATA);
}

TEST_CASE("stop keeps the .part and resume finishes", "[downloader]")
{
	TestServer srv(DATA);
	srv.delay_ms_per_chunk = 5;
	TempDir tmp;
	std::string dest = tmp / "movie.mp4";
	int64_t seen = 0;
	DownloadOptions o;
	o.progress_interval = 0;
	o.on_progress = [&](const Progress &p) { seen = p.done; };
	o.should_stop = [&]() { return seen >= 256 * 1024; };
	DownloadResult r = download(srv.url(), dest, o);
	CHECK(r.status == DlStatus::Stopped);
	CHECK_FALSE(file_exists(dest));
	CHECK(file_size(dest + ".part") == r.done);
	CHECK(r.done >= 256 * 1024);
	CHECK(r.done < static_cast<int64_t>(DATA.size()));

	srv.delay_ms_per_chunk = 0;
	DownloadResult r2 = download(srv.url(), dest, {});
	CHECK(r2.status == DlStatus::Completed);
	CHECK(r2.resumed_from == r.done);
	CHECK(read_bytes(dest) == DATA);
}

TEST_CASE("HTTP errors are reported", "[downloader]")
{
	TestServer srv(DATA);
	srv.status = 404;
	TempDir tmp;
	DownloadResult r = download(srv.url(), tmp / "x.mp4", {});
	CHECK(r.status == DlStatus::Error);
	CHECK(r.message.find("404") != std::string::npos);
}

TEST_CASE("connection refused is an error, not a crash", "[downloader]")
{
	int port;
	{
		TestServer srv(DATA);
		port = srv.port();
	}
	TempDir tmp;
	DownloadOptions o;
	o.connect_timeout = 3;
	DownloadResult r = download("http://127.0.0.1:" + std::to_string(port) + "/x.mp4", tmp / "x.mp4", o);
	CHECK(r.status == DlStatus::Error);
	CHECK_FALSE(r.message.empty());
}

TEST_CASE("live recordings append without Range", "[downloader]")
{
	TestServer srv(DATA);
	TempDir tmp;
	std::string dest = tmp / "live.ts";
	write_bytes(dest, "earlier recording");
	DownloadOptions o;
	o.live = true;
	DownloadResult r = download(srv.url(), dest, o);
	CHECK(r.status == DlStatus::Completed);
	CHECK(srv.ranges() == std::vector<std::string>{ "" });
	CHECK(read_bytes(dest) == "earlier recording" + DATA);
}

TEST_CASE("parse_content_range", "[downloader]")
{
	CHECK(parse_content_range("bytes 5-9/10") == ContentRange{ 5, 9, 10 });
	CHECK(parse_content_range("bytes 5-9/*") == ContentRange{ 5, 9, -1 });
	CHECK(parse_content_range("BYTES 0-0/1") == ContentRange{ 0, 0, 1 });
	CHECK_FALSE(parse_content_range("garbage").has_value());
	CHECK_FALSE(parse_content_range("").has_value());
}
