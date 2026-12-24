PROG_CXX=	iptvd
SRCS=		main.cc config.cc http.cc xtream.cc downloader.cc queue.cc \
		posters.cc server.cc
# Shared code
SRCS+=		json.cc fsutil.cc text.cc proto.cc preview.cc
.PATH:		${.CURDIR}/../lib ${.CURDIR}/../man
BINDIR=		${PREFIX}/sbin
MAN=		iptvd.8 iptvd.conf.5
LDADD=		-lcurl -lucl -lmd -lpthread

.include <bsd.prog.mk>
