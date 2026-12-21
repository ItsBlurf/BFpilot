"""Routine file and action regressions. Use an isolated all-features PC host."""

from pathlib import Path
import subprocess
import sys
from urllib.parse import urlsplit

from ui_harness import URL
from ui_permissions import api

if __name__ == "__main__":
    if (
        not __debug__
        or urlsplit(URL).hostname != "127.0.0.1"
        or not api("status")["version"].endswith("-host")
    ):
        sys.exit("Requires an isolated loopback test server")
    for name in (
        "ui_pending_actions",
        "ui_action_integrity",
        "ui_permissions_dialog",
        "ui_permissions",
        "ui_integrity",
        "ui_file_workflow",
    ):
        print("Running", name, flush=True)
        subprocess.run(
            [sys.executable, "-B", Path(__file__).with_name(name + ".py")], check=True
        )
