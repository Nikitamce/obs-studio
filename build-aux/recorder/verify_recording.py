"""Check a finished OBS recording locally, including full audio/video decode."""

import argparse
from fractions import Fraction
import json
from pathlib import Path
import subprocess


def verify(path, size, fps, seconds, tracks):
    if not path.is_file() or not path.stat().st_size:
        raise ValueError(f"Missing or empty file: {path}")
    metadata = subprocess.check_output([
        "ffprobe", "-v", "error", "-protocol_whitelist", "file",
        "-show_entries", "stream=codec_type,codec_name,width,height,avg_frame_rate,r_frame_rate:format=duration",
        "-of", "json", str(path.resolve()),
    ])
    info = json.loads(metadata)
    video, = [s for s in info["streams"] if s["codec_type"] == "video"]
    audio = [s["codec_name"] for s in info["streams"] if s["codec_type"] == "audio"]
    frame_rate = video.get("avg_frame_rate", "0/0")
    if frame_rate == "0/0":
        frame_rate = video["r_frame_rate"]
    actual_size = f"{video['width']}x{video['height']}"
    duration = Fraction(info["format"]["duration"])
    print(f"{video['codec_name']} {actual_size} {frame_rate} fps, {float(duration):.3f}s; audio: {audio}", flush=True)
    if actual_size != size or abs(Fraction(frame_rate) - fps) > Fraction(1, 100):
        raise ValueError(f"Expected {size} at {fps} fps")
    if len(audio) != tracks or duration < seconds:
        raise ValueError(f"Expected {tracks} audio track(s) and at least {seconds} seconds")

    # A truncated file can still advertise the original duration in its header.
    progress = subprocess.check_output([
        "ffmpeg", "-nostdin", "-v", "error", "-xerror", "-abort_on", "empty_output_stream",
        "-progress", "pipe:1", "-protocol_whitelist", "file", "-i", str(path.resolve()),
        "-map", "0:v:0", "-map", "0:a?", "-fps_mode", "passthrough", "-f", "null", "-",
    ], text=True)
    frames = [int(s[6:]) for s in progress.splitlines() if s.startswith("frame=")]
    if not frames or frames[-1] < max(1, int(fps * seconds)):
        raise ValueError("Too few video frames decoded")
    print(f"PASS: {frames[-1]} decoded frames; inspect the picture and sound separately.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("file", type=Path)
    parser.add_argument("--size", required=True, help="expected output, e.g. 1920x1080")
    parser.add_argument("--fps", required=True, type=Fraction, help="e.g. 60 or 60000/1001")
    parser.add_argument("--min-seconds", type=Fraction, default=Fraction(1))
    parser.add_argument("--audio-tracks", type=int, default=1)
    args = parser.parse_args()
    if args.fps <= 0 or args.min_seconds <= 0 or args.audio_tracks < 0:
        parser.error("FPS and duration must be positive, audio track count non-negative")
    try:
        verify(args.file, args.size, args.fps, args.min_seconds, args.audio_tracks)
    except (OSError, ValueError, ZeroDivisionError, KeyError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"FAIL: {error}\n")


if __name__ == "__main__":
    main()
