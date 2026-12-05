"""Run the source Makefile's cleanup targets in a disposable checkout."""

import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory
import unittest


SOURCE = Path(__file__).resolve().parents[1]


class MakeCleanTest(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.source = Path(temp.name).resolve() / "source"
        (self.source / "scripts").mkdir(parents=True)
        shutil.copy(SOURCE / "Makefile", self.source)
        shutil.copy(SOURCE / "scripts/clean_build.py", self.source / "scripts")

    def make(self, *args, check=True):
        return subprocess.run(["make", *args], cwd=self.source, env={"PATH": os.environ["PATH"]}, check=check)

    def test_python_artifacts_without_build(self):
        artifacts = ("optiphy.egg-info/PKG-INFO", "src/old.egg-info", "src/pkg/__pycache__/module.pyc",
                     "src/pkg/loose.pyc", "src/pkg/old.pyo")
        keep = ("src/pkg/module.py", ".venv/lib/pkg.egg-info/PKG-INFO", ".venv/lib/__pycache__/pkg.pyc",
                "another-env/pyvenv.cfg", "another-env/lib/pkg.pyc", ".git/hooks/cache.pyc",
                "submodule/.git", "submodule/cache.pyc", "other-build/CMakeCache.txt", "other-build/saved.pyc")
        outside = self.source.parent / "outside"
        outside.mkdir()
        (outside / "cache.pyc").touch()
        (self.source / "linked").symlink_to(outside, target_is_directory=True)
        for target in ("clean", "distclean"):
            with self.subTest(target=target):
                for name in artifacts + keep:
                    path = self.source / name
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.touch()
                self.make(target)
                for name in artifacts + ("optiphy.egg-info", "src/pkg/__pycache__"):
                    self.assertFalse((self.source / name).exists(), name)
                for name in keep:
                    self.assertTrue((self.source / name).is_file(), name)
                self.assertTrue((outside / "cache.pyc").is_file())

    def test_cacheless_build_directory(self):
        build = self.source / "custom build"
        build.mkdir()
        (build / "saved.pyc").touch()
        loose = self.source / "loose.pyc"
        loose.touch()
        self.assertNotEqual(self.make("distclean", "BUILD_DIR=custom build", check=False).returncode, 0)
        self.assertTrue(loose.exists())
        self.make("clean", "BUILD_DIR=custom build")
        self.assertFalse(loose.exists())
        self.assertTrue((build / "saved.pyc").is_file())

    def test_distclean_with_configured_build(self):
        (self.source / "CMakeLists.txt").write_text("cmake_minimum_required(VERSION 3.22)\nproject(test NONE)\n")
        subprocess.run(["cmake", "-S", ".", "-B", "build"], cwd=self.source, check=True)
        artifact = self.source / "pkg.egg-info"
        artifact.touch()
        self.make("distclean")
        self.assertFalse((self.source / "build").exists())
        self.assertFalse(artifact.exists())


if __name__ == "__main__":
    unittest.main()
