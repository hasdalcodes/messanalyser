# SPDX-License-Identifier: BSD-2-Clause
# Unit tests (no display, no network). ../Makefile.inc is included
# automatically by bsd.init.mk.
PROG_CXX=	unit_tests
MAN=
SRCS=		test_main.cpp test_geometry.cpp test_session.cpp test_tracker.cpp \
		test_zone.cpp test_packet_queue.cpp test_tracker_kalman.cpp test_vision_util.cpp \
		test_staff_scorer.cpp test_users.cpp test_queries.cpp test_fmp4.cpp test_alerts.cpp \
		test_heat_suggest.cpp test_protocol.cpp test_duplicates.cpp test_zoom.cpp test_config.cpp \
		session_fsm.cpp hungarian.cpp tracker_centroid.cpp tracker_kalman.cpp zone.cpp \
		vision_util.cpp staff_scorer.cpp log.cpp users.cpp queries.cpp sqlite_store.cpp \
		fmp4_muxer.cpp alerts.cpp overlay_text.cpp event_bus.cpp webhook.cpp heatmap.cpp table_suggest.cpp \
		protocol.cpp config.cpp

.PATH:		${.CURDIR}/../src/scene ${.CURDIR}/../src/vision ${.CURDIR}/../src/core \
		${.CURDIR}/../src/store ${.CURDIR}/../src/video ${.CURDIR}/../src/viewer

PKG_CFLAGS!=	pkg-config --cflags libucl libavcodec libavformat opencv4 sqlite3 libcurl
PKG_LIBS!=	pkg-config --libs libucl libavcodec libavformat libavutil sqlite3 libcurl
CXXFLAGS+=	${PKG_CFLAGS:S/^-I/-isystem/} -DMA_TESTDATA=\"${.CURDIR}/../testdata\"
LDADD+=		${PKG_LIBS} -lcrypt -lcrypto -L${PREFIX}/lib -lopencv_objdetect -lopencv_imgproc -lopencv_core

.include <bsd.prog.mk>

test: ${PROG_CXX}
	${.OBJDIR}/${PROG_CXX}
