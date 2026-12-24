#include "downloader.h"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <regex>
#include <unistd.h>

#include "fsutil.h"
#include "http.h"

namespace iptv {

std::string
part_path(const std::string &dest)
{
	return dest + kPartSuffix;
}

std::string
working_path(const std::string &dest, bool live)
{
	return live ? dest : part_path(dest);
}

int64_t
partial_size(const std::string &dest, bool live)
{
	int64_t n = file_size(working_path(dest, live));
	return n < 0 ? 0 : n;
}

static bool
parse_i64(const std::string &s, int64_t &out)
{
	if (s.empty() || s.size() > 18)
		return false;
	int64_t v = 0;
	for (char c : s) {
		if (c < '0' || c > '9')
			return false;
		v = v * 10 + (c - '0');
	}
	out = v;
	return true;
}

std::optional<ContentRange>
parse_content_range(std::string_view value)
{
	static const std::regex re(R"(^bytes\s+(\d+)-(\d+)/(\d+|\*))", std::regex::icase);
	std::cmatch m;
	if (!std::regex_search(value.data(), value.data() + value.size(), m, re))
		return std::nullopt;
	ContentRange cr;
	if (!parse_i64(m[1].str(), cr.first) || !parse_i64(m[2].str(), cr.last))
		return std::nullopt;
	if (m[3].str() != "*" && !parse_i64(m[3].str(), cr.total))
		return std::nullopt;
	return cr;
}

static std::optional<int64_t>
parse_unsatisfied_range(std::string_view value)
{
	static const std::regex re(R"(^bytes\s+\*/(\d+))", std::regex::icase);
	std::cmatch m;
	int64_t v = 0;
	if (!std::regex_search(value.data(), value.data() + value.size(), m, re) || !parse_i64(m[1].str(), v))
		return std::nullopt;
	return v;
}

namespace {

struct Attempt {
	DownloadResult result;
	bool restart = false;
	std::string restart_why;
};

bool
write_all_fd(int fd, const char *p, size_t n)
{
	while (n > 0) {
		ssize_t w = write(fd, p, n);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			return false;
		}
		p += w;
		n -= static_cast<size_t>(w);
	}
	return true;
}

Attempt
attempt(const std::string &url, const std::string &dest, const DownloadOptions &opt, bool restarted)
{
	using clock = std::chrono::steady_clock;
	const bool live = opt.live;
	const std::string work = working_path(dest, live);
	int64_t offset = partial_size(dest, live);
	auto should_stop = [&]() { return opt.should_stop && opt.should_stop(); };

	int fd = -1;
	bool headers_ok = false, already_complete = false, stopped = false;
	std::string restart_why, http_error, disk_error;
	int64_t total = -1, resumed_from = 0, done = offset, session_bytes = 0;
	auto start = clock::now();
	auto last_report = clock::time_point();

	auto report = [&](bool force) {
		if (!opt.on_progress)
			return;
		auto now = clock::now();
		if (!force && std::chrono::duration<double>(now - last_report).count() < opt.progress_interval)
			return;
		last_report = now;
		Progress p;
		p.done = done;
		p.total = total;
		p.session_bytes = session_bytes;
		p.elapsed = std::chrono::duration<double>(now - start).count();
		p.resumed_from = resumed_from;
		p.restarted = restarted;
		opt.on_progress(p);
	};

	StreamHandlers h;
	h.on_headers = [&](long status, const HeaderMap &hdrs) -> bool {
		auto header = [&](const char *name) -> std::string {
			auto it = hdrs.find(name);
			return it == hdrs.end() ? std::string() : it->second;
		};
		if (status == 416 && offset > 0) {
			auto m = parse_unsatisfied_range(header("content-range"));
			if (m && *m == offset)
				already_complete = true; // we already had every byte
			else
				restart_why = "server rejected the resume range";
			return false;
		}
		if (status < 200 || status >= 300) {
			http_error = "HTTP " + std::to_string(status);
			return false;
		}
		int64_t length = -1;
		if (!parse_i64(header("content-length"), length))
			length = -1;
		bool append;
		if (live) {
			append = true;
			total = -1;
			resumed_from = offset;
		} else if (offset > 0 && status == 206) {
			auto cr = parse_content_range(header("content-range"));
			if (!cr || cr->first != offset) {
				restart_why = "server returned a different range";
				return false;
			}
			total = cr->total >= 0 ? cr->total : (length >= 0 ? offset + length : -1);
			append = true;
			resumed_from = offset;
		} else {
			// 200: a fresh download, or a server that ignored our Range header.
			restarted = restarted || offset > 0;
			append = false;
			total = length;
			resumed_from = 0;
			offset = 0;
		}
		done = offset;
		fd = open(work.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC | (append ? O_APPEND : O_TRUNC), 0644);
		if (fd < 0) {
			disk_error = strerror(errno);
			return false;
		}
		headers_ok = true;
		report(true);
		return true;
	};
	h.on_data = [&](const char *data, size_t len) -> bool {
		if (should_stop()) {
			stopped = true;
			return false;
		}
		if (!write_all_fd(fd, data, len)) {
			disk_error = strerror(errno);
			return false;
		}
		done += static_cast<int64_t>(len);
		session_bytes += static_cast<int64_t>(len);
		report(false);
		return true;
	};
	h.should_abort = [&]() -> bool {
		if (should_stop()) {
			stopped = true;
			return true;
		}
		return false;
	};

	HttpOptions ho;
	ho.connect_timeout = opt.connect_timeout;
	ho.read_timeout = opt.read_timeout;
	ho.compressed = false;
	StreamResult sr = http_stream(url, (offset > 0 && !live) ? offset : -1, ho, h);
	if (fd >= 0 && close(fd) != 0 && disk_error.empty())
		disk_error = strerror(errno);

	Attempt a;
	DownloadResult &r = a.result;
	r.resumed_from = resumed_from;
	r.restarted = restarted;
	r.total = total;
	r.done = headers_ok ? done : partial_size(dest, live);

	if (already_complete) {
		if (rename(work.c_str(), dest.c_str()) != 0) {
			r.status = DlStatus::Error;
			r.message = std::string("Disk: ") + strerror(errno);
			return a;
		}
		r = DownloadResult{ DlStatus::Completed, offset, offset, "Already complete", offset, restarted };
		return a;
	}
	if (!restart_why.empty()) {
		a.restart = true;
		a.restart_why = restart_why;
		return a;
	}
	if (!disk_error.empty()) {
		r.status = DlStatus::Error;
		r.message = "Disk: " + disk_error;
		return a;
	}
	if (!http_error.empty()) {
		r.status = DlStatus::Error;
		r.message = http_error;
		return a;
	}
	if (stopped || should_stop()) {
		r.status = DlStatus::Stopped;
		r.message = "Stopped";
		return a;
	}
	if (!sr.transport_ok) {
		if (headers_ok && total >= 0 && done < total && sr.partial) {
			r.status = DlStatus::Incomplete;
			r.message = "Connection ended early";
		} else {
			r.status = DlStatus::Error;
			r.message = sr.error;
		}
		return a;
	}
	if (!headers_ok) {
		r.status = DlStatus::Error;
		r.message = sr.status ? "HTTP " + std::to_string(sr.status) : "No response";
		return a;
	}
	report(true);
	if (total >= 0 && done < total) {
		r.status = DlStatus::Incomplete;
		r.message = "Connection ended early";
		return a;
	}
	if (!live && rename(work.c_str(), dest.c_str()) != 0) {
		r.status = DlStatus::Error;
		r.message = std::string("Disk: ") + strerror(errno);
		return a;
	}
	r.status = DlStatus::Completed;
	r.total = total >= 0 ? total : done;
	r.message.clear();
	return a;
}

} // namespace

DownloadResult
download(const std::string &url, const std::string &dest, const DownloadOptions &opt)
{
	std::string err;
	if (!make_dirs(dir_name(dest), 0755, &err)) {
		DownloadResult r;
		r.status = DlStatus::Error;
		r.message = "Disk: " + err;
		r.done = partial_size(dest, opt.live);
		return r;
	}
	Attempt a = attempt(url, dest, opt, false);
	if (!a.restart)
		return a.result;
	remove_file(working_path(dest, opt.live));
	Attempt b = attempt(url, dest, opt, true);
	if (!b.restart)
		return b.result;
	DownloadResult r;
	r.status = DlStatus::Error;
	r.done = partial_size(dest, opt.live);
	r.message = "Restart failed: " + b.restart_why;
	return r;
}

} // namespace iptv
