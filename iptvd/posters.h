// Poster fetching with an on-disk LRU cache (port of posters.py; decoding
// happens in the TUI).
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

namespace iptv {

constexpr size_t kMaxPosterBytes = 8 * 1024 * 1024; // ignore anything larger than a sane poster

// Deletes the least recently used files until the directory fits in max_bytes.
void prune_cache(const std::string &dir, int64_t max_bytes);

// "jpeg", "png", "webp", "gif" or "" from the first bytes.
std::string image_format(const std::string &data);

class PosterCache {
public:
	PosterCache(std::string dir, const std::atomic<bool> *shutdown);

	void set_max_bytes(int64_t n) { max_bytes_.store(n); }
	// Returns the image bytes, from the cache or the network. Only http(s)
	// URLs that return a known image format are accepted.
	bool get(const std::string &url, std::string &data, std::string *err);
	void prune() { prune_cache(dir_, max_bytes_.load()); }

	static std::string cache_name(const std::string &url);

private:
	std::string dir_;
	const std::atomic<bool> *shutdown_;
	std::atomic<int64_t> max_bytes_{ 200LL * 1024 * 1024 };
	std::atomic<int> added_since_prune_{ 0 };
};

} // namespace iptv
