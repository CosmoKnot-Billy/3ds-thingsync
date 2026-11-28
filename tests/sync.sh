#!/bin/bash
# End-to-end tests for the sync client (Phases 1 and 2): the Mac build
# against a throwaway two-way Syncthing (tools/testenv.sh). Never touches
# the real Syncthing or any real saves. Starts from a fresh testenv/.
#
# "Our side" = testenv/c1 (what the 3DS will be).
# "Their side" = testenv/st-folder (the test Syncthing's copy).
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
ENV=testenv
BIN=build/mac/st3ds
STATE=$ENV/c1-state
OURS=$ENV/c1
THEIRS=$ENV/st-folder
PASS=0
FAIL=0

ok()  { echo "  PASS: $*"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL: $*"; FAIL=$((FAIL + 1)); }

run() {
    LAST=$("$BIN" sync --state "$STATE" --dir "$OURS" --port 22001 \
           --peer "$PEER" --folder 3ds-test 2>&1)
    CODE=$?
    LAST_ALL=$LAST
}

# Pulls one number out of the summary line.
num() {
    local LAST
    LAST=$(echo "$LAST_ALL" | grep -E "^(DONE|PROBLEM):")
    case "$1" in
        sent_new)     echo "$LAST" | sed -nE 's/.*sent ([0-9]+) new.*/\1/p' ;;
        sent_changed) echo "$LAST" | sed -nE 's/.*new, ([0-9]+) changed.*/\1/p' ;;
        sent_deleted) echo "$LAST" | sed -nE 's/.*changed, ([0-9]+) deleted.*/\1/p' ;;
        received)     echo "$LAST" | sed -nE 's/.*received ([0-9]+) files.*/\1/p' ;;
        deletions)    echo "$LAST" | sed -nE 's/.* ([0-9]+) deletions.*/\1/p' ;;
        matched)      echo "$LAST" | sed -nE 's/.* ([0-9]+) matched.*/\1/p' ;;
        conflicts)    echo "$LAST" | sed -nE 's/.* ([0-9]+) conflicts.*/\1/p' ;;
        served)       echo "$LAST" | sed -nE 's/.*served ([0-9]+) blocks.*/\1/p' ;;
        failed)       echo "$LAST" | sed -nE 's/.* ([0-9]+) failed.*/\1/p' ;;
    esac
}

expect() { # expect FIELD VALUE
    local got
    got=$(num "$1")
    if [ "$got" = "$2" ]; then ok "$1 = $2"; else bad "$1 = '$got', wanted $2"; echo "$LAST" | sed 's/^/      /'; fi
}

expect_done() {
    if [ $CODE -eq 0 ] && echo "$LAST" | grep -q "^DONE"; then ok "sync finished cleanly"
    else bad "sync did not finish cleanly"; echo "$LAST" | sed 's/^/      /'; fi
}

same_tree() { # compares both sides, treating Unicode spellings of a name alike
    python3 -I - "$THEIRS" "$OURS" <<'EOF'
import os, sys, unicodedata, hashlib
def tree(root):
    out = {}
    for d, dirs, files in os.walk(root):
        for n in dirs + files:
            p = os.path.join(d, n)
            rel = unicodedata.normalize("NFC", os.path.relpath(p, root))
            if rel.startswith(".st") or "/.syncthing." in "/" + rel: continue
            out[rel] = None if os.path.isdir(p) else hashlib.sha256(open(p, "rb").read()).hexdigest()
    return out
a, b = tree(sys.argv[1]), tree(sys.argv[2])
if a != b:
    for k in sorted(set(a) | set(b)):
        if a.get(k, "missing") != b.get(k, "missing"):
            print("      differs:", k, "(theirs:", "dir" if a.get(k, 1) is None else ("missing" if k not in a else "file"),
                  ", ours:", "dir" if b.get(k, 1) is None else ("missing" if k not in b else "file") + ")")
    sys.exit(1)
EOF
}

check_same() { same_tree && ok "$1" || bad "$1"; }

