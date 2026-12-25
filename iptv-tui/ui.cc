#include "ui.h"

#include <ncurses.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <cwchar>

#include "proto.h"
#include "text.h"
#include "version.h"

namespace iptv {

namespace {

using clock_type = std::chrono::steady_clock;

enum Pair : short {
	P_BAR = 1,    // title and function key bars
	P_CURSOR,     // cursor row in the focused pane
	P_MARK,       // marked rows
	P_ERROR,
	P_OK,
	P_BORDER,     // focused pane border
	P_KEYNUM,     // function key numbers
	P_ACCENT,
};

constexpr int KEY_CTRL_T = 20;
constexpr int KEY_CTRL_S = 19;
constexpr int KEY_CTRL_R = 18;
constexpr int KEY_ESCAPE = 27;

// --- text helpers ----------------------------------------------------------------

// Bidi formatting characters that arrive in server text (embeddings, overrides,
// isolates, marks). They would change how a bidi terminal orders a whole row.
bool
is_bidi_control(wchar_t c)
{
	return c == 0x200E || c == 0x200F || c == 0x061C || (c >= 0x202A && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069);
}

// Characters with a right-to-left bidi class (Hebrew, Arabic, Syriac, Thaana,
// NKo and their presentation forms).
bool
is_rtl(wchar_t c)
{
	return (c >= 0x0590 && c <= 0x08FF) || (c >= 0xFB1D && c <= 0xFDFF) || (c >= 0xFE70 && c <= 0xFEFF) ||
	    (c >= 0x10800 && c <= 0x10FFF) || (c >= 0x1E800 && c <= 0x1EFFF);
}

constexpr wchar_t kLRM = 0x200E; // LEFT-TO-RIGHT MARK, zero width

// Screen rows that hold right-to-left text in the frame being drawn.
std::vector<bool> g_rtl_rows;

std::wstring
widen(const std::string &s)
{
	std::wstring out;
	out.reserve(s.size());
	mbstate_t st;
	memset(&st, 0, sizeof(st));
	const char *p = s.data();
	size_t left = s.size();
	while (left > 0) {
		wchar_t wc;
		size_t n = mbrtowc(&wc, p, left, &st);
		if (n == static_cast<size_t>(-1) || n == static_cast<size_t>(-2)) {
			out += L'?';
			memset(&st, 0, sizeof(st));
			p++;
			left--;
			continue;
		}
		if (n == 0)
			n = 1;
		if (wc < 32 || wc == 127)
			wc = L' ';
		if (is_bidi_control(wc)) {
			p += n;
			left -= n;
			continue;
		}
		out += wc;
		p += n;
		left -= n;
	}
	return out;
}

std::string
narrow(const std::wstring &w)
{
	std::string out;
	char buf[MB_LEN_MAX];
	mbstate_t st;
	memset(&st, 0, sizeof(st));
	for (wchar_t c : w) {
		size_t n = wcrtomb(buf, c, &st);
		if (n != static_cast<size_t>(-1))
			out.append(buf, n);
	}
	return out;
}

int
wch_width(wchar_t c)
{
	int w = wcwidth(c);
	return w < 0 ? 1 : w;
}

int
wstr_width(const std::wstring &s)
{
	int w = 0;
	for (wchar_t c : s)
		w += wch_width(c);
	return w;
}

// Draws s at (y, x) clipped to `width` columns; pads with spaces when `pad`.
// Returns the columns used.
int
put(int y, int x, int width, const std::wstring &s, attr_t attr = 0, short pair = 0, bool pad = false)
{
	if (width <= 0 || y < 0 || y >= LINES || x >= COLS)
		return 0;
	width = std::min(width, COLS - x);
	std::wstring clipped;
	int used = 0;
	for (wchar_t c : s) {
		int cw = wch_width(c);
		if (used + cw > width)
			break;
		clipped += c;
		used += cw;
	}
	// A bidi terminal (mlterm) reorders rows with Arabic or Hebrew in them. Ending
	// the text with an LRM keeps the spaces and borders after it in left-to-right
	// order; frame() also starts each such row with one (see mark_rtl_rows).
	if (std::any_of(clipped.begin(), clipped.end(), is_rtl)) {
		clipped += kLRM;
		if (static_cast<size_t>(y) >= g_rtl_rows.size())
			g_rtl_rows.resize(static_cast<size_t>(LINES), false);
		g_rtl_rows[static_cast<size_t>(y)] = true;
	}
	if (pad)
		while (used < width) {
			clipped += L' ';
			used++;
		}
	attr_set(attr, pair, nullptr);
	mvaddnwstr(y, x, clipped.c_str(), static_cast<int>(clipped.size()));
	attr_set(A_NORMAL, 0, nullptr);
	return used;
}

int
put(int y, int x, int width, const std::string &s, attr_t attr = 0, short pair = 0, bool pad = false)
{
	return put(y, x, width, widen(s), attr, pair, pad);
}

// Word-wraps text to `width` columns, honouring newlines.
std::vector<std::wstring>
wrap(const std::string &text, int width, size_t max_lines)
{
	std::vector<std::wstring> lines;
	if (width <= 0)
		return lines;
	std::string t = text;
	for (size_t i = 0; i < t.size(); i++)
		if (t[i] == '\r')
			t[i] = ' ';
	size_t start = 0;
	while (start <= t.size() && lines.size() < max_lines) {
		size_t nl = t.find('\n', start);
		std::wstring para = widen(t.substr(start, nl == std::string::npos ? std::string::npos : nl - start));
		std::wstring line;
		int lw = 0;
		size_t i = 0;
		while (i < para.size() && lines.size() < max_lines) {
			size_t j = para.find(L' ', i);
			if (j == std::wstring::npos)
				j = para.size();
			std::wstring word = para.substr(i, j - i);
			int ww = wstr_width(word);
			if (lw > 0 && lw + 1 + ww > width) {
				lines.push_back(line);
				line.clear();
				lw = 0;
			}
			while (ww > width && lines.size() < max_lines) { // hard-break long words
				std::wstring head;
				int hw = 0;
				size_t k = 0;
				while (k < word.size() && hw + wch_width(word[k]) <= width - lw) {
					hw += wch_width(word[k]);
					head += word[k++];
				}
				if (head.empty())
					break;
				lines.push_back(line + head);
				line.clear();
				lw = 0;
				word = word.substr(k);
				ww = wstr_width(word);
			}
			if (!word.empty()) {
				if (lw > 0) {
					line += L' ';
					lw++;
				}
				line += word;
				lw += ww;
			}
			i = j + 1;
		}
		if (!line.empty() && lines.size() < max_lines)
			lines.push_back(line);
		if (nl == std::string::npos)
			break;
		start = nl + 1;
	}
	return lines;
}

void
draw_box(int y, int x, int h, int w, const std::string &title, bool focused)
{
	if (h < 2 || w < 2)
		return;
	short pair = focused ? P_BORDER : 0;
	attr_t attr = focused ? A_BOLD : A_NORMAL;
	attr_set(attr, pair, nullptr);
	mvaddch(y, x, ACS_ULCORNER);
	mvaddch(y, x + w - 1, ACS_URCORNER);
	mvaddch(y + h - 1, x, ACS_LLCORNER);
	mvaddch(y + h - 1, x + w - 1, ACS_LRCORNER);
	mvhline(y, x + 1, ACS_HLINE, w - 2);
	mvhline(y + h - 1, x + 1, ACS_HLINE, w - 2);
	mvvline(y + 1, x, ACS_VLINE, h - 2);
	mvvline(y + 1, x + w - 1, ACS_VLINE, h - 2);
	attr_set(A_NORMAL, 0, nullptr);
	if (!title.empty() && w > 6)
		put(y, x + 2, w - 4, " " + title + " ", attr, pair);
}

void
fill_rect(int y, int x, int h, int w)
{
	for (int i = 0; i < h; i++)
		put(y + i, x, w, std::wstring(), 0, 0, true);
}

std::string
format_expiry(const std::string &ts)
{
	char *end = nullptr;
	long long v = strtoll(ts.c_str(), &end, 10);
	if (ts.empty() || end == ts.c_str() || v <= 0)
		return "never";
	time_t t = static_cast<time_t>(v);
	struct tm tmv;
	localtime_r(&t, &tmv);
	char buf[32];
	strftime(buf, sizeof(buf), "%Y-%m-%d", &tmv);
	return buf;
}

Json
ids_json(const std::vector<int64_t> &ids)
{
	Json a = Json::array();
	for (int64_t id : ids)
		a.push(Json::num(id));
	return a;
}

// Adds an LRM before the first right-to-left character of every row that has
// one, so a bidi terminal lays the row out left to right: otherwise its first
// strong character is Arabic, which mirrors the whole row, borders included.
// The mark is zero width and rides on an ordinary cell left of the text (ncurses
// drops marks on line-drawing cells, which are the usual column 0).
void
mark_rtl_rows()
{
	for (size_t y = 0; y < g_rtl_rows.size() && static_cast<int>(y) < LINES; y++) {
		if (!g_rtl_rows[y])
			continue;
		for (int x = 0; x < COLS; x++) {
			cchar_t cell;
			wchar_t wch[CCHARW_MAX + 1] = {};
			attr_t attr = 0;
			short pair = 0;
			if (mvin_wch(static_cast<int>(y), x, &cell) == ERR ||
			    getcchar(&cell, wch, &attr, &pair, nullptr) == ERR)
				break;
			if (is_rtl(wch[0]))
				break; // nothing usable before it; the end marks still help
			size_t n = wcslen(wch);
			if (n == 0 || (attr & A_ALTCHARSET) || wch_width(wch[0]) != 1)
				continue;
			if (wch[n - 1] != kLRM && n < CCHARW_MAX) {
				wch[n] = kLRM;
				wch[n + 1] = 0;
				if (setcchar(&cell, wch, attr, pair, nullptr) == OK)
					mvadd_wch(static_cast<int>(y), x, &cell);
			}
			break;
		}
	}
}

} // namespace

// --- LineEdit ----------------------------------------------------------------------

void
LineEdit::set(const std::string &utf8)
{
	buf = widen(utf8);
	pos = buf.size();
}

std::string
LineEdit::text() const
{
	return narrow(buf);
}

LineEdit::Result
LineEdit::key(int rc, wint_t ch)
{
	if (rc == KEY_CODE_YES) {
		switch (ch) {
		case KEY_LEFT:
			if (pos > 0)
				pos--;
			break;
		case KEY_RIGHT:
			if (pos < buf.size())
				pos++;
			break;
		case KEY_HOME:
			pos = 0;
			break;
		case KEY_END:
			pos = buf.size();
			break;
		case KEY_BACKSPACE:
			if (pos > 0)
				buf.erase(--pos, 1);
			break;
		case KEY_DC:
			if (pos < buf.size())
				buf.erase(pos, 1);
			break;
		case KEY_ENTER:
			return Accept;
		default:
			break;
		}
		return Continue;
	}
	switch (ch) {
	case L'\n':
	case L'\r':
		return Accept;
	case KEY_ESCAPE:
		return Cancel;
	case 127:
	case 8:
		if (pos > 0)
			buf.erase(--pos, 1);
		return Continue;
	case 21: // Ctrl-U
		buf.erase(0, pos);
		pos = 0;
		return Continue;
	case 1: // Ctrl-A
		pos = 0;
		return Continue;
	case 5: // Ctrl-E
		pos = buf.size();
		return Continue;
	default:
		if (ch >= 32 && ch != 127)
			buf.insert(pos++, 1, static_cast<wchar_t>(ch));
		return Continue;
	}
}

// --- App: setup ----------------------------------------------------------------------

App::App(const TuiConfig &cfg, const std::string &cfg_path, PosterRenderer &renderer)
    : cfg_(cfg), cfg_path_(cfg_path), socket_(cfg.socket.empty() ? proto::kDefaultSocket : cfg.socket),
      renderer_(renderer), sync_(socket_, 15)
{
	// Catalog requests can take minutes on slow servers (full-catalog fallback).
	list_ch_ = std::make_unique<AsyncChannel>(socket_, 400, false);
	info_ch_ = std::make_unique<AsyncChannel>(socket_, 90, false);
	poster_ch_ = std::make_unique<AsyncChannel>(socket_, 60, true);
}

App::~App() = default;

const char *
App::mode_key(Mode m)
{
	switch (m) {
	case Mode::Movies:
		return "movies";
	case Mode::Series:
		return "series";
	case Mode::Live:
		return "live";
	}
	return "movies";
}

const char *
App::mode_label(Mode m)
{
	switch (m) {
	case Mode::Movies:
		return "Movies";
	case Mode::Series:
		return "Series";
	case Mode::Live:
		return "Live TV";
	}
	return "";
}

void
App::set_status(const std::string &msg, bool error)
{
	status_ = msg;
	status_error_ = error;
	dirty_ = true;
}

int
App::run()
{
	Json st = Json::object();
	st.set("op", "status").set("check", true);
	status_gen_ = info_ch_->submit(st);
	switch_mode(Mode::Movies);
	poll_queue(true);

	while (!quit_) {
		handle_results();
		tick_preview();
		mpv_.reap();
		auto now = clock_type::now();
		auto interval = view_ == View::Queue ? std::chrono::milliseconds(500) : std::chrono::milliseconds(2000);
		if (now - last_poll_ >= interval)
			poll_queue(false);
		if (dirty_ || force_repaint_)
			frame();
		wint_t ch = 0;
		int rc = get_wch(&ch);
		if (rc == ERR)
			continue;
		on_key(rc, ch);
		// Drain keys that are already waiting (fast scrolling) before redrawing.
		nodelay(stdscr, TRUE);
		int n = 0;
		while (!quit_ && n++ < 64 && (rc = get_wch(&ch)) != ERR)
			on_key(rc, ch);
		nodelay(stdscr, FALSE);
		timeout(100);
	}
	if (placed_.valid())
		renderer_.clear(placed_.y, placed_.x, placed_.cols, placed_.rows);
	return 0;
}

// --- App: data -----------------------------------------------------------------------

void
App::switch_mode(Mode m)
{
	mode_ = m;
	cats_.clear();
	items_.clear();
	episodes_.clear();
	all_episodes_.clear();
	seasons_.clear();
	in_episodes_ = false;
	in_seasons_ = false;
	filtered_.clear();
	marks_.clear();
	filter_.clear();
	cat_cur_ = cat_top_ = item_cur_ = item_top_ = 0;
	open_cat_name_.clear();
	focus_ = 0;
	preview_ = Preview();
	preview_key_.clear();
	poster_url_.clear();
	poster_img_.reset();
	poster_msg_.clear();
	load_categories();
	dirty_ = true;
}

void
App::load_categories()
{
	Json req = Json::object();
	req.set("op", "categories").set("mode", mode_key(mode_));
	list_gen_ = list_ch_->submit(req);
	list_loading_ = "Loading categories...";
	set_status(std::string("Loading ") + mode_label(mode_) + " categories...");
}

void
App::open_category()
{
	if (cats_.empty())
		return;
	const Category &c = cats_[static_cast<size_t>(cat_cur_)];
	Json req = Json::object();
	req.set("op", "items").set("mode", mode_key(mode_)).set("category_id", c.id);
	list_gen_ = list_ch_->submit(req);
	open_cat_name_ = c.name;
	list_loading_ = "Loading...";
	items_.clear();
	episodes_.clear();
	all_episodes_.clear();
	seasons_.clear();
	in_episodes_ = false;
	in_seasons_ = false;
	filtered_.clear();
	marks_.clear();
	filter_.clear();
	item_cur_ = item_top_ = 0;
	focus_ = 1;
	set_status("Fetching '" + c.name + "' (up to a minute on large servers)...");
}

void
App::open_series(const Item &series, bool download_all)
{
	Json req = Json::object();
	req.set("op", "series_info").set("id", series.id).set("title", series.title);
	req.set("preview", series.preview.to_json());
	list_gen_ = list_ch_->submit(req);
	pending_download_all_ = download_all ? series.id : "";
	list_loading_ = "Loading episodes...";
	episodes_parent_ = series;
	set_status("Loading episodes of " + series.title + "...");
}

void
App::leave_episodes()
{
	if (!in_episodes_)
		return;
	if (!in_seasons_ && seasons_.size() > 1) {
		in_seasons_ = true;
		open_season_ = -1;
		episodes_.clear();
		marks_.clear();
		filter_.clear();
		apply_filter();
		item_cur_ = std::min(saved_season_cur_, std::max(0, static_cast<int>(filtered_.size()) - 1));
		cursor_changed();
		set_status(episodes_parent_.title + ": " + std::to_string(seasons_.size()) + " seasons.");
		return;
	}
	in_episodes_ = false;
	in_seasons_ = false;
	episodes_.clear();
	all_episodes_.clear();
	seasons_.clear();
	marks_.clear();
	filter_.clear();
	apply_filter();
	item_cur_ = std::min(saved_item_cur_, std::max(0, static_cast<int>(filtered_.size()) - 1));
	cursor_changed();
}

std::vector<App::Item>
App::season_episodes(int season) const
{
	std::vector<Item> out;
	for (const Item &e : all_episodes_)
		if (e.season == season)
			out.push_back(e);
	return out;
}

void
App::open_season(const Item &season)
{
	saved_season_cur_ = item_cur_;
	open_season_ = season.season;
	episodes_ = season_episodes(season.season);
	in_seasons_ = false;
	marks_.clear();
	filter_.clear();
	apply_filter();
	item_cur_ = item_top_ = 0;
	cursor_changed();
	set_status("Season " + std::to_string(season.season) + ": " + std::to_string(episodes_.size()) +
	    " episodes. Backspace returns to the seasons.");
}

std::vector<App::Item>
App::parse_items(const Json &arr) const
{
	std::vector<Item> out;
	out.reserve(arr.size());
	for (const Json &j : arr.items()) {
		Item it;
		it.kind = j["kind"].as_string();
		it.id = j["id"].as_string();
		it.title = j["title"].as_string();
		it.ext = j["ext"].as_string();
		it.series_title = j["series_title"].as_string();
		it.season = static_cast<int>(j["season"].as_int(0));
		it.preview = Preview::from_json(j["preview"]);
		out.push_back(std::move(it));
	}
	return out;
}

void
App::handle_results()
{
	for (AsyncResult &r : list_ch_->take())
		on_list_result(r);
	for (AsyncResult &r : info_ch_->take())
		on_info_result(r);
	for (AsyncResult &r : poster_ch_->take())
		on_poster_result(r);
}

void
App::on_list_result(AsyncResult &r)
{
	if (r.gen != list_gen_)
		return; // superseded
	list_loading_.clear();
	dirty_ = true;
	std::string op = r.request["op"].as_string();
	if (!r.error.empty()) {
		pending_download_all_.clear();
		set_status(r.error, true);
		return;
	}
	if (op == "categories") {
		cats_.clear();
		for (const Json &c : r.reply["categories"].items())
			cats_.push_back({ c["id"].as_string(), c["name"].as_string() });
		cat_cur_ = cat_top_ = 0;
		set_status(std::to_string(cats_.size()) + " categories. Enter opens one.");
	} else if (op == "items") {
		items_ = parse_items(r.reply["items"]);
		apply_filter();
		item_cur_ = item_top_ = 0;
		cursor_changed();
		set_status("Showing " + std::to_string(items_.size()) + " items.");
	} else if (op == "series_info") {
		std::string sid = r.request["id"].as_string();
		Preview sp = Preview::from_json(r.reply["preview"]);
		for (Item &it : items_)
			if (it.kind == "series" && it.id == sid)
				it.preview = sp;
		all_episodes_ = parse_items(r.reply["episodes"]);
		// One row per season, in season order, keeping the series poster.
		std::map<int, int> counts;
		for (const Item &e : all_episodes_)
			counts[e.season]++;
		seasons_.clear();
		for (const auto &[num, n] : counts) {
			Item s;
			s.kind = "season";
			s.id = std::to_string(num);
			s.season = num;
			s.series_title = episodes_parent_.title;
			s.title = "Season " + std::to_string(num) + "  (" + std::to_string(n) + (n == 1 ? " episode)" : " episodes)");
			s.preview = sp;
			s.preview.title = episodes_parent_.title + " - Season " + std::to_string(num);
			seasons_.push_back(std::move(s));
		}
		if (!in_episodes_)
			saved_item_cur_ = item_cur_;
		in_episodes_ = true;
		episodes_parent_.preview = sp;
		saved_season_cur_ = 0;
		if (seasons_.size() > 1) {
			in_seasons_ = true;
			open_season_ = -1;
			episodes_.clear();
		} else {
			in_seasons_ = false;
			open_season_ = seasons_.empty() ? -1 : seasons_[0].season;
			episodes_ = all_episodes_;
		}
		marks_.clear();
		filter_.clear();
		apply_filter();
		item_cur_ = item_top_ = 0;
		focus_ = 1;
		cursor_changed();
		if (in_seasons_)
			set_status(std::to_string(seasons_.size()) + " seasons, " + std::to_string(all_episodes_.size()) +
			    " episodes. Enter opens a season, F5 downloads marked seasons, F6 the whole series.");
		else
			set_status("Loaded " + std::to_string(episodes_.size()) + " episodes. Backspace returns to the series list.");
		if (!pending_download_all_.empty() && pending_download_all_ == sid) {
			pending_download_all_.clear();
			enqueue(all_episodes_);
		}
	}
}

void
App::on_info_result(AsyncResult &r)
{
	std::string op = r.request["op"].as_string();
	if (op == "status") {
		if (r.gen != status_gen_)
			return;
		dirty_ = true;
		if (!r.error.empty()) {
			account_line_.clear();
			set_status(r.error, true);
			return;
		}
		if (!r.reply["configured"].as_bool()) {
			account_line_ = "no account";
			set_status("No account set up yet: press F2 to enter the server login.", true);
			return;
		}
		Json acc = r.reply["account"];
		if (acc.valid()) {
			account_line_ = r.reply["username"].as_string() + " · " + acc["status"].as_string("?") +
			    " · expires " + format_expiry(acc["exp_date"].as_string());
		} else {
			account_line_ = "login failed";
			set_status(r.reply["account_error"].as_string("Login failed"), true);
		}
		return;
	}
	if (op == "vod_info") {
		if (r.gen != info_gen_)
			return;
		std::string id = r.request["id"].as_string();
		if (preview_key_ == "movie:" + id) {
			info_loading_ = false;
			dirty_ = true;
		}
		if (!r.error.empty())
			return; // the list preview stays; details are a bonus
		Preview p = Preview::from_json(r.reply["preview"]);
		info_cache_[id] = p;
		if (preview_key_ == "movie:" + id) {
			preview_ = p;
			if (p.poster != poster_url_)
				request_poster(p.poster);
			dirty_ = true;
		}
	}
}

void
App::on_poster_result(AsyncResult &r)
{
	std::string url = r.request["url"].as_string();
	if (r.error.empty() && !r.image.empty()) {
		auto img = std::make_shared<Image>(std::move(r.image));
		poster_cache_[url] = img;
		poster_lru_.push_back(url);
		if (poster_lru_.size() > 40) {
			poster_cache_.erase(poster_lru_.front());
			poster_lru_.erase(poster_lru_.begin());
		}
		if (url == poster_url_) {
			poster_img_ = img;
			poster_msg_.clear();
			dirty_ = true;
		}
	} else if (r.gen == poster_gen_ && url == poster_url_) {
		poster_msg_ = r.error.empty() ? "Poster unavailable" : r.error;
		dirty_ = true;
	}
}

// --- App: lists ----------------------------------------------------------------------

std::vector<App::Item> &
App::current_list()
{
	if (!in_episodes_)
		return items_;
	return in_seasons_ ? seasons_ : episodes_;
}

const App::Item *
App::current_item() const
{
	const std::vector<Item> &list = !in_episodes_ ? items_ : in_seasons_ ? seasons_ : episodes_;
	if (item_cur_ < 0 || item_cur_ >= static_cast<int>(filtered_.size()))
		return nullptr;
	return &list[static_cast<size_t>(filtered_[static_cast<size_t>(item_cur_)])];
}

void
App::apply_filter()
{
	filtered_.clear();
	const std::vector<Item> &list = current_list();
	std::string needle = to_lower(filter_);
	for (size_t i = 0; i < list.size(); i++)
		if (needle.empty() || to_lower(list[i].title).find(needle) != std::string::npos)
			filtered_.push_back(static_cast<int>(i));
	if (item_cur_ >= static_cast<int>(filtered_.size()))
		item_cur_ = std::max(0, static_cast<int>(filtered_.size()) - 1);
	dirty_ = true;
}

void
App::cursor_changed()
{
	const Item *it = current_item();
	std::string key = it ? it->kind + ":" + it->id : "";
	if (key == preview_key_)
		return;
	preview_key_ = key;
	info_loading_ = it && it->kind == "movie" && info_cache_.find(it->id) == info_cache_.end();
	if (!it) {
		preview_ = Preview();
		poster_url_.clear();
		poster_img_.reset();
		poster_msg_.clear();
	} else {
		preview_ = it->preview;
		if (it->kind == "movie") {
			auto c = info_cache_.find(it->id);
			if (c != info_cache_.end())
				preview_ = c->second;
		}
		if (preview_.title.empty())
			preview_.title = it->title;
		preview_dirty_ = true;
		cursor_moved_ = clock_type::now();
		// Show a cached poster at once; otherwise clear the old one.
		auto pc = poster_cache_.find(preview_.poster);
		if (pc != poster_cache_.end()) {
			poster_url_ = preview_.poster;
			poster_img_ = pc->second;
			poster_msg_.clear();
		} else {
			poster_img_.reset();
			poster_msg_ = preview_.poster.empty() ? "No poster" : "Loading poster...";
		}
	}
	dirty_ = true;
}

void
App::move_cursor(int &cur, int count, int delta)
{
	if (count <= 0) {
		cur = 0;
		return;
	}
	cur = std::clamp(cur + delta, 0, count - 1);
	dirty_ = true;
}

// --- App: preview --------------------------------------------------------------------

void
App::request_poster(const std::string &url)
{
	poster_url_ = url;
	auto pc = poster_cache_.find(url);
	if (pc != poster_cache_.end()) {
		poster_img_ = pc->second;
		poster_msg_.clear();
		return;
	}
	poster_img_.reset();
	if (url.empty()) {
		poster_msg_ = "No poster";
		return;
	}
	poster_msg_ = "Loading poster...";
	if (renderer_.mode() == PosterMode::Off)
		return;
	Json req = Json::object();
	req.set("op", "poster").set("url", url);
	poster_gen_ = poster_ch_->submit(req);
}

void
App::tick_preview()
{
	// Wait until the cursor rests briefly, so scrolling doesn't fire a request per row.
	if (!preview_dirty_ || clock_type::now() - cursor_moved_ < std::chrono::milliseconds(150))
		return;
	preview_dirty_ = false;
	const Item *it = current_item();
	if (!it)
		return;
	if (preview_.poster != poster_url_ || (!poster_img_ && !preview_.poster.empty()))
		request_poster(preview_.poster);
	if (it->kind == "movie" && info_cache_.find(it->id) == info_cache_.end()) {
		Json req = Json::object();
		req.set("op", "vod_info").set("id", it->id).set("preview", it->preview.to_json());
		info_gen_ = info_ch_->submit(req);
	}
	dirty_ = true;
}

// --- App: actions --------------------------------------------------------------------

void
App::enqueue(const std::vector<Item> &items)
{
	if (items.empty())
		return;
	Json arr = Json::array();
	for (const Item &it : items) {
		Json j = Json::object();
		j.set("kind", it.kind).set("id", it.id).set("ext", it.ext).set("title", it.title);
		j.set("series_title", it.series_title);
		arr.push(j);
	}
	Json req = Json::object();
	req.set("op", "enqueue").set("items", arr);
	Json reply;
	std::string err;
	if (!sync_.request(req, reply, nullptr, &err)) {
		set_status(err, true);
		return;
	}
	std::string msg = "Queued " + std::to_string(reply["added"].as_int());
	if (int64_t n = reply["already_listed"].as_int())
		msg += " · " + std::to_string(n) + " already in the list (resume or restart them there)";
	if (int64_t n = reply["on_disk"].as_int())
		msg += " · " + std::to_string(n) + " already on disk";
	std::string warn = reply["warning"].as_string();
	if (!warn.empty())
		msg += " · " + warn;
	set_status(msg + ". F9 shows the queue.", !warn.empty());
	marks_.clear();
	poll_queue(true);
}

void
App::download_selected()
{
	std::vector<Item> &list = current_list();
	std::vector<Item> chosen;
	bool skipped_series = false;
	auto add = [&](const Item &it) {
		if (it.kind == "series") {
			skipped_series = true;
		} else if (it.kind == "season") {
			for (const Item &e : season_episodes(it.season))
				chosen.push_back(e);
		} else {
			chosen.push_back(it);
		}
	};
	if (!marks_.empty()) {
		for (const Item &it : list)
			if (marks_.count(it.id))
				add(it);
	} else if (const Item *it = current_item()) {
		add(*it);
	}
	if (skipped_series && chosen.empty()) {
		set_status("To download a series, open it (Enter) and pick episodes, or press F6 for all episodes.");
		return;
	}
	if (chosen.empty()) {
		set_status("Nothing selected. Open a category (Enter) and select an item first.");
		return;
	}
	enqueue(chosen);
}

void
App::download_all_episodes()
{
	if (in_episodes_) {
		enqueue(all_episodes_);
		return;
	}
	const Item *it = current_item();
	if (mode_ != Mode::Series || !it || it->kind != "series") {
		set_status("F6 downloads every episode of a series: select a series first.");
		return;
	}
	open_series(*it, true);
}

void
App::play_selected()
{
	const Item *it = current_item();
	if (!it || it->kind == "series" || it->kind == "season") {
		set_status(it ? "Open it (Enter) and pick an episode to play." : "Select something to play first.");
		return;
	}
	Json req = Json::object();
	req.set("op", "stream_url").set("kind", it->kind).set("id", it->id).set("ext", it->ext);
	Json reply;
	std::string err;
	if (!sync_.request(req, reply, nullptr, &err)) {
		set_status(err, true);
		return;
	}
	std::string url = reply["url"].as_string();
	std::string title = it->title;
	if (cfg_.mpv_mode == "foreground") {
		if (placed_.valid()) {
			renderer_.clear(placed_.y, placed_.x, placed_.cols, placed_.rows);
			placed_ = Placement();
		}
		def_prog_mode();
		endwin();
		bool ok = mpv_.run_foreground(url, title, cfg_.mpv_args, &err);
		reset_prog_mode();
		force_repaint_ = true;
		if (!ok || !err.empty())
			set_status(err, true);
		else
			set_status("Played " + title + ".");
	} else if (mpv_.start_detached(url, title, cfg_.mpv_args, &err)) {
		set_status("Started mpv: " + title);
	} else {
		set_status(err, true);
	}
}

void
App::poll_queue(bool force)
{
	(void)force;
	last_poll_ = clock_type::now();
	Json req = Json::object();
	req.set("op", "queue_list");
	Json reply;
	std::string err;
	if (!sync_.request(req, reply, nullptr, &err)) {
		if (view_ == View::Queue)
			set_status(err, true);
		return;
	}
	std::string before = queue_.valid() ? queue_.dump() : "";
	queue_ = reply["downloads"];
	summary_ = reply["summary"];
	queue_hint_ = reply["hint"].as_string();
	if (queue_.dump() != before)
		dirty_ = true;
	int n = static_cast<int>(queue_.size());
	if (q_cur_ >= n)
		q_cur_ = std::max(0, n - 1);
	// Forget marks of entries that are gone.
	std::set<int64_t> present;
	for (const Json &d : queue_.items())
		present.insert(d["id"].as_int());
	for (auto it = q_marks_.begin(); it != q_marks_.end();)
		it = present.count(*it) ? std::next(it) : q_marks_.erase(it);
}

std::vector<int64_t>
App::selected_queue_ids() const
{
	std::vector<int64_t> ids(q_marks_.begin(), q_marks_.end());
	if (ids.empty() && q_cur_ < static_cast<int>(queue_.size()))
		ids.push_back(queue_.at(static_cast<size_t>(q_cur_))["id"].as_int());
	return ids;
}

void
App::queue_action(const std::string &op, const std::string &done_msg)
{
	std::vector<int64_t> ids = selected_queue_ids();
	if (ids.empty()) {
		set_status("The download queue is empty.");
		return;
	}
	Json req = Json::object();
	req.set("op", op).set("ids", ids_json(ids));
	Json reply;
	std::string err;
	if (!sync_.request(req, reply, nullptr, &err)) {
		set_status(err, true);
		return;
	}
	int64_t n = reply["changed"].as_int();
	std::string warn = reply["warning"].as_string();
	if (n == 0 && op == "queue_resume")
		set_status("Only paused or failed downloads can be resumed.");
	else if (n == 0 && op == "queue_pause")
		set_status("Only queued or running downloads can be paused.");
	else
		set_status(std::to_string(n) + " " + done_msg + (warn.empty() ? "" : " · " + warn), !warn.empty());
	q_marks_.clear();
	poll_queue(true);
}

void
App::confirm(const std::string &question, std::function<void()> action)
{
	confirm_text_ = question;
	confirm_action_ = std::move(action);
	modal_ = Modal::Confirm;
	dirty_ = true;
}

void
App::open_settings()
{
	Json req = Json::object();
	req.set("op", "settings_get");
	Json reply;
	std::string err;
	if (!sync_.request(req, reply, nullptr, &err)) {
		set_status(err, true);
		return;
	}
	Json s = reply["settings"];
	password_set_ = s["password_set"].as_bool();
	fields_.clear();
	auto header = [&](const std::string &label) {
		Field f;
		f.label = label;
		f.header = true;
		fields_.push_back(f);
	};
	auto field = [&](const std::string &label, const std::string &key, Field::Type t, const std::string &value,
			 std::vector<std::string> choices = {}) {
		Field f;
		f.label = label;
		f.key = key;
		f.type = t;
		f.value = value;
		f.choices = std::move(choices);
		fields_.push_back(f);
	};
	header("Service (" + reply["config_path"].as_string("iptvd.conf") + ")");
	field("Server", "server", Field::Text, s["server"].as_string());
	field("Username", "username", Field::Text, s["username"].as_string());
	field("Password", "password", Field::Password, "");
	field("Max parallel downloads", "max_parallel", Field::Int, s["max_parallel"].as_string("2"));
	field("Auto-resume on error", "auto_retry", Field::Bool, s["auto_retry"].as_bool(true) ? "yes" : "no");
	field("Poster cache (MB)", "poster_cache_mb", Field::Int, s["poster_cache_mb"].as_string("200"));
	header("This terminal (" + cfg_path_ + ")");
	field("mpv", "tui.mpv_mode", Field::Choice, cfg_.mpv_mode, { "detached", "foreground" });
	field("mpv options", "tui.mpv_args", Field::Text, cfg_.mpv_args);
	field("Posters", "tui.poster_mode", Field::Choice, cfg_.poster_mode,
	    { "auto", "kitty", "sixel", "symbols", "off" });
	field_cur_ = 1;
	field_editing_ = false;
	settings_msg_.clear();
	modal_ = Modal::Settings;
	dirty_ = true;
}

void
App::save_settings()
{
	Json changes = Json::object();
	bool daemon_changed = false;
	bool account_changed = false;
	TuiConfig next = cfg_;
	bool tui_changed = false;
	for (const Field &f : fields_) {
		if (f.header || !f.changed)
			continue;
		if (f.key.rfind("tui.", 0) == 0) {
			tui_changed = true;
			if (f.key == "tui.mpv_mode")
				next.mpv_mode = f.value;
			else if (f.key == "tui.mpv_args")
				next.mpv_args = f.value;
			else if (f.key == "tui.poster_mode")
				next.poster_mode = f.value;
			continue;
		}
		daemon_changed = true;
		if (f.key == "server" || f.key == "username" || f.key == "password")
			account_changed = true;
		if (f.type == Field::Int) {
			char *end = nullptr;
			long v = strtol(f.value.c_str(), &end, 10);
			if (f.value.empty() || *end != '\0') {
				settings_msg_ = f.label + " must be a number";
				dirty_ = true;
				return;
			}
			changes.set(f.key, static_cast<int64_t>(v));
		} else if (f.type == Field::Bool) {
			changes.set(f.key, f.value == "yes");
		} else {
			changes.set(f.key, f.value);
		}
	}
	if (daemon_changed) {
		Json req = Json::object();
		req.set("op", "settings_set").set("settings", changes);
		Json reply;
		std::string err;
		if (!sync_.request(req, reply, nullptr, &err)) {
			settings_msg_ = err;
			dirty_ = true;
			return;
		}
	}
	if (tui_changed) {
		std::string err;
		bool poster_changed = next.poster_mode != cfg_.poster_mode;
		cfg_ = next;
		if (!cfg_.save(cfg_path_, &err)) {
			settings_msg_ = "Could not save " + cfg_path_ + ": " + err;
			dirty_ = true;
			return;
		}
		if (poster_changed)
			set_status("Saved. The poster mode applies the next time iptv-tui starts.");
	}
	modal_ = Modal::None;
	force_repaint_ = true;
	if (daemon_changed) {
		set_status("Settings saved. Checking the login...");
		Json st = Json::object();
		st.set("op", "status").set("check", true);
		status_gen_ = info_ch_->submit(st);
		if (account_changed)
			switch_mode(mode_); // a different server or account has different lists
	} else if (!tui_changed) {
		set_status("Nothing changed.");
	}
}

// --- App: input ----------------------------------------------------------------------

void
App::on_key(int rc, wint_t ch)
{
	dirty_ = true;
	if (rc == OK && ch == 3) { // Ctrl-C (raw mode delivers it as a key)
		quit_ = true;
		return;
	}
	if (rc == KEY_CODE_YES && ch == KEY_RESIZE) {
		renderer_.update_cell_size();
		rendered_key_.clear();
		force_repaint_ = true;
		return;
	}
	if (modal_ == Modal::Help) {
		modal_ = Modal::None;
		return;
	}
	if (modal_ == Modal::Confirm) {
		modal_ = Modal::None;
		if (rc == OK && (ch == L'y' || ch == L'Y' || ch == L'\n' || ch == L'\r')) {
			auto action = std::move(confirm_action_);
			confirm_action_ = nullptr;
			if (action)
				action();
		} else {
			set_status("Cancelled.");
		}
		return;
	}
	if (modal_ == Modal::Settings) {
		key_settings(rc, ch);
		return;
	}
	if (rc == KEY_CODE_YES) {
		switch (ch) {
		case KEY_F(10):
			quit_ = true;
			return;
		case KEY_F(1):
			modal_ = Modal::Help;
			return;
		case KEY_F(2):
			open_settings();
			return;
		case KEY_F(9):
			view_ = view_ == View::Queue ? View::Browse : View::Queue;
			if (view_ == View::Queue)
				poll_queue(true);
			return;
		default:
			break;
		}
	}
	switch (view_) {
	case View::Browse:
		key_browse(rc, ch);
		break;
	case View::Queue:
		key_queue(rc, ch);
		break;
	case View::Info:
		key_info(rc, ch);
		break;
	}
}

void
App::key_browse(int rc, wint_t ch)
{
	if (searching_) {
		LineEdit::Result res = search_edit_.key(rc, ch);
		if (rc == KEY_CODE_YES && (ch == KEY_UP || ch == KEY_DOWN || ch == KEY_NPAGE || ch == KEY_PPAGE)) {
			searching_ = false; // let arrows move in the filtered list
		} else if (res == LineEdit::Cancel) {
			searching_ = false;
			filter_.clear();
			apply_filter();
			cursor_changed();
			return;
		} else if (res == LineEdit::Accept) {
			searching_ = false;
			return;
		} else {
			filter_ = search_edit_.text();
			item_cur_ = item_top_ = 0;
			apply_filter();
			cursor_changed();
			return;
		}
	}
	int page = std::max(1, LINES - 6);
	int &cur = focus_ == 0 ? cat_cur_ : item_cur_;
	int count = focus_ == 0 ? static_cast<int>(cats_.size()) : static_cast<int>(filtered_.size());
	auto moved = [&]() {
		if (focus_ == 1)
			cursor_changed();
	};
	if (rc == KEY_CODE_YES) {
		switch (ch) {
		case KEY_UP:
			move_cursor(cur, count, -1);
			moved();
			return;
		case KEY_DOWN:
			move_cursor(cur, count, 1);
			moved();
			return;
		case KEY_PPAGE:
			move_cursor(cur, count, -page);
			moved();
			return;
		case KEY_NPAGE:
			move_cursor(cur, count, page);
			moved();
			return;
		case KEY_HOME:
			move_cursor(cur, count, -count);
			moved();
			return;
		case KEY_END:
			move_cursor(cur, count, count);
			moved();
			return;
		case KEY_LEFT:
			if (focus_ == 1 && in_episodes_)
				leave_episodes();
			else
				focus_ = 0;
			return;
		case KEY_RIGHT:
			if (!filtered_.empty())
				focus_ = 1;
			return;
		case KEY_BACKSPACE:
			if (in_episodes_)
				leave_episodes();
			else
				focus_ = 0;
			return;
		case KEY_ENTER:
			break; // handled below with '\n'
		case KEY_IC:
			if (focus_ == 1)
				goto mark;
			return;
		case KEY_F(3):
			if (current_item()) {
				info_return_ = view_;
				view_ = View::Info;
			}
			return;
		case KEY_F(4):
			play_selected();
			return;
		case KEY_F(5):
			download_selected();
			return;
		case KEY_F(6):
		case KEY_F(17): // Shift-F5 in xterm
			download_all_episodes();
			return;
		case KEY_F(7):
			goto search;
		default:
			return;
		}
	}
	if (rc == KEY_CODE_YES || ch == L'\n' || ch == L'\r') {
		if (focus_ == 0) {
			open_category();
		} else if (const Item *it = current_item()) {
			if (it->kind == "series") {
				open_series(*it, false);
			} else if (it->kind == "season") {
				Item s = *it;
				open_season(s);
			} else {
				info_return_ = view_;
				view_ = View::Info;
			}
		}
		return;
	}
	switch (ch) {
	case L'\t':
		focus_ = focus_ == 0 && !filtered_.empty() ? 1 : 0;
		return;
	case L'1':
		switch_mode(Mode::Movies);
		return;
	case L'2':
		switch_mode(Mode::Series);
		return;
	case L'3':
		switch_mode(Mode::Live);
		return;
	case L'/':
		goto search;
	case 127:
	case 8:
		if (in_episodes_)
			leave_episodes();
		else
			focus_ = 0;
		return;
	case KEY_CTRL_T:
		if (focus_ == 1)
			goto mark;
		return;
	case KEY_CTRL_R:
		if (focus_ == 0 || cats_.empty())
			load_categories();
		else if (in_episodes_)
			open_series(episodes_parent_, false);
		else
			open_category();
		return;
	case KEY_ESCAPE:
		if (!filter_.empty()) {
			filter_.clear();
			apply_filter();
			cursor_changed();
		}
		return;
	case L'q':
		quit_ = true;
		return;
	default:
		return;
	}
mark:
	if (const Item *it = current_item()) {
		if (marks_.count(it->id))
			marks_.erase(it->id);
		else
			marks_.insert(it->id);
		move_cursor(item_cur_, static_cast<int>(filtered_.size()), 1);
		cursor_changed();
		set_status(std::to_string(marks_.size()) + " marked. F5 downloads them.");
	}
	return;
search:
	if (filtered_.empty() && current_list().empty()) {
		set_status("Open a category first; search filters its items.");
		return;
	}
	focus_ = 1;
	searching_ = true;
	search_edit_.set(filter_);
}

void
App::key_queue(int rc, wint_t ch)
{
	int count = static_cast<int>(queue_.size());
	int page = std::max(1, LINES - 6);
	if (rc == KEY_CODE_YES) {
		switch (ch) {
		case KEY_UP:
			move_cursor(q_cur_, count, -1);
			return;
		case KEY_DOWN:
			move_cursor(q_cur_, count, 1);
			return;
		case KEY_PPAGE:
			move_cursor(q_cur_, count, -page);
			return;
		case KEY_NPAGE:
			move_cursor(q_cur_, count, page);
			return;
		case KEY_HOME:
			move_cursor(q_cur_, count, -count);
			return;
		case KEY_END:
			move_cursor(q_cur_, count, count);
			return;
		case KEY_IC:
			goto mark;
		case KEY_DC:
			goto remove;
		case KEY_F(8):
			goto del;
		default:
			return;
		}
	}
	switch (ch) {
	case L'p':
		queue_action("queue_pause", "paused (partial data kept)");
		return;
	case L'r':
		queue_action("queue_resume", "resumed");
		return;
	case L'R': {
		size_t n = selected_queue_ids().size();
		if (n)
			confirm("Discard the downloaded data of " + std::to_string(n) +
				" item(s) and download them again from the start?",
			    [this]() { queue_action("queue_restart", "restarting from scratch"); });
		return;
	}
	case L'x':
		goto remove;
	case KEY_CTRL_T:
		goto mark;
	case KEY_ESCAPE:
	case L'q':
		view_ = View::Browse;
		force_repaint_ = true;
		return;
	default:
		return;
	}
mark:
	if (q_cur_ < count) {
		int64_t id = queue_.at(static_cast<size_t>(q_cur_))["id"].as_int();
		if (q_marks_.count(id))
			q_marks_.erase(id);
		else
			q_marks_.insert(id);
		move_cursor(q_cur_, count, 1);
	}
	return;
remove:
	queue_action("queue_remove", "removed from the list (files kept on disk)");
	return;
del: {
	size_t n = selected_queue_ids().size();
	if (n)
		confirm("Delete " + std::to_string(n) +
			" item(s) from the list AND remove their files (including partial downloads) from disk?",
		    [this]() { queue_action("queue_delete", "deleted from the list and disk"); });
}
}

void
App::key_info(int rc, wint_t ch)
{
	if (rc == KEY_CODE_YES) {
		switch (ch) {
		case KEY_F(3):
		case KEY_BACKSPACE:
		case KEY_LEFT:
			view_ = info_return_;
			force_repaint_ = true;
			return;
		case KEY_F(4):
			play_selected();
			return;
		case KEY_F(5):
			download_selected();
			return;
		default:
			return;
		}
	}
	if (ch == KEY_ESCAPE || ch == L'q' || ch == 127 || ch == 8 || ch == L'\n' || ch == L'\r') {
		view_ = info_return_;
		force_repaint_ = true;
	}
}

void
App::key_settings(int rc, wint_t ch)
{
	if (fields_.empty()) {
		modal_ = Modal::None;
		return;
	}
	Field &f = fields_[static_cast<size_t>(field_cur_)];
	if (field_editing_) {
		LineEdit::Result res = field_edit_.key(rc, ch);
		if (res == LineEdit::Accept) {
			std::string v = field_edit_.text();
			if (v != f.value || f.type == Field::Password) {
				f.value = v;
				f.changed = !(f.type == Field::Password && v.empty());
			}
			field_editing_ = false;
		} else if (res == LineEdit::Cancel) {
			field_editing_ = false;
		}
		return;
	}
	auto step = [&](int d) {
		int n = static_cast<int>(fields_.size());
		int i = field_cur_;
		do
			i = (i + d + n) % n;
		while (fields_[static_cast<size_t>(i)].header);
		field_cur_ = i;
	};
	if (rc == KEY_CODE_YES) {
		switch (ch) {
		case KEY_UP:
			step(-1);
			return;
		case KEY_DOWN:
			step(1);
			return;
		case KEY_F(2):
			save_settings();
			return;
		case KEY_F(10):
			modal_ = Modal::None;
			force_repaint_ = true;
			return;
		case KEY_ENTER:
			break;
		default:
			return;
		}
	}
	if (rc == OK && ch == L'\t') {
		step(1);
		return;
	}
	if (rc == OK && (ch == KEY_ESCAPE || ch == L'q')) {
		modal_ = Modal::None;
		force_repaint_ = true;
		set_status("Settings not changed.");
		return;
	}
	if (rc == OK && ch == KEY_CTRL_S) {
		save_settings();
		return;
	}
	bool activate = (rc == KEY_CODE_YES && ch == KEY_ENTER) || (rc == OK && (ch == L'\n' || ch == L'\r' || ch == L' '));
	if (!activate)
		return;
	if (f.type == Field::Bool) {
		f.value = f.value == "yes" ? "no" : "yes";
		f.changed = true;
	} else if (f.type == Field::Choice) {
		auto it = std::find(f.choices.begin(), f.choices.end(), f.value);
		size_t i = it == f.choices.end() ? 0 : (static_cast<size_t>(it - f.choices.begin()) + 1) % f.choices.size();
		f.value = f.choices[i];
		f.changed = true;
	} else if (ch != L' ') {
		field_edit_.set(f.type == Field::Password ? "" : f.value);
		field_edit_.masked = f.type == Field::Password;
		field_editing_ = true;
	}
}

// --- App: drawing --------------------------------------------------------------------

App::Placement
App::poster_slot(int y, int x, int max_cols, int max_rows, bool center)
{
	Placement p;
	if (!poster_img_ || renderer_.mode() == PosterMode::Off || max_cols < 4 || max_rows < 3)
		return p;
	std::string key = poster_url_ + "|" + std::to_string(max_cols) + "x" + std::to_string(max_rows);
	if (key != rendered_key_) {
		rendered_ = renderer_.render(*poster_img_, max_cols, max_rows);
		rendered_key_ = key;
	}
	if (rendered_.empty())
		return p;
	p.y = y;
	p.x = center ? x + (max_cols - rendered_.cols) / 2 : x;
	p.cols = rendered_.cols;
	p.rows = rendered_.rows;
	p.key = key;
	return p;
}

// The poster is written straight to the terminal, so curses believes its cells
// are blank. Curses' scroll optimiser moves lines it finds again at another
// row (e.g. when a list scrolls), and would drag the poster pixels along with
// them; idlok() doesn't turn that off. Giving every poster row a different
// invisible character (U+2800, a blank braille cell, at a different column)
// makes those rows unique, so they are never moved. The image covers them.
void
App::reserve_poster_cells(const Placement &p)
{
	for (int i = 0; i < p.rows; i++) {
		int y = p.y + i;
		std::wstring row(static_cast<size_t>(p.cols), L' ');
		row[static_cast<size_t>(y % p.cols)] = L'\x2800';
		put(y, p.x, p.cols, row);
	}
}

void
App::frame()
{
	dirty_ = false;
	erase();
	g_rtl_rows.assign(static_cast<size_t>(std::max(LINES, 0)), false);
	want_ = Placement();
	cur_y_ = -1;
	if (LINES < 10 || COLS < 50) {
		put(0, 0, COLS, "Terminal too small (need at least 50x10).", A_BOLD, P_ERROR);
	} else {
		draw_title();
		switch (view_) {
		case View::Browse:
			draw_browse();
			break;
		case View::Queue:
			draw_queue();
			break;
		case View::Info:
			draw_info();
			break;
		}
		draw_status();
		draw_fkeys();
		if (modal_ == Modal::Help)
			draw_help();
		else if (modal_ == Modal::Settings)
			draw_settings();
		else if (modal_ == Modal::Confirm)
			draw_confirm();
	}
	if (modal_ != Modal::None)
		want_ = Placement(); // dialogs cover the poster
	mark_rtl_rows();

	// Raw poster output has to be erased before curses draws over its cells.
	if (force_repaint_) {
		if (placed_.valid())
			renderer_.clear(placed_.y, placed_.x, placed_.cols, placed_.rows);
		placed_ = Placement();
		clearok(curscr, TRUE);
		force_repaint_ = false;
	} else if (placed_.valid() && !(placed_ == want_)) {
		renderer_.clear(placed_.y, placed_.x, placed_.cols, placed_.rows);
		placed_ = Placement();
	}
	if (cur_y_ >= 0) {
		move(cur_y_, cur_x_);
		curs_set(1);
	} else {
		curs_set(0);
	}
	refresh();
	if (want_.valid() && !(placed_ == want_)) {
		renderer_.draw(rendered_, want_.y, want_.x);
		placed_ = want_;
	}
}

void
App::draw_title()
{
	put(0, 0, COLS, std::wstring(), 0, P_BAR, true);
	int x = put(0, 0, COLS, " iptv-tui ", A_BOLD, P_BAR);
	const Mode modes[] = { Mode::Movies, Mode::Series, Mode::Live };
	for (int i = 0; i < 3; i++) {
		std::string label = " " + std::to_string(i + 1) + " " + mode_label(modes[i]) + " ";
		bool active = modes[i] == mode_ && view_ != View::Queue;
		x += put(0, x, COLS - x, label, active ? A_REVERSE | A_BOLD : A_NORMAL, P_BAR);
	}
	std::string right;
	if (summary_.valid()) {
		int64_t d = summary_["downloading"].as_int(), q = summary_["queued"].as_int(), e = summary_["error"].as_int();
		right = "Downloads: " + std::to_string(d) + " active, " + std::to_string(q) + " queued";
		if (e)
			right += ", " + std::to_string(e) + " failed";
	}
	if (!account_line_.empty())
		right = account_line_ + "  │  " + right;
	int rw = display_width(right) + 1;
	if (x + rw < COLS)
		put(0, COLS - rw, rw, right, 0, P_BAR);
}

void
App::draw_fkeys()
{
	struct K {
		const char *num, *label;
	};
	std::vector<K> keys;
	if (modal_ == Modal::Settings)
		keys = { { "2", "Save" }, { "", "" }, { "", "" }, { "", "" }, { "", "" }, { "", "" }, { "", "" }, { "", "" },
			{ "10", "Cancel" } };
	else if (view_ == View::Queue)
		keys = { { "1", "Help" }, { "2", "Setup" }, { "p", "Pause" }, { "r", "Resume" }, { "R", "Restart" },
			{ "x", "Remove" }, { "Ins", "Mark" }, { "8", "Delete" }, { "9", "Browse" }, { "10", "Quit" } };
	else
		keys = { { "1", "Help" }, { "2", "Setup" }, { "3", "Info" }, { "4", "Play" }, { "5", "Downld" },
			{ "6", "AllEps" }, { "7", "Search" }, { "8", "" }, { "9", "Queue" }, { "10", "Quit" } };
	int y = LINES - 1;
	int slot = std::max(6, COLS / static_cast<int>(keys.size()));
	int x = 0;
	for (const K &k : keys) {
		if (x >= COLS)
			break;
		int used = put(y, x, COLS - x, k.num, A_NORMAL, 0);
		put(y, x + used, std::min(slot - used, COLS - x - used), k.label, 0, P_KEYNUM, true);
		x += slot;
	}
	if (x < COLS)
		put(y, x, COLS - x, std::wstring(), 0, 0, true);
}

void
App::draw_status()
{
	int y = LINES - 2;
	if (searching_) {
		std::string label = "Search: ";
		int x = put(y, 0, COLS, label, A_BOLD, P_ACCENT);
		std::wstring shown = search_edit_.buf;
		put(y, x, COLS - x, shown, 0, 0, true);
		int cx = x + wstr_width(shown.substr(0, search_edit_.pos));
		cur_y_ = y;
		cur_x_ = std::min(cx, COLS - 1);
		return;
	}
	std::string msg = status_;
	if (msg.empty() && !queue_hint_.empty())
		msg = queue_hint_;
	put(y, 0, COLS, " " + msg, status_error_ ? A_BOLD : A_NORMAL, status_error_ ? P_ERROR : 0, true);
}

void
App::draw_browse()
{
	int top = 1, h = LINES - 3;
	int cat_w = std::max(18, COLS * 22 / 100);
	int prev_w = std::max(28, COLS * 34 / 100);
	int items_w = COLS - cat_w - prev_w;
	if (items_w < 24) {
		prev_w = 0;
		items_w = COLS - cat_w;
	}

	// Categories
	std::string ctitle = std::string(mode_label(mode_)) + " categories";
	draw_box(top, 0, h, cat_w, ctitle, focus_ == 0);
	int inner = h - 2;
	if (cats_.empty()) {
		put(top + 1, 2, cat_w - 4, list_loading_.empty() ? "(none)" : list_loading_, A_DIM);
	} else {
		if (cat_cur_ < cat_top_)
			cat_top_ = cat_cur_;
		if (cat_cur_ >= cat_top_ + inner)
			cat_top_ = cat_cur_ - inner + 1;
		for (int i = 0; i < inner && cat_top_ + i < static_cast<int>(cats_.size()); i++) {
			int idx = cat_top_ + i;
			bool cur = idx == cat_cur_;
			attr_t a = cur ? (focus_ == 0 ? A_BOLD : A_REVERSE) : A_NORMAL;
			short pair = cur && focus_ == 0 ? P_CURSOR : 0;
			put(top + 1 + i, 1, cat_w - 2, " " + cats_[static_cast<size_t>(idx)].name, a, pair, true);
		}
	}

	// Items or episodes
	std::string ititle;
	if (in_episodes_ && in_seasons_)
		ititle = episodes_parent_.title + " › " + std::to_string(seasons_.size()) + " seasons";
	else if (in_episodes_ && seasons_.size() > 1)
		ititle = episodes_parent_.title + " › Season " + std::to_string(open_season_) + " (" +
		    std::to_string(episodes_.size()) + " episodes)";
	else if (in_episodes_)
		ititle = episodes_parent_.title + " › " + std::to_string(episodes_.size()) + " episodes";
	else if (!open_cat_name_.empty())
		ititle = open_cat_name_ + " (" + std::to_string(items_.size()) + ")";
	else
		ititle = mode_label(mode_);
	if (!filter_.empty())
		ititle += " [" + filter_ + ": " + std::to_string(filtered_.size()) + "]";
	draw_box(top, cat_w, h, items_w, ititle, focus_ == 1);
	const std::vector<Item> &list = current_list();
	if (filtered_.empty()) {
		std::string msg = !list_loading_.empty() && (focus_ == 1 || !open_cat_name_.empty()) ? list_loading_ :
		    !filter_.empty()                                                   ? "No matches" :
		    open_cat_name_.empty() ? "Select a category and press Enter" :
					     "Empty";
		put(top + 1, cat_w + 2, items_w - 4, msg, A_DIM);
	} else {
		if (item_cur_ < item_top_)
			item_top_ = item_cur_;
		if (item_cur_ >= item_top_ + inner)
			item_top_ = item_cur_ - inner + 1;
		for (int i = 0; i < inner && item_top_ + i < static_cast<int>(filtered_.size()); i++) {
			int idx = item_top_ + i;
			const Item &it = list[static_cast<size_t>(filtered_[static_cast<size_t>(idx)])];
			bool cur = idx == item_cur_;
			bool marked = marks_.count(it.id) > 0;
			attr_t a = A_NORMAL;
			short pair = 0;
			if (cur && focus_ == 1) {
				a = A_BOLD;
				pair = P_CURSOR;
			} else if (cur) {
				a = A_REVERSE;
			}
			if (marked) {
				a |= A_BOLD;
				if (!(cur && focus_ == 1))
					pair = P_MARK;
			}
			std::string label = std::string(marked ? "*" : " ") + it.title + (it.kind == "series" || it.kind == "season" ? " /" : "");
			put(top + 1 + i, cat_w + 1, items_w - 2, label, a, pair, true);
		}
	}

	// Preview
	if (prev_w <= 0)
		return;
	int px = cat_w + items_w;
	draw_box(top, px, h, prev_w, "Preview", false);
	int iy = top + 1, ix = px + 1, iw = prev_w - 2, ih = h - 2;
	if (preview_key_.empty()) {
		put(iy, ix + 1, iw - 2, "Nothing selected", A_DIM);
		return;
	}
	int max_rows = std::max(3, ih * 60 / 100);
	Placement slot = poster_slot(iy, ix, iw, max_rows, true);
	int text_y = iy;
	if (slot.valid()) {
		want_ = slot;
		reserve_poster_cells(slot);
		text_y += slot.rows + 1;
	} else {
		if (!poster_msg_.empty())
			put(iy, ix + 1, iw - 2, renderer_.mode() == PosterMode::Off ? "Posters are off (F2)" : poster_msg_,
			    A_DIM);
		text_y += 2;
	}
	draw_preview_text(text_y, ix + 1, iw - 2, iy + ih - text_y, false);
}

void
App::draw_preview_text(int y, int x, int w, int h, bool full_plot)
{
	if (h <= 0 || w <= 0)
		return;
	int end = y + h;
	for (const std::wstring &l : wrap(preview_.title, w, 2)) {
		if (y >= end)
			return;
		put(y++, x, w, l, A_BOLD);
	}
	std::vector<std::string> meta;
	if (!preview_.year.empty())
		meta.push_back(preview_.year);
	if (!preview_.rating.empty())
		meta.push_back("★ " + preview_.rating);
	if (!preview_.duration.empty())
		meta.push_back(preview_.duration);
	std::string m;
	for (const std::string &s : meta)
		m += (m.empty() ? "" : " · ") + s;
	if (!m.empty() && y < end)
		put(y++, x, w, m, 0, P_ACCENT);
	if (!preview_.genre.empty())
		for (const std::wstring &l : wrap(preview_.genre, w, 2)) {
			if (y >= end)
				return;
			put(y++, x, w, l, A_DIM);
		}
	if (y < end)
		y++;
	size_t lines = static_cast<size_t>(std::max(0, end - y));
	if (!full_plot && lines == 0)
		return;
	if (preview_.plot.empty() && info_loading_)
		return; // details are on their way; don't flash a placeholder
	std::vector<std::wstring> plot = wrap(preview_.plot.empty() ? "No description." : preview_.plot, w, lines);
	for (const std::wstring &l : plot)
		put(y++, x, w, l, preview_.plot.empty() ? A_DIM : A_NORMAL);
}

void
App::draw_info()
{
	int top = 1, h = LINES - 3;
	draw_box(top, 0, h, COLS, "Info", true);
	int iy = top + 1, ih = h - 2;
	int poster_w = std::max(10, COLS * 40 / 100);
	Placement slot = poster_slot(iy, 2, poster_w, ih, false);
	int tx = 2;
	if (slot.valid()) {
		want_ = slot;
		reserve_poster_cells(slot);
		tx = 2 + slot.cols + 2;
	} else if (!poster_msg_.empty()) {
		put(iy, 2, poster_w, poster_msg_, A_DIM);
		tx = 2 + poster_w + 2;
	}
	draw_preview_text(iy, tx, COLS - tx - 2, ih, true);
}

void
App::draw_queue()
{
	int top = 1, h = LINES - 3;
	std::string title = "Download queue (" + std::to_string(queue_.size()) + ")";
	if (!q_marks_.empty())
		title += " · " + std::to_string(q_marks_.size()) + " marked";
	draw_box(top, 0, h, COLS, title, true);
	int inner = h - 3;
	int w = COLS - 2;
	int pct_w = 7, size_w = 21, speed_w = 11;
	int status_w = std::max(16, w * 30 / 100);
	int name_w = w - pct_w - size_w - speed_w - status_w - 4;
	if (name_w < 12) {
		status_w = std::max(10, status_w - (12 - name_w));
		name_w = w - pct_w - size_w - speed_w - status_w - 4;
	}
	int y = top + 1;
	int x = 1;
	auto col = [&](int &cx, int cw, const std::string &s, attr_t a, short p) {
		put(y, cx, cw, s, a, p, true);
		cx += cw + 1;
	};
	{
		int cx = x;
		col(cx, name_w, " Name", A_BOLD | A_UNDERLINE, 0);
		col(cx, pct_w, "Done", A_BOLD | A_UNDERLINE, 0);
		col(cx, size_w, "Size", A_BOLD | A_UNDERLINE, 0);
		col(cx, speed_w, "Speed", A_BOLD | A_UNDERLINE, 0);
		col(cx, status_w, "Status", A_BOLD | A_UNDERLINE, 0);
	}
	int count = static_cast<int>(queue_.size());
	if (count == 0) {
		put(top + 2, 2, w - 2, "Nothing in the queue. In the browser, F5 downloads the selection.", A_DIM);
		return;
	}
	if (q_cur_ < q_top_)
		q_top_ = q_cur_;
	if (q_cur_ >= q_top_ + inner)
		q_top_ = q_cur_ - inner + 1;
	for (int i = 0; i < inner && q_top_ + i < count; i++) {
		int idx = q_top_ + i;
		Json d = queue_.at(static_cast<size_t>(idx));
		y = top + 2 + i;
		std::string state = d["state"].as_string();
		int64_t done = d["done"].as_int(), total = d["total"].as_int(-1);
		std::string pct, size;
		if (total > 0) {
			char b[16];
			snprintf(b, sizeof(b), "%.1f%%", std::min(1.0, static_cast<double>(done) / static_cast<double>(total)) * 100);
			pct = b;
			size = fmt_size(done) + " / " + fmt_size(total);
		} else if (d["kind"].as_string() == "live") {
			pct = "Live";
			size = fmt_size(done);
		} else {
			pct = state == "completed" ? "100%" : (done ? "?" : "0%");
			size = state == "completed" ? fmt_size(done) : fmt_size(done) + " / ?";
		}
		double speed = d["speed"].as_double();
		bool cur = idx == q_cur_;
		bool marked = q_marks_.count(d["id"].as_int()) > 0;
		attr_t a = cur ? A_BOLD : A_NORMAL;
		short p = cur ? P_CURSOR : 0;
		short sp = p;
		if (!cur) {
			if (state == "error")
				sp = P_ERROR;
			else if (state == "completed")
				sp = P_OK;
			if (marked)
				p = sp = P_MARK;
		}
		if (marked)
			a |= A_BOLD;
		int cx = x;
		col(cx, name_w, std::string(marked ? "*" : " ") + d["filename"].as_string(), a, p);
		col(cx, pct_w, pct, a, p);
		col(cx, size_w, size, a, p);
		col(cx, speed_w, state == "downloading" ? fmt_speed(speed) : "-", a, p);
		col(cx, status_w, d["status"].as_string(), a, sp);
		if (cur)
			put(y, cx - 1, COLS - cx, std::wstring(), a, p, true);
	}
}

void
App::draw_help()
{
	static const char *lines[] = {
		"Browsing",
		"  1 / 2 / 3        Movies / Series / Live TV",
		"  Tab, Left/Right  Switch between categories and items",
		"  Enter            Open category, series or season; info for a title",
		"  Backspace        Back: episodes > seasons > series list",
		"  Insert, Ctrl-T   Mark / unmark (multi-select)",
		"  F7 or /          Search the item list (Esc clears)",
		"  F3               Info: big poster and the whole plot",
		"  F4               Play in mpv",
		"  F5               Download marked items, seasons (or the current one)",
		"  F6, Shift-F5     Download all episodes of the series",
		"  Ctrl-R           Reload the list",
		"Download queue (F9)",
		"  p / r            Pause (keeps data) / Resume",
		"  R                Restart from scratch",
		"  x, Delete        Remove from list (files stay)",
		"  F8               Delete from list and disk",
		"Anywhere",
		"  F2               Settings     F10  Quit",
		"",
		"Press any key to close.",
	};
	int n = static_cast<int>(sizeof(lines) / sizeof(lines[0]));
	int w = std::min(COLS - 4, 66), h = std::min(LINES - 2, n + 2);
	int y = (LINES - h) / 2, x = (COLS - w) / 2;
	fill_rect(y, x, h, w);
	draw_box(y, x, h, w, "Help · iptv-tui " IPTV_VERSION, true);
	for (int i = 0; i < n && i < h - 2; i++) {
		bool head = lines[i][0] != ' ' && lines[i][0] != '\0' && i != n - 1;
		put(y + 1 + i, x + 2, w - 4, lines[i], head ? A_BOLD : A_NORMAL, head ? P_ACCENT : 0);
	}
}

void
App::draw_settings()
{
	int w = std::min(COLS - 4, 76);
	int h = std::min(LINES - 2, static_cast<int>(fields_.size()) + 6);
	int y = (LINES - h) / 2, x = (COLS - w) / 2;
	fill_rect(y, x, h, w);
	draw_box(y, x, h, w, "Settings", true);
	int label_w = 26;
	int vx = x + 2 + label_w;
	int vw = w - label_w - 4;
	int row = y + 1;
	for (size_t i = 0; i < fields_.size() && row < y + h - 3; i++, row++) {
		const Field &f = fields_[i];
		if (f.header) {
			put(row, x + 2, w - 4, f.label, A_BOLD, P_ACCENT);
			continue;
		}
		bool cur = static_cast<int>(i) == field_cur_;
		put(row, x + 2, label_w, "  " + f.label, cur ? A_BOLD : A_NORMAL);
		std::string v;
		if (f.type == Field::Password)
			v = f.changed ? std::string(f.value.size(), '*') + " (new)" : (password_set_ ? "******** (set)" : "(not set)");
		else if (f.type == Field::Bool || f.type == Field::Choice)
			v = "< " + f.value + " >";
		else
			v = f.value;
		if (cur && field_editing_) {
			std::wstring shown = field_edit_.masked ? std::wstring(field_edit_.buf.size(), L'*') : field_edit_.buf;
			// Keep the cursor visible in long values.
			int cpos = wstr_width(shown.substr(0, field_edit_.pos));
			size_t skip = 0;
			while (cpos >= vw - 1 && skip < shown.size()) {
				cpos -= wch_width(shown[skip]);
				skip++;
			}
			put(row, vx, vw, shown.substr(skip), A_UNDERLINE, 0, true);
			cur_y_ = row;
			cur_x_ = vx + cpos;
		} else {
			put(row, vx, vw, v + (f.changed ? "  •" : ""), cur ? A_BOLD : A_NORMAL, cur ? P_CURSOR : 0, cur);
		}
	}
	std::string help = field_editing_ ? "Enter accept · Esc cancel" :
					    "Enter edit/toggle · F2 or Ctrl-S save · Esc cancel";
	put(y + h - 2, x + 2, w - 4, settings_msg_.empty() ? help : settings_msg_, settings_msg_.empty() ? A_DIM : A_BOLD,
	    settings_msg_.empty() ? 0 : P_ERROR);
}

void
App::draw_confirm()
{
	int w = std::min(COLS - 4, 64);
	std::vector<std::wstring> lines = wrap(confirm_text_, w - 4, 6);
	int h = static_cast<int>(lines.size()) + 4;
	int y = (LINES - h) / 2, x = (COLS - w) / 2;
	fill_rect(y, x, h, w);
	draw_box(y, x, h, w, "Confirm", true);
	for (size_t i = 0; i < lines.size(); i++)
		put(y + 1 + static_cast<int>(i), x + 2, w - 4, lines[i]);
	put(y + h - 2, x + 2, w - 4, "y = yes   any other key = no", A_BOLD, P_ACCENT);
}

} // namespace iptv
