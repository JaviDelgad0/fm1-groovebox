#!/usr/bin/env python3
"""
Convierte el kit de samples/ en un archivo C para meterlo dentro del firmware:
16 kHz, mono, µ-law de 8 bits y recortado, para que quepa en la flash del FM-1.

Uso:  python3 tools/make_fw_kit.py samples firmware/app/rt8/rt8_kit.c
"""
import os
import sys
import wave

import numpy as np

RATE = 16000
# Duración máxima de cada sonido en el firmware (segundos).
KIT = [("00_bombo", 0.45), ("01_caja", 0.28), ("02_palmas", 0.32), ("03_hat_cerrado", 0.10),
       ("04_hat_abierto", 0.45), ("05_tom", 0.38), ("06_aro", 0.07), ("07_campana", 0.70)]


def ulaw(x):
    s = np.clip(np.abs(x), 0, 32635) + 0x84
    sign = np.where(x < 0, 0x80, 0)
    exp = np.zeros_like(s)
    for e in range(7, 0, -1):
        exp = np.where((exp == 0) & (s >= (1 << (e + 7))), e, exp)
    mant = (s >> (exp + 3)) & 0x0F
    return (~(sign | (exp << 4) | mant)) & 0xFF


def load(path):
    with wave.open(path) as w:
        assert w.getnchannels() == 1 and w.getsampwidth() == 2
        rate = w.getframerate()
        x = np.frombuffer(w.readframes(w.getnframes()), "<i2").astype(np.float64)
    if rate != RATE:
        # Filtro paso bajo (sinc con ventana) y diezmado.
        ratio = rate / RATE
        n = np.arange(-32, 33)
        fc = 0.45 / ratio
        h = np.sinc(2 * fc * n) * np.hamming(len(n))
        h /= h.sum()
        y = np.convolve(x, h, mode="same")
        x = np.interp(np.arange(0, len(x), ratio), np.arange(len(x)), y)
    return x


def main():
    src, out = sys.argv[1], sys.argv[2]
    os.makedirs(os.path.dirname(out), exist_ok=True)
    lines = ["/* Generado por tools/make_fw_kit.py a partir de samples/. No editar a mano.",
             " * Sonidos sintetizados por el proyecto RITMO-8 (CC0). */",
             '#include "rt8_kit.h"', ""]
    total = 0
    entries = []
    for i, (name, dur) in enumerate(KIT):
        x = load(os.path.join(src, name + ".wav"))
        n = min(len(x), int(dur * RATE))
        x = x[:n].copy()
        fade = min(n, int(0.01 * RATE))
        x[-fade:] *= np.linspace(1, 0, fade)
        u = ulaw(np.round(x).astype(np.int64))
        total += n
        body = ",".join(str(int(v)) for v in u)
        lines.append(f"static const uint8_t k{i}[{n}] = {{{body}}};")
        entries.append(f"    {{k{i}, {n}, \"{name[3:].upper()[:8]}\"}},")
    lines += ["", "const struct rt8_kit_sample rt8_kit[RT8_KIT_SIZE] = {"] + entries + ["};", ""]
    with open(out, "w") as f:
        f.write("\n".join(lines))
    print(f"{out}: {total} muestras = {total / RATE:.2f} s, {total / 1024:.1f} KB")


if __name__ == "__main__":
    main()
