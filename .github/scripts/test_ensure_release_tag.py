"""Check versioned release tags using a local Git remote."""

from pathlib import Path
import subprocess
import tempfile
import unittest


SCRIPT = Path(__file__).with_name("ensure_release_tag.sh").resolve()


class ReleaseTagTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.remote = self.root / "remote.git"
        self.git("init", "--bare", str(self.remote))
        self.git("init", "-b", "main")
        self.git("config", "user.name", "test")
        self.git("config", "user.email", "test@example.invalid")
        self.git("remote", "add", "origin", str(self.remote))
        self.git("commit", "--allow-empty", "-m", "upstream")
        self.git("push", "origin", "main")
        self.git("checkout", "-b", "fixes")
        self.git("commit", "--allow-empty", "-m", "release source")
        self.tag = "v1.7.7-20261128"

    def git(self, *args):
        return subprocess.run(["git", *args], cwd=self.root, check=True,
                              capture_output=True, text=True).stdout.strip()

    def ensure_tag(self):
        return subprocess.run(["bash", SCRIPT, self.tag], cwd=self.root, capture_output=True)

    def test_new_tag_uses_build_commit_and_can_be_retried(self):
        for _ in range(2):
            self.ensure_tag().check_returncode()
        self.assertEqual(self.git("--git-dir", str(self.remote), "rev-parse", self.tag),
                         self.git("rev-parse", "HEAD"))

    def test_annotated_tag_on_same_commit_is_preserved(self):
        self.git("tag", "-a", self.tag, "-m", "release")
        self.git("push", "origin", self.tag)
        self.ensure_tag().check_returncode()
        self.assertEqual(self.git("--git-dir", str(self.remote), "rev-parse", self.tag),
                         self.git("rev-parse", self.tag))

    def test_conflicting_tag_stops_publication(self):
        self.git("tag", self.tag, "main")
        self.git("push", "origin", self.tag)
        self.assertNotEqual(self.ensure_tag().returncode, 0)
        self.assertEqual(self.git("--git-dir", str(self.remote), "rev-parse", self.tag),
                         self.git("rev-parse", "main"))
