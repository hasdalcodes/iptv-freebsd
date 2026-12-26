# Changelog

## 1.0.4 — 2026-12-26

### Fixed
- **iptv-tui:** mlterm is now also recognised over ssh, where the `MLTERM`
  variable is lost, so Arabic rows stay aligned there too. At start, `iptv-tui`
  asks the terminal its name (XTVERSION, `CSI > q`) and secondary device
  attributes. This probe now runs whatever the poster mode is.

## 1.0.3 — 2026-12-26

### Fixed
- **iptv-tui:** in mlterm, ل (lam) no longer shows a missing-glyph box. The
  mark that keeps lam + alef in two cells is now a variation selector, which
  mlterm never draws, instead of a combining grapheme joiner. It is added only
  when running in mlterm (detected from `MLTERM`); other terminals get the text
  unchanged.

## 1.0.2 — 2026-12-26

### Fixed
- **iptv-tui:** fixed shifted pane borders on rows with Arabic text in mlterm,
  where the 1.0.1 fix had no effect. The cause was mlterm merging each lam + alef
  (لا) into one ligature cell, which made the row a column shorter. Each such pair
  now carries an invisible combining grapheme joiner, so mlterm keeps both cells
  and still draws the letters joined.
- **iptv-tui:** removed the left-to-right marks added in 1.0.1. mlterm gives every
  zero-width character a cell of its own, so they shifted rows too. Zero-width
  and direction-control characters in server text are now removed for the same
  reason.

## 1.0.1 — 2026-12-26

### Fixed
- **iptv-tui:** fixed shifted pane borders on rows with Arabic or Hebrew text in
  terminals that reorder right-to-left text themselves, such as mlterm. Each such
  row now carries invisible left-to-right marks, so the terminal still reorders
  and joins the Arabic words but leaves the rest of the row in place.
  Direction-control characters in server text are now removed.
- **iptv-tui:** the preview no longer shows "No description." for a moment while
  a movie's details are loading.

## 1.0.0 — 2026-12-25

First release of the C++ version for FreeBSD. It replaces the Python/Tk
[iptv-downloader](https://github.com/hasdalcodes/iptv-downloader) 7.0.0 and
keeps its behaviour, now split into a service and a terminal client.

### Added
- **`iptvd`**, an rc.d service running as the `iptv` user. It makes every
  Xtream API call, fetches and caches posters, and runs the download queue.
  - Download folders for movies, series and live TV are set in `rc.conf`
    (`iptvd_movies_dir`, `iptvd_series_dir`, `iptvd_live_dir`).
  - The account and tunables live in `/usr/local/etc/iptvd/iptvd.conf` (UCL,
    mode 0600). `service iptvd reload` re-reads it.
  - Downloads that were queued or running when the service stopped
    **continue automatically** when it starts again.
  - Logs go to syslog.
- **`iptv-tui`**, an ncurses client with three panes (categories, items or
  episodes, poster and info), a download queue view, an info view and
  Midnight Commander-style keys.
  - Series open season by season: series → seasons → episodes. A series
    with one season goes straight to its episodes. F5 on seasons downloads
    whole seasons; F6 downloads the whole series.
  - Posters are drawn by built-in encoders: Kitty graphics or Sixel when
    the terminal supports them, coloured Unicode half-blocks otherwise. No
    graphics library is needed beyond the JPEG, PNG and WebP decoders.
  - A settings screen (F2) edits every `iptvd.conf` setting through the
    service. The password is write-only.
  - mpv can run detached or in the foreground. The stream URL is passed in
    a private temporary playlist, so the password doesn't appear in `ps`.
- Man pages: iptvd(8), iptvd.conf(5) and iptv-tui(1).
- `make package` builds a FreeBSD package. It installs the dependencies and
  creates the `iptv` user and group. Release builds target FreeBSD 15 amd64.
- Catch2 test suite. It runs the download engine against a local HTTP
  server that drops connections, ignores Range and returns 416, and it
  tests the queue and the socket server end to end.

### Kept from the Python version
- `.part` files, Range resume, clean restart when the server ignores Range,
  and 416 handling.
- Connections that end early are errors you can resume, never "Completed".
- Auto-resume on error: 3 attempts, after 5, 10 and 20 seconds.
- Duplicate detection, "Already on disk", pause, resume, restart, remove,
  and delete from disk.
- If a category request times out, the full catalog is fetched once and
  filtered locally.
- File naming. Episodes are saved as `<Series>/<Series - [SxxEyy] Title>.<ext>`.

### Changed
- File names are cut to 180 bytes, and names made only of dots are
  rejected. Stream ids and container extensions from the server are
  validated before they are used in paths or URLs.
- Arabic text is no longer reshaped. It is passed to the terminal as it is.
