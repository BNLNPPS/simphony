"""Implement the Makefile cleanup targets for out-of-source CMake builds."""

from pathlib import Path
import shutil
import subprocess
import sys


SOURCE = Path(__file__).resolve().parents[1]


def clean_python_artifacts(directory, build):
    for path in directory.iterdir():
        if path == build or path.name in (".git", ".venv") or path.is_symlink():
            continue
        if path.is_dir():
            if any((path / marker).exists() for marker in ("pyvenv.cfg", ".git", "CMakeCache.txt")):
                continue
            if path.name == "__pycache__" or path.name.endswith(".egg-info"):
                shutil.rmtree(path)
            else:
                clean_python_artifacts(path, build)
        elif path.name.endswith((".egg-info", ".pyc", ".pyo")):
            path.unlink()


def check_cache(cache, source, build):
    expected = {"CMAKE_HOME_DIRECTORY:INTERNAL": source, "CMAKE_CACHEFILE_DIR:INTERNAL": build}
    recorded = {}
    with cache.open(encoding="utf-8", errors="surrogateescape") as stream:
        for line in stream:
            key, _, value = line.rstrip("\n").partition("=")
            if key in expected and Path(value).is_absolute():
                recorded[key] = Path(value).resolve()
    if recorded != expected:
        raise ValueError(f"{cache} does not identify {build} as a build of {source}")


def cleanup(target, directory, cmake):
    path = Path(directory)
    if not directory.strip():
        raise ValueError("BUILD_DIR is empty")
    if path.is_symlink():
        raise ValueError(f"{path} is a symlink. Set BUILD_DIR to its physical directory.")
    if not path.exists():
        return

    build = path.resolve(strict=True)
    if not build.is_dir() or build == SOURCE or build in SOURCE.parents or (build / "CMakeLists.txt").exists():
        raise ValueError(f"Refusing unsafe build directory {build}")

    cache = build / "CMakeCache.txt"
    if not cache.is_file():
        if target == "clean":
            print(f"No configured CMake build in {build}.")
        elif any(build.iterdir()):
            raise ValueError(f"Refusing nonempty directory {build} without a CMake cache")
        elif target == "distclean":
            build.rmdir()
        return

    check_cache(cache, SOURCE, build)
    if target == "clean":
        return subprocess.run([cmake, "--build", build, "--target", "clean"]).returncode
    if target == "distclean":
        shutil.rmtree(build)


if __name__ == "__main__":
    try:
        target, directory, cmake = sys.argv[1:]
        status = cleanup(target, directory, cmake)
        if target in ("clean", "distclean") and not status:
            clean_python_artifacts(SOURCE, Path(directory).resolve())
        sys.exit(status)
    except (OSError, ValueError) as error:
        sys.exit(str(error))
