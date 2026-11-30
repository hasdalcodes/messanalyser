# SPDX-License-Identifier: BSD-2-Clause
# Shared build settings for all subdirectories.
PREFIX?=	/usr/local
CXXSTD=		c++20
CXXFLAGS+=	-O2 -g -Wall -Wextra -Wno-unused-parameter -Wno-system-headers -pthread
LDFLAGS+=	-pthread
WARNS?=		3
MK_DEBUG_FILES=	no

# Build outputs go to obj/ inside each source directory, so the sources stay
# clean (bmake's .OBJDIR special target; the directory is made on first use).
.if !exists(${.CURDIR}/obj)
_MA_MKOBJ!=	mkdir -p ${.CURDIR}/obj
.endif
.OBJDIR:	${.CURDIR}/obj
