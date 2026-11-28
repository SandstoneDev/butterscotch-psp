"""Build the local Metro sound bank beside metro.win."""

from argparse import ArgumentParser
import os
from pathlib import Path
import struct
import subprocess
import tempfile


RATE = 22050
MAX_BYTES = 16 * 1024 * 1024
MUSIC = "Paris2.ogg"
SOUNDS = (
    "sndBonesBreak", "sndBreakDoor", "sndComplete", "sndCut1", "sndCut2",
    "sndDoorHit", "sndDoorOpen", "sndDoubleBarrel", "sndDrawKnife", "sndEM16",
    "sndGlass1", "sndGlass2", "sndGrunt", "sndHit", "sndHitWall", "sndKnifeWall",
    "sndLock", "sndM16", "sndMagnum", "sndMP5", "sndNeck", "sndPickupWeapon",
    "sndPump", "sndPunch", "sndRelease", "sndScorpion", "sndShotgun",
    "sndSilencer", "sndSubwayDoor", "sndSwing1", "sndSwing2", "sndThrow",
    "sndToken", "sndTrain", "sndUzi", "sndWeaponHit",
)
HEADER = struct.Struct("<4sIII")
ENTRY = struct.Struct("<48sIII")
MONO_S16 = 1
STEREO_MULAW = 2


def convert(ffmpeg, source, raw, channels, encoding):
    def command_path(path):
        if os.name == "posix" and Path(ffmpeg).suffix.lower() == ".exe":
            return subprocess.check_output(
                ["wslpath", "-w", str(path.resolve())], text=True,
            ).strip()
        return str(path)

    result = subprocess.run(
        [ffmpeg, "-nostdin", "-hide_banner", "-loglevel", "error", "-y",
         "-i", command_path(source), "-map", "0:a:0", "-vn", "-ar", str(RATE),
         "-ac", str(channels), "-f", encoding, command_path(raw)],
        stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
        check=False,
    )
    if result.returncode:
        raise ValueError(f"{source.name}: {result.stderr.decode(errors='replace').strip()}")
    if not 0 < raw.stat().st_size <= MAX_BYTES:
        raise ValueError(f"{source.name}: invalid converted audio")
    pcm = raw.read_bytes()
    if len(pcm) % 2:
        raise ValueError(f"{source.name}: invalid converted audio")
    return pcm


def pack(source, output, ffmpeg):
    entries = []
    payload = bytearray()

    def add(name, path, raw, channels, encoding, sample_format):
        pcm = convert(ffmpeg, path, raw, channels, encoding)
        if len(payload) + len(pcm) > MAX_BYTES:
            raise ValueError(f"Bank exceeds {MAX_BYTES} bytes")
        frames = len(pcm) // 2
        entries.append(ENTRY.pack(name.encode("ascii"), len(payload), frames, sample_format))
        payload.extend(pcm)
        return frames

    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as directory:
        raw = Path(directory) / "samples.raw"
        # objLevelSelect case 0 selects Paris2.mp3. sxeasy_play resolves it to OGG.
        music_frames = add(MUSIC, source / "datafiles" / MUSIC, raw, 2, "mulaw", STEREO_MULAW)
        for name in SOUNDS:
            add(name, source / "sound" / "audio" / f"{name}.wav", raw, 1, "s16le", MONO_S16)

    temporary = None
    try:
        with tempfile.NamedTemporaryFile(dir=output.parent, delete=False) as file:
            temporary = Path(file.name)
            file.write(HEADER.pack(b"MAB1", RATE, len(entries), len(payload)))
            for entry in entries:
                file.write(entry)
            file.write(payload)
        temporary.replace(output)
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)
    print(f"{len(SOUNDS)} effects, {MUSIC} {music_frames / RATE:.2f}s, {len(payload)} sample bytes")


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("gmx", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--ffmpeg", default="ffmpeg")
    args = parser.parse_args()
    try:
        pack(args.gmx, args.output, args.ffmpeg)
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")
