#!/usr/bin/env python3
#
# Copyright (c) 2026 Nordic Semiconductor ASA
#
# SPDX-License-Identifier: LicenseRef-Nordic-5-Clause

"""Generate offline Norwegian station names as mono, 48-kHz/10-ms/96-kbps LC3."""

import argparse
from array import array
import math
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import wave


STATIONS = (
    ("P1", "enn err k\u00e5, pe en"),
    ("P1_PLUS", "enn err k\u00e5, pe en pluss"),
    ("P2", "enn err k\u00e5, pe to"),
    ("P3", "enn err k\u00e5, pe tre"),
    ("P3_MUSIKK", "enn err k\u00e5, pe tre musikk"),
    ("MP3", "enn err k\u00e5, em pe tre"),
    ("NYHETER", "enn err k\u00e5, nyheter"),
    ("SUPER", "enn err k\u00e5, radio super"),
    ("KLASSISK", "enn err k\u00e5, klassisk"),
    ("SAPMI", "enn err k\u00e5, samisk radio"),
    ("JAZZ", "enn err k\u00e5, jazz"),
    ("FOLKEMUSIKK", "enn err k\u00e5, folkemusikk"),
    ("SPORT", "enn err k\u00e5, sport"),
)
SAMPLE_RATE = 48000
FRAME_US = 10000
BITRATE = 96000
FRAME_BYTES = 120


def read_wave(path):
    with wave.open(str(path), "rb") as wav:
        if wav.getnchannels() != 1 or wav.getsampwidth() != 2:
            raise ValueError(f"{path}: expected mono signed 16-bit PCM")
        rate = wav.getframerate()
        samples = array("h", wav.readframes(wav.getnframes()))
    if sys.byteorder != "little":
        samples.byteswap()
    return rate, samples


def write_wave(path, samples):
    pcm = array("h", samples)
    if sys.byteorder != "little":
        pcm.byteswap()
    with wave.open(str(path), "wb") as wav:
        wav.setparams((1, 2, SAMPLE_RATE, 0, "NONE", "not compressed"))
        wav.writeframes(pcm.tobytes())


