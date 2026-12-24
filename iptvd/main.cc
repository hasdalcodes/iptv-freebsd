// iptvd: Xtream Codes download service. Started by rc.d through daemon(8) as
// the "iptv" user; stays in the foreground itself.
#include <sys/stat.h>

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <locale.h>
#include <pthread.h>
#include <string>
#include <syslog.h>
#include <thread>
#include <unistd.h>

#include "config.h"
#include "fsutil.h"
#include "http.h"
#include "posters.h"
#include "queue.h"
#include "server.h"
#include "version.h"
#include "xtream.h"

using namespace iptv;

static void
usage()
{
	fprintf(stderr,
	    "usage: iptvd [-f] [-c config] [-S socket] [-D state_dir] [-C cache_dir]\n"
	    "             [-m movies_dir] [-s series_dir] [-l live_dir]\n"
	    "       iptvd -V\n");
	exit(2);
}

static void
check_dir(const char *what, const std::string &dir)
{
	if (dir.empty()) {
		syslog(LOG_WARNING, "no %s folder set (iptvd_%s_dir in rc.conf); those downloads will be refused", what,
		    what);
		return;
	}
	std::string err;
	if (!make_dirs(dir, 0755, &err)) {
		syslog(LOG_ERR, "%s folder: %s", what, err.c_str());
		return;
	}
	if (access(dir.c_str(), W_OK | X_OK) != 0)
		syslog(LOG_ERR, "%s folder %s is not writable by this user: %s", what, dir.c_str(), strerror(errno));
}

int
main(int argc, char **argv)
{
	Paths paths;
	bool foreground = false;
	int ch;
	while ((ch = getopt(argc, argv, "fc:S:D:C:m:s:l:Vh")) != -1) {
		switch (ch) {
		case 'f':
			foreground = true;
			break;
		case 'c':
			paths.config = optarg;
			break;
		case 'S':
			paths.socket = optarg;
			break;
		case 'D':
			paths.state_dir = optarg;
			break;
		case 'C':
			paths.cache_dir = optarg;
			break;
		case 'm':
			paths.movies_dir = optarg;
			break;
		case 's':
			paths.series_dir = optarg;
			break;
		case 'l':
			paths.live_dir = optarg;
			break;
		case 'V':
			printf("iptvd %s\n", IPTV_VERSION);
			return 0;
		default:
			usage();
		}
	}
	if (optind != argc)
		usage();

	setlocale(LC_CTYPE, "C.UTF-8");
	umask(022); // downloads: files 0644, folders 0755
	openlog("iptvd", LOG_PID | (foreground ? LOG_PERROR : 0), LOG_DAEMON);

	// Signals are handled by sigwait() in this thread; every other thread
	// inherits the blocked mask.
	sigset_t sigs;
	sigemptyset(&sigs);
	sigaddset(&sigs, SIGTERM);
	sigaddset(&sigs, SIGINT);
	sigaddset(&sigs, SIGHUP);
	pthread_sigmask(SIG_BLOCK, &sigs, nullptr);
	signal(SIGPIPE, SIG_IGN);

	Config cfg;
	std::string err;
	if (!load_config(paths.config, cfg, &err) || !cfg.validate(&err)) {
		syslog(LOG_ERR, "%s", err.c_str());
		return 1;
	}
	if (!make_dirs(paths.state_dir, 0750, &err))
		syslog(LOG_ERR, "state folder: %s", err.c_str());
	check_dir("movies", paths.movies_dir);
	check_dir("series", paths.series_dir);
	check_dir("live", paths.live_dir);

	http_global_init();
	std::atomic<bool> shutdown{ false };
	XtreamClient xtream(&shutdown);
	xtream.set_credentials(Credentials::from(cfg));
	PosterCache posters(paths.poster_dir(), &shutdown);
	DownloadQueue queue(paths, &xtream);
	Server server(paths, cfg, xtream, queue, posters, shutdown);
	server.apply_config(cfg);

	if (!server.listen(&err)) {
		syslog(LOG_ERR, "%s", err.c_str());
		return 1;
	}
	std::thread prune_thread([&posters]() { posters.prune(); });
	queue.load();
	queue.start();
	std::thread accept_thread([&server]() { server.run(); });

	syslog(LOG_INFO, "iptvd %s started, listening on %s%s", IPTV_VERSION, paths.socket.c_str(),
	    cfg.has_account() ? "" : " (no account set up yet)");

	for (;;) {
		int sig = 0;
		if (sigwait(&sigs, &sig) != 0)
			continue;
		if (sig == SIGHUP) {
			server.reload_config();
			continue;
		}
		syslog(LOG_INFO, "received signal %d, stopping (downloads continue next start)", sig);
		break;
	}
	shutdown = true;
	accept_thread.join();
	prune_thread.join();
	server.stop();
	queue.stop();
	http_global_cleanup();
	syslog(LOG_INFO, "stopped");
	return 0;
}
