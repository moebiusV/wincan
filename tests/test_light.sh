#! /bin/sh
# test_light.sh -- the light link: candled's key commands and listener, with tests/light_client as the client.
# Everything is on the loopback address, on ports picked at random, in a temporary directory.
#   CANDLED=path/to/candled LIGHT_CLIENT=path/to/light_client sh tests/test_light.sh
set -u
CANDLED=${CANDLED:-./candled}
CLIENT=${LIGHT_CLIENT:-./light_client}
srcdir=${srcdir:-.}
command -v python3 >/dev/null 2>&1 || { echo "test_light: python3 is needed (for the candle writer); skipped"; exit 77; }
T=$(mktemp -d)
PID=""
cleanup() { [ -n "$PID" ] && kill "$PID" 2>/dev/null; wait 2>/dev/null; rm -rf "$T"; }
trap cleanup EXIT INT TERM
fails=0; n=0
ok()   { n=$((n + 1)); echo "ok $n - $1"; }
fail() { n=$((n + 1)); fails=$((fails + 1)); echo "not ok $n - $1"; }
check() { if eval "$2"; then ok "$1"; else fail "$1"; fi; }

PORT=$(( 20000 + $(od -An -N2 -tu2 /dev/urandom | tr -d ' ') % 30000 ))
LPORT=$(( PORT + 1 ))
echo "# no settings: the options" > "$T/empty.conf"
python3 "$srcdir/contrib/candle-writer.py" --out "$T/d" --pair ZEC --minutes 120 >/dev/null || { echo "the writer failed"; exit 1; }
K="--config $T/empty.conf --light-keys $T/etc/light-keys"

# ---- the keys
$CANDLED $K --light-public box.example.org:8768 --light-new-key laptop >"$T/laptop.key" 2>"$T/err"
check "--light-new-key prints the client's copy" 'grep -Eq "^key \"laptop\" [0-9a-f]{16} [0-9a-f]{64} candles$" "$T/laptop.key"'
check "with the server to connect to" 'grep -q "^server \"light://box.example.org:8768\"" "$T/laptop.key"'
check "the key file is not open to others (640)" '[ "$(stat -c %a "$T/etc/light-keys")" = 640 ]'
check "a second key of the same name is refused" '! $CANDLED $K --light-new-key laptop >/dev/null 2>&1'
check "a name with a space is refused" '! $CANDLED $K --light-new-key "a b" >/dev/null 2>&1'
printf 'key "desk" 00112233445566aa %s candles\n' "$(printf '5a%.0s' $(seq 32))" > "$T/desk.key"
$CANDLED $K --light-add-key - <"$T/desk.key" >/dev/null
check "--light-add-key takes a client's key from standard input" 'grep -q "^key \"desk\" 00112233445566aa" "$T/etc/light-keys"'
check "and keeps the keys that were there" 'grep -q "^key \"laptop\"" "$T/etc/light-keys"'
check "the same key twice is refused" '! $CANDLED $K --light-add-key "$T/desk.key" >/dev/null 2>&1'
printf 'nonsense\n' > "$T/junk.key"
check "a file that is no key file adds nothing" '! $CANDLED $K --light-add-key "$T/junk.key" >/dev/null 2>&1 && [ "$(grep -c ^key "$T/etc/light-keys")" = 2 ]'
check "--check-config names the light link" '$CANDLED $K --no-tls --light-listen 127.0.0.1 --check-config | grep -q "light link"'
check "a relay does not serve the light link" '! $CANDLED $K --relay-server --light-listen 127.0.0.1 --check-config >/dev/null 2>&1'

