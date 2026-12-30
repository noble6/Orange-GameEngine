#!/usr/bin/env python3
"""Composes the music of the island template and packs it with ffmpeg. Needs numpy. The result is in the repository."""
import subprocess
import sys

import numpy as np

RATE = 44100
BEAT = 60 / 66
BARS = 16
LENGTH = int(BARS * 4 * BEAT * RATE)
rng = np.random.default_rng(4)
mix = np.zeros((LENGTH, 2))


def note(n):
    return 440 * 2 ** ((n - 69) / 12)


def add(sound, start, volume, pan=0.0):
    """Tails run over the end into the beginning, so the loop has no seam."""
    at = (int(start * RATE) + np.arange(len(sound))) % LENGTH
    np.add.at(mix[:, 0], at, sound * volume * np.sqrt((1 - pan) / 2))
    np.add.at(mix[:, 1], at, sound * volume * np.sqrt((1 + pan) / 2))


def pad(n, seconds):
    t = np.arange(int((seconds + 2.5) * RATE)) / RATE
    envelope = np.clip(t / 1.8, 0, 1) * np.clip((seconds + 2.5 - t) / 2.5, 0, 1)
    out = np.zeros_like(t)
    for detune in (-0.12, 0.0, 0.11):
        f = note(n + detune)
        for k in range(1, 7):
            out += np.sin(2 * np.pi * f * k * t + rng.random() * 6.28) / k**2.2
    return out * envelope * envelope


def pluck(n, brightness):
    t = np.arange(int(2.6 * RATE)) / RATE
    out = np.zeros_like(t)
    for k in range(1, 9):
        out += np.sin(2 * np.pi * note(n) * k * (1 + 0.0004 * k * k) * t) * np.exp(-t * (1.6 + k * 1.1)) / k**brightness
    return out * np.clip(t / 0.004, 0, 1)


CHORDS = [(45, 52, 57, 60, 64), (41, 53, 57, 60, 65), (48, 52, 55, 60, 67), (43, 50, 55, 59, 62)] * 3 + [(38, 50, 57, 60, 65), (45, 52, 57, 60, 64), (41, 53, 57, 60, 69), (43, 50, 55, 62, 67)]
for bar, chord in enumerate(CHORDS):
    start = bar * 4 * BEAT
    for i, n in enumerate(chord):
        add(pad(n, 4 * BEAT), start, 0.10 if i else 0.2, (i - 2) * 0.3)
    if bar % 8 < 2:
        continue  # Room to breathe.
    for step in range(8):
        if rng.random() < 0.25:
            continue
        n = chord[1:][[0, 2, 3, 1, 3, 2, 1, 2][step]] + 12
        add(pluck(n, 1.6), start + step * BEAT / 2 + rng.normal(0, 0.006), 0.16 * (1.0 if step % 4 == 0 else 0.7), rng.uniform(-0.5, 0.5))
mix *= 0.5 / np.abs(mix).max()
out = sys.argv[1] if len(sys.argv) > 1 else "projects/templates/island/sounds/island.ogg"
subprocess.run(["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", "-f", "f32le", "-ar", str(RATE), "-ac", "2", "-i", "-", "-map_metadata", "-1", "-fflags", "+bitexact", "-flags:a", "+bitexact", "-c:a", "libvorbis", "-q:a", "2", out],
               input=mix.astype(np.float32).tobytes(), check=True)
