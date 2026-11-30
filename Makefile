# SPDX-License-Identifier: BSD-2-Clause
# messanalyser top-level build (BSD make).
#   make                build everything
#   make test           build and run the unit tests
#   make run            run against the sample config (testdata clip)
#   make install        install programs, web files, models, rc.d script and
#                       config template under PREFIX (default /usr/local);
#                       honours DESTDIR. Then, as root: make setup-user
#   make dist           source tarball for the FreeBSD port (port/)
PREFIX?=	/usr/local
VERSION=	0.5.0

.if make(install) || make(realinstall) || make(stage)
SUBDIR=	src src/viewer
.else
SUBDIR=	src src/viewer tests
.endif

SHAREDIR_MA=	${PREFIX}/share/messanalyser
SED_PREFIX=	sed -e 's|%%PREFIX%%|${PREFIX}|g'

test: .PHONY
	${MAKE} -C ${.CURDIR}/tests test

run: .PHONY
	${MAKE} -C ${.CURDIR}/src
	${.CURDIR}/src/obj/messanalyser -c ${.CURDIR}/etc/messanalyser.conf.sample

models: .PHONY
	${.CURDIR}/tools/fetch-models.sh ${.CURDIR}/models

beforeinstall: .PHONY
	${INSTALL} -d -m 0755 ${DESTDIR}${PREFIX}/bin ${DESTDIR}${PREFIX}/etc

afterinstall: .PHONY
	${INSTALL} -d -m 0755 ${DESTDIR}${SHAREDIR_MA}/www/css ${DESTDIR}${SHAREDIR_MA}/www/js \
	    ${DESTDIR}${SHAREDIR_MA}/models ${DESTDIR}${PREFIX}/etc/rc.d \
	    ${DESTDIR}${PREFIX}/etc/syslog.d ${DESTDIR}${PREFIX}/etc/newsyslog.conf.d
	${INSTALL} -m 0444 ${.CURDIR}/www/*.html ${.CURDIR}/www/*.svg ${DESTDIR}${SHAREDIR_MA}/www/
	${INSTALL} -m 0444 ${.CURDIR}/www/css/*.css ${DESTDIR}${SHAREDIR_MA}/www/css/
	${INSTALL} -m 0444 ${.CURDIR}/www/js/*.js ${DESTDIR}${SHAREDIR_MA}/www/js/
.if exists(${.CURDIR}/models/nanodet-plus-m_416.param)
	${INSTALL} -m 0444 ${.CURDIR}/models/*.param ${.CURDIR}/models/*.bin ${DESTDIR}${SHAREDIR_MA}/models/
.else
	@echo "note: no models in ${.CURDIR}/models; run 'make models' (needed for detector cnn/hybrid)"
.endif
	${SED_PREFIX} ${.CURDIR}/etc/messanalyser.conf.dist > ${DESTDIR}${PREFIX}/etc/messanalyser.conf.sample
	chmod 0644 ${DESTDIR}${PREFIX}/etc/messanalyser.conf.sample
	${SED_PREFIX} ${.CURDIR}/etc/rc.d/messanalyser.in > ${DESTDIR}${PREFIX}/etc/rc.d/messanalyser
	chmod 0555 ${DESTDIR}${PREFIX}/etc/rc.d/messanalyser
	${INSTALL} -m 0555 ${.CURDIR}/tools/setup-user.sh ${DESTDIR}${SHAREDIR_MA}/setup-user.sh
	${INSTALL} -m 0644 ${.CURDIR}/etc/syslog.d/messanalyser.conf ${DESTDIR}${PREFIX}/etc/syslog.d/messanalyser.conf
	${INSTALL} -m 0644 ${.CURDIR}/etc/newsyslog.conf.d/messanalyser.conf ${DESTDIR}${PREFIX}/etc/newsyslog.conf.d/messanalyser.conf

setup-user: .PHONY
	${.CURDIR}/tools/setup-user.sh

dist: .PHONY
	@rm -rf ${.OBJDIR}/messanalyser-${VERSION}
	@mkdir -p ${.OBJDIR}/messanalyser-${VERSION}
	cd ${.CURDIR} && tar -cf - --exclude '*.o' --exclude '*.pieo' --exclude '.depend*' \
	    --exclude 'obj' \
	    --exclude '*.debug' --exclude '*.full' --exclude 'var' --exclude 'testdata/*.mp4' \
	    Makefile Makefile.inc src tests www etc tools models testdata port docs README.md LICENSE 2>/dev/null | \
	    tar -xf - -C ${.OBJDIR}/messanalyser-${VERSION}
	tar -czf ${.OBJDIR}/messanalyser-${VERSION}.tar.gz -C ${.OBJDIR} messanalyser-${VERSION}
	@rm -rf ${.OBJDIR}/messanalyser-${VERSION}
	@echo "${.OBJDIR}/messanalyser-${VERSION}.tar.gz"

.include <bsd.subdir.mk>
