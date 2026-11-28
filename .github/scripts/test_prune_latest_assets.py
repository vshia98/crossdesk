"""Regression coverage for rotating installers on the rolling release."""

import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import prune_latest_assets as prune


class LatestAssetsTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.directory = Path(temporary.name)
        self.current = "crossdesk-macos-arm64-v1.7.7-20261124.pkg"
        (self.directory / self.current).write_bytes(b"pkg")
        self.releases = "repos/test/crossdesk/releases"
        self.assets = {}
        self.deleted = []
        self.read_pages = 0
        for fn, response in (("subprocess.check_output", self.read_api),
                             ("subprocess.run", self.delete_asset), ("time.sleep", lambda _: None)):
            mocked = patch(f"prune_latest_assets.{fn}", side_effect=response)
            mocked.start()
            self.addCleanup(mocked.stop)

    def add_asset(self, id_, name, size=3, state="uploaded"):
        self.assets[id_] = dict(id=id_, name=name, size=size, state=state)

    def read_api(self, command):
        if command == ["gh", "api", f"{self.releases}/tags/latest", "--jq", ".id"]:
            return b"71\n"
        self.assertEqual(command, ["gh", "api", f"{self.releases}/71/assets?per_page=100",
                                   "--paginate", "--slurp"])
        self.read_pages += 1
        rows = list(self.assets.values())
        return json.dumps([rows[start:start + 100] for start in range(0, len(rows), 100)])

    def delete_asset(self, command, check):
        self.assertTrue(check)
        asset_id = int(command[-1].split("/")[-1])
        self.assertEqual(command, ["gh", "api", "--method", "DELETE", f"{self.releases}/assets/{asset_id}"])
        self.assets.pop(asset_id)
        self.deleted.append(asset_id)

    def test_historical_and_current_installers_across_pages(self):
        for i in range(1, 502):
            self.add_asset(i, f"crossdesk-linux-amd64-1.0.{i}-beta-cba644f.deb")
        self.add_asset(502, "crossdesk-win-x86_64-0.0.1.exe")
        self.add_asset(503, "crossdesk-virtual-desktop-xfce-linux-arm64-v1.7.6-20261112.deb")
        self.add_asset(504, "crossdesk-ios-arm64-unsigned-v1.7.6-20261112.zip")
        self.add_asset(505, "crossdesk-win-x64-portable-v1.7.6-20261112.zip")
        self.add_asset(506, "crossdesk-android-arm64-v1.7.6-20261112.apk")
        self.add_asset(507, "checksums.txt")
        self.add_asset(508, self.current)

        prune.prune_latest_assets("test/crossdesk", self.directory)
        self.assertEqual(set(self.assets), {507, 508})
        self.assertEqual(len(self.deleted), 506)
        prune.prune_latest_assets("test/crossdesk", self.directory)
        self.assertEqual(len(self.deleted), 506)
        self.assertEqual(self.read_pages, 2)

    def test_incomplete_upload_keeps_every_old_asset(self):
        self.add_asset(1, "crossdesk-macos-arm64-v1.7.6-20261112.pkg")
        for size, state in ((None, None), (1, "uploaded"), (3, "starter")):
            with self.subTest(size=size, state=state):
                if size is not None:
                    self.add_asset(2, self.current, size, state)
                with self.assertRaisesRegex(ValueError, "missing or incomplete"):
                    prune.prune_latest_assets("test/crossdesk", self.directory)
                self.assertEqual(self.deleted, [])

    def test_empty_build_cannot_prune_latest(self):
        (self.directory / self.current).unlink()
        with self.assertRaisesRegex(ValueError, "empty"):
            prune.prune_latest_assets("test/crossdesk", self.directory)
        self.assertEqual(self.read_pages, 0)
        self.assertEqual(self.deleted, [])


if __name__ == "__main__":
    unittest.main()
