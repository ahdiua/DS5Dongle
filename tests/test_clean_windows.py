"""Exercise the cleanup preflight on disposable repositories, always with -WhatIf."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

SCRIPT = Path(__file__).resolve().parents[1] / "tools" / "clean-windows.ps1"


@unittest.skipUnless(shutil.which("pwsh") and shutil.which("git"), "requires PowerShell 7 and Git")
class CleanupTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name)
        self.profile = root / "profile"
        self.clone = self.profile / ".ds5-build" / "DS5Dongle"
        self.clone.mkdir(parents=True)
        checkout = root / "checkout [test]"
        self.script = checkout / "tools" / SCRIPT.name
        self.script.parent.mkdir(parents=True)
        shutil.copyfile(SCRIPT, self.script)
        self.firmware = self.script.with_name("ds5-bridge.uf2")
        self.firmware.touch()
        self.build = checkout / "build"
        self.build.mkdir()
        (checkout / "src").mkdir()
        (checkout / "src" / "main.cpp").touch()
        self.cmake = checkout / "CMakeLists.txt"
        self.cmake.write_text("project(ds5-bridge C CXX ASM)\n")
        self.env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
        self.env.update(USERPROFILE=str(self.profile), GIT_CONFIG_GLOBAL=os.devnull,
                        GIT_CONFIG_NOSYSTEM="1")

    def git(self, *args):
        subprocess.run(["git", "-c", "user.name=Test", "-c", "user.email=test@example.org", *args],
                       check=True, cwd=self.clone, env=self.env, capture_output=True)

    def init_clone(self, remote=True):
        self.git("init", "-b", "main")
        self.git("commit", "--allow-empty", "-m", "baseline")
        if remote:
            self.git("update-ref", "refs/remotes/origin/main", "HEAD")

    def preview(self, *args, refused=None):
        run = subprocess.run(["pwsh", "-NoProfile", "-NonInteractive", "-File",
                              str(self.script), "-WhatIf", *args], env=self.env,
                             capture_output=True, encoding="utf-8", errors="replace")
        self.assertTrue(self.firmware.exists() and self.build.is_dir() and self.clone.is_dir())
        if refused:
            self.assertNotEqual(run.returncode, 0, run.stdout)
            self.assertIn(refused, run.stderr)
            # No action may be offered before *all* checks have succeeded.
            self.assertNotIn("Remove ", run.stdout)
        else:
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertIn("Cleanup preview complete", run.stdout)
        return run.stdout

    def test_project_identity(self):
        self.assertIn("Remove repository build directory", self.preview())
        self.cmake.write_text("project(ds5-bridge-other CXX)\n")
        self.assertNotIn("Remove repository build directory", self.preview())

    def test_missing_or_unverifiable_history(self):
        self.preview("-All", refused=".git")
        self.init_clone(remote=False)
        self.preview("-Dependencies", refused="remote-tracking")
        self.git("update-ref", "refs/remotes/origin/main", "HEAD")
        self.assertIn("Remove builder dependency environment", self.preview("-All"))

    def test_git_failure_stops_preflight(self):
        self.init_clone()
        (self.clone / ".git" / "index").write_bytes(b"bad index")
        self.preview("-All", refused="Could not verify")

    def test_unpushed_branch_and_detached_head(self):
        self.init_clone()
        self.git("switch", "-c", "local")
        self.git("commit", "--allow-empty", "-m", "local work")
        self.git("switch", "main")
        self.preview("-All", refused="Commit")
        self.git("update-ref", "refs/remotes/origin/local", "local")
        self.git("switch", "--detach")
        self.preview("-Dependencies")
        self.git("commit", "--allow-empty", "-m", "detached work")
        self.preview("-Dependencies", refused="Commit")

    def test_dirty_stashed_and_forced(self):
        self.init_clone()
        (self.clone / "work.txt").write_text("only copy")
        self.preview("-All", refused="uncommitted")
        self.git("stash", "push", "--include-untracked")
        self.preview("-All", refused="stash")
        self.assertIn("Remove builder dependency environment", self.preview("-Force", "-All"))

    def test_force_does_not_bypass_path_checks(self):
        self.firmware.with_name("ds5-bridge-debug.uf2").mkdir()
        self.preview("-Force", "-All", refused="Unexpected")


if __name__ == "__main__":
    unittest.main()
