#!/bin/sh
#
# bt-autopair.sh - background watchdog that auto-pairs and keeps connected a
# known Bluetooth headset.
#
# Run by /etc/init.d/bt-autopair on boot, or by hand:
#
#   bt-autopair.sh <MAC> [interval] [scantime]
#
#   MAC       headset to watch (e.g. 84:0F:2A:01:48:95)
#   interval  seconds to sleep between passes (default 30)
#   scantime  seconds each discovery pass lasts (default 12)
#
# What it does:
#   - powers the controller on;
#   - every pass it reads the target's record once and acts on it:
#       * connected            -> nothing to do;
#       * paired or trusted    -> connect straight away by MAC.  This needs no
#         discovery session and still works while the headset is not
#         advertising, which is exactly the situation right after a dropped
#         link;
#       * unknown to the radio -> a brief discovery, then pair, trust and
#         connect the first time the target shows up.
#   - if bluetoothctl itself wedges (it holds a D-Bus connection to
#     bluetoothd, and enough clients make every call hang), it restarts
#     bluetoothd and the clients that depend on it after a few bad probes in
#     a row.
#
# The auto-accepting agent is NOT started here: /etc/init.d/btagent on this
# image already registers a NoInputNoOutput agent (START=90), and a second
# agent would only fight it for the default-agent role.  This script comes up
# after it (START=95) and just drives pair/trust/connect.
#
# Pairing only happens when the target is actually in range, so the watchdog
# can run continuously without holding a discovery session open (which keeps
# the radio busy and costs battery).

set -u

TARGET=$(printf '%s' "${1:-}" | tr 'A-F' 'a-f')
INTERVAL="${2:-30}"
SCANTIME="${3:-12}"
FAILS=0
LAST=            # last logged state, so a pass only logs when it changes
REC=             # the target's record, fetched once per pass

[ -n "$TARGET" ] || {
    echo "usage: $0 <MAC> [interval] [scantime]" >&2
    exit 1
}

# grep the needle on stdin (bluetoothctl output is plain when piped, no ANSI).
has() { # has <needle>
    grep -qi "$1"
}

# Power the controller on if it is not already.
timeout 8 bluetoothctl power on >/dev/null 2>&1

# The target's record, or empty when the radio does not know it.  "info" is
# used rather than "paired-devices", which this bluetoothctl build lacks.
record() {
    timeout 8 bluetoothctl info "$TARGET" 2>/dev/null
}

# The radio-reported device name, e.g. "realme Buds Air 5 Pro".  Empty when
# the name never came back from the remote side: BlueZ only falls back to
# printing the address when the advertising data, the SDP DeviceName record
# and the GATT Device Name characteristic are all unavailable, which is
# normal for passive devices and for a discovery pass that ended before the
# SDP reply arrived.
devname() {
    printf '%s' "$REC" | grep -i 'Name:' | head -1 | sed 's/^[^:]*:[ ]*//'
}

# How to refer to the target in a log line: name plus address when the name
# is known, the address alone otherwise.
label() {
    [ -n "$REC" ] || { printf '%s' "$TARGET"; return 0; }
    N=$(devname)
    [ -n "$N" ] || { printf '%s' "$TARGET"; return 0; }
    printf '%s (%s)' "$N" "$TARGET"
}

# Does the stack answer at all?  A cheap probe: if this hangs, every
# bluetoothctl call will, and the watchdog would be blind.
stack_ok() {
    timeout 6 bluetoothctl show >/dev/null 2>&1
}

# Restart the stack so the next pass has something live to talk to.  Order
# matters: the daemon first, then the agent that registers on its bus, then
# the serial profile that talks to it.
recover() {
    logger -t bt-autopair "bluetoothctl wedged, restarting bluetoothd + clients"
    [ -x /etc/init.d/bluetoothd ] && /etc/init.d/bluetoothd restart >/dev/null 2>&1
    sleep 3
    [ -x /etc/init.d/btagent ] && /etc/init.d/btagent restart >/dev/null 2>&1
    [ -x /etc/init.d/bt-spp ] && /etc/init.d/bt-spp restart >/dev/null 2>&1
    sleep 2
    announce
}

# say <state> <message> - log once per state change, not once per pass, so an
# absent headset does not fill the log every interval.
say() {
    [ "$LAST" = "$1" ] && return 0
    LAST=$1
    logger -t bt-autopair "$2"
}

# Announce what we are watching.  Fetched here so the line carries the friendly
# name when the target is already known.
announce() {
    REC=$(record)
    logger -t bt-autopair "watching $(label) every ${INTERVAL}s (scan ${SCANTIME}s)"
}

announce

while :; do
    if ! stack_ok; then
        FAILS=$((FAILS + 1))
        if [ "$FAILS" -ge 3 ]; then
            recover
            FAILS=0
        fi
        sleep "$INTERVAL"
        continue
    fi
    FAILS=0

    REC=$(record)
    LABEL=$(label)

    if printf '%s' "$REC" | has "Connected: yes"; then
        say connected "$LABEL connected"
        sleep "$INTERVAL"
        continue
    fi

    # Not connected.  Anything the radio already trusts can be reached by MAC
    # alone, without a discovery session.
    if printf '%s' "$REC" | has "Paired: yes" || printf '%s' "$REC" | has "Trusted: yes"; then
        say connecting "$LABEL bonded, connecting"
        timeout 25 bluetoothctl connect "$TARGET" >/dev/null 2>&1
    else
        # Brief discovery so the target gets cached, then pair/trust/connect.
        timeout "$((SCANTIME + 4))" bluetoothctl --timeout "$SCANTIME" scan on >/dev/null 2>&1
        REC=$(record)
        LABEL=$(label)

        if [ -n "$REC" ]; then
            say pairing "$LABEL seen, pairing"
            timeout 15 bluetoothctl pair "$TARGET" >/dev/null 2>&1
            timeout 10 bluetoothctl trust "$TARGET" >/dev/null 2>&1
            timeout 25 bluetoothctl connect "$TARGET" >/dev/null 2>&1
        fi
    fi

    sleep "$INTERVAL"
done