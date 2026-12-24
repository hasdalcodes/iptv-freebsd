#include "poster.h"

#include <sys/ioctl.h>
#include <sys/select.h>

#include <chafa.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <termios.h>
#include <unistd.h>

extern char **environ;

namespace iptv {

const char *
poster_mode_name(PosterMode m)
{
	switch (m) {
	case PosterMode::Off:
		return "off";
	case PosterMode::Symbols:
		return "symbols";
	case PosterMode::Sixel:
		return "sixel";
	case PosterMode::Kitty:
		return "kitty";
	}
	return "symbols";
}

namespace {

struct Probe {
	bool kitty = false;
	bool sixel = false;
	int cell_w = 0, cell_h = 0;
};

// Asks the terminal what it supports: a Kitty graphics query, the cell size
// (CSI 16 t) and the primary device attributes (DA1, whose "4" means Sixel).
// Every terminal answers DA1, so its reply ends the probe. Must run before
// curses takes over the terminal.
Probe
probe_terminal()
{
	Probe p;
	int fd = open("/dev/tty", O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (fd < 0)
		return p;
	struct termios saved, raw;
	if (tcgetattr(fd, &saved) != 0) {
		close(fd);
		return p;
	}
	raw = saved;
	raw.c_lflag &= ~static_cast<tcflag_t>(ICANON | ECHO);
	raw.c_cc[VMIN] = 0;
	raw.c_cc[VTIME] = 0;
	tcsetattr(fd, TCSANOW, &raw);
	const char q[] = "\x1b_Gi=31,s=1,v=1,a=q,t=d,f=24;AAAA\x1b\\"
			 "\x1b[16t"
			 "\x1b[c";
	if (write(fd, q, sizeof(q) - 1) < 0) {
		tcsetattr(fd, TCSANOW, &saved);
		close(fd);
		return p;
	}
	std::string buf;
	auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(600);
	for (;;) {
		// Done once the DA1 reply "ESC [ ? ... c" is complete.
		size_t da = buf.find("\x1b[?");
		if (da != std::string::npos && buf.find('c', da) != std::string::npos)
			break;
		auto left = std::chrono::duration_cast<std::chrono::microseconds>(deadline - std::chrono::steady_clock::now());
		if (left.count() <= 0)
			break;
		fd_set rfds;
		FD_ZERO(&rfds);
		FD_SET(fd, &rfds);
		struct timeval tv = { 0, static_cast<suseconds_t>(left.count()) };
		if (select(fd + 1, &rfds, nullptr, nullptr, &tv) <= 0)
			break;
		char tmp[256];
		ssize_t n = read(fd, tmp, sizeof(tmp));
		if (n <= 0)
			break;
		buf.append(tmp, static_cast<size_t>(n));
	}
	tcsetattr(fd, TCSANOW, &saved);
	close(fd);

	p.kitty = buf.find("\x1b_Gi=31;OK") != std::string::npos;
	size_t da = buf.find("\x1b[?");
	if (da != std::string::npos) {
		size_t end = buf.find('c', da);
		std::string params = buf.substr(da + 3, end == std::string::npos ? std::string::npos : end - da - 3);
		size_t start = 0;
		while (start <= params.size()) {
			size_t semi = params.find(';', start);
			std::string v = params.substr(start, semi == std::string::npos ? std::string::npos : semi - start);
			if (v == "4")
				p.sixel = true;
			if (semi == std::string::npos)
				break;
			start = semi + 1;
		}
	}
	size_t cs = buf.find("\x1b[6;");
	if (cs != std::string::npos) {
		int h = 0, w = 0;
		if (sscanf(buf.c_str() + cs, "\x1b[6;%d;%dt", &h, &w) == 2 && h > 0 && w > 0) {
			p.cell_w = w;
			p.cell_h = h;
		}
	}
	return p;
}

} // namespace

struct PosterRenderer::Impl {
	ChafaTermInfo *term = nullptr;
	int probed_cell_w = 0, probed_cell_h = 0;
};

PosterRenderer::PosterRenderer(const std::string &pref) : impl_(std::make_unique<Impl>())
{
	ChafaTermDb *db = chafa_term_db_get_default();
	impl_->term = chafa_term_db_detect(db, environ);
	// Fill in any sequences the detected entry lacks (e.g. Sixel on a plain
	// "xterm" entry), so the mode chosen below can always be printed.
	ChafaTermInfo *fallback = chafa_term_db_get_fallback_info(db);
	chafa_term_info_supplement(impl_->term, fallback);
	chafa_term_info_unref(fallback);

	if (pref == "off") {
		mode_ = PosterMode::Off;
	} else if (pref == "kitty") {
		mode_ = PosterMode::Kitty;
	} else if (pref == "sixel") {
		mode_ = PosterMode::Sixel;
	} else if (pref == "symbols") {
		mode_ = PosterMode::Symbols;
	} else {
		Probe p = probe_terminal();
		impl_->probed_cell_w = p.cell_w;
		impl_->probed_cell_h = p.cell_h;
		if (p.kitty && getenv("TMUX") == nullptr)
			mode_ = PosterMode::Kitty;
		else if (p.sixel)
			mode_ = PosterMode::Sixel;
		else
			mode_ = PosterMode::Symbols;
	}
	update_cell_size();
}

PosterRenderer::~PosterRenderer()
{
	if (impl_->term)
		chafa_term_info_unref(impl_->term);
}

void
PosterRenderer::update_cell_size()
{
	struct winsize ws;
	if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_xpixel > 0 && ws.ws_ypixel > 0 && ws.ws_col > 0 &&
	    ws.ws_row > 0) {
		cell_w_ = ws.ws_xpixel / ws.ws_col;
		cell_h_ = ws.ws_ypixel / ws.ws_row;
	} else if (impl_->probed_cell_w > 0) {
		cell_w_ = impl_->probed_cell_w;
		cell_h_ = impl_->probed_cell_h;
	} else {
		cell_w_ = 10;
		cell_h_ = 20;
	}
	if (cell_w_ <= 0 || cell_h_ <= 0) {
		cell_w_ = 10;
		cell_h_ = 20;
	}
}

RenderedPoster
PosterRenderer::render(const Image &img, int max_cols, int max_rows) const
{
	RenderedPoster out;
	if (mode_ == PosterMode::Off || img.empty() || max_cols < 2 || max_rows < 2)
		return out;
	gint w = max_cols, h = max_rows;
	chafa_calc_canvas_geometry(img.width, img.height, &w, &h,
	    static_cast<gfloat>(cell_w_) / static_cast<gfloat>(cell_h_), TRUE, FALSE);
	if (w < 1 || h < 1)
		return out;

	ChafaCanvasConfig *cfg = chafa_canvas_config_new();
	chafa_canvas_config_set_geometry(cfg, w, h);
	chafa_canvas_config_set_cell_geometry(cfg, cell_w_, cell_h_);
	ChafaPixelMode pm = CHAFA_PIXEL_MODE_SYMBOLS;
	if (mode_ == PosterMode::Sixel)
		pm = CHAFA_PIXEL_MODE_SIXELS;
	else if (mode_ == PosterMode::Kitty)
		pm = CHAFA_PIXEL_MODE_KITTY;
	chafa_canvas_config_set_pixel_mode(cfg, pm);
	ChafaCanvasMode cm = chafa_term_info_get_best_canvas_mode(impl_->term);
	if (pm != CHAFA_PIXEL_MODE_SYMBOLS || getenv("COLORTERM") != nullptr)
		cm = CHAFA_CANVAS_MODE_TRUECOLOR;
	chafa_canvas_config_set_canvas_mode(cfg, cm);
	ChafaCanvas *canvas = chafa_canvas_new(cfg);
	chafa_canvas_draw_all_pixels(canvas, CHAFA_PIXEL_RGBA8_UNASSOCIATED, img.rgba.data(), img.width, img.height,
	    img.width * 4);
	GString *gs = chafa_canvas_print(canvas, impl_->term);
	std::string s(gs->str, gs->len);
	g_string_free(gs, TRUE);
	chafa_canvas_unref(canvas);
	chafa_canvas_config_unref(cfg);

	out.cols = w;
	out.rows = h;
	if (pm == CHAFA_PIXEL_MODE_SYMBOLS) {
		size_t start = 0;
		while (start < s.size() && static_cast<int>(out.lines.size()) < h) {
			size_t nl = s.find('\n', start);
			out.lines.push_back(s.substr(start, nl == std::string::npos ? std::string::npos : nl - start));
			if (nl == std::string::npos)
				break;
			start = nl + 1;
		}
	} else {
		out.blob = std::move(s);
	}
	return out;
}

static void
write_tty(const std::string &s)
{
	fflush(stdout); // curses output first
	const char *p = s.data();
	size_t n = s.size();
	while (n > 0) {
		ssize_t w = write(STDOUT_FILENO, p, n);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			return;
		}
		p += w;
		n -= static_cast<size_t>(w);
	}
}