# ---- the server
$CANDLED $K --no-tls --bind 127.0.0.1 --port "$PORT" --dir "$T/d/candles" --light-listen 127.0.0.1 --light-port "$LPORT" >"$T/log" 2>&1 &
PID=$!
i=0; while [ $i -lt 50 ]; do "$CLIENT" "$T/laptop.key" 127.0.0.1 "$LPORT" ping >/dev/null 2>&1 && break; sleep 0.1; i=$((i + 1)); done
c() { "$CLIENT" "$T/laptop.key" 127.0.0.1 "$LPORT" "$@"; }
check "the pairs come through" 'c /pairs | grep -q "ZEC"'
check "candles come through, several on one connection" '[ "$(c "/candles?pair=ZEC&tf=1m&n=30" "/candles?pair=ZEC&tf=5m&n=5" ping | grep -c -e "\"pair\":\"ZEC\"" -e pong)" = 3 ]'
check "an unknown pair is an error in words" 'c "/candles?pair=NOPE&tf=1m&n=1" | grep -q "no such pair"'
check "the other client is served too" '"$CLIENT" "$T/desk.key" 127.0.0.1 "$LPORT" /pairs | grep -q ZEC'
sed "s/[0-9a-f]\{64\}/$(printf '00%.0s' $(seq 32))/" "$T/laptop.key" > "$T/wrong.key"
check "a wrong secret is refused" '! "$CLIENT" "$T/wrong.key" 127.0.0.1 "$LPORT" /pairs >/dev/null 2>&1'
sed "s/\"laptop\" [0-9a-f]\{16\}/\"laptop\" ffffffffffffffff/" "$T/laptop.key" > "$T/unknown.key"
check "an unknown key id is refused" '! "$CLIENT" "$T/unknown.key" 127.0.0.1 "$LPORT" /pairs >/dev/null 2>&1'
"$CLIENT" -s 3600 "$T/laptop.key" 127.0.0.1 "$LPORT" /pairs >"$T/skew" 2>&1; RC=$?
check "a clock an hour fast is refused, and the difference told" '[ $RC = 3 ] && grep -Eq "differ by -(3570|3600) seconds" "$T/skew"'
check "a clock half a minute off is served" '"$CLIENT" -s -30 "$T/laptop.key" 127.0.0.1 "$LPORT" /pairs | grep -q ZEC'
python3 -I - "$LPORT" <<'PY'
import os, socket, sys
for i in range(40):
    s = socket.create_connection(("127.0.0.1", int(sys.argv[1])))
    try:
        s.sendall(os.urandom(i * 7) if i % 2 else b"CNDL\x01" + os.urandom(48) + os.urandom(i))
        s.shutdown(socket.SHUT_WR); s.settimeout(3); s.recv(100)
    except OSError:
        pass
    s.close()
PY
check "rubbish does not stop the server" 'c /pairs | grep -q ZEC'

# ---- a key added and removed while candled runs
$CANDLED $K --light-new-key phone >"$T/phone.key" 2>/dev/null
check "a new key gets in without a restart" '"$CLIENT" "$T/phone.key" 127.0.0.1 "$LPORT" /pairs | grep -q ZEC'
mkfifo "$T/go"
"$CLIENT" "$T/phone.key" 127.0.0.1 "$LPORT" /pairs wait /pairs <"$T/go" >"$T/held" 2>&1 &
HELD=$!
exec 3>"$T/go"
i=0; while [ $i -lt 50 ]; do grep -q ZEC "$T/held" && break; sleep 0.1; i=$((i + 1)); done
grep -v '^key "phone"' "$T/etc/light-keys" > "$T/etc/new" && mv "$T/etc/new" "$T/etc/light-keys"
echo go >&3; exec 3>&-
wait "$HELD"; RC=$?
check "removing a key shuts out a client that is connected" '[ $RC = 1 ] && [ "$(grep -c ZEC "$T/held")" = 1 ]'
check "and it cannot connect again" '! "$CLIENT" "$T/phone.key" 127.0.0.1 "$LPORT" /pairs >/dev/null 2>&1'
check "what happened is logged" 'grep -q "laptop connected" "$T/log" && grep -q "has been removed" "$T/log" && grep -q "refused a connection" "$T/log"'
check "no secret is in the log" '! grep -q "$(awk "/^key/ {print \$4}" "$T/laptop.key")" "$T/log"'

echo "test_light: $((n - fails)) of $n passed"
[ $fails = 0 ] || { sed 's/^/  log: /' "$T/log"; exit 1; }
