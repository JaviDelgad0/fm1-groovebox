#!/usr/bin/env python3
"""
Genera el kit de fábrica de RITMO-8 por síntesis.
Todos los sonidos salen de este script, así que son 100 % propios
(puedes compartirlos sin problemas: CC0).

Uso:  python3 make_kit.py carpeta_destino
"""
import sys, os, wave
import numpy as np

SR = 32000
rng = np.random.default_rng(8)


def t(dur):
    return np.arange(int(dur * SR)) / SR


def env(dur, decay, attack=0.001):
    x = t(dur)
    a = np.clip(x / attack, 0, 1)
    return a * np.exp(-x / decay)


def noise(dur):
    return rng.uniform(-1, 1, int(dur * SR))


def onepole_hp(x, fc):
    a = np.exp(-2 * np.pi * fc / SR)
    y = np.zeros_like(x); prev_x = prev_y = 0.0
    for i, v in enumerate(x):
        prev_y = a * (prev_y + v - prev_x); prev_x = v; y[i] = prev_y
    return y


def onepole_lp(x, fc):
    a = np.exp(-2 * np.pi * fc / SR)
    y = np.zeros_like(x); s = 0.0
    for i, v in enumerate(x):
        s = (1 - a) * v + a * s; y[i] = s
    return y


def bandpass(x, fc, q=2.0):
    # biquad paso banda (RBJ)
    w = 2 * np.pi * fc / SR; al = np.sin(w) / (2 * q)
    b0, b1, b2 = al, 0, -al
    a0, a1, a2 = 1 + al, -2 * np.cos(w), 1 - al
    y = np.zeros_like(x); x1 = x2 = y1 = y2 = 0.0
    for i, v in enumerate(x):
        o = (b0 * v + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2) / a0
        x2, x1, y2, y1 = x1, v, y1, o; y[i] = o
    return y


def sweep_sine(dur, f0, f1, k):
    x = t(dur)
    f = f1 + (f0 - f1) * np.exp(-x / k)
    return np.sin(2 * np.pi * np.cumsum(f) / SR)


def kick():
    d = 0.6
    body = sweep_sine(d, 180, 46, 0.035) * env(d, 0.22)
    click = onepole_hp(noise(d), 2000) * env(d, 0.004) * 0.5
    return np.tanh((body + click) * 1.8)


def snare():
    d = 0.35
    tone = (np.sin(2 * np.pi * 185 * t(d)) + 0.5 * np.sin(2 * np.pi * 330 * t(d))) * env(d, 0.05)
    nz = bandpass(noise(d), 3500, 0.8) * env(d, 0.09) * 2.2
    return np.tanh((tone * 0.6 + nz) * 1.4)


def clap():
    d = 0.4
    nz = bandpass(noise(d), 1300, 1.5) * 3
    x = t(d); e = np.zeros_like(x)
    for off in (0, 0.011, 0.022):            # tres palmadas muy juntas
        m = x >= off
        e[m] += np.exp(-(x[m] - off) / 0.007)
    m = x >= 0.03
    e[m] += 0.7 * np.exp(-(x[m] - 0.03) / 0.12)  # cola
    return np.tanh(nz * e)


def metal(d, decay, hp):
    # seis cuadradas desafinadas: textura metálica propia
    freqs = [263, 400, 421, 474, 587, 845]
    x = t(d)
    s = sum(np.sign(np.sin(2 * np.pi * f * 1.7 * x)) for f in freqs) / 6
    s = s + 0.4 * noise(d)
    return onepole_hp(bandpass(s, 9000, 0.7), hp) * env(d, decay) * 3


def hat_closed():
    return np.tanh(metal(0.12, 0.025, 6000))


def hat_open():
    return np.tanh(metal(0.6, 0.18, 5500))


def tom():
    d = 0.5
    return np.tanh(sweep_sine(d, 220, 120, 0.06) * env(d, 0.18) * 1.5
                   + onepole_lp(noise(d), 3000) * env(d, 0.01) * 0.3)


def rim():
    d = 0.08
    s = np.sin(2 * np.pi * 1700 * t(d)) * env(d, 0.008) + bandpass(noise(d), 2500, 3) * env(d, 0.004) * 2
    return np.tanh(s * 2)


def bell():
    d = 1.2
    x = t(d)
    s = sum(a * np.sin(2 * np.pi * f * x) * np.exp(-x / dd)
            for f, a, dd in [(880, 1, 0.5), (880 * 2.76, 0.5, 0.25), (880 * 5.4, 0.25, 0.1), (1320, 0.3, 0.35)])
    return s * env(d, 10, 0.002) * 0.6


KIT = [
    ("00_bombo", kick), ("01_caja", snare), ("02_palmas", clap),
    ("03_hat_cerrado", hat_closed), ("04_hat_abierto", hat_open),
    ("05_tom", tom), ("06_aro", rim), ("07_campana", bell),
]


def save(path, x):
    x = x / max(1e-9, np.max(np.abs(x))) * 0.95
    fade = min(len(x), int(0.005 * SR))
    x[-fade:] *= np.linspace(1, 0, fade)
    pcm = (x * 32767).astype("<i2")
    with wave.open(path, "wb") as w:
        w.setnchannels(1); w.setsampwidth(2); w.setframerate(SR)
        w.writeframes(pcm.tobytes())


if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else "samples"
    os.makedirs(out, exist_ok=True)
    total = 0
    for name, fn in KIT:
        x = fn(); total += len(x)
        save(os.path.join(out, name + ".wav"), x)
        print(f"{name:16s} {len(x)/SR:5.2f} s")
    print(f"total: {total/SR:.2f} s  ({total*2/1024:.0f} KB en 16 bits)")
