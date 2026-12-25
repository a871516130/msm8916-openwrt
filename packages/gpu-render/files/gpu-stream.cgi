#!/bin/sh
#
# /cgi-bin/gpu-stream — hardware-encoded H.264 as fragmented MP4 (for MSE).
#
#   ?w=640&h=480&fps=30&frames=300&br=2000000
#
# With the double-buffered pipeline the hardware does ~40 fps at 720p and
# ~55 fps at 640x480, so the clamp allows up to 60.
#
# The stream is: ftyp + moov, then one moof+mdat pair per frame.  The page
# parses top-level boxes and feeds them to a MediaSource.
#

sanitize() {
	echo "$1" | tr -cd '0-9'
}

get() {
	echo "$QUERY_STRING" | tr '&' '\n' | sed -n "s/^$1=//p" | head -n 1
}

w=$(sanitize "$(get w)");      w=${w:-640}
h=$(sanitize "$(get h)");      h=${h:-480}
fps=$(sanitize "$(get fps)");  fps=${fps:-15}
fr=$(sanitize "$(get frames)"); fr=${fr:-300}
br=$(sanitize "$(get br)");    br=${br:-2000000}

[ "$w" -gt 1280 ] && w=1280
[ "$w" -lt 96 ] && w=96
[ "$h" -gt 720 ] && h=720
[ "$h" -lt 64 ] && h=64
[ "$fps" -gt 60 ] && fps=60
[ "$fps" -lt 5 ] && fps=5
[ "$fr" -gt 900 ] && fr=900
[ "$fr" -lt 1 ] && fr=1
[ "$br" -gt 6000000 ] && br=6000000

echo "Content-Type: video/mp4"
echo "Cache-Control: no-store"
echo
exec /usr/bin/gpu-stream - "$w" "$h" "$fps" "$fr" "$br"
