// The ncurses interface: three browsing panes (categories, items or episodes,
// poster and info), a download queue view, an info view, and dialogs for
// settings, help and confirmations. Midnight Commander-style keys.
#pragma once

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "client.h"
#include "image.h"
#include "json.h"
#include "mpv.h"
#include "poster.h"
#include "preview.h"
#include "tuiconf.h"

namespace iptv {

// A single-line text editor for prompts and settings fields.
struct LineEdit {
	std::wstring buf;
	size_t pos = 0;
	bool masked = false;
	enum Result { Continue, Accept, Cancel };
	void set(const std::string &utf8);
	std::string text() const;
	Result key(int rc, wint_t ch);
};

class App {
public:
	App(const TuiConfig &cfg, const std::string &cfg_path, PosterRenderer &renderer);
	~App();
	int run();

private:
	enum class Mode { Movies, Series, Live };
	enum class View { Browse, Queue, Info };
	enum class Modal { None, Help, Settings, Confirm };

	struct Category {
		std::string id, name;
	};
	struct Item {
		std::string kind, id, title, ext, series_title;
		int season = 0; // episodes and season rows
		Preview preview;
	};
	struct Placement {
		int y = 0, x = 0, cols = 0, rows = 0;
		std::string key;
		bool valid() const { return cols > 0 && rows > 0; }
		bool operator==(const Placement &) const = default;
	};
	struct Field {
		std::string label, key; // key: daemon setting, or "tui.*" for local ones
		enum Type { Text, Password, Int, Bool, Choice } type = Text;
		std::string value;
		std::vector<std::string> choices;
		bool header = false; // a section title, not editable
		bool changed = false;
	};

	// --- data and requests
	static const char *mode_key(Mode m);
	static const char *mode_label(Mode m);
	void switch_mode(Mode m);
	void load_categories();
	void open_category();
	void open_series(const Item &series, bool download_all);
	void leave_episodes();
	void open_season(const Item &season);
	std::vector<Item> season_episodes(int season) const;
	void handle_results();
	void on_list_result(AsyncResult &r);
	void on_info_result(AsyncResult &r);
	void on_poster_result(AsyncResult &r);
	std::vector<Item> parse_items(const Json &arr) const;

	// --- lists
	std::vector<Item> &current_list();
	const Item *current_item() const;
	void apply_filter();
	void cursor_changed();
	void move_cursor(int &cur, int count, int delta);

	// --- preview
	void tick_preview();
	void request_poster(const std::string &url);

	// --- actions
	void download_selected();
	void download_all_episodes();
	void enqueue(const std::vector<Item> &items);
	void play_selected();
	void poll_queue(bool force);
	std::vector<int64_t> selected_queue_ids() const;
	void queue_action(const std::string &op, const std::string &done_msg);
	void open_settings();
	void save_settings();
	void confirm(const std::string &question, std::function<void()> action);
	void set_status(const std::string &msg, bool error = false);

	// --- input
	void on_key(int rc, wint_t ch);
	void key_browse(int rc, wint_t ch);
	void key_queue(int rc, wint_t ch);
	void key_info(int rc, wint_t ch);
	void key_settings(int rc, wint_t ch);

	// --- drawing
	void frame();
	void draw_title();
	void draw_fkeys();
	void draw_status();
	void draw_browse();
	void draw_queue();
	void draw_info();
	void draw_help();
	void draw_settings();
	void draw_confirm();
	void draw_preview_text(int y, int x, int w, int h, bool full_plot);
	Placement poster_slot(int y, int x, int max_cols, int max_rows, bool center);
	void reserve_poster_cells(const Placement &p);

	TuiConfig cfg_;
	std::string cfg_path_;
	std::string socket_;
	PosterRenderer &renderer_;
	MpvLauncher mpv_;
	Connection sync_;
	std::unique_ptr<AsyncChannel> list_ch_, info_ch_, poster_ch_;

	bool quit_ = false;
	bool dirty_ = true;
	bool force_repaint_ = true;
	Mode mode_ = Mode::Movies;
	View view_ = View::Browse;
	Modal modal_ = Modal::None;
	int focus_ = 0; // 0 categories, 1 items

	std::vector<Category> cats_;
	int cat_cur_ = 0, cat_top_ = 0;
	std::string open_cat_name_;
	std::vector<Item> items_;
	// Inside a series: its seasons, then the episodes of one season. A series
	// with a single season goes straight to its episodes.
	bool in_episodes_ = false;   // inside a series (seasons or episodes level)
	bool in_seasons_ = false;    // showing the season list
	std::vector<Item> all_episodes_;
	std::vector<Item> seasons_;  // kind "season", id = season number
	std::vector<Item> episodes_; // the episodes being shown
	int open_season_ = -1;
	Item episodes_parent_;
	int saved_item_cur_ = 0;
	int saved_season_cur_ = 0;
	std::vector<int> filtered_;
	int item_cur_ = 0, item_top_ = 0;
	std::set<std::string> marks_;
	std::string filter_;
	bool searching_ = false;
	LineEdit search_edit_;

	uint64_t list_gen_ = 0;
	std::string list_loading_; // what the list channel is doing, for the UI
	std::string pending_download_all_; // series id whose episodes should all be queued
	uint64_t info_gen_ = 0, poster_gen_ = 0, status_gen_ = 0;
	bool info_loading_ = false; // vod_info for the current movie is on its way

	Preview preview_;
	std::string preview_key_;
	bool preview_dirty_ = false;
	std::chrono::steady_clock::time_point cursor_moved_;
	std::map<std::string, Preview> info_cache_;
	std::string poster_url_; // wanted
	std::string poster_msg_;
	std::shared_ptr<Image> poster_img_;
	std::map<std::string, std::shared_ptr<Image>> poster_cache_;
	std::vector<std::string> poster_lru_;
	RenderedPoster rendered_;
	std::string rendered_key_;
	Placement placed_;
	Placement want_;

	std::string status_;
	bool status_error_ = false;
	std::string account_line_;

	Json queue_;
	Json summary_;
	std::string queue_hint_;
	int q_cur_ = 0, q_top_ = 0;
	std::set<int64_t> q_marks_;
	std::chrono::steady_clock::time_point last_poll_;

	std::vector<Field> fields_;
	int field_cur_ = 0;
	bool field_editing_ = false;
	LineEdit field_edit_;
	std::string settings_msg_;
	bool password_set_ = false;

	std::string confirm_text_;
	std::function<void()> confirm_action_;
	View info_return_ = View::Browse;
	int cur_y_ = -1, cur_x_ = 0; // where the text cursor goes, -1 = hidden
};

} // namespace iptv
