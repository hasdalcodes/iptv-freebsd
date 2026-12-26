# IPTV Downloader for FreeBSD (C++)

This tool browses an **Xtream Codes** IPTV account (movies, series and live TV) and downloads from it. It has two parts:

- **`iptvd`**: a FreeBSD service. It runs in the background as its own `iptv` user and does every download. Downloads **resume** where they stopped instead of starting over, even after a reboot.
- **`iptv-tui`**: a terminal interface in the style of Midnight Commander. It browses the catalog, shows **posters** in the terminal, plays streams in [mpv](https://mpv.io/) and controls the download queue.

This is the C++ rewrite of the Python/Tk [iptv-downloader](https://github.com/hasdalcodes/iptv-downloader) 7.0.0.

```
 iptv-tui   1 Movies  2 Series  3 Live TV            me · Active · expires 2027-06-01 │ Downloads: 1 active, 2 queued
┌ Movies categories ─┐┌ Action (412) ─────────────────────┐┌ Preview ──────────────────────┐
│ Action             ││ The Matrix                        ││        ▄▄▄▄▄▄▄▄▄▄▄▄           │
│ Comedy             ││*Heat                              ││        █ poster  █            │
│ Drama              ││*Alien                             ││        ▀▀▀▀▀▀▀▀▀▀▀▀           │
│ ...                ││ ...                               ││ The Matrix                    │
└────────────────────┘└───────────────────────────────────┘│ 1999 · ★ 8.7 · 02:16:00       │
 2 marked. F5 downloads them.                                └───────────────────────────────┘
1Help  2Setup  3Info  4Play  5Downld  6AllEps  7Search  8  9Queue  10Quit
```

## Features

- **Browse** movies, series and live TV by category, with a search filter.
- **Posters and details** of the selected title: poster, year, rating, genre, duration and plot. Movies load their full details in the background.
- **Posters in the terminal**, drawn by built-in encoders (no extra libraries):
  - Real images in terminals that support the **Kitty** graphics protocol or **Sixel**.
  - Coloured Unicode block art everywhere else, including inside tmux and over SSH.
- **Series open season by season**: a series shows its seasons, a season shows its episodes. A series with a single season goes straight to its episodes.
- **Download** a single title, a multi-selection, whole seasons, or every episode of a series. Episodes are saved in a folder named after the series.
- **Resumable downloads:**
  - Data is written to `<name>.part` and renamed only when every byte has arrived.
  - Pausing keeps the partial data. Resuming asks the server for the rest with HTTP Range requests.
  - A connection that ends early is reported as a resumable error, never as "Completed".
  - **When the service restarts or the machine reboots, unfinished downloads continue on their own.**
  - Optional auto-resume on error: 3 attempts, after 5, 10 and 20 seconds.
- **Concurrency limit** of 1–10 simultaneous downloads, in first-in, first-out order.
- **Play** in mpv, either detached or in the terminal.
- **Settings screen** (F2) that edits the service's settings, including the account.

## Requirements

- FreeBSD 14 or later, with base `clang++` and `make`.
- Packages:

  ```sh
  pkg install curl libucl jpeg-turbo png webp catch2
  pkg install mpv          # optional, for playback
  ```

  `catch2` is only needed for `make test`.

## Install the prebuilt package (FreeBSD 15, amd64)

Each [release](https://github.com/hasdalcodes/iptv-freebsd/releases) has a package for FreeBSD 15.x on amd64. Download it, check it and install it as root. `pkg` pulls in the dependencies, and the package creates the `iptv` user and group:

```sh
fetch https://github.com/hasdalcodes/iptv-freebsd/releases/download/v1.0.4/iptv-freebsd-1.0.4.pkg
fetch https://github.com/hasdalcodes/iptv-freebsd/releases/download/v1.0.4/iptv-freebsd-1.0.4.pkg.sha256
sha256 -c "$(cut -d' ' -f1 iptv-freebsd-1.0.4.pkg.sha256)" iptv-freebsd-1.0.4.pkg
pkg install ./iptv-freebsd-1.0.4.pkg
pkg install mpv          # optional, for playback
```

Then follow the [rc.conf](#rcconf) steps below: add yourself to the `iptv` group (`pw groupmod iptv -m yourname`), set the folders and start the service. `make package` builds the same package from source for the release you are running.

## Build from source

```sh
make
make test               # optional
make install            # as root; PREFIX=/usr/local by default
```

`make install` installs:
- `iptvd` to `/usr/local/sbin`
- `iptv-tui` to `/usr/local/bin`
- the man pages
- `/usr/local/etc/rc.d/iptvd`
- `/usr/local/etc/iptvd.conf.sample`

Then, as root, create the service user and the group that may control it:

```sh
pw groupadd iptv
pw useradd iptv -g iptv -d /nonexistent -s /usr/sbin/nologin -c "IPTV download service"
pw groupmod iptv -m yourname        # log in again afterwards
```

Choose where downloads go and start the service:

```sh
sysrc iptvd_enable=YES
sysrc iptvd_movies_dir=/data/iptv/movies
sysrc iptvd_series_dir=/data/iptv/series
sysrc iptvd_live_dir=/data/iptv/live
service iptvd start
```

Finally, run `iptv-tui` as your normal user and press **F2** to enter the server, username and password.

## Configuration

### rc.conf

| Variable | Default | Meaning |
|---|---|---|
| `iptvd_enable` | `NO` | Start at boot |
| `iptvd_movies_dir` | `/var/iptv/movies` | Movies |
| `iptvd_series_dir` | `/var/iptv/series` | Series. Each series gets a sub-folder. |
| `iptvd_live_dir` | `/var/iptv/live` | Live TV recordings |
| `iptvd_user` / `iptvd_group` | `iptv` | User the service runs as, and the group that may connect |
| `iptvd_config` | `/usr/local/etc/iptvd/iptvd.conf` | Settings file |
| `iptvd_args` | — | Extra `iptvd` options |

If a folder doesn't exist, the service creates it, owned by `iptv`. It never changes an existing folder, so an existing folder must already be writable by `iptv`. For example:

```sh
chown iptv /data/iptv/movies
```

Downloaded files are created with mode `0644` and folders with mode `0755`, so every user can read and play them. To delete files, use **F8** in the queue view, which deletes them through the service.

### iptvd.conf

The file is `/usr/local/etc/iptvd/iptvd.conf`. It uses UCL format and is owned by `iptv` with mode `0600`. The easiest way to edit it is the **F2** screen in `iptv-tui`. You can also edit it by hand and then run `service iptvd reload`. See `etc/iptvd.conf.sample` and iptvd.conf(5).

| Key | Default | Meaning |
|---|---|---|
| `server` | — | `http://host:port` |
| `username`, `password` | — | The account |
| `max_parallel` | `2` | Simultaneous downloads, 1–10 |
| `auto_retry` | `true` | Retry failed downloads 3 times |
| `poster_cache_mb` | `200` | Size of the poster cache |

### iptv-tui settings

These are kept in `~/.config/iptv-tui/iptv-tui.conf` and can also be edited with F2:

- `mpv_mode`:
  - `detached` (the default): mpv opens its own window and you keep browsing.
  - `foreground`: the terminal is handed to mpv until it exits. This suits SSH, together with `mpv_args = "--vo=tct"`.
- `mpv_args`: extra mpv options.
- `poster_mode`: `auto`, `kitty`, `sixel`, `symbols` or `off`.
- `socket`: another control socket.

## Keys

| Key | Browsing | Download queue (F9) |
|---|---|---|
| `1` `2` `3` | Movies / Series / Live TV | |
| Tab, ←/→ | Switch pane | |
| Enter | Open a category, series or season. On a title: show its info. | |
| Backspace | Go back: episodes → seasons → series list | |
| Insert, Ctrl-T | Mark (multi-select) | Mark |
| F3 | Info: large poster and the whole plot | |
| F4 | Play in mpv | |
| F5 | Download the marked items or seasons, or the current one | |
| F6, Shift-F5 | Download every episode of the series | |
| F7, `/` | Search. Esc clears it. | |
| Ctrl-R | Reload the list | |
| `p` / `r` | | Pause (keeps the data) / Resume |
| `R` | | Restart from scratch |
| `x`, Delete | | Remove from the list (files are kept) |
| F8 | | Delete from the list **and** the disk |
| F2 / F1 / F10 | Settings / Help / Quit | Settings / Help / Quit |

## Posters in the terminal

ncurses can only draw text, so `iptv-tui` draws posters itself. It has its own encoders for the Kitty graphics protocol (PNG), Sixel (a 256-colour palette chosen per poster) and Unicode half-blocks (24-bit colour when the terminal advertises it, otherwise the 256-colour palette). At start it asks the terminal what it supports:

| Terminal | What you get |
|---|---|
| kitty, WezTerm, Konsole | Real images (Kitty graphics protocol) |
| foot, mlterm, WezTerm, `xterm -ti vt340` | Real images (Sixel) |
| Plain xterm, tmux, SSH, most others | Coloured block-character art |

A plain `xterm` only shows Sixel images when started as `xterm -ti vt340`, or with `XTerm*decTerminalID: vt340` in `~/.Xresources`. If detection guesses wrong, choose the mode with `iptv-tui -p sixel` or in F2.

Arabic text is passed to the terminal as it is. mlterm is the one exception: it joins لا (lam + alef) into a single cell, which would shift the rest of the row. When `iptv-tui` sees mlterm (from its reply to the start-up query, or from `MLTERM`), it adds an invisible variation selector after each such lam to keep the two cells. Inside tmux, tmux answers the query instead, so this is not detected there.

## Files

| What | Where |
|---|---|
| Account and settings (contains the **password**) | `/usr/local/etc/iptvd/iptvd.conf`, mode 0600, owned by `iptv` |
| Control socket | `/var/run/iptvd/iptvd.sock`, mode 0660, group `iptv` |
| Download queue | `/var/db/iptvd/queue.json` |
| Poster cache | `/var/cache/iptvd/posters/` |
| Logs | syslog, facility `daemon` (`/var/log/messages`) |
| iptv-tui settings | `~/.config/iptv-tui/iptv-tui.conf` |

## Security notes

- The password is stored in plain text in `iptvd.conf`. Only the `iptv` user can read that file.
- Members of the `iptv` group can control the service and change its settings, but they can never read the password back.
- Playing a stream requires the stream URL, and that URL contains the password. Only add trusted users to the `iptv` group.
- `iptv-tui` passes the stream URL to mpv in a temporary playlist that only you can read, instead of on the command line. This way it doesn't show up in `ps`.
- The queue stores stream ids, not URLs. A changed password still works when a download resumes.

## Troubleshooting

- **"Cannot reach iptvd … Permission denied"**: your user isn't in the `iptv` group yet. Run `pw groupmod iptv -m yourname` and log in again.
- **"Cannot reach iptvd … No such file"**: the service isn't running. Check `service iptvd status` and `/var/log/messages`.
- **"No folder configured for movies"**: set `iptvd_movies_dir` (and the series and live folders) with `sysrc`, then restart the service.
- **"… is not writable by this user"** in the log: run `chown iptv` on that folder.
- **Posters look like coloured blocks**: your terminal doesn't support Kitty graphics or Sixel. See [Posters in the terminal](#posters-in-the-terminal).
- **A download keeps restarting from 0%**: the server doesn't support HTTP Range requests, so resuming isn't possible with that provider.
- **A category takes a long time**: some servers are slow to filter by category. After a timeout, the service downloads the full catalog once and filters it locally.

## Development

Every push to `main` and every pull request is built and tested in a FreeBSD 15.1 VM by GitHub Actions (`.github/workflows/freebsd.yml`). The resulting package is kept as a workflow artifact. Pushing a `v*` tag also attaches the package and its checksum to that release.

```sh
make            # builds iptvd and iptv-tui (WARNS=6, -Werror)
make test       # Catch2 suite
```

| Path | What it does |
|---|---|
| `lib/` | Shared code: libucl JSON wrapper, IPC framing, file and text helpers, poster/info extraction |
| `iptvd/` | Service: config, libcurl HTTP, Xtream client, resumable downloader, queue, poster cache, socket server |
| `iptv-tui/` | Client: ncurses UI, async socket channels, image decoding, Kitty/Sixel/block poster encoders, mpv launcher |
| `tests/` | Downloader against a misbehaving local HTTP server, queue and server end to end, parsing |
| `rc.d/`, `etc/`, `man/` | rc.d script, sample configuration, man pages |

The service and the client exchange length-prefixed JSON messages over the Unix socket. See `lib/proto.h`.

## Legal

This is a client for the Xtream Codes API. It doesn't provide any content, channels or accounts. Use it only with services you're subscribed to and allowed to download from, and respect your provider's terms and local copyright law.

## License

[MIT](LICENSE) © 2026 hasdalcodes
