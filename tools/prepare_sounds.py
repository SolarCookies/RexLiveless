"""Makes the Guide's sounds (assets/sounds/) from the originals, and with --web the website's (the server repo's src/sounds/).

The Guide's are WAV, 48 kHz 16-bit stereo. The website's are MP3, of only the sounds its homepage plays. The silence
around each sound is cut, so it is heard as soon as it is played. Needs ffmpeg.

usage: python -I prepare_sounds.py <folder with the originals> [--web <folder>]
"""
import argparse
import subprocess
from pathlib import Path

# The originals' names, and the Guide's (Sound in src/assets.h).
SOUNDS = {
    "Page Left": "page_left",
    "Page Right": "page_right",
    "Select": "select",
    "Open": "open",
    "Notify Popup": "notify",
    "Notify": "message",
    "Move": "move",
    "Back": "back",
    "Close": "close",
}
ON_WEBSITE = ("page_left", "page_right", "select", "move")

# Under -80 dB is silence. The end is cut the same way as the start, with the sound reversed.
CUT_START = "silenceremove=start_periods=1:start_threshold=-80dB:detection=peak"
TRIM = f"{CUT_START},areverse,{CUT_START},areverse"


def convert(source: Path, target: Path, *options: str) -> None:
    target.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-i", source, "-af", TRIM, "-ar", "48000", "-ac", "2", "-map_metadata", "-1", "-bitexact", *options, target], check=True)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("originals", type=Path)
    parser.add_argument("--web", type=Path)
    args = parser.parse_args()
    guide = Path(__file__).resolve().parent.parent / "assets" / "sounds"
    for original, name in SOUNDS.items():
        source = args.originals / f"{original}.wav"
        convert(source, guide / f"{name}.wav", "-c:a", "pcm_s16le")
        if args.web and name in ON_WEBSITE:
            convert(source, args.web / f"{name}.mp3", "-c:a", "libmp3lame", "-b:a", "128k")


if __name__ == "__main__":
    main()
