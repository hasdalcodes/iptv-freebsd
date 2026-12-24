#include <catch2/catch_test_macros.hpp>

#include "json.h"
#include "preview.h"
#include "xtream.h"

using namespace iptv;

static Json
J(const char *s)
{
	std::string err;
	Json j = Json::parse(s, &err);
	INFO(err);
	REQUIRE(j.valid());
	return j;
}

static const char *VOD_ITEM = R"({"name": "Some Movie", "stream_id": 11,
    "stream_icon": "https://img.example/poster.jpg", "rating": "7.4", "container_extension": "mkv"})";
static const char *VOD_INFO = R"({"info": {"movie_image": "https://img.example/big.jpg", "plot": "A plot.",
    "releasedate": "2019-05-01", "genre": "Drama", "duration": "01:52:00", "rating": ""},
    "movie_data": {"stream_id": 11, "name": "Some Movie"}})";
static const char *SERIES_ITEM = R"({"name": "A Show", "series_id": 5, "cover": "http://img.example/show.png",
    "genre": "Comedy", "plot": "", "releaseDate": "2021-01-01", "rating": "8"})";
static const char *SERIES_INFO = R"({
    "info": {"name": "A Show", "cover": "http://img.example/show-hd.png", "plot": "Show plot."},
    "episodes": {"1": [
        {"id": "100", "episode_num": 1, "title": "Pilot", "container_extension": "mkv",
         "info": {"movie_image": "https://img.example/e1.jpg", "plot": "Ep plot", "duration": "00:42:00"}},
        {"id": "101", "episode_num": 2, "title": "Two", "info": []}]}})";

TEST_CASE("movie preview, then info", "[preview]")
{
	Preview base = movie_preview(J(VOD_ITEM));
	CHECK(base.poster == "https://img.example/poster.jpg");
	CHECK(base.rating == "7.4");
	Preview full = movie_info_preview(J(VOD_INFO), base);
	CHECK(full.poster == "https://img.example/big.jpg");
	CHECK(full.year == "2019");
	CHECK(full.plot == "A plot.");
	CHECK(full.rating == "7.4"); // an empty info rating doesn't erase the list rating
	CHECK(full.duration == "01:52:00");
}

TEST_CASE("movie info with an empty info list", "[preview]")
{
	Preview base = movie_preview(J(VOD_ITEM));
	CHECK(movie_info_preview(J(R"({"info": [], "movie_data": []})"), base) == base);
}

TEST_CASE("series and episode previews", "[preview]")
{
	Preview s = series_info_preview(J(SERIES_INFO), series_preview(J(SERIES_ITEM)));
	CHECK(s.poster == "http://img.example/show-hd.png");
	CHECK(s.plot == "Show plot.");
	CHECK(s.year == "2021");
	CHECK(s.genre == "Comedy");

	Json eps = J(SERIES_INFO)["episodes"]["1"];
	Preview e1 = episode_preview(eps.at(0), "[S01E01] Pilot", s);
	CHECK(e1.poster == "https://img.example/e1.jpg");
	CHECK(e1.duration == "00:42:00");
	Preview e2 = episode_preview(eps.at(1), "[S01E02] Two", s);
	CHECK(e2.poster == s.poster); // falls back to the series cover
	CHECK(e2.genre == "Comedy");
}

TEST_CASE("bad values are ignored", "[preview]")
{
	Preview p = movie_preview(J(R"({"name": "X", "stream_icon": "null", "rating": 0, "year": "None"})"));
	CHECK(p.poster.empty());
	CHECK(p.rating.empty());
	CHECK(p.year.empty());
	CHECK(series_preview(J(R"({"name": "Y", "backdrop_path": ["https://b.example/1.jpg"]})")).poster ==
	    "https://b.example/1.jpg");
	CHECK(movie_preview(J(R"({"rating": 7.5})")).rating == "7.5");
}

TEST_CASE("stream URLs", "[xtream]")
{
	Config cfg;
	cfg.server = "http://h:8080/";
	cfg.username = " u ";
	cfg.password = "p";
	Credentials c = Credentials::from(cfg);
	CHECK(build_stream_url(c, "1", "mp4", "movie") == "http://h:8080/movie/u/p/1.mp4");
	CHECK(build_stream_url(c, "2", "mkv", "episode") == "http://h:8080/series/u/p/2.mkv");
	CHECK(build_stream_url(c, "3", "ts", "live") == "http://h:8080/live/u/p/3.ts");
	CHECK(c.endpoint() == "http://h:8080/player_api.php");
}

TEST_CASE("ids and extensions are validated", "[xtream]")
{
	CHECK(valid_id("123"));
	CHECK(valid_id("ab-c_9"));
	CHECK_FALSE(valid_id(""));
	CHECK_FALSE(valid_id("../1"));
	CHECK_FALSE(valid_id("1/2"));
	CHECK(safe_ext("mkv", "mp4") == "mkv");
	CHECK(safe_ext("", "mp4") == "mp4");
	CHECK(safe_ext("m/kv", "mp4") == "mp4");
	CHECK(safe_ext("verylongext", "mp4") == "mp4");
}

TEST_CASE("item lists are normalised", "[xtream]")
{
	Json movies = normalize_items("movies", J(R"([
	    {"name": "M1", "stream_id": 7, "container_extension": "mkv", "category_id": "3"},
	    {"title": "M2", "stream_id": "8"},
	    {"name": "bad id", "stream_id": "../x"},
	    "not an object"])"));
	REQUIRE(movies.size() == 2);
	CHECK(movies.at(0)["id"].as_string() == "7");
	CHECK(movies.at(0)["ext"].as_string() == "mkv");
	CHECK(movies.at(0)["kind"].as_string() == "movie");
	CHECK(movies.at(1)["title"].as_string() == "M2");
	CHECK(movies.at(1)["ext"].as_string() == "mp4");

	Json series = normalize_items("series", J(R"([{"name": "S", "series_id": 5}])"));
	CHECK(series.at(0)["kind"].as_string() == "series");
	Json live = normalize_items("live", J(R"([{"name": "Ch", "stream_id": 9}])"));
	CHECK(live.at(0)["ext"].as_string() == "ts");
}

TEST_CASE("series info is normalised into episodes", "[xtream]")
{
	Json r = normalize_series_info(J(SERIES_INFO), "A Show", series_preview(J(SERIES_ITEM)));
	Json eps = r["episodes"];
	REQUIRE(eps.size() == 2);
	CHECK(eps.at(0)["title"].as_string() == "[S01E01] Pilot");
	CHECK(eps.at(0)["ext"].as_string() == "mkv");
	CHECK(eps.at(0)["series_title"].as_string() == "A Show");
	CHECK(eps.at(1)["title"].as_string() == "[S01E02] Two");
	CHECK(eps.at(1)["preview"]["poster"].as_string() == "http://img.example/show-hd.png");
	CHECK(r["preview"]["plot"].as_string() == "Show plot.");

	// Episodes as a list of lists, and seasons given on the episode.
	Json r2 = normalize_series_info(
	    J(R"({"episodes": [[{"id": 1, "episode_num": "3", "season": 2, "name": "N"}], [{"id": 2}]]})"), "X", {});
	REQUIRE(r2["episodes"].size() == 2);
	CHECK(r2["episodes"].at(0)["title"].as_string() == "[S02E03] N");
	CHECK(r2["episodes"].at(1)["title"].as_string() == "[S02E00] Episode 0");
}
