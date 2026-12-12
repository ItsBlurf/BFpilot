#!/usr/bin/env bash
# Host suite for the 0.5.0 extras: fresh fixture tree, TLS fixture, fake loader,
# host server, then the API test. Usage: bash scripts/host/run_extras_suite.sh [BIN]
set -uo pipefail
repo="$(cd "$(dirname "$0")/../.." && pwd)"
bin="${1:-/tmp/bfhost/bfpilot-host}"
work=/tmp/bfextras
pkill -x bfpilot-host 2>/dev/null; pkill -f tls_fixture.py 2>/dev/null; pkill -f fake_elfldr.py 2>/dev/null
sleep 0.5
rm -rf "$work"; mkdir -p "$work/fake"
python3 "$repo/scripts/host/make_fixture.py" "$work/fix" >/dev/null
# Processes the fake console reports: loader, a system service, a foreign payload.
printf '%s\n' "100 1 0 4096 elfldr.elf term" "200 1 0 8192 SceShellUI term" \
  "300 1 0 2048 payload.elf term" > "$work/fake/procs.txt"
python3 "$repo/scripts/host/tls_fixture.py" "$work/tls" 18443 18444 > "$work/tls.log" 2>&1 &
python3 "$repo/scripts/host/fake_elfldr.py" "$work/fake" 9021 > "$work/elfldr.log" 2>&1 &
for i in $(seq 1 50); do grep -q "tls fixture" "$work/tls.log" 2>/dev/null && break; sleep 0.2; done
export BFPILOT_FAKE_DIR="$work/fake" BFPILOT_TEST_CA="$work/tls/ca.pem" BFPILOT_TEST_CONNECT_TO="::127.0.0.1:18443"
bash "$repo/scripts/host/run_host.sh" "$bin" "$work/fix" "$work/server.log" &
for i in $(seq 1 50); do curl -s -o /dev/null http://127.0.0.1:5905/api/status && break; sleep 0.2; done
python3 "$repo/scripts/host/test_api_extras.py" "$work/fix" "$work/fake" "$work/tls"; rc=$?
python3 "$repo/scripts/host/test_api_more.py" "$work/fix" "$work/fake" || rc=1
pkill -x bfpilot-host; sleep 0.5
python3 "$repo/scripts/host/test_autoload.py" "$bin" "$work/fix" "$work/fake" "$repo" || rc=1
pkill -x bfpilot-host; pkill -f tls_fixture.py; pkill -f fake_elfldr.py
echo "suite rc=$rc (logs in $work)"
exit $rc
