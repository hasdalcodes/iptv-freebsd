PROG_CXX=	iptv-tui
SRCS=		main.cc ui.cc client.cc poster.cc image.cc mpv.cc tuiconf.cc
# Shared code
SRCS+=		json.cc fsutil.cc text.cc proto.cc preview.cc
.PATH:		${.CURDIR}/../lib ${.CURDIR}/../man
MAN=		iptv-tui.1

CFLAGS+=	-DNCURSES_WIDECHAR=1
LDADD=		-lncursesw -ljpeg -lpng16 -lwebp -lucl -lpthread

.include <bsd.prog.mk>
