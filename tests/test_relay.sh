#! /bin/sh
# test_relay.sh -- candled as a relay (candled(8), THE RELAY): a relay with TLS and client keys, a home candled that dials it with a key of its
# own and pins its certificate, and clients (curl) that ask the relay.  Everything is on the loopback address, on ports picked at random.
#   CANDLED=path/to/candled srcdir=path/to/source sh tests/test_relay.sh
set -u
CANDLED=${CANDLED:-./candled}
srcdir=${srcdir:-.}
{ command -v curl >/dev/null 2>&1 && command -v openssl >/dev/null 2>&1 && command -v python3 >/dev/null 2>&1; } || { echo "test_relay: curl, openssl and python3 are needed; skipped"; exit 77; }
T=$(mktemp -d)
PIDS=""
cleanup() { for p in $PIDS; do kill "$p" 2>/dev/null; done; wait 2>/dev/null; rm -rf "$T"; }
trap cleanup EXIT INT TERM
fails=0; n=0
ok()   { n=$((n + 1)); echo "ok $n - $1"; }
fail() { n=$((n + 1)); fails=$((fails + 1)); echo "not ok $n - $1"; }
check() { if eval "$2"; then ok "$1"; else fail "$1"; fi; }
port() { echo $(( 20000 + $(od -An -N2 -tu2 /dev/urandom | tr -d ' ') % 30000 )); }

echo "# no settings" > "$T/empty.conf"
python3 "$srcdir/contrib/candle-writer.py" --out "$T/d" --pair ZEC --minutes 120 >/dev/null || { echo "the writer failed"; exit 1; }

# the relay's key and certificate, the home candled's, and two clients' (c1 is let in, c2 is not)
$CANDLED --gen-cert --certificate "$T/r.crt" --key "$T/r.key" >/dev/null 2>&1
$CANDLED --gen-cert --certificate "$T/h.crt" --key "$T/h.key" >/dev/null 2>&1
$CANDLED --gen-cert --certificate "$T/h2.crt" --key "$T/h2.key" >/dev/null 2>&1
RFP=$($CANDLED --fingerprint --certificate "$T/r.crt")
HFP=$($CANDLED --fingerprint --certificate "$T/h.crt")
for c in c1 c2; do
    openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -keyout "$T/$c.key" -out "$T/$c.crt" \
        -subj "/CN=$c" -days 2 -addext extendedKeyUsage=clientAuth >/dev/null 2>&1
done
FP1=$(openssl x509 -in "$T/c1.crt" -noout -fingerprint -sha256)

# the lists on the relay: clients, and the one key that may be the source
check "--tunnel-authorize adds a key to the tunnel list" '$CANDLED --config "$T/empty.conf" --tunnel-authorize "$HFP" --comment "home" --tunnel-authorized "$T/tunnel" | grep -q "tunnel key authorized"'
check "the tunnel list names the fingerprint and the note" 'grep -q "^SHA256:.*home" "$T/tunnel"'
$CANDLED --config "$T/empty.conf" --authorize "$FP1" --authorized "$T/clients" >/dev/null
check "the client list does not hold the tunnel key" '! grep -q "$HFP" "$T/clients"'
check "a relay refuses plain HTTP" '! $CANDLED --config "$T/empty.conf" --relay-server --no-tls --port 1 2>/dev/null'
check "a candled is not both a relay and a home candled" '! $CANDLED --config "$T/empty.conf" --relay-server --relay 127.0.0.1:9 --relay-pin "$RFP" --certificate "$T/r.crt" --key "$T/r.key" 2>/dev/null'
check "--relay needs --relay-pin" '! $CANDLED --config "$T/empty.conf" --relay 127.0.0.1:9 --certificate "$T/h.crt" --key "$T/h.key" --no-tls 2>/dev/null'
check "--check-config describes a relay" '$CANDLED --config "$T/empty.conf" --relay-server --tunnel-authorized "$T/tunnel" --certificate "$T/r.crt" --key "$T/r.key" --check-config | grep -q "a relay"'

RPORT=$(port)
RELAY="$CANDLED --config $T/empty.conf --relay-server --bind 127.0.0.1 --port $RPORT --certificate $T/r.crt --key $T/r.key --authorized $T/clients --tunnel-authorized $T/tunnel"
ask() { curl -sk --max-time 8 --cert "$T/c1.crt" --key "$T/c1.key" "$@"; }
code() { curl -sk --max-time 8 -o /dev/null -w '%{http_code}' --cert "$T/c1.crt" --key "$T/c1.key" "$@"; }
start_relay() {
    $RELAY >"$T/relay.log" 2>&1 &
    RPID=$!; PIDS="$PIDS $RPID"
    i=0; while [ $i -lt 50 ]; do ask "https://127.0.0.1:$RPORT/pairs" >/dev/null 2>&1 && break; sleep 0.1; i=$((i + 1)); done
}
start_relay

# nobody home yet
check "without the candle server the relay says so (503)" '[ "$(code "https://127.0.0.1:$RPORT/pairs")" = 503 ]'
check "...in words" 'ask "https://127.0.0.1:$RPORT/pairs" | grep -q "not connected"'

