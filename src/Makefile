# SPDX-License-Identifier: BSD-2-Clause
# messanalyser binary. ../Makefile.inc is included automatically by bsd.init.mk.
PROG_CXX=	messanalyser
MAN=
BINDIR?=	${PREFIX}/bin

SRCS=	main.cpp eval.cpp \
	config.cpp event_bus.cpp log.cpp maintenance.cpp \
	video_source.cpp fmp4_muxer.cpp \
	classical_detector.cpp cnn_detector.cpp hybrid_detector.cpp staff_scorer.cpp vision_util.cpp \
	hungarian.cpp tracker_centroid.cpp tracker_kalman.cpp \
	session_fsm.cpp zone.cpp scene_engine.cpp overlay_text.cpp alerts.cpp heatmap.cpp table_suggest.cpp \
	sqlite_store.cpp snapshot_writer.cpp users.cpp queries.cpp webhook.cpp \
	server.cpp mjpeg_encoder.cpp tls_cert.cpp \
	viewer_server.cpp protocol.cpp frame_shm.cpp \
	draw.cpp sdl_app.cpp overlay.cpp zone_editor.cpp local_backend.cpp

.PATH:	${.CURDIR}/core ${.CURDIR}/video ${.CURDIR}/vision ${.CURDIR}/scene \
	${.CURDIR}/store ${.CURDIR}/ui ${.CURDIR}/web ${.CURDIR}/viewer

PKGS=		libavformat libavcodec libavutil libswscale opencv4 sdl3 sdl3-ttf libucl sqlite3 ncnn libwebsockets libcurl
PKG_CFLAGS!=	pkg-config --cflags ${PKGS}
PKG_LIBS!=	pkg-config --libs libavformat libavcodec libavutil libswscale sdl3 sdl3-ttf libucl sqlite3 ncnn libwebsockets libcurl
# Third-party headers as system headers so -Werror only applies to our code.
CXXFLAGS+=	${PKG_CFLAGS:S/^-I/-isystem/}
LDADD+=		${PKG_LIBS} -lssl -lcrypto -lcrypt -L${PREFIX}/lib \
		-lopencv_objdetect -lopencv_video -lopencv_imgcodecs -lopencv_imgproc -lopencv_core

.include <bsd.prog.mk>
