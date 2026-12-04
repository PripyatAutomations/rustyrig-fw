#!/usr/bin/env python3
"""Generate reproducible, redistributable PCM16 modem test recordings.

Usage: python3 tools/generate-modem-testdata.py OUTPUT_DIRECTORY
No network access, third-party encoders, or Python modules required.
"""
import math
import struct
import sys
import wave
from pathlib import Path

RATE = 16000
AMPLITUDE = 11000
CHUNK = 4096


class ToneWriter:
    def __init__(self, filename):
        self.wav = wave.open(str(filename), "wb")
        self.wav.setnchannels(1)
        self.wav.setsampwidth(2)
        self.wav.setframerate(RATE)
        self.phase = 0.0
        self.count = 0

    def close(self):
        self.wav.close()

    def emit(self, duration_ms, value):
        """Emit a stable tone, or one frequency per pixel via a function."""
        end = int(round((self.count / RATE + duration_ms / 1000.0) * RATE))
        # The fractional duration is only used for fixed timing segments.
        # Callers use emit_samples() for continuous indexed scan segments.
        self.emit_samples(end - self.count, value)

    def emit_samples(self, count, values):
        samples = bytearray()
        if callable(values):
            iterator = (values(i, count) for i in range(count))
        else:
            iterator = (values for _ in range(count))
        for freq in iterator:
            self.phase += 2 * math.pi * freq / RATE
            samples.extend(struct.pack("<h",
                                       round(AMPLITUDE * math.sin(self.phase)) if freq else 0))
            if len(samples) >= CHUNK * 2:
                self.wav.writeframesraw(samples)
                samples.clear()
        if samples:
            self.wav.writeframesraw(samples)
        self.count += count


def wefax(path):
    """64 lines, IOC 576 / 120 LPM, FM grayscale bars and diagonal."""
    w = ToneWriter(path)
    for row in range(64):
        def frequency(i, length, row=row):
            x = i / length
            brightness = .08 if x < .25 else .5 if x < .5 else .9
            if abs(x - row / 63) < .012:
                brightness = 1.0
            return 1500 + 800 * brightness
        w.emit_samples(8000, frequency)
    w.close()


