// Poster/info extraction from Xtream API objects (port of xtream.py).
// Missing values are empty strings, so callers never need to check.
#pragma once

#include <string>

#include "json.h"

namespace iptv {

struct Preview {
	std::string title, poster, year, rating, genre, plot, duration;

	Json to_json() const;
	static Preview from_json(const Json &j);
	bool operator==(const Preview &) const = default;
};

// Fields from `extra` override `base` only when they are non-empty.
Preview merge_preview(const Preview &base, const Preview &extra);

Preview movie_preview(const Json &item);                         // get_vod_streams entry
Preview movie_info_preview(const Json &vod_info, const Preview &base); // get_vod_info response
Preview series_preview(const Json &item);                        // get_series entry
Preview series_info_preview(const Json &series_info, const Preview &base);
Preview episode_preview(const Json &ep, const std::string &title, const Preview &series);
Preview live_preview(const Json &item);                          // get_live_streams entry

// Exposed for tests: "" for null/0/"null"/"none"/"n/a"/"0", else the trimmed text.
std::string clean_value(const Json &v);

} // namespace iptv
