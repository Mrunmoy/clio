#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
#
# RFC 5424 interoperability test against the real rsyslogd.
#
#   tests/interop/syslog/run.sh <path to clio_syslog_interop_sender>
#
# Starts rsyslogd as the current user with a private configuration (imudp and imtcp bound to
# 127.0.0.1 on free high ports; imtcp accepts RFC 6587 octet-counted framing), lets the Clio
# sender deliver messages over both transports, and compares the fields rsyslog parsed
# (%pri%, %timereported:::date-rfc3339%, %hostname%, %app-name%, %procid%, %msgid%,
# %structured-data%, %msg%) with what was sent. Exits non-zero on any mismatch.

set -euo pipefail

sender="${1:?usage: run.sh <clio_syslog_interop_sender>}"
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
rsyslogd="$(command -v rsyslogd || echo /usr/sbin/rsyslogd)"
[ -x "$rsyslogd" ] || { echo "rsyslogd not found"; exit 77; }

work="$(mktemp -d /tmp/clio-rsyslog.XXXXXX)"
pid=""
cleanup() {
    if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then
        kill "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
    fi
    if [ "${KEEP_WORK:-0}" = "1" ]; then echo "work dir kept: $work"; else rm -rf "$work"; fi
}
trap cleanup EXIT

read -r udp_port tcp_port < <(python3 -I -c '
import socket
s1 = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s1.bind(("127.0.0.1", 0))
s2 = socket.socket(socket.AF_INET, socket.SOCK_STREAM); s2.bind(("127.0.0.1", 0))
print(s1.getsockname()[1], s2.getsockname()[1])')

mkdir -p "$work/spool"
cat > "$work/rsyslog.conf" <<CONF
global(workDirectory="$work/spool" maxMessageSize="64k")
module(load="imudp")
module(load="imtcp")
template(name="clio_fields" type="list" option.jsonf="on") {
    property(outname="input" name="inputname" format="jsonf")
    property(outname="pri" name="pri" format="jsonf")
    property(outname="timereported" name="timereported" dateFormat="rfc3339" format="jsonf")
    property(outname="hostname" name="hostname" format="jsonf")
    property(outname="app_name" name="app-name" format="jsonf")
    property(outname="procid" name="procid" format="jsonf")
    property(outname="msgid" name="msgid" format="jsonf")
    property(outname="structured_data" name="structured-data" format="jsonf")
    property(outname="msg" name="msg" format="jsonf")
}
ruleset(name="clio") {
    action(type="omfile" file="$work/received.jsonl" template="clio_fields")
}
input(type="imudp" address="127.0.0.1" port="$udp_port" ruleset="clio")
input(type="imtcp" address="127.0.0.1" port="$tcp_port" ruleset="clio")
CONF

"$rsyslogd" -N1 -f "$work/rsyslog.conf" >"$work/check.log" 2>&1 || {
    cat "$work/check.log"; echo "FAIL: rsyslog rejected the configuration"; exit 1; }
"$rsyslogd" -n -f "$work/rsyslog.conf" -i "$work/rsyslogd.pid" >"$work/rsyslogd.log" 2>&1 &
pid=$!

# Wait for both listeners.
for _ in $(seq 1 100); do
    if ss -ltn 2>/dev/null | grep -q "127.0.0.1:$tcp_port " && \
       ss -lun 2>/dev/null | grep -q "127.0.0.1:$udp_port "; then
        break
    fi
    sleep 0.05
done

"$sender" "$udp_port" "$tcp_port" "$work"
python3 -I "$here/verify.py" "$work"
