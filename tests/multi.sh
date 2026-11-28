#!/bin/bash
# 1.0 tests: several devices, devices connecting to us, unknown devices
# ("wants to connect"), ignore patterns and versioning. Mac build (run
# mode) against two throwaway Syncthings: A (testenv/, we call it) and
# B (testenv-b/, it calls us on port 22010). Never touches real Syncthing.
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
BIN=build/mac/st3ds
STATE=testenv/m-state
MINE=testenv/m-folder
A_DIR=testenv/st-folder
B_DIR=testenv-b/st-folder
GUI=8391
PASS=0
FAIL=0

ok()  { echo "  PASS: $*"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL: $*"; FAIL=$((FAIL + 1)); }
check() { if eval "$1"; then ok "$2"; else bad "$2"; fi; }

cleanup() {
    tools/testenv.sh stop >/dev/null 2>&1
    TESTENV=b tools/testenv.sh stop >/dev/null 2>&1
}
trap cleanup EXIT

tools/testenv.sh reset >/dev/null
TESTENV=b tools/testenv.sh reset >/dev/null
tools/testenv.sh init >/dev/null
NOSEED=1 TESTENV=b tools/testenv.sh init >/dev/null
tools/testenv.sh start >/dev/null
TESTENV=b tools/testenv.sh start >/dev/null
A=$(tools/testenv.sh id)
B=$(TESTENV=b tools/testenv.sh id)
mkdir -p "$STATE"
ME=$("$BIN" id --state "$STATE" | tail -1)
tools/testenv.sh add-device "$ME" >/dev/null
TESTENV=b tools/testenv.sh add-device "$ME" tcp://127.0.0.1:22010 >/dev/null

write_config() { # $1: 1 = also know device B; $2: ignore; $3: versioning; $4: keep
    {
        echo "device_name = multi-test"
        echo "gui_port = $GUI"
        echo "auto_exit = 0"
        echo "device1.id = $A"
        echo "device1.address = 127.0.0.1:22001"
        if [ "$1" = 1 ]; then
            echo "device2.id = $B"
            echo "device2.address = dynamic"
        fi
        echo "folder1.id = 3ds-test"
        echo "folder1.path = $ROOT/$MINE"
        echo "folder1.type = sendreceive"
        echo "folder1.rescan = 5"
        echo "folder1.ignore = $2"
        echo "folder1.versioning = $3"
        echo "folder1.keep = $4"
    } > "$STATE/config.ini"
}

run_for() { # seconds; leaves the log in $LOG
    LOG=$("$BIN" run --state "$STATE" --seconds "$1" --listen 22010 --rescan-seconds 5 2>&1)
}

echo "== 1. A only; B calls in but is unknown =="
write_config 0 "compressible.txt" simple 1
( sleep 25; curl -fsS "http://127.0.0.1:$GUI/api/status" > testenv/m-status.json ) &
run_for 35
wait
check '[ -f "$MINE/hello.txt" ] && [ -f "$MINE/sub/multi-block.bin" ]' "files from A arrived"
check 'cmp -s "$A_DIR/sub/multi-block.bin" "$MINE/sub/multi-block.bin"' "multi-block file intact"
check '[ ! -e "$MINE/compressible.txt" ]' "ignored file (ignore pattern) not taken"
check 'grep -q "$B" testenv/m-status.json' "B shows up as 'wants to connect' on the page"
check 'echo "$LOG" | grep -q "wants to connect"' "log says B wants to connect"

echo "== 2. A and B known: files pass A -> us -> B =="
write_config 1 "compressible.txt" simple 1
run_for 90
check 'echo "$LOG" | grep -q "connected to us"' "B connected to us (incoming)"
check '[ -f "$B_DIR/hello.txt" ] && cmp -s "$A_DIR/sub/multi-block.bin" "$B_DIR/sub/multi-block.bin"' "A's files reached B through us"
check '[ ! -e "$B_DIR/compressible.txt" ]' "ignored file not passed on"

echo "== 3. Versioning: simple, keep 1 =="
echo "change one" > "$A_DIR/hello.txt"; tools/testenv.sh scan >/dev/null
run_for 25
echo "change two" > "$A_DIR/hello.txt"; tools/testenv.sh scan >/dev/null
run_for 25
check 'grep -q "change two" "$MINE/hello.txt"' "newest version arrived"
N=$(ls "$STATE/versions/3ds-test/" 2>/dev/null | grep -c '^hello~.*\.txt$')
check '[ "$N" = 1 ]' "simple keep 1: exactly one old copy kept (found $N)"

echo "== 4. Versioning: none =="
write_config 1 "compressible.txt" none 1
rm -rf "$STATE/versions"
echo "change three" > "$A_DIR/hello.txt"; tools/testenv.sh scan >/dev/null
run_for 25
check 'grep -q "change three" "$MINE/hello.txt"' "change arrived"
check '[ -z "$(ls "$STATE/versions/3ds-test/" 2>/dev/null)" ]' "versioning none: no old copies"

echo "== 5. A rename that only changes upper/lowercase =="
echo "case test" > "$A_DIR/case-file.txt"; tools/testenv.sh scan >/dev/null
run_for 25
mv "$A_DIR/case-file.txt" "$A_DIR/tmp-case.txt" && mv "$A_DIR/tmp-case.txt" "$A_DIR/CASE-File.txt"
tools/testenv.sh scan >/dev/null
run_for 30
check 'ls "$MINE" | grep -qx "CASE-File.txt"' "renamed file is here under its new name"
check 'grep -q "case test" "$MINE/CASE-File.txt" 2>/dev/null' "its content survived"
check '! ls "$MINE" | grep -q "sync-conflict"' "no conflict copies"

echo
echo "RESULT: $PASS passed, $FAIL failed"
[ "$FAIL" = 0 ]
