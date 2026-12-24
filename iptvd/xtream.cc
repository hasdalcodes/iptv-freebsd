#include "xtream.h"

#include <cstdio>
#include <syslog.h>

#include "http.h"
#include "text.h"

namespace iptv {

Credentials
Credentials::from(const Config &cfg)
{
	Credentials c;
	c.host = trim(cfg.server);
	while (!c.host.empty() && c.host.back() == '/')
		c.host.pop_back();
	c.user = trim(cfg.username);
	c.password = trim(cfg.password);
	return c;
}

std::string
build_stream_url(const Credentials &c, const std::string &stream_id, const std::string &ext, const std::string &kind)
{
	std::string path;
	if (kind == "movie")
		path = "movie";
	else if (kind == "episode" || kind == "series_episode")
		path = "series";
	else
		path = "live";
	return c.host + "/" + path + "/" + c.user + "/" + c.password + "/" + stream_id + "." + ext;
}

bool
valid_id(const std::string &id)
{
	if (id.empty() || id.size() > 64)
		return false;
	for (char ch : id) {
		bool ok = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
		    ch == '_' || ch == '-';
		if (!ok)
			return false;
	}
	return true;
}

std::string
safe_ext(const std::string &ext, const std::string &def)
{
	std::string e = trim(ext);
	if (e.empty() || e.size() > 8)
		return def;
	for (char ch : e)
		if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')))
			return def;
	return e;
}

static const char *
items_action(const std::string &mode)
{
	if (mode == "movies")
		return "get_vod_streams";
	if (mode == "series")
		return "get_series";
	if (mode == "live")
		return "get_live_streams";
	return nullptr;
}

static const char *
categories_action(const std::string &mode)
{
	if (mode == "movies")
		return "get_vod_categories";
	if (mode == "series")
		return "get_series_categories";
	if (mode == "live")
		return "get_live_categories";
	return nullptr;
}

// str(x) of a JSON id, the way Python's str() would print an int or string.
static std::string
id_string(const Json &v)
{
	if (v.is_int() || v.is_string())
		return trim(v.as_string());
	if (v.is_float())
		return std::to_string(v.as_int());
	return "";
}

Json
normalize_items(const std::string &mode, const Json &list)
{
	Json out = Json::array();
	for (const Json &item : list.items()) {
		if (!item.is_object())
			continue;
		std::string title = trim(item["name"].as_string());
		if (title.empty())
			title = trim(item["title"].as_string());
		if (title.empty())
			title = "Untitled";
		Json n = Json::object();
		std::string id;
		if (mode == "series") {
			id = id_string(item["series_id"]);
			n.set("kind", "series").set("ext", "");
			n.set("preview", series_preview(item).to_json());
		} else if (mode == "movies") {
			id = id_string(item["stream_id"]);
			n.set("kind", "movie").set("ext", safe_ext(item["container_extension"].as_string(), "mp4"));
			n.set("preview", movie_preview(item).to_json());
		} else {
			id = id_string(item["stream_id"]);
			n.set("kind", "live").set("ext", "ts");
			n.set("preview", live_preview(item).to_json());
		}
		if (!valid_id(id))
			continue;
		n.set("id", id).set("title", title);
		out.push(n);
	}
	return out;
}

static int
to_int_or(const Json &v, int def)
{
	int64_t n = v.as_int(INT64_MIN);
	if (n == INT64_MIN || n < 0 || n > 100000)
		return def;
	return static_cast<int>(n);
}

Json
normalize_series_info(const Json &res, const std::string &series_title, const Preview &base)
{
	Preview series = series_info_preview(res, base);
	Json episodes = Json::array();
	Json by_season = res["episodes"];

	std::vector<std::pair<std::string, Json>> seasons;
	if (by_season.is_object()) {
		seasons = by_season.entries();
	} else if (by_season.is_array()) {
		int i = 1;
		for (const Json &v : by_season.items())
			seasons.emplace_back(std::to_string(i++), v);
	}
	for (const auto &[season_key, ep_list] : seasons) {
		if (!ep_list.is_object() && !ep_list.is_array())
			continue;
		for (const Json &ep : ep_list.items()) {
			if (!ep.is_object())
				continue;
			int season_num = to_int_or(Json::str(season_key), 1);
			int s = ep["season"].valid() && clean_value(ep["season"]) != "" ?
			    to_int_or(ep["season"], 1) :
			    season_num;
			int e = to_int_or(ep["episode_num"], 0);
			std::string raw = trim(ep["title"].as_string());
			if (raw.empty())
				raw = trim(ep["name"].as_string());
			if (raw.empty())
				raw = "Episode " + std::to_string(e);
			char tag[32];
			snprintf(tag, sizeof(tag), "[S%02dE%02d] ", s, e);
			std::string title = tag + raw;
			std::string id = id_string(ep["id"]);
			if (!valid_id(id))
				continue;
			Json n = Json::object();
			n.set("kind", "episode").set("id", id).set("title", title);
			n.set("series_title", series_title);
			n.set("ext", safe_ext(ep["container_extension"].as_string(), "mp4"));
			n.set("season", s).set("episode", e);
			n.set("preview", episode_preview(ep, title, series).to_json());
			episodes.push(n);
		}
	}
	Json out = Json::object();
	out.set("preview", series.to_json());
	out.set("episodes", episodes);
	return out;
}

void
XtreamClient::set_credentials(const Credentials &c)
{
	std::lock_guard<std::mutex> lk(mu_);
	creds_ = c;
	generation_++;
	full_catalog_.clear();
}

Credentials
XtreamClient::credentials() const
{
	std::lock_guard<std::mutex> lk(mu_);
	return creds_;
}

Json
XtreamClient::api(const Credentials &c, const std::string &action,
    const std::vector<std::pair<std::string, std::string>> &params, long connect_timeout, long read_timeout,
    std::string *err) const
{
	if (!c.valid()) {
		if (err)
			*err = "No account set up. Enter the server login in Settings (F2).";
		return Json();
	}
	std::string url = c.endpoint() + "?username=" + url_escape(c.user) + "&password=" + url_escape(c.password);
	if (!action.empty())
		url += "&action=" + url_escape(action);
	for (const auto &[k, v] : params)
		url += "&" + url_escape(k) + "=" + url_escape(v);
	HttpOptions o;
	o.connect_timeout = connect_timeout;
	o.read_timeout = read_timeout;
	o.retries = 3;
	HttpResponse r = http_get(url, o, shutdown_);
	if (!r.ok()) {
		if (err)
			*err = r.describe();
		return Json();
	}
	std::string perr;
	Json j = Json::parse(r.body, &perr);
	if (!j.valid() && err)
		*err = "Bad reply from server: " + perr;
	return j;
}

Json
XtreamClient::account(std::string *err) const
{
	Json res = api(credentials(), "", {}, 12, 30, err);
	if (!res.valid())
		return Json();
	Json ui = res["user_info"];
	if (!ui.is_object() || ui["auth"].as_int(1) == 0) {
		if (err)
			*err = "Login failed: check server, username and password";
		return Json();
	}
	Json out = Json::object();
	out.set("status", ui["status"].as_string());
	out.set("exp_date", ui["exp_date"].as_string());
	out.set("max_connections", ui["max_connections"].as_string());
	out.set("active_cons", ui["active_cons"].as_string());
	return out;
}

Json
XtreamClient::categories(const std::string &mode, std::string *err) const
{
	const char *action = categories_action(mode);
	if (!action) {
		if (err)
			*err = "unknown mode";
		return Json();
	}
	Json res = api(credentials(), action, {}, 15, 45, err);
	if (!res.valid())
		return Json();
	Json out = Json::array();
	for (const Json &c : res.items()) {
		if (!c.is_object())
			continue;
		Json n = Json::object();
		n.set("id", id_string(c["category_id"]));
		std::string name = trim(c["category_name"].as_string());
		n.set("name", name.empty() ? "Unnamed" : name);
		out.push(n);
	}
	return out;
}

Json
XtreamClient::items(const std::string &mode, const std::string &category_id, std::string *err)
{
	const char *action = items_action(mode);
	if (!action) {
		if (err)
			*err = "unknown mode";
		return Json();
	}
	Credentials c;
	uint64_t gen;
	Json full;
	{
		std::lock_guard<std::mutex> lk(mu_);
		c = creds_;
		gen = generation_;
		auto it = full_catalog_.find(mode);
		if (it != full_catalog_.end())
			full = it->second;
	}
	auto filter = [&](const Json &all) {
		Json picked = Json::array();
		for (const Json &x : all.items())
			if (id_string(x["category_id"]) == category_id)
				picked.push(x);
		return normalize_items(mode, picked);
	};
	if (full.valid())
		return filter(full);

	std::string e1;
	Json res = api(c, action, { { "category_id", category_id } }, 15, 75, &e1);
	if (res.valid())
		return normalize_items(mode, res); // an object (e.g. an empty category) gives an empty list
	if (!c.valid()) {
		if (err)
			*err = e1;
		return Json();
	}
	// Some servers are slow to filter by category: download the full catalog
	// once and filter it locally from then on.
	syslog(LOG_INFO, "category query failed (%s); fetching the full %s catalog", e1.c_str(), mode.c_str());
	std::string e2;
	Json all = api(c, action, {}, 20, 120, &e2);
	if (!all.is_array()) {
		if (err)
			*err = e2.empty() ? "Bad reply from server" : e2;
		return Json();
	}
	{
		std::lock_guard<std::mutex> lk(mu_);
		if (gen == generation_)
			full_catalog_[mode] = all;
	}
	return filter(all);
}

Json
XtreamClient::series_info(const std::string &series_id, const std::string &title, const Preview &base,
    std::string *err) const
{
	Json res = api(credentials(), "get_series_info", { { "series_id", series_id } }, 15, 60, err);
	if (!res.valid())
		return Json();
	if (!res.is_object())
		res = Json::object();
	return normalize_series_info(res, title, base);
}

Json
XtreamClient::vod_info(const std::string &vod_id, const Preview &base, std::string *err) const
{
	Json res = api(credentials(), "get_vod_info", { { "vod_id", vod_id } }, 10, 30, err);
	if (!res.valid())
		return Json();
	if (!res.is_object())
		return base.to_json();
	return movie_info_preview(res, base).to_json();
}

} // namespace iptv
