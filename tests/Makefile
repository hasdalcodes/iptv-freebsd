PROG_CXX=	iptv-tests
SRCS=		testserver.cc test_downloader.cc test_preview.cc test_misc.cc test_queue.cc \
		test_server.cc
# Code under test (everything from the daemon except main.cc)
SRCS+=		config.cc http.cc xtream.cc downloader.cc queue.cc posters.cc server.cc
SRCS+=		json.cc fsutil.cc text.cc proto.cc preview.cc
.PATH:		${.CURDIR}/../iptvd ${.CURDIR}/../lib
CFLAGS+=	-I${.CURDIR}/../iptvd
# Catch2's macros trip some of the stricter warnings.
WARNS=		3
MAN=
LDADD=		-lCatch2Main -lCatch2 -lcurl -lucl -lmd -lpthread

# Never installed.
install:

test: ${PROG_CXX}
	./${PROG_CXX}

.include <bsd.prog.mk>
