PORTNAME=	messanalyser
DISTVERSION=	0.5.1
CATEGORIES=	multimedia
# Not published anywhere yet: build the tarball with `make dist` in the
# source tree and copy it to ${DISTDIR} (/usr/ports/distfiles), then run
# `make makesum` once here.
MASTER_SITES=	# local distfile

MAINTAINER=	hasdalcodes@gmail.com
COMMENT=	Live restaurant table analytics from IP cameras
LICENSE=	BSD2CLAUSE
LICENSE_FILE=	${WRKSRC}/LICENSE

LIB_DEPENDS=	libavformat.so:multimedia/ffmpeg \
		libopencv_core.so:graphics/opencv \
		libSDL3.so:devel/sdl3 \
		libSDL3_ttf.so:graphics/sdl3_ttf \
		libwebsockets.so:net/libwebsockets \
		libucl.so:textproc/libucl \
		libsqlite3.so:databases/sqlite3 \
		libcurl.so:ftp/curl \
		libncnn.so:misc/ncnn
RUN_DEPENDS=	dejavu>0:x11-fonts/dejavu

USES=		compiler:c++20-lang pkgconfig
SUB_FILES=	pkg-message

MAKE_ARGS=	PREFIX=${PREFIX}
ALL_TARGET=	all
# bsd.prog.mk installs with -o/-g; a non-root (INSTALL_AS_USER) build must
# use the building user. Root builds keep root:wheel.
.if defined(INSTALL_AS_USER)
_OWNERSHIP=	BINOWN=$$(id -un) BINGRP=$$(id -gn)
.else
_OWNERSHIP=	BINOWN=${BINOWN} BINGRP=${BINGRP}
.endif

# The project's install target stages binaries, web files, models, the
# rc.d script and the config template.
do-install:
	cd ${WRKSRC} && ${SETENV} ${MAKE_ENV} ${MAKE_CMD} install \
	    DESTDIR=${STAGEDIR} PREFIX=${PREFIX} \
	    ${_OWNERSHIP} MK_DEBUG_FILES=no

do-test:
	cd ${WRKSRC} && ${SETENV} ${MAKE_ENV} ${MAKE_CMD} test

.include <bsd.port.mk>
