#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Creates the service account and groups (idempotent; run as root):
#   user  messanalyser       runs the service (no login, no home)
#   group messanalyser       full control in messanalyser-view (on top of
#                            messanalyser-view, which every viewer needs)
#   group messanalyser-view  watch-only messanalyser-view; owns the socket file,
#                            so the service user is a member too
set -eu

if ! pw groupshow messanalyser >/dev/null 2>&1; then
	pw groupadd messanalyser
	echo "created group messanalyser"
fi
if ! pw groupshow messanalyser-view >/dev/null 2>&1; then
	pw groupadd messanalyser-view
	echo "created group messanalyser-view"
fi
if ! pw usershow messanalyser >/dev/null 2>&1; then
	pw useradd messanalyser -g messanalyser -G messanalyser-view \
	    -d /nonexistent -s /usr/sbin/nologin -c "messanalyser service"
	echo "created user messanalyser"
else
	pw groupmod messanalyser-view -m messanalyser
fi
# Camera access through webcamd/V4L2 needs group video/webcamd; RTSP does not.
echo "Add operators with:  pw groupmod messanalyser-view -m <login> && pw groupmod messanalyser -m <login>"
echo "Add viewers with:    pw groupmod messanalyser-view -m <login>"
