# Shared settings for every subdirectory (included by bsd.init.mk).
PREFIX?=	/usr/local
LOCALBASE?=	/usr/local
CXXSTD=		c++20
WARNS?=		6
MK_DEBUG_FILES=	no
CFLAGS+=	-I${.CURDIR}/../lib -I${LOCALBASE}/include
LDFLAGS+=	-L${LOCALBASE}/lib -Wl,-rpath,${LOCALBASE}/lib
MANDIR=		${PREFIX}/share/man/man
BINDIR?=	${PREFIX}/bin
