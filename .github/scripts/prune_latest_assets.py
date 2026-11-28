#!/usr/bin/env python3
"""Keep the rolling latest release's CrossDesk installers in sync with a build."""

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import time


# Early builds omitted the v prefix and used x86_64 or beta/commit suffixes.
INSTALLER = re.compile(
    r"crossdesk-(?:virtual-desktop-xfce-linux|linux|macos|win|android|ios)-"
    r"[a-z0-9_-]+-v?[0-9]+(?:\.[0-9]+)+(?:-[a-zA-Z0-9.]+)*\.(?:apk|deb|exe|pkg|zip)"
)


def prune_latest_assets(repository, directory):
    expected = {path.name: path.stat().st_size for path in directory.iterdir() if path.is_file()}
    if not expected:
        raise ValueError("Release artifact directory is empty")

    releases = f"repos/{repository}/releases"
    release_id = int(subprocess.check_output(["gh", "api", f"{releases}/tags/latest", "--jq", ".id"]))
    # Snapshot every page before deleting anything: deletions shift offset-based pages.
    pages = json.loads(subprocess.check_output([
        "gh", "api", f"{releases}/{release_id}/assets?per_page=100", "--paginate", "--slurp",
    ]))
    assets = {asset["name"]: asset for page in pages for asset in page}
    for name, size in expected.items():
        asset = assets.get(name)
        if not asset or asset["state"] != "uploaded" or asset["size"] != size:
            raise ValueError(f"Current release artifact is missing or incomplete on latest: {name}")

    for name, asset in assets.items():
        if name not in expected and INSTALLER.fullmatch(name):
            subprocess.run(["gh", "api", "--method", "DELETE", f"{releases}/assets/{asset['id']}"],
                           check=True)
            # Space mutations for the initial cleanup of hundreds of historical installers.
            time.sleep(1)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("artifacts", type=Path)
    prune_latest_assets(os.environ["GITHUB_REPOSITORY"], parser.parse_args().artifacts)
