# SPDX-License-Identifier: BSD-2-Clause
# messanalyser-view: local window for the running service.
# Shared settings (bsd.init.mk only looks one directory up).
.include "${.CURDIR}/../../Makefile.inc"

PROG_CXX=	messanalyser-view
MAN=
BINDIR?=	${PREFIX}/bin

SRCS=	view_main.cpp remote_backend.cpp protocol.cpp frame_shm.cpp \
	draw.cpp sdl_app.cpp overlay.cpp zone_editor.cpp \
	overlay_text.cpp zone.cpp heatmap.cpp log.cpp

.PATH:	${.CURDIR} ${.CURDIR}/../ui ${.CURDIR}/../scene ${.CURDIR}/../core

PKGS=		sdl3 sdl3-ttf libucl opencv4 libavutil
PKG_CFLAGS!=	pkg-config --cflags ${PKGS}
PKG_LIBS!=	pkg-config --libs sdl3 sdl3-ttf libucl
CXXFLAGS+=	${PKG_CFLAGS:S/^-I/-isystem/}
LDADD+=		${PKG_LIBS} -L${PREFIX}/lib -lopencv_imgproc -lopencv_core

.include <bsd.prog.mk>
