#include "queue.h"

#include <algorithm>
#include <syslog.h>
#include <unistd.h>

#include "fsutil.h"
#include "text.h"
#include "xtream.h"

namespace iptv {

const char *
state_name(DlState s)
{
	switch (s) {
	case DlState::Queued:
		return "queued";
	case DlState::Downloading:
		return "downloading";
	case DlState::Completed:
		return "completed";
	case DlState::Error:
		return "error";
	case DlState::Paused:
		return "paused";
	}
	return "queued";
}

std::string
QueueEntry::status_text() const
{
	switch (state) {
	case DlState::Queued:
		return pending_restart ? "Queued (restarting)" : "Queued";
	case DlState::Downloading:
		return live_status.empty() ? "Downloading" : live_status;
	case DlState::Completed:
		if (!message.empty())
			return message;
		return live() ? "Recording saved" : "Completed";
	case DlState::Error:
		return "Error: " + message + " - Resume available";
	case DlState::Paused:
		return done ? "Paused - Resume available" : "Cancelled";
	}
	return "";
}

DownloadQueue::DownloadQueue(const Paths &paths, const XtreamClient *xtream) : paths_(paths), xtream_(xtream) {}

DownloadQueue::~DownloadQueue()
{
	stop();
}

// --- persistence ---------------------------------------------------------------
//
// Entries store what is needed to rebuild the request (kind, stream id,
// extension) rather than the stream URL, so the password isn't copied into a
// second file and a changed password still works when resuming.

bool
DownloadQueue::save_entries(const std::string &path, const std::vector<QueueEntry> &entries, std::string *err)
{
	Json list = Json::array();
	for (const QueueEntry &e : entries) {
		Json j = Json::object();
		j.set("kind", e.kind).set("stream_id", e.stream_id).set("ext", e.ext);
		j.set("filepath", e.filepath).set("filename", e.filename);
		j.set("state", state_name(e.state));
		j.set("done", e.done);
		j.set("total", e.total >= 0 ? Json::num(e.total) : Json::null());
		list.push(j);
	}
	Json doc = Json::object();
	doc.set("version", 1);
	doc.set("downloads", list);
	return write_file_atomic(path, doc.dump(true), 0600, err);
}

std::vector<QueueEntry>
DownloadQueue::load_entries(const std::string &path)
{
	std::vector<QueueEntry> out;
	Json doc = Json::parse_file(path);
	for (const Json &j : doc["downloads"].items()) {
		if (!j.is_object())
			continue;
		QueueEntry e;
		e.kind = j["kind"].as_string();
		if (e.kind == "series_episode")
			e.kind = "episode";
		e.stream_id = j["stream_id"].as_string();
		e.ext = safe_ext(j["ext"].as_string(), "mp4");
		e.filepath = j["filepath"].as_string();
		e.filename = j["filename"].as_string();
		if (e.filepath.empty() || !valid_id(e.stream_id) ||
		    (e.kind != "movie" && e.kind != "episode" && e.kind != "live"))
			continue;
		if (e.filename.empty())
			e.filename = base_name(e.filepath);
		std::string st = j["state"].as_string();
		// The daemon is a service: whatever was queued or running when it
		// stopped continues on its own.
		if (st == "completed")
			e.state = DlState::Completed;
		else if (st == "error")
			e.state = DlState::Error;
		else if (st == "paused" || st == "cancelled")
			e.state = DlState::Paused;
		else
			e.state = DlState::Queued;
		e.done = j["done"].as_int(0);
		e.total = j["total"].is_null() ? -1 : j["total"].as_int(-1);
		if (e.state != DlState::Completed)
			e.done = partial_size(e.filepath, e.live());
		out.push_back(std::move(e));
	}
	return out;
}

void
DownloadQueue::load()
{
	std::lock_guard<std::mutex> lk(mu_);
	entries_ = load_entries(paths_.queue_file());
	size_t resumed = 0;
	for (QueueEntry &e : entries_) {
		e.id = next_id_++;
		if (e.state == DlState::Queued)
			resumed++;
	}
	if (!entries_.empty())
		syslog(LOG_INFO, "restored %zu downloads, %zu continue now", entries_.size(), resumed);
}

void
DownloadQueue::save_locked()
{
	std::string err;
	if (!save_entries(paths_.queue_file(), entries_, &err))
		syslog(LOG_ERR, "could not save the download queue: %s", err.c_str());
}

// --- scheduling ------------------------------------------------------------------

void
DownloadQueue::start()
{
	stopping_ = false;
	scheduler_ = std::thread(&DownloadQueue::scheduler_loop, this);
}

void
DownloadQueue::stop()
{
	{
		std::lock_guard<std::mutex> lk(mu_);
		if (stopping_ && !scheduler_.joinable() && threads_.empty())
			return;
		stopping_ = true;
		for (QueueEntry &e : entries_)
			if (e.cancel)
				e.cancel->store(true);
	}
	cv_.notify_all();
	if (scheduler_.joinable())
		scheduler_.join();
	std::map<uint64_t, std::thread> threads;
	{
		std::lock_guard<std::mutex> lk(mu_);
		threads.swap(threads_);
	}
	for (auto &[key, t] : threads)
		if (t.joinable())
			t.join();
	std::lock_guard<std::mutex> lk(mu_);
	save_locked(); // running downloads are stored as interrupted and continue next time
}

void
DownloadQueue::set_limits(int max_parallel, bool auto_retry)
{
	{
		std::lock_guard<std::mutex> lk(mu_);
		max_parallel_ = std::clamp(max_parallel, 1, 10);
		auto_retry_ = auto_retry;
	}
	cv_.notify_all();
}

void
DownloadQueue::wake()
{
	cv_.notify_all();
}

void
DownloadQueue::scheduler_loop()
{
	std::unique_lock<std::mutex> lk(mu_);
	while (!stopping_) {
		auto now = std::chrono::steady_clock::now();
		auto wake_at = now + std::chrono::seconds(5);

		// Auto-resume failed downloads whose back-off has passed.
		bool changed = false;
		for (QueueEntry &e : entries_) {
			if (!e.retry_pending)
				continue;
			if (e.state != DlState::Error) {
				e.retry_pending = false;
			} else if (now >= e.retry_at) {
				e.retry_pending = false;
				e.state = DlState::Queued;
				changed = true;
			} else {
				wake_at = std::min(wake_at, e.retry_at);
			}
		}

		// Join workers that have finished.
		std::vector<std::thread> done;
		for (uint64_t key : finished_threads_) {
			auto it = threads_.find(key);
			if (it != threads_.end()) {
				done.push_back(std::move(it->second));
				threads_.erase(it);
			}
		}
		finished_threads_.clear();

		// Start queued downloads, oldest first, up to the limit.
		int active = 0;
		for (const QueueEntry &e : entries_)
			active += e.worker_alive ? 1 : 0;
		Credentials creds = xtream_->credentials();
		hint_.clear();
		for (QueueEntry &e : entries_) {
			if (active >= max_parallel_)
				break;
			// A previous worker must have exited before a new one may touch the file.
			if (e.state != DlState::Queued || e.worker_alive)
				continue;
			if (!creds.valid()) {
				hint_ = "No account set up: queued downloads wait for the server login (F2)";
				break;
			}
			start_worker_locked(e);
			active++;
			changed = true;
		}
		if (changed)
			save_locked();

		if (!done.empty()) {
			lk.unlock();
			for (std::thread &t : done)
				t.join();
			lk.lock();
			continue;
		}
		cv_.wait_until(lk, wake_at);
	}
}

void
DownloadQueue::start_worker_locked(QueueEntry &e)
{
	Credentials creds = xtream_->credentials();
	e.state = DlState::Downloading;
	e.cancel = std::make_shared<std::atomic<bool>>(false);
	e.attempt_id++;
	e.worker_alive = true;
	e.message.clear();
	e.live_status = "Starting...";
	e.speed = 0;
	std::string url = build_stream_url(creds, e.stream_id, e.ext, e.kind);
	uint64_t key = next_thread_key_++;
	threads_[key] = std::thread(&DownloadQueue::worker, this, key, e.id, e.attempt_id, url, e.filepath, e.live(),
	    e.cancel);
}

void
DownloadQueue::worker(uint64_t thread_key, uint64_t id, uint64_t attempt, std::string url, std::string path, bool live,
    std::shared_ptr<std::atomic<bool>> cancel)
{
	DownloadOptions o;
	o.live = live;
	o.should_stop = [this, cancel]() { return cancel->load() || stopping_.load(); };
	o.on_progress = [this, id, attempt](const Progress &p) {
		std::lock_guard<std::mutex> lk(mu_);
		QueueEntry *e = find_locked(id);
		if (!e || e->attempt_id != attempt || e->state != DlState::Downloading)
			return;
		e->done = p.done;
		e->total = p.total;
		e->speed = p.speed();
		if (p.restarted)
			e->live_status = "Downloading (server can't resume; restarted)";
		else if (p.resumed_from)
			e->live_status = "Resumed from " + fmt_size(p.resumed_from);
		else
			e->live_status = "Downloading";
	};
	DownloadResult r = download(url, path, o);
	finished(id, attempt, r);
	{
		std::lock_guard<std::mutex> lk(mu_);
		finished_threads_.push_back(thread_key);
	}
	cv_.notify_all();
}

void
DownloadQueue::finished(uint64_t id, uint64_t attempt, const DownloadResult &r)
{
	std::lock_guard<std::mutex> lk(mu_);
	auto orphan = orphan_deletes_.find(id);
	if (orphan != orphan_deletes_.end()) {
		for (const std::string &p : orphan->second)
			remove_file(p);
		orphan_deletes_.erase(orphan);
	}
	QueueEntry *e = find_locked(id);
	if (!e || e->attempt_id != attempt)
		return;
	e->worker_alive = false;
	e->speed = 0;
	e->done = r.done;
	if (r.total >= 0)
		e->total = r.total;
	if (stopping_)
		return; // stays "downloading" in the saved queue, so it continues next start

	if (e->pending_restart) {
		e->pending_restart = false;
		discard_data(*e);
		e->state = DlState::Queued;
	} else if (e->state == DlState::Downloading) { // ended on its own, not by a user action
		if (r.status == DlStatus::Completed) {
			e->state = DlState::Completed;
			e->message.clear();
			e->auto_attempts = 0;
			syslog(LOG_INFO, "completed: %s", e->filepath.c_str());
		} else {
			e->state = DlState::Error;
			e->message = r.message.empty() ? "Failed" : r.message;
			syslog(LOG_NOTICE, "download failed: %s: %s", e->filepath.c_str(), e->message.c_str());
			if (auto_retry_ && e->auto_attempts < kAutoResumeMax) {
				e->auto_attempts++;
				int delay = 5 * (1 << (e->auto_attempts - 1));
				e->message += " - auto-resume " + std::to_string(e->auto_attempts) + "/" +
				    std::to_string(kAutoResumeMax) + " in " + std::to_string(delay) + "s";
				e->retry_pending = true;
				e->retry_at = std::chrono::steady_clock::now() + std::chrono::seconds(delay);
			}
		}
	}
	save_locked();
}

QueueEntry *
DownloadQueue::find_locked(uint64_t id)
{
	for (QueueEntry &e : entries_)
		if (e.id == id)
			return &e;
	return nullptr;
}

void
DownloadQueue::discard_data(QueueEntry &e)
{
	std::string err;
	if (!remove_file(part_path(e.filepath), &err))
		syslog(LOG_WARNING, "%s", err.c_str());
	if (!remove_file(e.filepath, &err))
		syslog(LOG_WARNING, "%s", err.c_str());
	e.done = 0;
	e.total = -1;
}

bool
DownloadQueue::is_base_dir(const std::string &dir) const
{
	for (const std::string *b : { &paths_.movies_dir, &paths_.series_dir, &paths_.live_dir }) {
		std::string bb = *b;
		while (bb.size() > 1 && bb.back() == '/')
			bb.pop_back();
		if (!bb.empty() && bb == dir)
			return true;
	}
	return false;
}

// --- requests ----------------------------------------------------------------------

std::vector<uint64_t>
DownloadQueue::ids_of(const Json &ids) const
{
	std::vector<uint64_t> out;
	for (const Json &j : ids.items()) {
		int64_t v = j.as_int(-1);
		if (v > 0)
			out.push_back(static_cast<uint64_t>(v));
	}
	return out;
}

static Json
counts(std::initializer_list<std::pair<const char *, int>> kv)
{
	Json j = Json::object();
	j.set("ok", true);
	for (const auto &[k, v] : kv)
		j.set(k, v);
	return j;
}

Json
DownloadQueue::enqueue(const Json &items)
{
	int added = 0, already = 0, on_disk = 0, invalid = 0;
	std::string error;
	{
		std::lock_guard<std::mutex> lk(mu_);
		for (const Json &it : items.items()) {
			std::string kind = it["kind"].as_string();
			std::string id = it["id"].as_string();
			std::string title = trim(it["title"].as_string());
			if (title.empty())
				title = "Untitled";
			if (!valid_id(id) || (kind != "movie" && kind != "episode" && kind != "live")) {
				invalid++;
				continue;
			}
			std::string ext = safe_ext(it["ext"].as_string(), kind == "live" ? "ts" : "mp4");
			std::string base, dir, disk_title = title;
			if (kind == "episode") {
				base = paths_.series_dir;
				std::string series = trim(it["series_title"].as_string());
				if (series.empty())
					series = "Series";
				dir = path_join(base, sanitize_filename(series));
				// Make sure the file name on disk includes the series name.
				if (to_lower(title).find(to_lower(series)) == std::string::npos)
					disk_title = series + " - " + title;
			} else {
				base = kind == "movie" ? paths_.movies_dir : paths_.live_dir;
				dir = base;
			}
			if (base.empty()) {
				error = std::string("No folder configured for ") +
				    (kind == "movie" ? "movies" : kind == "live" ? "live TV" : "series") +
				    " (set iptvd_" + (kind == "movie" ? "movies" : kind == "live" ? "live" : "series") +
				    "_dir in rc.conf)";
				invalid++;
				continue;
			}
			std::string filename = sanitize_filename(disk_title) + "." + ext;
			std::string filepath = path_join(dir, filename);
			bool listed = std::any_of(entries_.begin(), entries_.end(),
			    [&](const QueueEntry &e) { return e.filepath == filepath; });
			if (listed) {
				already++;
				continue;
			}
			QueueEntry e;
			e.id = next_id_++;
			e.kind = kind;
			e.stream_id = id;
			e.ext = ext;
			e.filepath = filepath;
			e.filename = filename;
			if (kind != "live" && file_size(filepath) >= 0) {
				e.state = DlState::Completed;
				e.done = file_size(filepath);
				e.total = e.done;
				e.message = "Already on disk";
				on_disk++;
			} else {
				e.state = DlState::Queued;
				added++;
			}
			entries_.push_back(std::move(e));
		}
		save_locked();
	}
	cv_.notify_all();
	Json r = counts({ { "added", added }, { "already_listed", already }, { "on_disk", on_disk }, { "invalid", invalid } });
	if (!error.empty())
		r.set("warning", error);
	return r;
}

Json
DownloadQueue::list() const
{
	std::lock_guard<std::mutex> lk(mu_);
	Json arr = Json::array();
	int n_down = 0, n_queued = 0, n_err = 0, n_paused = 0, n_done = 0;
	for (auto it = entries_.rbegin(); it != entries_.rend(); ++it) { // newest first
		const QueueEntry &e = *it;
		Json j = Json::object();
		j.set("id", static_cast<int64_t>(e.id));
		j.set("kind", e.kind).set("filename", e.filename).set("filepath", e.filepath);
		j.set("state", state_name(e.state));
		j.set("done", e.done).set("total", e.total);
		j.set("speed", Json::real(e.state == DlState::Downloading ? e.speed : 0));
		j.set("status", e.status_text());
		arr.push(j);
		switch (e.state) {
		case DlState::Downloading: n_down++; break;
		case DlState::Queued: n_queued++; break;
		case DlState::Error: n_err++; break;
		case DlState::Paused: n_paused++; break;
		case DlState::Completed: n_done++; break;
		}
	}
	Json summary = Json::object();
	summary.set("downloading", n_down).set("queued", n_queued).set("error", n_err);
	summary.set("paused", n_paused).set("completed", n_done);
	Json r = Json::object();
	r.set("ok", true);
	r.set("downloads", arr);
	r.set("summary", summary);
	r.set("hint", hint_);
	return r;
}

Json
DownloadQueue::pause(const Json &ids)
{
	int n = 0;
	{
		std::lock_guard<std::mutex> lk(mu_);
		for (uint64_t id : ids_of(ids)) {
			QueueEntry *e = find_locked(id);
			if (!e || (e->state != DlState::Queued && e->state != DlState::Downloading))
				continue;
			if (e->cancel)
				e->cancel->store(true);
			e->state = DlState::Paused;
			e->pending_restart = false;
			e->speed = 0;
			n++;
		}
		save_locked();
	}
	cv_.notify_all();
	return counts({ { "changed", n } });
}

Json
DownloadQueue::resume(const Json &ids)
{
	int n = 0;
	{
		std::lock_guard<std::mutex> lk(mu_);
		for (uint64_t id : ids_of(ids)) {
			QueueEntry *e = find_locked(id);
			if (!e || (e->state != DlState::Error && e->state != DlState::Paused))
				continue;
			e->state = DlState::Queued;
			e->auto_attempts = 0;
			e->retry_pending = false;
			n++;
		}
		save_locked();
	}
	cv_.notify_all();
	return counts({ { "changed", n } });
}

Json
DownloadQueue::restart(const Json &ids)
{
	int n = 0;
	{
		std::lock_guard<std::mutex> lk(mu_);
		for (uint64_t id : ids_of(ids)) {
			QueueEntry *e = find_locked(id);
			if (!e)
				continue;
			if (e->cancel)
				e->cancel->store(true);
			e->auto_attempts = 0;
			e->retry_pending = false;
			e->message.clear();
			if (e->worker_alive)
				e->pending_restart = true; // files are discarded once the worker has let go of them
			else
				discard_data(*e);
			e->state = DlState::Queued;
			n++;
		}
		save_locked();
	}
	cv_.notify_all();
	return counts({ { "changed", n } });
}

Json
DownloadQueue::remove(const Json &ids)
{
	int n = 0;
	{
		std::lock_guard<std::mutex> lk(mu_);
		for (uint64_t id : ids_of(ids)) {
			auto it = std::find_if(entries_.begin(), entries_.end(), [&](const QueueEntry &e) { return e.id == id; });
			if (it == entries_.end())
				continue;
			if (it->cancel)
				it->cancel->store(true);
			entries_.erase(it);
			n++;
		}
		save_locked();
	}
	cv_.notify_all();
	return counts({ { "changed", n } });
}

Json
DownloadQueue::remove_and_delete(const Json &ids)
{
	int n = 0;
	std::string first_error;
	{
		std::lock_guard<std::mutex> lk(mu_);
		for (uint64_t id : ids_of(ids)) {
			auto it = std::find_if(entries_.begin(), entries_.end(), [&](const QueueEntry &e) { return e.id == id; });
			if (it == entries_.end())
				continue;
			if (it->cancel)
				it->cancel->store(true);
			std::vector<std::string> paths{ it->filepath, part_path(it->filepath) };
			if (it->worker_alive)
				orphan_deletes_[it->id] = paths; // delete again once the worker exits
			for (const std::string &p : paths) {
				std::string err;
				if (!remove_file(p, &err) && first_error.empty())
					first_error = err;
			}
			// Remove the series folder if it is now empty.
			std::string parent = dir_name(it->filepath);
			if (!is_base_dir(parent))
				rmdir(parent.c_str());
			syslog(LOG_INFO, "deleted: %s", it->filepath.c_str());
			entries_.erase(it);
			n++;
		}
		save_locked();
	}
	cv_.notify_all();
	Json r = counts({ { "changed", n } });
	if (!first_error.empty())
		r.set("warning", "Could not delete " + first_error);
	return r;
}

} // namespace iptv
