#!/usr/bin/env python3
# /// script
# requires-python = ">=3.10"
# dependencies = ["numpy"]
# ///
"""Sweep the demodulator under synthesized line noise and score it.

Generates a waveform with `gen`, corrupts it with numpy, decodes
it with `listen`, and compares the decoded text with the source
text, reporting a rate of success.

Tests cover what a copper phone line brings: Gaussian hiss, switching and
lightning impulses, the voice band's own limits, mains hum, receiver clipping,
and plain line loss.
"""

import argparse
import os
import subprocess
import tempfile

import numpy as np

try:
    import pytest
except ImportError:
    # A bare run characterizes without asserting; pytest is only present in
    # the environments that gate on the sweep.
    pytest = None

ROOT = subprocess.run(
    ["git", "rev-parse", "--show-toplevel"],
    cwd=os.path.dirname(os.path.abspath(__file__)),
    capture_output=True,
    text=True,
    check=True,
).stdout.strip()
GEN = os.getenv("GEN", os.path.join(ROOT, "build/host/gen"))
LISTEN = os.getenv("LISTEN", os.path.join(ROOT, "build/host/listen"))
RATE = 8000

DEFAULT_TEXT = "Hi!\nThe quick brown fox. " * 4

TEXT = DEFAULT_TEXT


def gen_wave(ch=0, gain=1.0):
    p = subprocess.run(
        [GEN, "-C", str(ch), "-G", str(gain)],
        input=TEXT.encode(),
        capture_output=True,
        check=True,
    )
    return np.frombuffer(p.stdout, dtype="<i2").astype(np.float64)


def decode(wav, ch=0, **opts):
    wav = np.clip(wav, -32768, 32767)
    with tempfile.NamedTemporaryFile(suffix=".raw", delete=False) as fh:
        fh.write(wav.astype("<i2").tobytes())
        name = fh.name
    try:
        args = [LISTEN, "-C", str(ch), "-b", "16", "-F", name]
        for key, val in opts.items():
            args += ["-" + key, str(val)]
        p = subprocess.run(args, check=False, capture_output=True)
        return p.stdout.decode(errors="replace")
    finally:
        os.unlink(name)


def awgn(x, snr_db, rng):
    rms = np.sqrt(np.mean(x * x))
    noise_rms = rms / (10.0 ** (snr_db / 20.0))
    return x + rng.normal(0.0, noise_rms, x.size)


def clicks(x, prob, amp, rng):
    y = x.copy()
    peak = np.max(np.abs(x))
    n = rng.random(x.size) < prob
    sign = np.where(rng.random(x.size) < 0.5, -1.0, 1.0)
    y[n] += sign[n] * amp * peak
    return y


def bandlimit(x, lo=300.0, hi=3400.0, trans=80.0):
    spec = np.fft.rfft(x)
    freqs = np.fft.rfftfreq(x.size, 1.0 / RATE)
    gain = np.zeros_like(freqs)
    gain[(freqs >= lo) & (freqs <= hi)] = 1.0
    m_lo = (freqs >= lo - trans / 2) & (freqs < lo)
    gain[m_lo] = 0.5 * (1 - np.cos(np.pi * (freqs[m_lo] - (lo - trans / 2)) / trans))
    m_hi = (freqs > hi) & (freqs <= hi + trans / 2)
    gain[m_hi] = 0.5 * (1 + np.cos(np.pi * (freqs[m_hi] - hi) / trans))
    return np.fft.irfft(spec * gain, x.size)


def hum(x, a60, a120):
    t = np.arange(x.size) / RATE
    return x + a60 * np.sin(2 * np.pi * 60 * t) + a120 * np.sin(2 * np.pi * 120 * t)


def clip(x, frac):
    peak = np.max(np.abs(x))
    return np.clip(x, -frac * peak, frac * peak)


def loss(x, db):
    return x * (10.0 ** (-db / 20.0))


FAMILIES = {}


def family(name):
    def deco(fn):
        FAMILIES[name] = fn
        return fn

    return deco


@family("awgn")
def _awgn(x, level, rng):
    return awgn(x, level, rng)


@family("clicks")
def _clicks(x, level, rng):
    prob, amp = level
    return clicks(x, prob, amp, rng)


@family("bandlimit")
def _bandlimit(x, level, rng):
    return bandlimit(x)


@family("hum")
def _hum(x, level, rng):
    return hum(x, level, level / 2)


@family("clip")
def _clip(x, level, rng):
    return clip(x, level)


@family("loss")
def _loss(x, level, rng):
    return loss(x, level)


LEVELS = {
    "awgn": [24, 20, 16, 13, 11, 9, 7, 5],
    "clicks": [
        (0.005, 2.0),
        (0.005, 4.0),
        (0.01, 2.0),
        (0.01, 4.0),
        (0.02, 4.0),
        (0.02, 8.0),
        (0.05, 4.0),
        (0.05, 8.0),
    ],
    "bandlimit": [0],
    "hum": [0, 200, 800, 2000, 5000],
    "clip": [0.95, 0.8, 0.6, 0.4],
    "loss": [0, 3, 6, 9, 12, 15],
}


