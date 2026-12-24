#include "posters.h"

#include <sys/stat.h>
#include <sys/time.h>

#include <algorithm>
#include <dirent.h>
#include <sha256.h>
#include <tuple>
#include <unistd.h>
#include <vector>

#include "fsutil.h"
#include "http.h"

namespace iptv {

void
prune_cache(const std::string &dir, int64_t max_bytes)
{
	DIR *d = opendir(dir.c_str());
	if (d == nullptr)
		return;
	std::vector<std::tuple<struct timespec, int64_t, std::string>> files;
	int64_t total = 0;
	while (struct dirent *e = readdir(d)) {
		if (e->d_name[0] == '.')
			continue;
		std::string p = path_join(dir, e->d_name);
		struct stat st;
		if (stat(p.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
			continue;
		files.emplace_back(st.st_atim, st.st_size, p);
		total += st.st_size;
	}
	closedir(d);
	std::sort(files.begin(), files.end(), [](const auto &a, const auto &b) {
		const struct timespec &ta = std::get<0>(a), &tb = std::get<0>(b);
		return ta.tv_sec != tb.tv_sec ? ta.tv_sec < tb.tv_sec : ta.tv_nsec < tb.tv_nsec;
	});
	for (const auto &[atime, size, path] : files) {
		if (total <= max_bytes)
			break;
		if (unlink(path.c_str()) == 0)
			total -= size;
	}
}

std::string
image_format(const std::string &d)
{
	auto starts = [&](const char *magic, size_t n, size_t at = 0) {
		return d.size() >= at + n && d.compare(at, n, magic, n) == 0;
	};
	if (starts("\xFF\xD8\xFF", 3))
		return "jpeg";
	if (starts("\x89PNG\r\n\x1A\n", 8))
		return "png";
	if (starts("RIFF", 4) && starts("WEBP", 4, 8))
		return "webp";
	if (starts("GIF87a", 6) || starts("GIF89a", 6))
		return "gif";
	return "";
}

PosterCache::PosterCache(std::string dir, const std::atomic<bool> *shutdown)
    : dir_(std::move(dir)), shutdown_(shutdown)
{
	make_dirs(dir_, 0750);
}

std::string
PosterCache::cache_name(const std::string &url)
{
	char hex[65];
	SHA256_Data(url.data(), url.size(), hex);
	return hex;
}

bool
PosterCache::get(const std::string &url, std::string &data, std::string *err)
{
	if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) {
		if (err)
			*err = "No poster";
		return false;
	}
	std::string path = path_join(dir_, cache_name(url));
	if (read_file(path, data) && !data.empty()) {
		utimes(path.c_str(), nullptr); // LRU for prune_cache
		return true;
	}
	HttpOptions o;
	o.connect_timeout = 8;
	o.read_timeout = 20;
	o.max_body = kMaxPosterBytes;
	o.retries = 1;
	HttpResponse r = http_get(url, o, shutdown_);
	if (!r.ok()) {
		if (err)
			*err = "Poster unavailable (" + r.describe() + ")";
		return false;
	}
	if (r.body.empty() || image_format(r.body).empty()) {
		if (err)
			*err = "Poster unavailable (not an image)";
		return false;
	}
	data = std::move(r.body);
	write_file_atomic(path, data, 0640);
	if (++added_since_prune_ >= 50) {
		added_since_prune_ = 0;
		prune();
	}
	return true;
}

} // namespace iptv
