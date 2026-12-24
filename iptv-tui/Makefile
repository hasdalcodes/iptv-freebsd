PROG_CXX=	iptv-tui
SRCS=		main.cc ui.cc client.cc poster.cc image.cc mpv.cc tuiconf.cc
# Shared code
SRCS+=		json.cc fsutil.cc text.cc proto.cc preview.cc
.PATH:		${.CURDIR}/../lib ${.CURDIR}/../man
MAN=		iptv-tui.1

CFLAGS+=	-DNCURSES_WIDECHAR=1
CHAFA_CFLAGS!=	pkg-config --cflags chafa 2>/dev/null || echo -I${LOCALBASE}/include/chafa -I${LOCALBASE}/lib/chafa/include -I${LOCALBASE}/include/glib-2.0 -I${LOCALBASE}/lib/glib-2.0/include
CHAFA_LIBS!=	pkg-config --libs chafa 2>/dev/null || echo -lchafa -lglib-2.0
# glib's headers are not -Wsystem-headers clean: include them as system headers.
CFLAGS+=	${CHAFA_CFLAGS:S/^-I/-isystem /}
LDADD=		${CHAFA_LIBS} -lncursesw -ljpeg -lpng16 -lwebp -lucl -lpthread

.include <bsd.prog.mk>
