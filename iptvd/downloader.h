// Resumable HTTP download engine (port of downloader.py).
//
// Files (movies, episodes) download to "<dest>.part". After a failure or a
// pause, the next attempt asks the server for the remaining bytes with an HTTP
// Range request and appends them. The .part file is renamed to its final name
// only once every byte announced by the server has arrived.
//
// Live channels have no fixed length, so they record straight into the
// destination file. Resuming a live recording appends new footage to it,
// which is fine for MPEG-TS.
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace iptv {

constexpr const char *kPartSuffix = ".part";

enum class DlStatus {
	Completed,  // whole file on disk under its final name
	Stopped,    // should_stop() asked us to stop; partial data kept
	Incomplete, // connection ended before the announced size; resumable
	Error,      // HTTP/network/disk error; partial data kept, resumable
};

struct Progress {
	int64_t done = 0;          // whole file, including resumed bytes
	int64_t total = -1;        // -1 when unknown
	int64_t session_bytes = 0; // this attempt only
	double elapsed = 0;        // seconds, this attempt
	int64_t resumed_from = 0;
	bool restarted = false;
	double speed() const { return static_cast<double>(session_bytes) / (elapsed > 0.001 ? elapsed : 0.001); }
};

struct DownloadResult {
	DlStatus status = DlStatus::Error;
	int64_t done = 0;
	int64_t total = -1;
	std::string message;
	int64_t resumed_from = 0;
	bool restarted = false;
};

struct DownloadOptions {
	bool live = false;
	long connect_timeout = 15;
	long read_timeout = 60;
	double progress_interval = 0.25;
	std::function<void(const Progress &)> on_progress;
	std::function<bool()> should_stop;
};

struct ContentRange {
	int64_t first = 0, last = 0;
	int64_t total = -1; // -1 for "*"
	bool operator==(const ContentRange &) const = default;
};

std::string part_path(const std::string &dest);
std::string working_path(const std::string &dest, bool live);
int64_t partial_size(const std::string &dest, bool live);
// "bytes 100-199/1000" -> {100, 199, 1000}; total is -1 for "*".
std::optional<ContentRange> parse_content_range(std::string_view value);

// Downloads `url` to `dest`, resuming from any partial data. Never throws for
// network, HTTP or disk errors; they come back in the result.
DownloadResult download(const std::string &url, const std::string &dest, const DownloadOptions &opt);

} // namespace iptv