# the home candled
HPORT=$(port)
HOME_OPTS="--config $T/empty.conf --no-tls --bind 127.0.0.1 --port $HPORT --dir $T/d/candles --certificate $T/h.crt --key $T/h.key --relay 127.0.0.1:$RPORT"
$CANDLED $HOME_OPTS --relay-pin "$RFP" >"$T/home.log" 2>&1 &
HPID=$!; PIDS="$PIDS $HPID"
i=0; while [ $i -lt 100 ]; do [ "$(code "https://127.0.0.1:$RPORT/pairs")" = 200 ] && break; sleep 0.1; i=$((i + 1)); done
check "the home candled connects and the relay serves its pairs" '[ "$(code "https://127.0.0.1:$RPORT/pairs")" = 200 ]'
check "the relay logs the tunnel" 'grep -q "the candle server is connected" "$T/relay.log"'
check "the home candled logs it too" 'grep -q "relay: connected to 127.0.0.1:$RPORT" "$T/home.log"'
check "the pairs are the home candled's" 'ask "https://127.0.0.1:$RPORT/pairs" | grep -q ZEC'
DIRECT=$(curl -s --max-time 5 "http://127.0.0.1:$HPORT/candles?pair=ZEC&tf=5m&n=6" | python3 -c 'import sys,json; d=json.load(sys.stdin); print(d["t"], d["c"])')
VIA=$(ask "https://127.0.0.1:$RPORT/candles?pair=ZEC&tf=5m&n=6" | python3 -c 'import sys,json; d=json.load(sys.stdin); print(d["t"], d["c"])')
check "candles through the relay are the candles served at home" '[ -n "$VIA" ] && [ "$VIA" = "$DIRECT" ]'
check "the status of the home candled's answer is kept (404)" '[ "$(code "https://127.0.0.1:$RPORT/candles?pair=NOSUCH&tf=1m")" = 404 ]'
check "a bad request is answered by the home candled (400)" '[ "$(code "https://127.0.0.1:$RPORT/candles?pair=ZEC&tf=7m")" = 400 ]'
SIG=$(ask "https://127.0.0.1:$RPORT/candles?pair=ZEC&tf=1m&n=2" | python3 -c 'import sys,json; print(json.load(sys.stdin)["sig"])')
check "the incremental poll works through the relay" 'ask "https://127.0.0.1:$RPORT/candles?pair=ZEC&tf=1m&n=2&sig=$SIG" | grep -q "\"unchanged\":true"'
check "a connection is kept for several requests" '[ "$(curl -sk --max-time 8 --cert "$T/c1.crt" --key "$T/c1.key" -o /dev/null -o /dev/null -w "%{http_code} " "https://127.0.0.1:$RPORT/pairs" "https://127.0.0.1:$RPORT/pairs")" = "200 200 " ]'

# several clients at once
for k in 1 2 3 4 5 6 7 8; do ( ask "https://127.0.0.1:$RPORT/candles?pair=ZEC&tf=1m&n=30" | grep -c '"pair":"ZEC"' > "$T/par$k" ) & done
sleep 4
check "eight clients at once are all answered" '[ "$(cat "$T"/par? | grep -c ^1$)" = 8 ]'

# who may connect
check "an unauthorized client key is refused by the relay" '! curl -sk --max-time 5 --cert "$T/c2.crt" --key "$T/c2.key" "https://127.0.0.1:$RPORT/pairs" | grep -q "\["'
check "a client without a certificate is refused" '! curl -sk --max-time 5 "https://127.0.0.1:$RPORT/pairs" | grep -q "\["'
check "plain HTTP to the relay is refused" '! curl -s --max-time 5 "http://127.0.0.1:$RPORT/pairs" | grep -q "\["'
sleep 0.3
check "the refused client is logged with its fingerprint" 'grep -q "not authorized: SHA256:" "$T/relay.log"'

# a home candled whose key is not on the tunnel list, and one that pins another certificate
$CANDLED --config "$T/empty.conf" --no-tls --bind 127.0.0.1 --port "$(port)" --dir "$T/d/candles" --certificate "$T/h2.crt" --key "$T/h2.key" --relay "127.0.0.1:$RPORT" --relay-pin "$RFP" >"$T/home2.log" 2>&1 &
H2=$!; PIDS="$PIDS $H2"
WRONG=$($CANDLED --fingerprint --certificate "$T/h2.crt")
$CANDLED --config "$T/empty.conf" --no-tls --bind 127.0.0.1 --port "$(port)" --dir "$T/d/candles" --certificate "$T/h2.crt" --key "$T/h2.key" --relay "127.0.0.1:$RPORT" --relay-pin "$WRONG" >"$T/home3.log" 2>&1 &
H3=$!; PIDS="$PIDS $H3"
sleep 3
check "a candled whose key is not on the tunnel list is refused, and told what to do" 'grep -q "tunnel list" "$T/home2.log"'
check "a candled that pins another certificate does not connect" 'grep -q "not the pinned one" "$T/home3.log"'
check "the real tunnel is untouched by both" '[ "$(code "https://127.0.0.1:$RPORT/pairs")" = 200 ]'
kill $H2 $H3 2>/dev/null

# the relay restarts: the home candled dials again by itself
kill "$RPID"; wait "$RPID" 2>/dev/null
start_relay
i=0; while [ $i -lt 300 ]; do [ "$(code "https://127.0.0.1:$RPORT/pairs")" = 200 ] && break; sleep 0.1; i=$((i + 1)); done
check "after the relay restarts the home candled is back by itself" '[ "$(code "https://127.0.0.1:$RPORT/pairs")" = 200 ]'

# the home candled stops: the relay says so
kill "$HPID"; wait "$HPID" 2>/dev/null
i=0; while [ $i -lt 100 ]; do [ "$(code "https://127.0.0.1:$RPORT/pairs")" = 503 ] && break; sleep 0.1; i=$((i + 1)); done
check "when the home candled stops the relay answers 503 again" '[ "$(code "https://127.0.0.1:$RPORT/pairs")" = 503 ]'
check "...and logs that it is gone" 'grep -q "the candle server is gone" "$T/relay.log"'

echo "$n tests, $fails failed"
[ "$fails" = 0 ]