static std::string
cup(int y, int x)
{
	return "\x1b[" + std::to_string(y + 1) + ";" + std::to_string(x + 1) + "H";
}

void
PosterRenderer::draw(const RenderedPoster &p, int y, int x) const
{
	if (p.empty())
		return;
	// DECSC/DECRC keep curses' idea of the cursor position and attributes valid.
	std::string out = "\x1b" "7";
	if (!p.lines.empty()) {
		for (size_t i = 0; i < p.lines.size(); i++)
			out += cup(y + static_cast<int>(i), x) + p.lines[i] + "\x1b[0m";
	} else {
		out += cup(y, x) + p.blob;
	}
	out += "\x1b" "8";
	write_tty(out);
}

void
PosterRenderer::clear(int y, int x, int cols, int rows) const
{
	if (cols <= 0 || rows <= 0)
		return;
	std::string out = "\x1b" "7";
	if (mode_ == PosterMode::Kitty)
		out += "\x1b_Ga=d,d=A\x1b\\"; // delete every placement and free the data
	out += "\x1b[0m";
	for (int i = 0; i < rows; i++)
		out += cup(y + i, x) + "\x1b[" + std::to_string(cols) + "X"; // ECH: erase cells and pixels
	out += "\x1b" "8";
	write_tty(out);
}

} // namespace iptv