def prepare_pcm(path):
    rate, samples = read_wave(path)
    audible = [i for i, value in enumerate(samples) if abs(value) > 160]
    if not audible:
        raise ValueError(f"{path}: synthesized speech is silent")
    samples = samples[max(0, audible[0] - rate // 20):audible[-1] + 1]
    peak = max(abs(value) for value in samples)
    count = (len(samples) - 1) * SAMPLE_RATE // rate + 1
    result = array("h", [0]) * (SAMPLE_RATE // 10)
    for i in range(count):
        index, fraction = divmod(i * rate, SAMPLE_RATE)
        following = min(index + 1, len(samples) - 1)
        value = (samples[index] * (SAMPLE_RATE - fraction) +
                 samples[following] * fraction) // SAMPLE_RATE
        result.append(value * 16000 // peak)
    result.extend([0] * (SAMPLE_RATE // 5))
    result.extend([0] * (-len(result) % (SAMPLE_RATE // 100)))
    return result


def extract_frames(path):
    data = path.read_bytes()
    header = struct.unpack_from("<9H", data)
    if (header[0], header[2], header[3], header[4], header[5], header[6]) != (
            0xCC1C, SAMPLE_RATE // 100, BITRATE // 100, 1, FRAME_US // 10, 0):
        raise ValueError(f"{path}: incompatible LC3 header: {header}")
    offset = header[1]
    frames = bytearray()
    while offset < len(data):
        size, = struct.unpack_from("<H", data, offset)
        offset += 2
        if size != FRAME_BYTES or offset + size > len(data):
            raise ValueError(f"{path}: invalid LC3 frame at {offset}")
        frames.extend(data[offset:offset + size])
        offset += size
    if not frames or len(frames) // FRAME_BYTES > 65535:
        raise ValueError(f"{path}: invalid clip length")
    return frames


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--espeak", default="espeak-ng")
    parser.add_argument("--espeak-data", type=Path,
                        help="eSpeak NG --path (directory containing espeak-ng-data)")
    parser.add_argument("--encoder", required=True, type=Path, help="liblc3 elc3 executable")
    parser.add_argument("--decoder", required=True, type=Path, help="liblc3 dlc3 executable")
    parser.add_argument("--preview-dir", type=Path, help="Save decoded WAVs for listening")
    args = parser.parse_args()
    output = Path(__file__).resolve().parent
    if args.preview_dir:
        args.preview_dir.mkdir(parents=True, exist_ok=True)
    blob = bytearray()
    entries = []
    preview = array("h")
    with tempfile.TemporaryDirectory(prefix="nrk-prompts-") as temporary:
        work = Path(temporary)
        for key, text in STATIONS:
            synth, pcm, encoded, decoded = [work / name for name in
                                           ("speech.wav", "pcm.wav", "speech.lc3", "decoded.wav")]
            command = [args.espeak]
            if args.espeak_data:
                command.append(f"--path={args.espeak_data}")
            subprocess.run(command + ["-v", "nb", "-s", "155", "-w", str(synth), text],
                           check=True)
            samples = prepare_pcm(synth)
            write_wave(pcm, samples)
            subprocess.run([str(args.encoder), "-b", str(BITRATE), "-m", "10",
                            str(pcm), str(encoded)], check=True)
            frames = extract_frames(encoded)
            subprocess.run([str(args.decoder), str(encoded), str(decoded)], check=True)
            rate, decoded_pcm = read_wave(decoded)
            rms = math.sqrt(sum(value * value for value in decoded_pcm) / len(decoded_pcm))
            if rate != SAMPLE_RATE or len(decoded_pcm) != len(samples) or rms < 100:
                raise ValueError(f"{key}: decoded clip failed PCM validation")
            entries.append((key, len(blob), len(frames) // FRAME_BYTES))
            blob.extend(frames)
            if args.preview_dir:
                write_wave(args.preview_dir / f"{key.lower()}.wav", decoded_pcm)
                preview.extend(decoded_pcm)
                preview.extend([0] * (SAMPLE_RATE // 2))
            print(f"{key}: {len(frames) // FRAME_BYTES} frames, {len(frames)} bytes, "
                  f"decoded RMS {rms:.0f}")
    header = [
        "/* Generated by generate.py using eSpeak NG nb and liblc3; do not edit. */",
        "/* SPDX-License-Identifier: LicenseRef-Nordic-5-Clause */",
        "#ifndef NRK_STATION_PROMPTS_H__",
        "#define NRK_STATION_PROMPTS_H__",
        "",
        f"#define NRK_PROMPT_SAMPLE_RATE {SAMPLE_RATE}",
        f"#define NRK_PROMPT_FRAME_US {FRAME_US}",
        f"#define NRK_PROMPT_BITRATE {BITRATE}",
        f"#define NRK_PROMPT_FRAME_BYTES {FRAME_BYTES}",
        f"#define NRK_PROMPT_DATA_BYTES {len(blob)}",
        "",
        "enum nrk_prompt_id {",
        *[f"\tNRK_PROMPT_{key}," for key, _, _ in entries],
        "\tNRK_PROMPT_COUNT",
        "};",
        "",
        "static const struct {",
        "\tuint32_t offset;",
        "\tuint16_t frames;",
        "} nrk_station_prompts[] = {",
        *[f"\t[NRK_PROMPT_{key}] = {{{offset}, {count}}},"
          for key, offset, count in entries],
        "};",
        "",
        "#endif /* NRK_STATION_PROMPTS_H__ */",
        "",
    ]
    (output / "stations.lc3.bin").write_bytes(blob)
    (output / "nrk_station_prompts.h").write_text("\n".join(header), encoding="ascii")
    if args.preview_dir:
        write_wave(args.preview_dir / "all-stations.wav", preview)
    print(f"Stored {len(entries)} clips: {len(blob)} bytes in stations.lc3.bin")


if __name__ == "__main__":
    main()
