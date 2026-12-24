# IPTV Downloader: iptvd (service) and iptv-tui (terminal client).
#
#   make            build both programs
#   make test       build and run the test suite
#   make install    install programs, man pages, rc.d script, sample config
#   make package    build iptv-freebsd-<version>.pkg for this FreeBSD release
#   make clean

PREFIX?=	/usr/local
DESTDIR?=
SUBDIRS=	iptvd iptv-tui

all:
.for d in ${SUBDIRS}
	@${MAKE} -C ${.CURDIR}/${d} all
.endfor

test:
	@${MAKE} -C ${.CURDIR}/tests test

install: all
	install -d ${DESTDIR}${PREFIX}/sbin ${DESTDIR}${PREFIX}/bin \
	    ${DESTDIR}${PREFIX}/share/man/man1 ${DESTDIR}${PREFIX}/share/man/man5 \
	    ${DESTDIR}${PREFIX}/share/man/man8 ${DESTDIR}${PREFIX}/etc/rc.d
.for d in ${SUBDIRS}
	@${MAKE} -C ${.CURDIR}/${d} install PREFIX=${PREFIX} DESTDIR=${DESTDIR}
.endfor
	sed 's|%%PREFIX%%|${PREFIX}|g' ${.CURDIR}/rc.d/iptvd > ${.OBJDIR}/iptvd.rc
	install -m 0555 ${.OBJDIR}/iptvd.rc ${DESTDIR}${PREFIX}/etc/rc.d/iptvd
	rm -f ${.OBJDIR}/iptvd.rc
	install -m 0644 ${.CURDIR}/etc/iptvd.conf.sample ${DESTDIR}${PREFIX}/etc/iptvd.conf.sample

package:
	@sh ${.CURDIR}/pkg/make-package.sh

clean:
.for d in ${SUBDIRS} tests
	@${MAKE} -C ${.CURDIR}/${d} clean cleandepend
.endfor

.PHONY: all test install package clean
