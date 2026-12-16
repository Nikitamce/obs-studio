"""Build and validate a Windows x64 OBS recorder ZIP in a clean checkout."""

import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import zipfile


ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / "build_x64"
CONFIG = "RelWithDebInfo"
OPTIONS = ("--portable", "--disable-updater", "--only-bundled-plugins")
REQUIRED = (
    "bin/64bit/obs64.exe",
    "bin/64bit/obs.dll",
    "bin/64bit/Qt6Core.dll",
    "bin/64bit/platforms/qwindows.dll",
    "core/win-capture/win-capture.dll",
    "core/win-wasapi/win-wasapi.dll",
    "core/obs-outputs/obs-outputs.dll",
    "core/obs-ffmpeg/obs-ffmpeg.dll",
    "core/obs-x264/obs-x264.dll",
    "data/obs-studio/locale/en-US.ini",
    "data/obs-studio/locale/ru-RU.ini",
)


def package(stage, output, revision):
    """Package only the fresh install tree; never collect a running instance."""
    for name in REQUIRED:
        path = stage / name
        if not path.is_file() or not path.stat().st_size:
            raise RuntimeError(f"Missing runtime file: {name}")

    launcher = (
        '@echo off\r\nsetlocal\r\n'
        'cd /d "%~dp0bin\\64bit" || exit /b 1\r\n'
        f'obs64.exe {" ".join(OPTIONS)}\r\n'
    )
    source = f"Unofficial test build\nhttps://github.com/Nikitamce/obs-studio/tree/{revision}\n"
    output.mkdir(exist_ok=False)
    archive = output / f"recorder-windows-x64-{revision[:12]}.zip"
    with zipfile.ZipFile(archive, "x", zipfile.ZIP_DEFLATED, compresslevel=5) as z:
        for path in sorted(stage.rglob("*")):
            rel = path.relative_to(stage)
            if path.is_symlink() or os.path.isjunction(path) or rel.parts[0].lower() == "config":
                raise RuntimeError(f"Unsafe runtime entry: {rel}")
            if path.is_file() and path.suffix.lower() != ".pdb":
                z.write(path, rel.as_posix())
        z.writestr("Start-Recorder.cmd", launcher)
        z.writestr("portable_mode.txt", "")
        z.writestr("disable_updater.txt", "")
        z.writestr("SOURCE.txt", source)
        z.write(ROOT / "COPYING", "COPYING")
        z.write(ROOT / "docs/recorder-windows.md", "README.md")
    with zipfile.ZipFile(archive) as z:
        bad = z.testzip()
        if bad:
            raise RuntimeError(f"ZIP CRC failed: {bad}")
    with archive.open("rb") as stream:
        digest = hashlib.file_digest(stream, "sha256").hexdigest()
    archive.with_suffix(".zip.sha256").write_text(f"{digest}  {archive.name}\n", encoding="ascii")
    print(f"{archive.name}: SHA-256 {digest}")
    return archive


def git(*args):
    return subprocess.check_output(["git", *args], cwd=ROOT, text=True).rstrip()


def main():
    if sys.platform != "win32":
        sys.exit("Windows x64 is required. See docs/recorder-windows.md.")
    if BUILD.exists() or (ROOT / "build_x86").exists() or git("status", "--porcelain"):
        sys.exit("Use a fresh, clean checkout. Existing build or source changes left untouched.")
    if any(not line.startswith(" ") for line in git("submodule", "status", "--recursive").splitlines()):
        sys.exit("Run git submodule update --init --recursive first.")
    revision = git("rev-parse", "HEAD")
    print(f"Building {revision}", flush=True)

    def run(*cmd, **kwargs):
        print("+", *cmd, flush=True)
        subprocess.run(cmd, check=True, cwd=kwargs.pop("cwd", ROOT), **kwargs)

    run("cmake", "--version")
    run("cmake", "--preset", "windows-ci-x64", "-DBUILD_TESTING=ON")
    run("cmake", "--build", "--preset", "windows-x64", "--config", CONFIG, "--parallel")
    # Use a full install: shared DLLs are not all in the Runtime component.
    with tempfile.TemporaryDirectory(dir=BUILD) as temp:
        stage = Path(temp)
        run("cmake", "--install", BUILD, "--prefix", stage, "--config", CONFIG)
        binary_dir = stage / "bin/64bit"
        test_env = dict(os.environ, PATH=str(binary_dir) + os.pathsep + os.environ["PATH"])
        run("ctest", "--test-dir", BUILD, "-C", CONFIG, "--output-on-failure",
            "--no-tests=error", "--output-junit", BUILD / "recorder-tests.xml", env=test_env)
        # Loader smoke only, before profile selection; never start recording on a runner.
        run(binary_dir / "obs64.exe", *OPTIONS, "--version", cwd=binary_dir, timeout=30)
        package(stage, BUILD / "recorder-artifacts", revision)


if __name__ == "__main__":
    main()
