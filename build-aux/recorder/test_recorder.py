"""Exercise the same packaging and recording checker used by the Windows build."""

import hashlib
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import zipfile

from build import REQUIRED, package


class PortableTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.stage = Path(temp.name) / "runtime"
        self.output = Path(temp.name) / "output"
        for name in REQUIRED:
            path = self.stage / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"fixture")

    def test_isolated_zip(self):
        (self.stage / "test.pdb").write_bytes(b"not runtime")
        archive = package(self.stage, self.output, "a" * 40)
        self.assertEqual(archive.with_suffix(".zip.sha256").read_text().split()[0],
                         hashlib.sha256(archive.read_bytes()).hexdigest())
        with zipfile.ZipFile(archive) as z:
            self.assertNotIn("test.pdb", z.namelist())
            self.assertIn("portable_mode.txt", z.namelist())
            self.assertIn("disable_updater.txt", z.namelist())
            launcher = z.read("Start-Recorder.cmd")
            self.assertIn(b'cd /d "%~dp0bin\\64bit" || exit /b 1', launcher)
            self.assertIn(b"obs64.exe --portable --disable-updater --only-bundled-plugins", launcher)
            self.assertNotIn(b"--startrecording", launcher)
        with self.assertRaises(FileExistsError):
            package(self.stage, self.output, "a" * 40)

    def test_reject_config(self):
        (self.stage / "Config").mkdir()
        with self.assertRaisesRegex(RuntimeError, "Unsafe"):
            package(self.stage, self.output, "a" * 40)

    def test_reject_missing_component(self):
        (self.stage / "core/win-capture/win-capture.dll").unlink()
        with self.assertRaisesRegex(RuntimeError, "Missing"):
            package(self.stage, self.output, "a" * 40)


class MediaTests(unittest.TestCase):
    def test_real_decode_and_failures(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "Тест OBS.mkv"
            subprocess.run([
                "ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", "-i", "testsrc2=s=320x180:r=30",
                "-f", "lavfi", "-i", "sine=frequency=440", "-t", "2", "-c:v", "ffv1", "-c:a", "flac", str(path),
            ], check=True)
            check = [sys.executable, str(Path(__file__).with_name("verify_recording.py")),
                     str(path), "--size", "320x180", "--fps", "30", "--min-seconds", "1.5"]
            subprocess.run(check, check=True)
            for args in (["--fps", "25"], ["--audio-tracks", "0"], ["--size", "640x360"], ["--min-seconds", "3"]):
                with self.subTest(args=args):
                    self.assertNotEqual(subprocess.run(check + args, capture_output=True).returncode, 0)
            data = path.read_bytes()
            path.write_bytes(data[:len(data) // 3])
            self.assertNotEqual(subprocess.run(check, capture_output=True).returncode, 0)


if __name__ == "__main__":
    unittest.main()
