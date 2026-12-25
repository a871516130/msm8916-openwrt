#!/bin/sh
#
# /cgi-bin/gpu-jpeg — render a frame on the GPU and hand it to the browser.
#
#   ?w=800&h=480&q=80&frames=1   single image/jpeg (default)
#   ?w=800&h=480&frames=60       multipart/x-mixed-replace animation
#   ?info=1                      text/plain GL vendor/renderer
#
# Everything is clamped: this endpoint is reachable without a LuCI session, so
# it must not be able to ask for a 8k render or an endless stream.
#

sanitize() {
	echo "$1" | tr -cd '0-9.'
}

get() {
	echo "$QUERY_STRING" | tr '&' '\n' | sed -n "s/^$1=//p" | head -n 1
}

w=$(sanitize "$(get w)");      w=${w:-800}
h=$(sanitize "$(get h)");      h=${h:-480}
q=$(sanitize "$(get q)");      q=${q:-80}
ph=$(sanitize "$(get phase)"); ph=${ph:-0}
fr=$(sanitize "$(get frames)"); fr=${fr:-1}

[ "$w" -gt 1920 ] && w=1920
[ "$w" -lt 64 ] && w=64
[ "$h" -gt 1080 ] && h=1080
[ "$h" -lt 64 ] && h=64
[ "$q" -gt 95 ] && q=95
[ "$q" -lt 30 ] && q=30
[ "$fr" -gt 120 ] && fr=120
[ "$fr" -lt 1 ] && fr=1

if [ "$(get info)" = "1" ]; then
	echo "Content-Type: text/plain"
	echo "Cache-Control: no-store"
	echo
	exec /usr/bin/gpu-jpeg -i
fi

if [ "$fr" -gt 1 ]; then
	echo "Content-Type: multipart/x-mixed-replace; boundary=frame"
	echo "Cache-Control: no-store"
	echo
	exec /usr/bin/gpu-jpeg - "$w" "$h" "$q" "$ph" "$fr"
fi

echo "Content-Type: image/jpeg"
echo "Cache-Control: no-store"
echo
exec /usr/bin/gpu-jpeg - "$w" "$h" "$q" "$ph" 1
