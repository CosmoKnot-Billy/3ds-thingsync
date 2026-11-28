#!/bin/bash
# Phase 4 tests: several folders in one session, folder rules (include
# patterns), receive-only mirrors, and RetroArch save-state conversion.
# Mac build against a throwaway Syncthing (tools/testenv.sh); never touches
# the real Syncthing or real saves. Starts from a fresh testenv/.
#
# Mirrors a typical GBA setup in miniature:
#   "roms"  = a ROM folder with extras (patches, notes, screenshots, a
#             subfolder); we take only top-level *.gba, receive only.
#   "saves" = RetroArch saves + states; we take .srm and numbered states,
#             two-way, states stored the way gpSP-3D writes them.
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
ENV=testenv
BIN=build/mac/st3ds
STATE=$ENV/f-state
MY_ROMS=$ENV/f-roms
MY_SAVES=$ENV/f-saves
TH_ROMS=$ENV/st-roms
TH_SAVES=$ENV/st-saves
INC_SAVES='*.srm;*.state;*.state?;*.state??'
PASS=0
FAIL=0

ok()  { echo "  PASS: $*"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL: $*"; FAIL=$((FAIL + 1)); }
check() { if eval "$1"; then ok "$2"; else bad "$2"; fi; }

run() {
    LAST=$("$BIN" sync --state "$STATE" --port 22001 --peer "$PEER" \
           --fspec "roms|$MY_ROMS|receive-only|*.gba" \
           --fspec "saves|$MY_SAVES|two-way|$INC_SAVES|retroarch-states" 2>&1)
    CODE=$?
}

num() { echo "$LAST" | grep -E "^(DONE|PROBLEM):" | sed -nE "s/.*[ ,]([0-9]+) $1.*/\1/p" | head -1; }

expect_done() {
    if [ $CODE -eq 0 ] && echo "$LAST" | grep -q "^DONE"; then ok "sync finished cleanly"
    else bad "sync did not finish cleanly"; echo "$LAST" | sed 's/^/      /'; fi
}

key() { sed -n 's:.*<apikey>\(.*\)</apikey>.*:\1:p' $ENV/st-home/config.xml; }
api() { curl -fsS -H "X-API-Key: $(key)" "http://127.0.0.1:8385$1"; }
completion() {
    api "/rest/db/completion?folder=$1&device=$ME" |
        python3 -I -c "import json,sys; print(int(json.load(sys.stdin)['completion']))"
}
rescan() { curl -fsS -X POST -H "X-API-Key: $(key)" "http://127.0.0.1:8385/rest/db/scan?folder=$1"; }

# RetroArch state helpers: wrap / unwrap the "RASTATE" container.
wrap() { python3 -I - "$1" "$2" <<'EOF'
import sys, struct
d = open(sys.argv[1], "rb").read()
pad = (len(d) + 7) & ~7
out = b"RASTATE\x01" + b"MEM " + struct.pack("<I", len(d)) + d + b"\0" * (pad - len(d)) + b"END " + struct.pack("<I", 0)
open(sys.argv[2], "wb").write(out)
EOF
}
same() { cmp -s "$1" "$2"; }

echo "== setup: throwaway Syncthing with a ROM folder and a saves folder"
tools/testenv.sh reset >/dev/null
tools/testenv.sh init >/dev/null && tools/testenv.sh start >/dev/null || { echo "testenv failed"; exit 1; }
PEER=$(tools/testenv.sh id)
ME=$("$BIN" id --state "$STATE")
mkdir -p "$TH_ROMS/Rom Patching" "$TH_ROMS/sub" "$TH_SAVES/gpSP" "$MY_ROMS" "$MY_SAVES"
head -c 300000 /dev/urandom > "$TH_ROMS/Alpha.gba"
head -c 200000 /dev/urandom > "$TH_ROMS/Beta.GBA"
echo "notes" > "$TH_ROMS/notes.txt"
head -c 4096 /dev/urandom > "$TH_ROMS/._Alpha.gba"   # macOS metadata junk
echo "patch" > "$TH_ROMS/Rom Patching/patch.ips"
head -c 1000 /dev/urandom > "$TH_ROMS/sub/Gamma.gba"
head -c 500 /dev/urandom > "$TH_ROMS/Alpha-220407.png"
head -c 131072 /dev/urandom > "$TH_SAVES/Alpha.srm"
head -c 425984 /dev/urandom > $ENV/payload0; wrap $ENV/payload0 "$TH_SAVES/Alpha.state"
head -c 425984 /dev/urandom > $ENV/payload1; wrap $ENV/payload1 "$TH_SAVES/Alpha.state1"
head -c 425984 /dev/urandom > $ENV/payloadA; wrap $ENV/payloadA "$TH_SAVES/Alpha.state.auto"
head -c 900 /dev/urandom > "$TH_SAVES/Alpha.state.auto.png"
cp "$TH_SAVES/Alpha.state.auto" "$TH_SAVES/gpSP/Alpha.state.auto"
# A ROM the 3DS already has (same bytes) and things only the 3DS has.
cp "$TH_ROMS/Beta.GBA" "$MY_ROMS/Beta.GBA"
echo "only on the 3DS" > "$MY_ROMS/Local Only.gba"
echo "3ds notes" > "$MY_ROMS/readme-3ds.txt"
echo "other emulator save" > "$MY_SAVES/Alpha.sav"
for f in roms:$TH_ROMS saves:$TH_SAVES; do
    tools/testenv.sh cli config folders add --id "${f%%:*}" --label "${f%%:*}" --path "$ROOT/${f#*:}" >/dev/null
    tools/testenv.sh cli config folders "${f%%:*}" fs-watcher-enabled set false >/dev/null 2>&1
done
tools/testenv.sh cli config devices add --device-id "$ME" --name "3ds-client" --addresses dynamic >/dev/null
for f in roms saves; do tools/testenv.sh cli config folders $f devices add --device-id "$ME" >/dev/null; done
sleep 2; rescan roms; rescan saves; sleep 1

echo "== 1. first sync of both folders in one session"
run
expect_done
check 'same "$TH_ROMS/Alpha.gba" "$MY_ROMS/Alpha.gba"' "ROM came over"
check 'same "$TH_ROMS/Beta.GBA" "$MY_ROMS/Beta.GBA"' "ROM we already had is still right"
check '[ "$(num matched)" -ge 1 ]' "ROM we already had wasn't downloaded again"
check '[ ! -e "$MY_ROMS/notes.txt" ] && [ ! -e "$MY_ROMS/sub" ] && [ ! -e "$MY_ROMS/Rom Patching" ] && [ ! -e "$MY_ROMS/Alpha-220407.png" ]' \
      "only top-level .gba files taken"
check '[ ! -e "$MY_ROMS/._Alpha.gba" ]' "macOS ._ junk files left out"
check 'same "$TH_SAVES/Alpha.srm" "$MY_SAVES/Alpha.srm"' "battery save came over unchanged"
check 'same $ENV/payload0 "$MY_SAVES/Alpha.state" && same $ENV/payload1 "$MY_SAVES/Alpha.state1"' \
      "states stored gpSP-3D's way (unwrapped)"
check '[ ! -e "$MY_SAVES/Alpha.state.auto" ] && [ ! -e "$MY_SAVES/gpSP" ] && [ ! -e "$MY_SAVES/Alpha.state.auto.png" ]' \
      "auto states, thumbnails and subfolders left out"
check '[ -e "$MY_ROMS/Local Only.gba" ] && [ ! -e "$TH_ROMS/Local Only.gba" ]' "3DS-only ROM kept here, not sent"
check '[ -e "$MY_ROMS/readme-3ds.txt" ] && [ -e "$MY_SAVES/Alpha.sav" ]' "files outside the rules untouched"
check '[ ! -e "$TH_SAVES/Alpha.sav" ] && [ ! -e "$TH_ROMS/readme-3ds.txt" ]' "...and not sent"
sleep 1
C1=$(completion roms); C2=$(completion saves)
check '[ "$C1" = 100 ]' "Syncthing shows the ROM folder 100% (ignored files don't count): $C1"
check '[ "$C2" = 100 ]' "Syncthing shows the saves folder 100%: $C2"

echo "== 2. nothing changed: nothing moves (conversion doesn't look like a change)"
run
expect_done
check '[ "$(num files)" = 0 ] && [ "$(echo "$LAST" | sed -nE "s/.*sent ([0-9]+) new, ([0-9]+) changed.*/\1\2/p")" = 00 ]' \
      "nothing sent or received"

echo "== 3. a state saved on the 3DS reaches the Mac in RetroArch's form"
head -c 425984 /dev/urandom > "$MY_SAVES/Alpha.state2"
cp "$MY_SAVES/Alpha.state2" $ENV/payload2
sleep 1; head -c 425984 /dev/urandom > "$MY_SAVES/Alpha.state1"; cp "$MY_SAVES/Alpha.state1" $ENV/payload1b
run
expect_done
wrap $ENV/payload2 $ENV/want2; wrap $ENV/payload1b $ENV/want1b
check 'same $ENV/want2 "$TH_SAVES/Alpha.state2"' "new state arrived wrapped"
check 'same $ENV/want1b "$TH_SAVES/Alpha.state1"' "changed state arrived wrapped"
check 'same $ENV/payload2 "$MY_SAVES/Alpha.state2"' "our copy stays unwrapped"
run
check '[ "$(echo "$LAST" | sed -nE "s/.*sent ([0-9]+) new, ([0-9]+) changed.*/\1\2/p")" = 00 ] && [ "$(num files)" = 0 ]' \
      "and it doesn't bounce back and forth"

echo "== 4. a state saved on the Mac (RetroArch) arrives unwrapped"
sleep 1
head -c 425984 /dev/urandom > $ENV/payload3; wrap $ENV/payload3 "$TH_SAVES/Alpha.state3"
rescan saves; sleep 1
run
expect_done
check 'same $ENV/payload3 "$MY_SAVES/Alpha.state3"' "state3 unwrapped here"

echo "== 5. receive only: our edits are never sent; the Mac's new copy wins"
sleep 1; echo "edited on 3DS" >> "$MY_ROMS/Alpha.gba"
run
expect_done
check '! same "$TH_ROMS/Alpha.gba" "$MY_ROMS/Alpha.gba"' "local edit kept here"
check '[ "$(stat -f %z "$TH_ROMS/Alpha.gba")" = 300000 ]' "...and not sent to the Mac"
sleep 1; head -c 300000 /dev/urandom > "$TH_ROMS/Alpha.gba"; rescan roms; sleep 1
run
expect_done
check 'same "$TH_ROMS/Alpha.gba" "$MY_ROMS/Alpha.gba"' "the Mac's new version replaced ours"
check 'ls $STATE/versions/roms/Alpha~*.gba >/dev/null 2>&1' "our edited copy was backed up first"
check '[ ! -e "$MY_ROMS/versions" ]' "backups kept outside the ROM folder"

echo "== 6. receive only: a ROM deleted on the Mac is removed here (with a backup)"
rm "$TH_ROMS/Beta.GBA"; rescan roms; sleep 1
run
expect_done
check '[ ! -e "$MY_ROMS/Beta.GBA" ] && ls $STATE/versions/roms/Beta~*.GBA >/dev/null 2>&1' "removed and backed up"

echo "== 7. a battery save edited on the 3DS reaches the Mac unchanged"
sleep 1; head -c 131072 /dev/urandom > "$MY_SAVES/Alpha.srm"
run
expect_done
check 'same "$TH_SAVES/Alpha.srm" "$MY_SAVES/Alpha.srm"' "save arrived as-is"
sleep 1
C1=$(completion roms); C2=$(completion saves)
check '[ "$C1" = 100 ] && [ "$C2" = 100 ]' "Syncthing shows both folders 100% ($C1, $C2)"

echo "== 8. staying connected: changes cross both ways without reconnecting"
"$BIN" sync --state "$STATE" --port 22001 --peer "$PEER" \
    --fspec "roms|$MY_ROMS|receive-only|*.gba" \
    --fspec "saves|$MY_SAVES|two-way|$INC_SAVES|retroarch-states" \
    --stay-seconds 20 --rescan-seconds 3 > $ENV/stay.log 2>&1 &
STAY=$!
sleep 5
head -c 131072 /dev/urandom > "$TH_SAVES/Live.srm"; rescan saves
head -c 131072 /dev/urandom > "$MY_SAVES/Fromhere.srm"
wait $STAY; CODE=$?
check '[ $CODE -eq 0 ]' "stayed connected and finished cleanly"
check 'same "$TH_SAVES/Live.srm" "$MY_SAVES/Live.srm"' "Mac's new save arrived while connected"
check 'same "$MY_SAVES/Fromhere.srm" "$TH_SAVES/Fromhere.srm"' "our new save reached the Mac while connected"
check '[ "$(grep -c "Connecting to" $ENV/stay.log)" = 1 ]' "one connection the whole time"

echo "== 9. switching to 'auto-resume = slot 0' numbering moves nothing on the Mac"
unwrap() { python3 -I - "$1" "$2" <<'PYEOF'
import sys, struct
d = open(sys.argv[1], "rb").read()
n = struct.unpack("<I", d[12:16])[0]
open(sys.argv[2], "wb").write(d[16:16 + n])
PYEOF
}
before=$(cd "$TH_SAVES" && shasum *.state* | sort)
LAST=$("$BIN" sync --state "$STATE" --port 22001 --peer "$PEER" \
       --fspec "roms|$MY_ROMS|receive-only|*.gba" \
       --fspec "saves|$MY_SAVES|two-way|$INC_SAVES;*.state.auto|retroarch-states-auto-first" 2>&1); CODE=$?
expect_done
check '[ "$(cd "$TH_SAVES" && shasum *.state* | sort)" = "$before" ]' "the Mac's states are untouched"
unwrap "$TH_SAVES/Alpha.state.auto" $ENV/u-auto; unwrap "$TH_SAVES/Alpha.state" $ENV/u-0
unwrap "$TH_SAVES/Alpha.state2" $ENV/u-2
check 'same $ENV/u-auto "$MY_SAVES/Alpha.state"' "auto-resume state is slot 0 here"
check 'same $ENV/u-0 "$MY_SAVES/Alpha.state1"' "RetroArch slot 0 is slot 1 here"
check 'same $ENV/u-2 "$MY_SAVES/Alpha.state3"' "RetroArch slot 2 is slot 3 here"
check 'ls $STATE/versions/saves/Alpha~*.state* >/dev/null 2>&1' "old-numbered states kept in versions/"
sleep 1; head -c 425984 /dev/urandom > "$MY_SAVES/Alpha.state"; cp "$MY_SAVES/Alpha.state" $ENV/p-auto
head -c 425984 /dev/urandom > "$MY_SAVES/Alpha.state5"; cp "$MY_SAVES/Alpha.state5" $ENV/p-5
LAST=$("$BIN" sync --state "$STATE" --port 22001 --peer "$PEER" \
       --fspec "roms|$MY_ROMS|receive-only|*.gba" \
       --fspec "saves|$MY_SAVES|two-way|$INC_SAVES;*.state.auto|retroarch-states-auto-first" 2>&1); CODE=$?
expect_done
wrap $ENV/p-auto $ENV/w-auto; wrap $ENV/p-5 $ENV/w-5
check 'same $ENV/w-auto "$TH_SAVES/Alpha.state.auto"' "slot 0 here became RetroArch's auto-resume state"
check 'same $ENV/w-5 "$TH_SAVES/Alpha.state4"' "slot 5 here became RetroArch slot 4"

echo "== 10. Syncthing's log: no protocol errors or sequence anomalies"
if grep -iE "protocol error|anomal|unmarshal|mismatching index|out of sync with reality" $ENV/st.log; then
    bad "see lines above"
else
    ok "clean"
fi

tools/testenv.sh stop >/dev/null
echo
echo "RESULT: $PASS passed, $FAIL failed"
[ $FAIL -eq 0 ]
