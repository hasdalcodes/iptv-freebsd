#include "preview.h"

#include <cctype>
#include <initializer_list>

#include "text.h"

namespace iptv {

std::string
clean_value(const Json &v)
{
	if (!v.valid() || v.is_null() || v.is_bool() || v.is_object() || v.is_array())
		return "";
	if (v.is_int())
		return v.as_int() == 0 ? "" : v.as_string();
	if (v.is_float())
		return v.as_double() == 0 ? "" : v.as_string();
	std::string s = trim(v.as_string());
	std::string l = to_lower(s);
	if (l.empty() || l == "null" || l == "none" || l == "n/a" || l == "0")
		return "";
	return s;
}

static std::string
first(std::initializer_list<Json> values)
{
	for (const Json &v : values) {
		std::string c = clean_value(v);
		if (!c.empty())
			return c;
	}
	return "";
}

static std::string
url(std::initializer_list<Json> values)
{
	for (Json v : values) {
		if (v.is_array())  // e.g. backdrop_path: ["https://..."]
			v = v.at(0);
		std::string c = clean_value(v);
		if (c.rfind("http://", 0) == 0 || c.rfind("https://", 0) == 0)
			return c;
	}
	return "";
}

static std::string
year(std::initializer_list<Json> values)
{
	for (const Json &v : values) {
		std::string c = clean_value(v);
		if (c.size() >= 4 && isdigit(static_cast<unsigned char>(c[0])) &&
		    isdigit(static_cast<unsigned char>(c[1])) && isdigit(static_cast<unsigned char>(c[2])) &&
		    isdigit(static_cast<unsigned char>(c[3])))
			return c.substr(0, 4);
	}
	return "";
}

// Servers return "info" as an object, or as an empty list when there is no data.
static Json
info_of(const Json &obj)
{
	Json info = obj["info"];
	return info.is_object() ? info : Json();
}

Json
Preview::to_json() const
{
	Json j = Json::object();
	j.set("title", title).set("poster", poster).set("year", year).set("rating", rating);
	j.set("genre", genre).set("plot", plot).set("duration", duration);
	return j;
}

Preview
Preview::from_json(const Json &j)
{
	Preview p;
	p.title = j["title"].as_string();
	p.poster = j["poster"].as_string();
	p.year = j["year"].as_string();
	p.rating = j["rating"].as_string();
	p.genre = j["genre"].as_string();
	p.plot = j["plot"].as_string();
	p.duration = j["duration"].as_string();
	return p;
}

Preview
merge_preview(const Preview &base, const Preview &extra)
{
	Preview out = base;
	auto take = [](std::string &dst, const std::string &src) {
		if (!src.empty())
			dst = src;
	};
	take(out.title, extra.title);
	take(out.poster, extra.poster);
	take(out.year, extra.year);
	take(out.rating, extra.rating);
	take(out.genre, extra.genre);
	take(out.plot, extra.plot);
	take(out.duration, extra.duration);
	return out;
}

Preview
movie_preview(const Json &item)
{
	Preview p;
	p.title = first({ item["name"], item["title"] });
	p.poster = url({ item["stream_icon"], item["cover"] });
	p.year = year({ item["year"], item["releaseDate"], item["release_date"] });
	p.rating = first({ item["rating"], item["rating_5based"] });
	p.genre = first({ item["genre"] });
	p.plot = first({ item["plot"] });
	return p;
}

Preview
movie_info_preview(const Json &vod_info, const Preview &base)
{
	Json info = info_of(vod_info);
	Json movie_data = vod_info["movie_data"];
	if (!movie_data.is_object())
		movie_data = Json();
	Preview extra;
	extra.title = first({ info["name"], movie_data["name"] });
	extra.poster = url({ info["movie_image"], info["cover_big"], info["cover"] });
	extra.year = year({ info["releasedate"], info["release_date"], info["year"] });
	extra.rating = first({ info["rating"] });
	extra.genre = first({ info["genre"] });
	extra.plot = first({ info["plot"], info["description"] });
	extra.duration = first({ info["duration"] });
	return merge_preview(base, extra);
}

Preview
series_preview(const Json &item)
{
	Preview p;
	p.title = first({ item["name"], item["title"] });
	p.poster = url({ item["cover"], item["stream_icon"], item["backdrop_path"] });
	p.year = year({ item["year"], item["releaseDate"], item["release_date"] });
	p.rating = first({ item["rating"], item["rating_5based"] });
	p.genre = first({ item["genre"] });
	p.plot = first({ item["plot"] });
	return p;
}

Preview
series_info_preview(const Json &series_info, const Preview &base)
{
	Json info = info_of(series_info);
	Preview extra;
	extra.title = first({ info["name"] });
	extra.poster = url({ info["cover"], info["backdrop_path"] });
	extra.year = year({ info["releaseDate"], info["release_date"], info["year"] });
	extra.rating = first({ info["rating"] });
	extra.genre = first({ info["genre"] });
	extra.plot = first({ info["plot"] });
	return merge_preview(base, extra);
}

Preview
episode_preview(const Json &ep, const std::string &title, const Preview &series)
{
	Json info = info_of(ep);
	Preview p;
	p.title = title;
	p.poster = url({ info["movie_image"], info["cover_big"] });
	if (p.poster.empty())
		p.poster = series.poster;
	p.year = year({ info["releasedate"], info["release_date"], info["air_date"] });
	p.rating = first({ info["rating"] });
	p.genre = series.genre;
	p.plot = first({ info["plot"], info["overview"] });
	p.duration = first({ info["duration"] });
	return p;
}

Preview
live_preview(const Json &item)
{
	Preview p;
	p.title = first({ item["name"], item["title"] });
	p.poster = url({ item["stream_icon"] });
	return p;
}

} // namespace iptv
