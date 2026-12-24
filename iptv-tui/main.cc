// iptv-tui: terminal client for iptvd.
#include <ncurses.h>

#include <clocale>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unistd.h>

#include "poster.h"
#include "tuiconf.h"
#include "ui.h"
#include "version.h"

using namespace iptv;

static void
usage()
{
	fprintf(stderr, "usage: iptv-tui [-S socket] [-c config] [-p auto|kitty|sixel|symbols|off]\n"
			"       iptv-tui -V\n");
	exit(2);
}

static void
init_colors()
{
	if (!has_colors())
		return;
	start_color();
	use_default_colors();
	init_pair(1, COLOR_BLACK, COLOR_CYAN);  // bars
	init_pair(2, COLOR_BLACK, COLOR_CYAN);  // cursor
	init_pair(3, COLOR_YELLOW, -1);         // marked
	init_pair(4, COLOR_RED, -1);            // error
	init_pair(5, COLOR_GREEN, -1);          // ok
	init_pair(6, COLOR_CYAN, -1);           // focused border
	init_pair(7, COLOR_BLACK, COLOR_CYAN);  // key labels
	init_pair(8, COLOR_CYAN, -1);           // accent
}

int
main(int argc, char **argv)
{
	std::string cfg_path = TuiConfig::default_path();
	std::string socket_override, poster_override;
	int ch;
	while ((ch = getopt(argc, argv, "S:c:p:Vh")) != -1) {
		switch (ch) {
		case 'S':
			socket_override = optarg;
			break;
		case 'c':
			cfg_path = optarg;
			break;
		case 'p':
			poster_override = optarg;
			break;
		case 'V':
			printf("iptv-tui %s\n", IPTV_VERSION);
			return 0;
		default:
			usage();
		}
	}
	if (optind != argc)
		usage();
	if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
		fprintf(stderr, "iptv-tui: needs a terminal\n");
		return 1;
	}
	setlocale(LC_ALL, "");

	TuiConfig cfg;
	std::string err;
	if (!cfg.load(cfg_path, &err)) {
		fprintf(stderr, "iptv-tui: %s\n", err.c_str());
		return 1;
	}
	if (!socket_override.empty())
		cfg.socket = socket_override;
	std::string mode = poster_override.empty() ? cfg.poster_mode : poster_override;

	signal(SIGPIPE, SIG_IGN);
	// Probes the terminal for Kitty/Sixel support, so it runs before curses.
	PosterRenderer renderer(mode);

	set_escdelay(25);
	initscr();
	raw();
	noecho();
	nonl();
	keypad(stdscr, TRUE);
	intrflush(stdscr, FALSE);
	// Posters are drawn outside curses' knowledge, so curses must not move
	// screen lines (see App::reserve_poster_cells for its scroll optimiser).
	idlok(stdscr, FALSE);
	scrollok(stdscr, FALSE);
	timeout(100);
	curs_set(0);
	init_colors();
	renderer.update_cell_size();

	int rc;
	{
		App app(cfg, cfg_path, renderer);
		rc = app.run();
	}
	endwin();
	return rc;
}