def sstv(path):
    """Full Martin M1 VIS 44 and G/B/R 320x256 color-bar raster."""
    w = ToneWriter(path)
    # SSTV calibration leader and VIS header (LSB first, even parity).
    for ms, hz in [(300, 1900), (10, 1200), (300, 1900), (30, 1200)]:
        w.emit_samples(round(RATE * ms / 1000), hz)
    vis = 44
    for bit in range(7):
        w.emit_samples(480, 1100 if (vis >> bit) & 1 else 1300)
    w.emit_samples(480, 1100 if vis.bit_count() & 1 else 1300)
    w.emit_samples(480, 1200)
    # 320 columns, 256 rows; G / B / R color channels.
    for row in range(256):
        w.emit_samples(round(RATE * .004862), 1200)
        w.emit_samples(round(RATE * .000572), 1500)
        for ch in (1, 2, 0):
            def pixel_frequency(i, length, ch=ch, row=row):
                x = min(319, 320 * i // length)
                bar = x // 40
                rgb = [
                    (255, 255, 255), (255, 255, 0),
                    (0, 255, 255), (0, 255, 0),
                    (255, 0, 255), (255, 0, 0),
                    (0, 0, 255), (0, 0, 0),
                ][bar]
                # Bright horizontal band provides visible row alignment.
                value = 255 if 112 <= row < 128 else rgb[ch]
                return 1500 + 800 * value / 255
            w.emit_samples(round(RATE * .146432), pixel_frequency)
            w.emit_samples(round(RATE * .000572), 1500)
    w.close()



def dtmf(path):
    """Generate clean DTMF 1,2,3,# for multimon-ng via recording.playback."""
    pairs = [(697, 1209), (697, 1336), (697, 1477), (941, 1477)]
    with wave.open(str(path), "wb") as wav:
        wav.setnchannels(1)
        wav.setsampwidth(2)
        wav.setframerate(RATE)
        frame = 0

        def segment(ms, low=0, high=0):
            nonlocal frame
            count = round(ms * RATE / 1000)
            values = bytearray()
            for _ in range(count):
                if low:
                    # Two equal, phase-continuous DTMF tones at safe level.
                    a = 6500 * math.sin(2 * math.pi * low * frame / RATE)
                    b = 6500 * math.sin(2 * math.pi * high * frame / RATE)
                    sample = round(a + b)
                else:
                    sample = 0
                values.extend(struct.pack("<h", sample))
                frame += 1
            wav.writeframesraw(values)

        segment(200)
        for low, high in pairs:
            segment(240, low, high)
            segment(140)
        segment(200)


def rtty(path, offset_hz=0):
    """Generate a clean 45.45-baud ITA2 RTTY CQ as 16 kHz PCM16 WAV."""
    letters = {
        "E": 1, "A": 3, "S": 5, "I": 6, "U": 7, "D": 9,
        "R": 10, "J": 11, "N": 12, "F": 13, "C": 14, "K": 15,
        "T": 16, "Z": 17, "L": 18, "W": 19, "H": 20, "Y": 21,
        "P": 22, "Q": 23, "O": 24, "B": 25, "G": 26, "M": 28,
        "X": 29, "V": 30, " ": 4,
    }
    figures = {
        "3": 1, "-": 3, " ": 4, "'": 5, "8": 6, "7": 7,
        "$": 9, "4": 10, ",": 12, "!": 13, ":": 14, "(": 15,
        "5": 16, '"': 17, ")": 18, "2": 19, "#": 20,
        "6": 21, "0": 22, "1": 23, "9": 24, "?": 25,
        "&": 26, ".": 28, "/": 29, ";": 30,
    }
    message = "CQ CQ DE RUSTYRIG TEST 599 K1ABC"
    state = "letters"
    codes = [31]
    for ch in message:
        dest = ("letters" if ch in letters and
                (state == "letters" or ch not in figures) else "figures")
        if dest != state:
            codes.append(31 if dest == "letters" else 27)
            state = dest
        codes.append((letters if state == "letters" else figures)[ch])
    writer = ToneWriter(path)
    bit_samples = RATE * 22 / 1000  # 45.454545... baud
    writer.emit_samples(round(bit_samples * 25), 2125+offset_hz)  # MARK lead-in
    for code in codes:
        writer.emit_samples(round(bit_samples), 2295+offset_hz)  # SPACE start
        for bit in range(5):
            writer.emit_samples(round(bit_samples),
                                (2125 if (code >> bit) & 1 else 2295)+offset_hz)
        writer.emit_samples(round(bit_samples * 1.5), 2125+offset_hz)
    writer.emit_samples(round(bit_samples * 45), 2125+offset_hz)
    writer.close()


def feldhell(path):
    """Original test-font FeldHell CQ TEST as 122.5-baud OOK, 980 Hz.

    The scan is seven rows per column, bottom-to-top; there is deliberately
    no text framing or OCR. Later TX can use the shared C hell-protocol.h
    constants and a complete licensed/independently authored glyph table.
    """
    font = {
        "C": ("01110","10001","10000","10000","10000","10001","01110"),
        "Q": ("01110","10001","10001","10001","10101","10010","01101"),
        "T": ("11111","00100","00100","00100","00100","00100","00100"),
        "E": ("11111","10000","10000","11110","10000","10000","11111"),
        "S": ("01111","10000","10000","01110","00001","00001","11110"),
        " ": ("00000",)*7,
    }
    writer = ToneWriter(path)
    symbol_samples = RATE / 122.5
    frame = 0
    pixels = [0]*35
    for ch in "CQ TEST":
        raster = font[ch]
        for x in range(7):
            for y in range(6,-1,-1):
                pixels.append(int(raster[y][x-1]) if 1<=x<=5 else 0)
    pixels.extend([0]*280)
    for bit in pixels:
        end = frame+symbol_samples
        writer.emit_samples(round(end)-round(frame),980 if bit else 0)
        frame = end
    writer.close()


def mfsk16(path, baud=15.625):
    """Generate original, protocol-correct MFSK16 CQ TEST 599 waveform.

    This independently generates MFSK Varicode, NASA K=7 FEC,
    4x4x10 convolutional interleaving, Gray tone mapping and
    16-tone phase-continuous audio. No TX device, fd5 or PTT.
    """
    text = "CQ TEST 599"
    codes = {
        " ": "100", "C": "11010100", "Q": "110110000",
        "T": "10110000", "E": "10111000", "S": "10110100",
        "5": "101100000", "9": "110101100",
    }
    bits = [0] * 360
    for ch in text:
        bits.extend(int(x) for x in codes[ch])
    bits.extend([1] + [0]*360)  # flush final Varicode symbol + FEC
    coded = []
    shift = 0
    for bit in bits:
        shift = ((shift << 1) | bit) & 127
        coded.extend(((shift & 0x6d).bit_count() & 1,
                      (shift & 0x4f).bit_count() & 1))
    while len(coded) % 4:
        coded.append(0)
    state = [[[0]*4 for _ in range(4)] for _ in range(10)]
    w = ToneWriter(path)
    clock = 0.
    for pos in range(0, len(coded), 4):
        sym = coded[pos:pos+4]
        for depth in range(10):
            for row in range(4):
                state[depth][row] = state[depth][row][1:] + [sym[row]]
            sym = [state[depth][row][3-row] for row in range(4)]
        word = 0
        for bit in sym:
            word = (word << 1) | bit
        gray = word ^ (word >> 1)
        freq = 1500 + (gray - 7.5) * baud
        end = clock + RATE / baud
        w.emit_samples(round(end) - round(clock), freq)
        clock = end
    w.close()


def dominoex16(path):
    """Original 18-tone IFK+ DominoEX16 text waveform for offline RX.

    Test-only protocol generator, no transmitter/device access.
    Dictionary is the minimal published ASCII DominoEX varicode subset.
    """
    codes = {
        " ": (0,), "C": (3, 12), "Q": (6, 15),
        "T": (2, 14), "E": (3, 8), "S": (2, 15),
        "5": (5, 12), "9": (6, 14), "D": (3, 14),
        "K": (6, 10), "1": (4, 10), "A": (3, 9),
        "B": (4, 14), "\n": (2, 8, 10),
    }
    sequence = [0] * 25
    for c in "CQ TEST 599 DE K1ABC\n" * 3:
        sequence.extend(codes[c])
    sequence.extend([0] * 5)
    prev = 0
    phase_clock = 0.0
    baud = 8000 / 512
    w = ToneWriter(path)
    for nibble in sequence:
        prev = (prev + 2 + nibble) % 18
        freq = 1500 + (prev - 8.5) * baud
        end = phase_clock + RATE / baud
        w.emit_samples(round(end) - round(phase_clock), freq)
        phase_clock = end
    w.close()


def navtex(path, message="ZCZC AB01\nTEST NAVTEX MESSAGE\nNNNN"):
    """Independent NAVTEX SITOR-B with CCIR 476 and 5-slot FEC diversity."""
    letters = {
        "Z": 0x63, "C": 0x1d, "Q": 0x2e, " ": 0x5c, "A": 0x47,
        "B": 0x72, "T": 0x74, "E": 0x56, "S": 0x4b,
        "N": 0x59, "V": 0x3c, "X": 0x3a, "M": 0x39,
        "G": 0x35, "\n": 0x6c
    }
    figures = {"0": 0x2d, "1": 0x2e, "5": 0x74, "9": 0x71}
    words = [0x5a]  # LTRS
    shift = False
    for char in message:
        if char in figures:
            if not shift:
                words.append(0x36)
                shift = True
            words.append(figures[char])
        else:
            if shift:
                words.append(0x5a)
                shift = False
            words.append(letters[char])
    assert all(word.bit_count()==4 for word in words)
    channel = [0x0f, 0x66] * 8  # ALPHA/REP preamble
    for i in range(len(words)+2):
        channel.append(words[i] if i<len(words) else 0x0f)
        channel.append(words[i-2] if i>=2 else 0x66)
    w = ToneWriter(path)
    for code in channel:
        for bit in range(7):
            w.emit_samples(RATE // 100, 1615 if (code >> bit) & 1 else 1785)
    w.close()


def main():
    if len(sys.argv) != 2:
        sys.exit("usage: generate-modem-testdata.py OUTPUT_DIRECTORY")
    output = Path(sys.argv[1])
    output.mkdir(parents=True, exist_ok=True)
    wefax(output / "wefax-ioc576-120lpm-bars.wav")
    sstv(output / "sstv-martin-m1-bars.wav")
    dtmf(output / "multimon-dtmf-123hash.wav")
    rtty(output / "rtty-45-baudot-cq.wav")
    rtty(output / "rtty-45-baudot-cq-detuned+55hz.wav", offset_hz=55)
    feldhell(output / "feldhell-cq-test.wav")
    mfsk16(output / "mfsk16-cq-test-599.wav")
    mfsk16(output / "mfsk32-cq-test-599.wav", baud=31.25)
    mfsk16(output / "mfsk64-cq-test-599.wav", baud=62.5)
    navtex(output / "navtex-sitor-b-ab01.wav")
    navtex(output / "amtor-b-cq-test-599.wav", message="CQ TEST 599\n")
    dominoex16(output / "dominoex16-cq-test.wav")
    for item in sorted(output.glob("*.wav")):
        with wave.open(str(item), "rb") as f:
            assert f.getframerate() == RATE and f.getnchannels() == 1
            print(f"{item}: {f.getnframes()/RATE:.1f}s")


if __name__ == "__main__":
    main()
