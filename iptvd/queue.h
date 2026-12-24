// The download queue: FIFO scheduling up to max_parallel, one thread per
// running download, auto-retry with back-off, and persistence so unfinished
// downloads continue after a daemon restart. Port of the queue logic in app.py.
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "config.h"
#include "downloader.h"
#include "json.h"

namespace iptv {

class XtreamClient;

enum class DlState { Queued, Downloading, Completed, Error, Paused };

const char *state_name(DlState s);

struct QueueEntry {
	uint64_t id = 0;
	std::string kind; // movie, episode, live
	std::string stream_id, ext, filepath, filename;
	DlState state = DlState::Queued;
	int64_t done = 0;
	int64_t total = -1;
	std::string message;     // last error, "Already on disk", ...
	std::string live_status; // shown while downloading
	double speed = 0;
	int auto_attempts = 0;
	bool pending_restart = false;
	bool retry_pending = false;
	std::chrono::steady_clock::time_point retry_at{};
	uint64_t attempt_id = 0;
	bool worker_alive = false;
	std::shared_ptr<std::atomic<bool>> cancel;

	bool live() const { return kind == "live"; }
	std::string status_text() const;
};

constexpr int kAutoResumeMax = 3;

class DownloadQueue {
public:
	DownloadQueue(const Paths &paths, const XtreamClient *xtream);
	~DownloadQueue();

	// Restores the saved queue. Queued and interrupted downloads continue.
	void load();
	void start();
	// Stops every download (keeping its data), saves and joins all threads.
	void stop();

	void set_limits(int max_parallel, bool auto_retry);
	// Credentials changed: queued downloads may be able to start now.
	void wake();

	// items: [{kind, id, ext, title, series_title}]
	Json enqueue(const Json &items);
	Json list() const;
	Json pause(const Json &ids);
	Json resume(const Json &ids);
	Json restart(const Json &ids);
	Json remove(const Json &ids);
	Json remove_and_delete(const Json &ids);

	// Exposed for tests.
	static bool save_entries(const std::string &path, const std::vector<QueueEntry> &entries, std::string *err);
	static std::vector<QueueEntry> load_entries(const std::string &path);

private:
	void scheduler_loop();
	void start_worker_locked(QueueEntry &e);
	void worker(uint64_t thread_key, uint64_t id, uint64_t attempt, std::string url, std::string path,
	    bool live, std::shared_ptr<std::atomic<bool>> cancel);
	void finished(uint64_t id, uint64_t attempt, const DownloadResult &r);
	void save_locked();
	QueueEntry *find_locked(uint64_t id);
	std::vector<uint64_t> ids_of(const Json &ids) const;
	void discard_data(QueueEntry &e);
	bool is_base_dir(const std::string &dir) const;

	Paths paths_;
	const XtreamClient *xtream_;
	mutable std::mutex mu_;
	std::condition_variable cv_;
	std::vector<QueueEntry> entries_; // oldest first
	uint64_t next_id_ = 1;
	int max_parallel_ = 2;
	bool auto_retry_ = true;
	std::string hint_;
	std::atomic<bool> stopping_{ false };
	std::thread scheduler_;
	std::map<uint64_t, std::thread> threads_;
	std::vector<uint64_t> finished_threads_;
	uint64_t next_thread_key_ = 1;
	// Files of removed entries to delete again once their worker has let go.
	std::map<uint64_t, std::vector<std::string>> orphan_deletes_;
};

} // namespace iptv
