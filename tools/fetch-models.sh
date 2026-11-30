#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Download the NanoDet-Plus person-detector models (Apache-2.0) in ncnn format
# from the official NanoDet release into models/.
#   https://github.com/RangiLyu/nanodet/releases/tag/v1.0.0-alpha-1
set -eu

REL="https://github.com/RangiLyu/nanodet/releases/download/v1.0.0-alpha-1"
DEST="${1:-$(dirname "$0")/../models}"
TMP=$(mktemp -d -t ma-models)
trap 'rm -rf "$TMP"' EXIT

mkdir -p "$DEST"
for m in nanodet-plus-m_416 nanodet-plus-m-1.5x_416; do
	if [ -f "$DEST/$m.param" ] && [ -f "$DEST/$m.bin" ]; then
		echo "$m: present"
		continue
	fi
	echo "$m: downloading"
	fetch -q -o "$TMP/$m.zip" "$REL/${m}_ncnn.zip"
	mkdir -p "$TMP/$m"
	unzip -q -o "$TMP/$m.zip" -d "$TMP/$m"
	param=$(find "$TMP/$m" -name '*.param' | head -1)
	bin=$(find "$TMP/$m" -name '*.bin' | head -1)
	if [ -z "$param" ] || [ -z "$bin" ]; then
		echo "$m: archive has no .param/.bin" >&2
		exit 1
	fi
	install -m 0644 "$param" "$DEST/$m.param"
	install -m 0644 "$bin" "$DEST/$m.bin"
done
ls -l "$DEST"