def run_condition(base, fam, level, seed, opts):
    rng = np.random.default_rng(seed)
    noisy = FAMILIES[fam](base, level, rng)
    got = decode(noisy, **opts)
    return got == TEXT, got


def survives_every_seed(base, fam, level, seeds):
    return all(run_condition(base, fam, level, seed, {})[0] for seed in seeds)


# The baseline checks: severities the demodulator survived when this script
# was introduced, and that a healthy decoder keeps surviving afterward. The
# impulse train's own boundary is characterized separately once the impulse
# front-end lands; asserting it here either way would pin a margin that the
# front-end exists to move.

BASELINE_SEEDS = (0, 1, 2)


def test_clean_round_trip():
    assert decode(gen_wave()) == TEXT


def test_voice_band_limit_is_transparent():
    assert decode(bandlimit(gen_wave())) == TEXT


def test_hum_is_rejected_by_the_filters():
    assert survives_every_seed(gen_wave(), "hum", 2000, BASELINE_SEEDS)


def test_receiver_clipping_is_survivable():
    assert survives_every_seed(gen_wave(), "clip", 0.6, BASELINE_SEEDS)


def test_line_loss_is_survivable():
    assert survives_every_seed(gen_wave(), "loss", 12, BASELINE_SEEDS)


def test_modest_gaussian_noise_is_survivable():
    assert survives_every_seed(gen_wave(), "awgn", 13, BASELINE_SEEDS)


# The matrix as assertions: for every family and level, whether every seed
# survives. This is the margin as characterized with the impulse front-end in
# place: the limiter bounds what the filters see, so the impulse trains and
# the low gaussian severities that closed the gate before it now decode, and
# the table says so rather than promising a margin the code no longer has.
MATRIX_SEEDS = (0, 1, 2, 3, 4)

MATRIX_EXPECTED = {
    "awgn": {
        24: True,
        20: True,
        16: True,
        13: True,
        11: True,
        9: True,
        7: True,
        5: True,
    },
    "clicks": {
        (0.005, 2.0): True,
        (0.005, 4.0): True,
        (0.01, 2.0): True,
        (0.01, 4.0): True,
        (0.02, 4.0): True,
        (0.02, 8.0): True,
        (0.05, 4.0): True,
        (0.05, 8.0): True,
    },
    "bandlimit": {0: True},
    "hum": {0: True, 200: True, 800: True, 2000: True, 5000: True},
    "clip": {0.95: True, 0.8: True, 0.6: True, 0.4: True},
    "loss": {0: True, 3: True, 6: True, 9: True, 12: True, 15: True},
}

_base_cache = None


def _base_wave():
    global _base_cache
    if _base_cache is None:
        _base_cache = gen_wave()
    return _base_cache


if pytest is not None:

    @pytest.mark.parametrize(
        ("family", "level"), [(f, l) for f in FAMILIES for l in LEVELS[f]]
    )
    def test_matrix_severity(family, level):
        ok = all(
            run_condition(_base_wave(), family, level, seed, {})[0]
            for seed in MATRIX_SEEDS
        )
        expected = MATRIX_EXPECTED[family][level]
        assert ok == expected, (
            f"{family} {level}: "
            f"{'every seed survives' if expected else 'not every seed survives'}"
        )


def main():
    global TEXT
    ap = argparse.ArgumentParser()
    ap.add_argument("--families", nargs="*", default=None)
    ap.add_argument("--seeds", type=int, default=5)
    ap.add_argument(
        "--text", default=None, help="text to modulate instead of the default"
    )
    ap.add_argument("--opts", nargs="*", default=[], help="listen options like -W 8")
    args = ap.parse_args()

    if args.text:
        with open(args.text) as f:
            TEXT = f.read()

    opts = {}
    i = 0
    while i < len(args.opts):
        opts[args.opts[i].lstrip("-")] = args.opts[i + 1]
        i += 2

    base = gen_wave()
    clean = decode(base, **opts)
    print("clean round-trip:", "OK" if clean == TEXT else "BROKEN: " + repr(clean))

    fams = args.families or list(LEVELS)
    for fam in fams:
        print(f"\n== {fam} ==")
        for level in LEVELS[fam]:
            oks = []
            for seed in range(args.seeds):
                ok, _ = run_condition(base, fam, level, seed, opts)
                oks.append(ok)
            label = (
                level if not isinstance(level, tuple) else f"p={level[0]} a={level[1]}"
            )
            print(f"  {label!s:>12}: {sum(oks)}/{len(oks)} survive")


if __name__ == "__main__":
    main()
