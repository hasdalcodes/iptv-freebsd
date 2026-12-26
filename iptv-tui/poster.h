// Draws posters next to the ncurses screen with built-in encoders: Kitty or Sixel
// graphics when the terminal supports them, coloured Unicode blocks otherwise.
//
// ncurses can't draw images, so the poster is written straight to the
// terminal after each screen update, into a region ncurses keeps blank.
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "image.h"

namespace iptv {

enum class PosterMode { Off, Symbols, Sixel, Kitty };

const char *poster_mode_name(PosterMode m);

struct RenderedPoster {
	int cols = 0, rows = 0;
	std::vector<std::string> lines; // Symbols mode: one escape-coded line per row
	std::string blob;               // Sixel/Kitty: one sequence placed at the top-left cell
	bool empty() const { return cols == 0 || rows == 0; }
};

class PosterRenderer {
public:
	// preference: auto | kitty | sixel | symbols | off
	explicit PosterRenderer(const std::string &preference);
	~PosterRenderer();
	PosterRenderer(const PosterRenderer &) = delete;
	PosterRenderer &operator=(const PosterRenderer &) = delete;

	PosterMode mode() const { return mode_; }
	// The terminal said it is mlterm (XTVERSION or DA2 reply), which also works
	// over ssh, where the MLTERM variable is usually lost.
	bool is_mlterm() const;
	// Re-reads the cell size in pixels (call after a resize).
	void update_cell_size();
	// Fits the image into at most max_cols x max_rows cells, keeping its aspect.
	RenderedPoster render(const Image &img, int max_cols, int max_rows) const;

	// Raw terminal output; screen coordinates are 0-based.
	void draw(const RenderedPoster &p, int y, int x) const;
	void clear(int y, int x, int cols, int rows) const;

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
	PosterMode mode_ = PosterMode::Symbols;
	int cell_w_ = 10, cell_h_ = 20;
};

} // namespace iptv
