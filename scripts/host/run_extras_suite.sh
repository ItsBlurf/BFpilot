#!/usr/bin/env bash
# Host suite for the 0.5.0 extras: fresh fixture tree, TLS fixture, fake loader,
# host server, then the API test. Usage: bash scripts/host/run_extras_suite.sh [BIN]
set -euo pipefail
# Keep test processes and mounts private, including on early failure.
if [[ $$ != 1 ]]; then
  exec unshare --mount --pid --fork --mount-proc --kill-child bash "$0" "$@"
fi
repo="$(cd "$(dirname "$0")/../.." && pwd)"
bin="${1:-/tmp/bfhost/bfpilot-host}"
work=$(mktemp -d /tmp/bfextras.XXXXXX)
echo "Extras logs in $work"
mkdir "$work/fake"
other=$(mktemp /dev/shm/bf-other.XXXXXX)
trap 'rm -f -- "$other"' EXIT
python3 "$repo/scripts/host/make_fixture.py" "$work/fix" --all-features >/dev/null
# A package that lives on another drive but shows up in this folder.
cp "$work/fix/data/pkg/Fixture Data Game.pkg" "$other"
touch "$work/fix/data/pkg/Other Drive.pkg"
mount --bind "$other" "$work/fix/data/pkg/Other Drive.pkg"
# A small drive for the space check of folder copies.
mkdir "$work/fix/data/plan-small"; mount -t tmpfs -o size=20m none "$work/fix/data/plan-small"
# Processes the fake console reports: loader, a system service, a foreign payload.
# Shaped like a real 11.60 console: Sony services include .elf names.
printf '%s\n' "1 0 0 4096 mini-syscore.elf term" "55 1 0 4096 SceSysCore.elf term" \
  "57 55 0 8192 AgcCompositor.elf term" "75 55 0 2048 fs_cleaner.elf term" \
  "70 55 0 4096 SceRedisServer term" "200 55 0 8192 SceShellUI term" \
  "86 1 0 4096 pldmgr.elf term" "100 70 0 4096 elfldr.elf term" \
  "300 100 0 2048 payload.elf term" > "$work/fake/procs.txt"
python3 "$repo/scripts/host/tls_fixture.py" "$work/tls" 18443 18444 > "$work/tls.log" 2>&1 &
python3 "$repo/scripts/host/fake_elfldr.py" "$work/fake" 9021 > "$work/elfldr.log" 2>&1 &
loader=$!
python3 "$repo/scripts/host/fake_dns.py" 15353 "$work/dns-queries.txt" > "$work/dns.log" 2>&1 &
for i in $(seq 1 50); do grep -q "tls fixture" "$work/tls.log" 2>/dev/null && break; sleep 0.2; done
export BFPILOT_FAKE_DIR="$work/fake" BFPILOT_TEST_CA="$work/tls/ca.pem" BFPILOT_TEST_CONNECT_TO="::127.0.0.1:18443" \
  BFPILOT_TEST_SYSTEM_DNS_FAIL=1 BFPILOT_TEST_DNS_SERVER=127.0.0.1:15353
bash "$repo/scripts/host/run_host.sh" "$bin" "$work/fix" "$work/server.log" &
server=$!
for i in $(seq 1 50); do curl -fs -o /dev/null http://127.0.0.1:5905/api/status && break; sleep 0.2; done
curl -fsS -m 3 -o /dev/null http://127.0.0.1:5905/api/status
rc=0
python3 "$repo/scripts/host/test_api_extras.py" "$work/fix" "$work/fake" "$work/tls" || rc=$?
python3 "$repo/scripts/host/test_api_more.py" "$work/fix" "$work/fake" || rc=1
python3 "$repo/scripts/host/test_permission_api.py" "$work/fix" || rc=1
python3 "$repo/scripts/host/test_fullscreen.py" "$work/fix" "$work/fake" || rc=1
python3 "$repo/scripts/host/test_batch.py" "$work/fix" || rc=1
python3 "$repo/scripts/host/test_copy_plan.py" "$work/fix" || rc=1
python3 "$repo/scripts/host/test_action_integrity.py" "$work/fix" || rc=1
python3 "$repo/scripts/host/test_github_dns.py" "$work/dns-queries.txt" || rc=1
kill "$server" "$loader"
wait "$server" || [[ $? == 143 ]]
wait "$loader" || [[ $? == 143 ]]
python3 "$repo/scripts/host/test_autoload.py" "$bin" "$work/fix" "$work/fake" "$repo" || rc=1
python3 "$repo/scripts/host/test_features.py" "$bin" "$work/fix" "$work/fake" "$repo" || rc=1
python3 "$repo/scripts/host/test_shutdown.py" "$bin" "$work/fix" "$repo" || rc=1
python3 "$repo/scripts/host/test_webdav_login.py" "$bin" "$repo" || rc=1
python3 "$repo/scripts/host/test_move_sync.py" "$bin" "$repo" || rc=1
python3 "$repo/scripts/host/test_drive_guard.py" "$bin" "$repo" || rc=1
python3 "$repo/scripts/host/test_delete_drive.py" "$bin" "$repo" || rc=1
python3 "$repo/scripts/host/test_upload_receipts.py" "$bin" "$repo" || rc=1
python3 "$repo/scripts/host/test_silent_sender.py" "$bin" "$repo" || rc=1
python3 "$repo/scripts/host/test_same_storage.py" "$bin" "$repo" || rc=1
python3 "$repo/scripts/host/test_net_lists.py" "$bin" "$repo" || rc=1
umount "$work/fix/data/pkg/Other Drive.pkg" "$work/fix/data/plan-small"
echo "suite rc=$rc (logs in $work)"
exit $rc