completion() { # Syncthing's view of how in-sync our device is (100 = up to date)
    local key
    key=$(sed -n 's:.*<apikey>\(.*\)</apikey>.*:\1:p' $ENV/st-home/config.xml)
    curl -fsS -H "X-API-Key: $key" \
        "http://127.0.0.1:8385/rest/db/completion?folder=3ds-test&device=$ME" |
        python3 -I -c "import json,sys; print(int(json.load(sys.stdin)['completion']))"
}

count_conflicts() { find "$1" -name '*.sync-conflict-*' | wc -l | tr -d ' '; }

echo "== setup: fresh throwaway Syncthing (two-way folder)"
tools/testenv.sh reset >/dev/null
tools/testenv.sh init >/dev/null && tools/testenv.sh start >/dev/null || { echo "testenv failed"; exit 1; }
PEER=$(tools/testenv.sh id)
ME=$("$BIN" id --state "$STATE")
mkdir -p "$OURS"

echo "== 1. unknown device gets a helpful message"
run
[ $CODE -ne 0 ] && echo "$LAST" | grep -q "doesn't" && ok "refused with explanation" || bad "unknown device: $LAST"

echo "== 2. first sync: everything comes over"
tools/testenv.sh add-device "$ME" >/dev/null
sleep 1
run
expect_done; expect received 7; expect sent_new 0
check_same "both sides identical"
echo "$LAST" | grep -qE "\(([1-9][0-9]*) LZ4" && ok "LZ4-compressed messages decoded" || bad "no LZ4 messages seen"
[ "$(completion)" = 100 ] && ok "Syncthing shows this device 100% in sync" || bad "Syncthing completion is $(completion)"

echo "== 3. nothing changed: nothing moves"
run
expect_done; expect received 0; expect sent_new 0; expect sent_changed 0

echo "== 4. new file on our side reaches Syncthing"
echo "a save made on the 3DS" > "$OURS/from-3ds.sav"
mkdir -p "$OURS/new-folder" && echo "nested" > "$OURS/new-folder/inner.txt"
run
expect_done; expect sent_new 3
check_same "Syncthing has our new files"
[ "$(completion)" = 100 ] && ok "still 100% in sync" || bad "completion $(completion)"

echo "== 5. edited file on our side reaches Syncthing"
sleep 1; echo "more progress" >> "$OURS/from-3ds.sav"
run
expect_done; expect sent_changed 1
check_same "Syncthing has the edit"

echo "== 6. a file touched but not changed is not re-sent"
touch "$OURS/hello.txt"
run
expect_done; expect sent_changed 0

echo "== 7. deleted file on our side is deleted at Syncthing"
rm "$OURS/new-folder/inner.txt"; rmdir "$OURS/new-folder"
run
expect_done; expect sent_deleted 2
check_same "deleted there too"

echo "== 8. edit on Syncthing's side comes to us, old copy kept"
sleep 1; echo "edited on the Mac" >> "$THEIRS/hello.txt"; tools/testenv.sh scan
run
expect_done; expect received 1
check_same "we have the edit"
ls $STATE/versions/*/hello~*.txt >/dev/null 2>&1 && ok "old hello.txt kept in versions/" || bad "no backup"

echo "== 9. delete on Syncthing's side comes to us, old copy kept"
rm "$THEIRS/one-block.bin"; tools/testenv.sh scan
run
expect_done; expect deletions 1
check_same "deleted here too"
ls $STATE/versions/*/one-block~*.bin >/dev/null 2>&1 && ok "deleted file kept in versions/" || bad "not kept"

