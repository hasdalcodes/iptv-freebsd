#include "poster.h"

#include <sys/ioctl.h>
#include <sys/select.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <png.h>
#include <termios.h>
#include <unistd.h>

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

// --- terminal probe ----------------------------------------------------------------

struct Probe {
	bool kitty = false;
	bool sixel = false;
	bool mlterm = false;
	int cell_w = 0, cell_h = 0;
};

// Asks the terminal what it supports: a Kitty graphics query, the cell size
// (CSI 16 t), its name and version (XTVERSION, CSI > q), the secondary device
// attributes (DA2) and the primary ones (DA1, whose "4" means Sixel).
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
			 "\x1b[>q"
			 "\x1b[>c"
			 "\x1b[c";
	if (write(fd, q, sizeof(q) - 1) < 0) {
		tcsetattr(fd, TCSANOW, &saved);
		close(fd);
		return p;
	}
	std::string buf;
	auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(600);
	for (;;) {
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
	// mlterm names itself in its XTVERSION reply ("\eP>|mlterm(3.9.6)\e\\"); older
	// versions without XTVERSION still give their fixed DA2 reply.
	p.mlterm = buf.find("\x1bP>|mlterm") != std::string::npos || buf.find("\x1b[>24;279;0c") != std::string::npos;
	size_t da = buf.find("\x1b[?");
	if (da != std::string::npos) {
		size_t end = buf.find('c', da);
		std::string params = buf.substr(da + 3, end == std::string::npos ? std::string::npos : end - da - 3);
		size_t start = 0;
		while (start <= params.size()) {
			size_t semi = params.find(';', start);
			if (params.substr(start, semi == std::string::npos ? std::string::npos : semi - start) == "4")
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

// Terminals that take 24-bit colour escapes. Others get the 256-colour palette.
bool
truecolor_terminal()
{
	auto env = [](const char *n) {
		const char *v = getenv(n);
		return std::string(v ? v : "");
	};
	std::string ct = env("COLORTERM"), term = env("TERM"), prog = env("TERM_PROGRAM");
	if (ct == "truecolor" || ct == "24bit")
		return true;
	for (const char *t : { "direct", "kitty", "foot", "alacritty", "wezterm", "ghostty" })
		if (term.find(t) != std::string::npos)
			return true;
	if (prog == "WezTerm" || prog == "iTerm.app" || prog == "ghostty")
		return true;
	return !env("KONSOLE_VERSION").empty() || !env("KITTY_WINDOW_ID").empty() ||
	    atoi(env("VTE_VERSION").c_str()) >= 3600;
}

// --- pixels ------------------------------------------------------------------------

struct Rgb {
	uint8_t r, g, b;
};

// Box-filter resize to w x h, alpha composited onto black.
std::vector<Rgb>
resize(const Image &img, int w, int h)
{
	std::vector<Rgb> out(static_cast<size_t>(w) * static_cast<size_t>(h));
	for (int y = 0; y < h; y++) {
		int sy0 = static_cast<int>(static_cast<int64_t>(y) * img.height / h);
		int sy1 = std::max(sy0 + 1, static_cast<int>(static_cast<int64_t>(y + 1) * img.height / h));
		for (int x = 0; x < w; x++) {
			int sx0 = static_cast<int>(static_cast<int64_t>(x) * img.width / w);
			int sx1 = std::max(sx0 + 1, static_cast<int>(static_cast<int64_t>(x + 1) * img.width / w));
			uint32_t r = 0, g = 0, b = 0, n = 0;
			for (int sy = sy0; sy < sy1 && sy < img.height; sy++) {
				const uint8_t *p = img.rgba.data() +
				    (static_cast<size_t>(sy) * static_cast<size_t>(img.width) + static_cast<size_t>(sx0)) * 4;
				for (int sx = sx0; sx < sx1 && sx < img.width; sx++, p += 4) {
					r += static_cast<uint32_t>(p[0] * p[3] / 255);
					g += static_cast<uint32_t>(p[1] * p[3] / 255);
					b += static_cast<uint32_t>(p[2] * p[3] / 255);
					n++;
				}
			}
			if (n == 0)
				n = 1;
			out[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)] = {
				static_cast<uint8_t>(r / n), static_cast<uint8_t>(g / n), static_cast<uint8_t>(b / n)
			};
		}
	}
	return out;
}

// Nearest entry of xterm's 256-colour palette (6x6x6 cube or 24 greys).
int
xterm256(const Rgb &c)
{
	auto cube = [](int v) { return v < 48 ? 0 : v < 115 ? 1 : (v - 35) / 40; };
	static const int levels[6] = { 0, 95, 135, 175, 215, 255 };
	int ri = cube(c.r), gi = cube(c.g), bi = cube(c.b);
	int cr = levels[ri], cg = levels[gi], cb = levels[bi];
	int avg = (c.r + c.g + c.b) / 3;
	int grey = avg > 238 ? 23 : std::max(0, (avg - 3) / 10);
	int gv = 8 + grey * 10;
	auto dist = [&](int r, int g, int b) {
		return (c.r - r) * (c.r - r) + (c.g - g) * (c.g - g) + (c.b - b) * (c.b - b);
	};
	return dist(gv, gv, gv) < dist(cr, cg, cb) ? 232 + grey : 16 + 36 * ri + 6 * gi + bi;
}

// --- symbols: one cell = two vertical pixels drawn with U+2580 ------------------------

std::vector<std::string>
encode_blocks(const Image &img, int cols, int rows, bool truecolor)
{
	std::vector<Rgb> px = resize(img, cols, rows * 2);
	std::vector<std::string> lines;
	lines.reserve(static_cast<size_t>(rows));
	char buf[64];
	auto at = [&](int y, int x) -> const Rgb & {
		return px[static_cast<size_t>(y) * static_cast<size_t>(cols) + static_cast<size_t>(x)];
	};
	for (int r = 0; r < rows; r++) {
		std::string line, last;
		for (int c = 0; c < cols; c++) {
			const Rgb &top = at(2 * r, c);
			const Rgb &bot = at(2 * r + 1, c);
			if (truecolor)
				snprintf(buf, sizeof(buf), "\x1b[38;2;%d;%d;%d;48;2;%d;%d;%dm", top.r, top.g, top.b, bot.r,
				    bot.g, bot.b);
			else
				snprintf(buf, sizeof(buf), "\x1b[38;5;%d;48;5;%dm", xterm256(top), xterm256(bot));
			if (last != buf) {
				line += buf;
				last = buf;
			}
			line += "\xe2\x96\x80"; // U+2580 upper half block
		}
		lines.push_back(std::move(line));
	}
	return lines;
}

// --- sixel ---------------------------------------------------------------------------

// Median-cut palette over a 15-bit colour histogram.
struct Box {
	std::vector<int> bins; // 15-bit colour indices
	int64_t weight = 0;
};

int
chan(int bin, int c)
{
	return (bin >> (10 - 5 * c)) & 31;
}

std::vector<Rgb>
median_cut(const std::vector<uint32_t> &hist, size_t max_colors)
{
	std::vector<Box> boxes(1);
	for (int i = 0; i < 32768; i++)
		if (hist[static_cast<size_t>(i)]) {
			boxes[0].bins.push_back(i);
			boxes[0].weight += hist[static_cast<size_t>(i)];
		}
	if (boxes[0].bins.empty())
		return { { 0, 0, 0 } };
	while (boxes.size() < max_colors) {
		// Split the heaviest box that still has more than one colour.
		int best = -1;
		for (size_t i = 0; i < boxes.size(); i++)
			if (boxes[i].bins.size() > 1 &&
			    (best < 0 || boxes[i].weight > boxes[static_cast<size_t>(best)].weight))
				best = static_cast<int>(i);
		if (best < 0)
			break;
		Box &b = boxes[static_cast<size_t>(best)];
		int lo[3] = { 31, 31, 31 }, hi[3] = { 0, 0, 0 };
		for (int bin : b.bins)
			for (int c = 0; c < 3; c++) {
				lo[c] = std::min(lo[c], chan(bin, c));
				hi[c] = std::max(hi[c], chan(bin, c));
			}
		int axis = 0;
		for (int c = 1; c < 3; c++)
			if (hi[c] - lo[c] > hi[axis] - lo[axis])
				axis = c;
		std::sort(b.bins.begin(), b.bins.end(), [&](int x, int y) { return chan(x, axis) < chan(y, axis); });
		int64_t half = b.weight / 2, acc = 0;
		size_t cut = 0;
		while (cut < b.bins.size() - 1 && acc + hist[static_cast<size_t>(b.bins[cut])] <= half)
			acc += hist[static_cast<size_t>(b.bins[cut++])];
		if (cut == 0)
			cut = 1;
		Box nb;
		nb.bins.assign(b.bins.begin() + static_cast<std::ptrdiff_t>(cut), b.bins.end());
		b.bins.resize(cut);
		b.weight = 0;
		for (int bin : b.bins)
			b.weight += hist[static_cast<size_t>(bin)];
		for (int bin : nb.bins)
			nb.weight += hist[static_cast<size_t>(bin)];
		boxes.push_back(std::move(nb));
	}
	std::vector<Rgb> pal;
	for (const Box &b : boxes) {
		double r = 0, g = 0, bl = 0, w = 0;
		for (int bin : b.bins) {
			double n = hist[static_cast<size_t>(bin)];
			r += n * (chan(bin, 0) * 255.0 / 31);
			g += n * (chan(bin, 1) * 255.0 / 31);
			bl += n * (chan(bin, 2) * 255.0 / 31);
			w += n;
		}
		pal.push_back({ static_cast<uint8_t>(r / w + 0.5), static_cast<uint8_t>(g / w + 0.5),
		    static_cast<uint8_t>(bl / w + 0.5) });
	}
	return pal;
}

std::string
encode_sixel(const Image &img, int w, int h)
{
	std::vector<Rgb> px = resize(img, w, h);
	auto bin_of = [](const Rgb &c) { return ((c.r >> 3) << 10) | ((c.g >> 3) << 5) | (c.b >> 3); };
	std::vector<uint32_t> hist(32768, 0);
	for (const Rgb &c : px)
		hist[static_cast<size_t>(bin_of(c))]++;
	std::vector<Rgb> pal = median_cut(hist, 256);

	// Map every used histogram bin to its nearest palette entry.
	std::vector<int16_t> lut(32768, -1);
	std::vector<uint8_t> idx(px.size());
	for (size_t i = 0; i < px.size(); i++) {
		size_t bin = static_cast<size_t>(bin_of(px[i]));
		if (lut[bin] < 0) {
			int best = 0, bd = INT_MAX;
			for (size_t p = 0; p < pal.size(); p++) {
				int dr = px[i].r - pal[p].r, dg = px[i].g - pal[p].g, db = px[i].b - pal[p].b;
				int d = dr * dr + dg * dg + db * db;
				if (d < bd) {
					bd = d;
					best = static_cast<int>(p);
				}
			}
			lut[bin] = static_cast<int16_t>(best);
		}
		idx[i] = static_cast<uint8_t>(lut[bin]);
	}

	std::string out = "\x1bPq\"1;1;" + std::to_string(w) + ";" + std::to_string(h);
	char buf[48];
	for (size_t p = 0; p < pal.size(); p++) {
		snprintf(buf, sizeof(buf), "#%zu;2;%d;%d;%d", p, pal[p].r * 100 / 255, pal[p].g * 100 / 255,
		    pal[p].b * 100 / 255);
		out += buf;
	}
	const size_t W = static_cast<size_t>(w);
	std::vector<uint8_t> bits(W);
	for (int band = 0; band < h; band += 6) {
		int bh = std::min(6, h - band);
		std::array<bool, 256> used{};
		for (int y = band; y < band + bh; y++)
			for (size_t x = 0; x < W; x++)
				used[idx[static_cast<size_t>(y) * W + x]] = true;
		bool first = true;
		for (size_t p = 0; p < pal.size(); p++) {
			if (!used[p])
				continue;
			std::fill(bits.begin(), bits.end(), 0);
			for (int y = 0; y < bh; y++)
				for (size_t x = 0; x < W; x++)
					if (idx[static_cast<size_t>(band + y) * W + x] == p)
						bits[x] = static_cast<uint8_t>(bits[x] | (1 << y));
			if (!first)
				out += '$'; // back to the start of the band for the next colour
			first = false;
			out += "#" + std::to_string(p);
			for (size_t x = 0; x < W;) {
				size_t run = 1;
				while (x + run < W && bits[x + run] == bits[x])
					run++;
				char c = static_cast<char>(63 + bits[x]);
				if (run > 3)
					out += "!" + std::to_string(run) + c;
				else
					out.append(run, c);
				x += run;
			}
		}
		out += '-'; // next band
	}
	out += "\x1b\\";
	return out;
}

// --- kitty -----------------------------------------------------------------------------

std::string
base64(const std::string &in)
{
	static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string out;
	out.reserve((in.size() + 2) / 3 * 4);
	for (size_t i = 0; i < in.size(); i += 3) {
		uint32_t v = static_cast<uint32_t>(static_cast<uint8_t>(in[i])) << 16;
		if (i + 1 < in.size())
			v |= static_cast<uint32_t>(static_cast<uint8_t>(in[i + 1])) << 8;
		if (i + 2 < in.size())
			v |= static_cast<uint8_t>(in[i + 2]);
		out += tbl[(v >> 18) & 63];
		out += tbl[(v >> 12) & 63];
		out += i + 1 < in.size() ? tbl[(v >> 6) & 63] : '=';
		out += i + 2 < in.size() ? tbl[v & 63] : '=';
	}
	return out;
}

std::string
encode_kitty(const Image &img, int w, int h, int cols, int rows)
{
	std::vector<Rgb> px = resize(img, w, h);
	png_image pi;
	memset(&pi, 0, sizeof(pi));
	pi.version = PNG_IMAGE_VERSION;
	pi.width = static_cast<png_uint_32>(w);
	pi.height = static_cast<png_uint_32>(h);
	pi.format = PNG_FORMAT_RGB;
	png_alloc_size_t len = 0;
	if (!png_image_write_to_memory(&pi, nullptr, &len, 0, px.data(), 0, nullptr))
		return "";
	std::string png(len, '\0');
	if (!png_image_write_to_memory(&pi, png.data(), &len, 0, px.data(), 0, nullptr))
		return "";
	png.resize(len);
	std::string b64 = base64(png);
	// q=2: no replies (they would arrive as keyboard input); C=1: keep the cursor.
	std::string out;
	const size_t chunk = 4096;
	for (size_t off = 0; off < b64.size(); off += chunk) {
		bool last = off + chunk >= b64.size();
		out += "\x1b_G";
		if (off == 0)
			out += "a=T,f=100,q=2,C=1,c=" + std::to_string(cols) + ",r=" + std::to_string(rows) + ",";
		out += std::string("m=") + (last ? "0" : "1") + ";" + b64.substr(off, chunk) + "\x1b\\";
	}
	return out;
}

} // namespace

// --- PosterRenderer ----------------------------------------------------------------------

struct PosterRenderer::Impl {
	int probed_cell_w = 0, probed_cell_h = 0;
	bool truecolor = false;
	bool mlterm = false;
};

PosterRenderer::PosterRenderer(const std::string &pref) : impl_(std::make_unique<Impl>())
{
	impl_->truecolor = truecolor_terminal();
	// Always probe: besides the graphics support, the cell size and the terminal's
	// name are needed whatever the poster mode is.
	Probe p = probe_terminal();
	impl_->probed_cell_w = p.cell_w;
	impl_->probed_cell_h = p.cell_h;
	impl_->mlterm = p.mlterm;
	if (pref == "off") {
		mode_ = PosterMode::Off;
	} else if (pref == "kitty") {
		mode_ = PosterMode::Kitty;
	} else if (pref == "sixel") {
		mode_ = PosterMode::Sixel;
	} else if (pref == "symbols") {
		mode_ = PosterMode::Symbols;
	} else {
		if (p.kitty && getenv("TMUX") == nullptr)
			mode_ = PosterMode::Kitty;
		else if (p.sixel)
			mode_ = PosterMode::Sixel;
		else
			mode_ = PosterMode::Symbols;
	}
	update_cell_size();
}

PosterRenderer::~PosterRenderer() = default;

bool
PosterRenderer::is_mlterm() const
{
	return impl_->mlterm;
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
	// Largest size that fits in max_cols x max_rows cells and keeps the aspect.
	double scale = std::min(static_cast<double>(max_cols) * cell_w_ / img.width,
	    static_cast<double>(max_rows) * cell_h_ / img.height);
	int pw = std::max(1, static_cast<int>(img.width * scale));
	int ph = std::max(1, static_cast<int>(img.height * scale));
	int cols = std::clamp(pw / cell_w_, 1, max_cols);
	int rows = std::clamp(ph / cell_h_, 1, max_rows);
	out.cols = cols;
	out.rows = rows;
	switch (mode_) {
	case PosterMode::Symbols:
		out.lines = encode_blocks(img, cols, rows, impl_->truecolor);
		break;
	case PosterMode::Sixel:
		// Exactly its cells' size: never taller, or the terminal could scroll.
		out.blob = encode_sixel(img, cols * cell_w_, rows * cell_h_);
		break;
	case PosterMode::Kitty:
		out.blob = encode_kitty(img, cols * cell_w_, rows * cell_h_, cols, rows);
		break;
	case PosterMode::Off:
		break;
	}
	if (out.lines.empty() && out.blob.empty())
		return RenderedPoster();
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
		out += "\x1b_Ga=d,d=A,q=2\x1b\\"; // delete every placement and free the data
	out += "\x1b[0m";
	for (int i = 0; i < rows; i++)
		out += cup(y + i, x) + "\x1b[" + std::to_string(cols) + "X"; // ECH: erase cells and pixels
	out += "\x1b" "8";
	write_tty(out);
}

} // namespace iptv
