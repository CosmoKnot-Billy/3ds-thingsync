#!/bin/bash
# A throwaway Syncthing instance for testing, completely separate from the
# real one. Everything lives in testenv/ (git-ignored):
#   testenv/st-home     its config, keys, database, log
#   testenv/st-folder   the shared test folder (fake files only)
#
# It listens on 127.0.0.1 only (BEP 22001, GUI 8385), with discovery,
# relays, NAT, usage reporting and upgrades all off.
#
#   tools/testenv.sh init            make config + test folder + test files
#   tools/testenv.sh start | stop    run / stop it in the background
#   tools/testenv.sh id              print its device ID
#   tools/testenv.sh add-device ID [ADDR]  trust our client and share the folder
#                                    (ADDR e.g. tcp://127.0.0.1:22010: it calls us)
#   tools/testenv.sh cli ARGS...     run "syncthing cli" against it
#   tools/testenv.sh reset           stop and delete testenv/ entirely
#
# TESTENV=hw tools/testenv.sh ...    a second, separate instance for testing
#   with the real 3DS: testenv-hw/, reachable from the Wi-Fi on port 22002
#   (GUI 8386, still Mac-only). The automated tests never touch it.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
if [ "${TESTENV:-}" = "hw" ]; then
    ENV="$ROOT/testenv-hw"; GUI="127.0.0.1:8386"; BEP="tcp://0.0.0.0:22002"
elif [ "${TESTENV:-}" = "b" ]; then
    # A second test Syncthing for multi-device tests (tests/multi.sh).
    ENV="$ROOT/testenv-b"; GUI="127.0.0.1:8387"; BEP="tcp://127.0.0.1:22003"
else
    ENV="$ROOT/testenv"; GUI="127.0.0.1:8385"; BEP="tcp://127.0.0.1:22001"
fi
HOME_DIR="$ENV/st-home"
FOLDER_DIR="$ENV/st-folder"
FOLDER_ID="3ds-test"
ST="${SYNCTHING:-/Applications/Syncthing.app/Contents/Resources/syncthing/syncthing}"

st_cli() { "$ST" cli --home "$HOME_DIR" "$@"; }

running() { [ -f "$ENV/st.pid" ] && kill -0 "$(cat "$ENV/st.pid")" 2>/dev/null; }

seed_files() {
    mkdir -p "$FOLDER_DIR/sub/deeper" "$FOLDER_DIR/empty-dir"
    echo "hello from the test Syncthing" > "$FOLDER_DIR/hello.txt"
    : > "$FOLDER_DIR/empty.bin"
    printf 'nested file\n' > "$FOLDER_DIR/sub/deeper/nested.txt"
    # Exactly one block (128 KiB), and several blocks with a short tail.
    head -c 131072 /dev/urandom > "$FOLDER_DIR/one-block.bin"
    head -c 3000000 /dev/urandom > "$FOLDER_DIR/sub/multi-block.bin"
    # Highly compressible, to make Syncthing use LZ4 where it can.
    yes "save data save data save data" | head -c 400000 > "$FOLDER_DIR/compressible.txt" || true
    # Names a save file might have.
    printf 'fake save\n' > "$FOLDER_DIR/$(printf 'Pok\xc3\xa9mon Emerald (USA).sav')"
}

cmd_init() {
    if [ -d "$HOME_DIR" ]; then echo "testenv already exists (use reset first)"; exit 1; fi
    mkdir -p "$ENV" "$FOLDER_DIR"
    "$ST" generate --home "$HOME_DIR" --no-port-probing >/dev/null 2>&1
    python3 -I - "$HOME_DIR/config.xml" "$FOLDER_DIR" "$FOLDER_ID" "$GUI" "$BEP" <<'EOF'
import sys, xml.etree.ElementTree as ET
path, folder_dir, folder_id, gui, bep = sys.argv[1:]
tree = ET.parse(path); root = tree.getroot()
me = root.find("device").get("id")
root.find("device").set("name", "test-syncthing")
# Drop the template folder, add our test folder shared with nobody yet.
for f in root.findall("folder"):
    root.remove(f)
f = ET.SubElement(root, "folder", {
    "id": folder_id, "label": "3DS test folder", "path": folder_dir,
    "type": "sendreceive", "rescanIntervalS": "60", "fsWatcherEnabled": "true",
    "fsWatcherDelayS": "1", "ignorePerms": "false", "autoNormalize": "true"})
ET.SubElement(f, "device", {"id": me, "introducedBy": ""})
root.find("gui/address").text = gui
o = root.find("options")
for tag, val in {"listenAddress": bep, "globalAnnounceEnabled": "false",
                 "localAnnounceEnabled": "false", "relaysEnabled": "false",
                 "natEnabled": "false", "startBrowser": "false",
                 "urAccepted": "-1", "autoUpgradeIntervalH": "0",
                 "crashReportingEnabled": "false"}.items():
    el = o.find(tag)
    if el is None:
        el = ET.SubElement(o, tag)
    el.text = val
tree.write(path)
EOF
    [ -n "${NOSEED:-}" ] || seed_files
    echo "testenv ready. Device ID: $("$ST" device-id --home "$HOME_DIR")"
}

cmd_start() {
    if running; then echo "already running"; return; fi
    "$ST" serve --home "$HOME_DIR" --no-browser --no-restart --no-upgrade \
        --gui-address "$GUI" > "$ENV/st.log" 2>&1 &
    echo $! > "$ENV/st.pid"
    for _ in $(seq 1 50); do
        if st_cli show system >/dev/null 2>&1; then echo "started (pid $(cat "$ENV/st.pid"))"; return; fi
        sleep 0.2
    done
    echo "did not come up; see testenv/st.log"; exit 1
}

cmd_stop() {
    if running; then kill "$(cat "$ENV/st.pid")"; sleep 1; fi
    rm -f "$ENV/st.pid"
    echo "stopped"
}

cmd_add_device() {
    local id="$1" addr="${2:-dynamic}"
    st_cli config devices add --device-id "$id" --name "3ds-client" \
        --addresses "$addr" 2>/dev/null || true
    st_cli config folders "$FOLDER_ID" devices add --device-id "$id" 2>/dev/null || true
    echo "device $id trusted and folder $FOLDER_ID shared with it"
}

case "${1:-}" in
    init) cmd_init ;;
    start) cmd_start ;;
    stop) cmd_stop ;;
    id) "$ST" device-id --home "$HOME_DIR" ;;
    add-device) cmd_add_device "${2:?device ID}" "${3:-dynamic}" ;;
    cli) shift; st_cli "$@" ;;
    scan) # rescan the test folder now (returns when the scan is done)
        key=$(sed -n 's:.*<apikey>\(.*\)</apikey>.*:\1:p' "$HOME_DIR/config.xml")
        curl -fsS -X POST -H "X-API-Key: $key" "http://$GUI/rest/db/scan?folder=$FOLDER_ID" ;;
    pending) # devices that tried to connect but aren't trusted yet
        key=$(sed -n 's:.*<apikey>\(.*\)</apikey>.*:\1:p' "$HOME_DIR/config.xml")
        curl -fsS -H "X-API-Key: $key" "http://$GUI/rest/cluster/pending/devices" |
            python3 -I -c "import json,sys; [print(k) for k in json.load(sys.stdin)]" ;;
    unshare) st_cli config folders "$FOLDER_ID" devices "${2:?device ID}" delete ;;
    reset) cmd_stop; rm -rf "$ENV"; echo "testenv deleted" ;;
    *) sed -n '2,17p' "$0"; exit 1 ;;
esac