echo "== 10. conflict, ours newer: ours wins, theirs kept as a conflict copy"
echo "Mac version" > "$THEIRS/compressible.txt"; tools/testenv.sh scan
sleep 2; echo "3DS version" > "$OURS/compressible.txt"
run; run   # second run settles the conflict copy both ways
expect_done
check_same "both sides agree"
[ "$(cat "$OURS/compressible.txt")" = "3DS version" ] && ok "newer edit (ours) kept the name" || bad "wrong winner: $(cat "$OURS/compressible.txt")"
[ "$(count_conflicts "$OURS")" = 1 ] && [ "$(count_conflicts "$THEIRS")" = 1 ] && ok "exactly one conflict copy each side" || bad "conflict copies: ours $(count_conflicts "$OURS"), theirs $(count_conflicts "$THEIRS")"
grep -q "Mac version" "$OURS"/compressible.sync-conflict-*.txt 2>/dev/null && ok "conflict copy holds the other edit" || bad "conflict copy content"

echo "== 11. conflict, theirs newer: theirs wins, ours kept as a conflict copy"
echo "3DS edit B" > "$OURS/sub/deeper/nested.txt"
sleep 2; echo "Mac edit B" > "$THEIRS/sub/deeper/nested.txt"; tools/testenv.sh scan
run
expect conflicts 1
run
expect_done
check_same "both sides agree"
[ "$(cat "$OURS/sub/deeper/nested.txt")" = "Mac edit B" ] && ok "newer edit (theirs) kept the name" || bad "wrong winner"
ls "$OURS"/sub/deeper/nested.sync-conflict-*.txt >/dev/null 2>&1 && grep -q "3DS edit B" "$OURS"/sub/deeper/nested.sync-conflict-*.txt && ok "our edit kept as conflict copy" || bad "our edit lost"

echo "== 12. same new file made on both sides: no conflict copy"
before=$(count_conflicts "$OURS")
echo "identical" > "$OURS/twin.txt"; echo "identical" > "$THEIRS/twin.txt"; tools/testenv.sh scan
run
expect_done
[ "$(count_conflicts "$OURS")" = "$before" ] && ok "no new conflict copy" || bad "made a needless conflict copy"
check_same "both sides agree"

echo "== 13. big file from our side (20 MB = 153 blocks of 128 KiB)"
head -c 20000000 /dev/urandom > "$OURS/big.bin"
run
expect_done
[ "$(num served)" -ge 153 ] 2>/dev/null && ok "served $(num served) blocks" || bad "served $(num served) blocks"
check_same "Syncthing has the big file"

echo "== 14. lost index.db: starts over without conflict copies"
before=$(count_conflicts "$OURS")
rm "$STATE"/index-*.db
run; run
expect_done
[ "$(count_conflicts "$OURS")" = "$before" ] && [ "$(count_conflicts "$THEIRS")" = "$before" ] && ok "no needless conflict copies" || bad "conflict copies appeared"
check_same "both sides agree"
[ "$(completion)" = 100 ] && ok "Syncthing shows 100% again" || bad "completion $(completion)"

echo "== 15a. setup helper: list the folders Syncthing shares with us"
FL=$("$BIN" folders --state "$STATE" --port 22001 --peer "$PEER" 2>&1)
echo "$FL" | grep -q "^FOLDER 3ds-test" && ok "folder list shows 3ds-test" || bad "folder list: $FL"
"$BIN" selftest-discovery >/dev/null && ok "discovery packet parser" || bad "discovery parser"

echo "== 15b. folder unshared: clear message, nothing touched"
tools/testenv.sh unshare "$ME" >/dev/null
sleep 1
snap=$(find "$OURS" -type f -exec shasum {} + | sort)
run
[ $CODE -ne 0 ] && echo "$LAST" | grep -q "has not shared folder" && ok "refused with explanation" || bad "unshared: $LAST"
[ "$(find "$OURS" -type f -exec shasum {} + | sort)" = "$snap" ] && ok "local files untouched" || bad "local files changed"

echo "== 16. Syncthing's log: no protocol errors or sequence anomalies from us"
if grep -iE "protocol error|anomal|unmarshal|mismatching index|out of sync with reality" $ENV/st.log; then
    bad "see lines above"
else
    ok "clean"
fi

tools/testenv.sh stop >/dev/null
echo
echo "RESULT: $PASS passed, $FAIL failed"
[ $FAIL -eq 0 ]
