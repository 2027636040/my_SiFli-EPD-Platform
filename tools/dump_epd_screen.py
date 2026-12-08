#!/usr/bin/env python3
"""One-click EPD push-buffer screenshot exporter via MSH `epd_dump`.

Reads the live 4-bit grayscale EPD push buffer (`mixed[]` in reference57) over
the device's debug serial console without writing to TF card or mutating display
state, verifies CRC32 integrity, reconstructs the portrait 684x1216 (or native
landscape 1216x684) grayscale image, and saves a lossless PNG.

CLI usage:
    python tools/dump_epd_screen.py --port COM4
    python tools/dump_epd_screen.py --port COM4 COM21 --wait
    python tools/dump_epd_screen.py --port COM4 -o screen.png --nibble low
    python tools/dump_epd_screen.py --port COM4 --both -o out_prefix

Library usage (reusing an already-open serial handle / LiveConsole):
    from dump_epd_screen import dump_epd_from_console, dump_epd_from_port
"""

from __future__ import annotations

import argparse
import base64
import datetime as dt
import re
import sys
import time
import zlib
from pathlib import Path
from typing import Iterable, Tuple

from PIL import Image

BEGIN_RE = re.compile(
    r"EPD_DUMP_BEGIN\s+w=(\d+)\s+h=(\d+)\s+nibble=(\w+)\s+fmt=(\S+)\s+raw=(\d+)\s+busy=(\d+)\s+pipe=(\d+)"
)
END_RE = re.compile(r"EPD_DUMP_END\s+enc=(\d+)\s+crc=([0-9a-fA-F]+)")
B64_LINE_RE = re.compile(r"^[A-Za-z0-9+/=]+$")


def _decode_packbits(data: bytes, expected_len: int) -> bytes:
    out = bytearray()
    i = 0
    n = len(data)
    while i < n:
        ctrl = data[i]
        i += 1
        if ctrl <= 127:
            count = ctrl + 1
            if i + count > n:
                raise ValueError(f"PackBits literal overrun at offset {i} (need {count}, have {n - i})")
            out.extend(data[i : i + count])
            i += count
        elif ctrl >= 129:
            count = 257 - ctrl
            if i >= n:
                raise ValueError(f"PackBits repeat missing value at offset {i}")
            out.extend(bytes([data[i]]) * count)
            i += 1
        # 128 is NOP
    if len(out) != expected_len:
        raise ValueError(f"Decoded raw length mismatch: got {len(out)}, expected {expected_len}")
    return bytes(out)


def decode_epd_dump_lines(lines: Iterable[str], portrait: bool = True) -> Tuple[Image.Image, dict]:
    """Decode lines captured from `epd_dump` into a Pillow L-mode image + metadata."""
    meta = None
    b64_chunks = []
    end_enc = None
    end_crc = None

    for raw_line in lines:
        line = raw_line.strip()
        if not line:
            continue
        if meta is None:
            m = BEGIN_RE.search(line)
            if m:
                meta = {
                    "width": int(m.group(1)),
                    "height": int(m.group(2)),
                    "nibble": m.group(3),
                    "fmt": m.group(4),
                    "raw_len": int(m.group(5)),
                    "busy": int(m.group(6)),
                    "pipe": int(m.group(7)),
                }
            continue
        m_end = END_RE.search(line)
        if m_end:
            end_enc = int(m_end.group(1))
            end_crc = int(m_end.group(2), 16)
            break
        # Tolerate interleaved asynchronous log lines on UART by keeping only pure Base64 lines.
        if len(line) >= 4 and len(line) % 4 == 0 and B64_LINE_RE.match(line):
            b64_chunks.append(line)

    if meta is None:
        raise RuntimeError("Missing EPD_DUMP_BEGIN marker in device output")
    if end_enc is None or end_crc is None:
        raise RuntimeError("Missing EPD_DUMP_END marker in device output (truncated transfer)")
    if meta["fmt"] != "gray4_packbits":
        raise ValueError(f"Unsupported epd_dump format: {meta['fmt']}")

    enc_bytes = base64.b64decode("".join(b64_chunks))
    if len(enc_bytes) != end_enc:
        raise ValueError(
            f"Encoded byte count mismatch: got {len(enc_bytes)}, device reported {end_enc} "
            "(possible UART drop or interleaved log collision)"
        )

    raw_packed = _decode_packbits(enc_bytes, meta["raw_len"])
    actual_crc = zlib.crc32(raw_packed) & 0xFFFFFFFF
    if actual_crc != end_crc:
        raise ValueError(f"CRC32 mismatch: decoded={actual_crc:08x}, device={end_crc:08x}")

    w, h = meta["width"], meta["height"]
    if len(raw_packed) * 2 != w * h:
        raise ValueError(f"Pixel count mismatch: {len(raw_packed) * 2} vs {w}*{h}")

    # Unpack 2 x 4-bit pixels per byte -> 8-bit grayscale (0..15 -> 0..255 via * 17).
    lut_hi = bytes(((b >> 4) & 0x0F) * 17 for b in range(256))
    lut_lo = bytes((b & 0x0F) * 17 for b in range(256))
    pixels = bytearray(w * h)
    pixels[0::2] = raw_packed.translate(lut_hi)
    pixels[1::2] = raw_packed.translate(lut_lo)

    img = Image.frombytes("L", (w, h), bytes(pixels))
    if portrait:
        # Firmware stores portrait (x, y) at native (native_x = y, native_y = 683 - x),
        # so native 1216x684 rotated 90 degrees clockwise reproduces upright 684x1216 portrait.
        img = img.transpose(Image.Transpose.ROTATE_270)

    meta["enc_bytes"] = end_enc
    meta["crc32"] = f"{actual_crc:08x}"
    meta["ratio"] = round(len(enc_bytes) / max(1, len(raw_packed)), 4)
    meta["out_size"] = list(img.size)
    return img, meta


def dump_epd_from_console(
    console,
    out_path: str | Path,
    nibble: str = "low",
    wait_idle: bool = False,
    portrait: bool = True,
    timeout: float = 15.0,
) -> dict:
    """Capture EPD buffer using an existing serial helper exposing `cmd(str, timeout=...)`."""
    cmd = f"epd_dump {nibble}" + (" wait" if wait_idle else "")
    t0 = time.monotonic()
    raw_out = console.cmd(cmd, timeout=timeout)
    elapsed_ms = int((time.monotonic() - t0) * 1000)
    lines = raw_out.splitlines() if isinstance(raw_out, str) else list(raw_out)
    img, meta = decode_epd_dump_lines(lines, portrait=portrait)
    out_file = Path(out_path)
    out_file.parent.mkdir(parents=True, exist_ok=True)
    img.save(out_file, format="PNG", optimize=True)
    meta["elapsed_ms"] = elapsed_ms
    meta["path"] = str(out_file)
    return meta


def dump_epd_from_port(
    port: str,
    out_path: str | Path,
    baud: int = 1000000,
    nibble: str = "low",
    wait_idle: bool = False,
    portrait: bool = True,
    timeout: float = 15.0,
) -> dict:
    """Open serial port directly, run `epd_dump`, and write PNG."""
    import serial

    ser = serial.Serial()
    ser.port = port
    ser.baudrate = baud
    ser.timeout = 0.2
    ser.dtr = False
    ser.rts = False
    ser.open()
    try:
        # Drain stale buffered UART noise and wake prompt
        ser.reset_input_buffer()
        ser.write(b"\r\n")
        ser.flush()
        time.sleep(0.12)
        ser.read(ser.in_waiting or 1)

        cmd = f"epd_dump {nibble}" + (" wait" if wait_idle else "")
        t0 = time.monotonic()
        ser.write((cmd + "\r\n").encode("ascii"))
        ser.flush()

        buf = bytearray()
        lines = []
        deadline = time.monotonic() + timeout
        found_end = False
        while time.monotonic() < deadline:
            chunk = ser.read(ser.in_waiting or 256)
            if chunk:
                buf.extend(chunk)
                while b"\n" in buf:
                    raw_line, _, rest = buf.partition(b"\n")
                    buf = bytearray(rest)
                    text = raw_line.decode("utf-8", errors="ignore").rstrip("\r")
                    lines.append(text)
                    if "EPD_DUMP_END " in text:
                        found_end = True
                        break
                if found_end:
                    break
        elapsed_ms = int((time.monotonic() - t0) * 1000)
        if not found_end:
            tail = "\n".join(lines[-8:])
            raise TimeoutError(f"{port}: timed out waiting for EPD_DUMP_END ({elapsed_ms} ms). Tail:\n{tail}")

        img, meta = decode_epd_dump_lines(lines, portrait=portrait)
        out_file = Path(out_path)
        out_file.parent.mkdir(parents=True, exist_ok=True)
        img.save(out_file, format="PNG", optimize=True)
        meta["port"] = port
        meta["elapsed_ms"] = elapsed_ms
        meta["path"] = str(out_file)
        return meta
    finally:
        ser.close()


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="One-click EPD push-buffer screenshot dumper.")
    parser.add_argument("--port", nargs="+", required=True, help="Serial port(s), e.g. COM4 or COM4 COM21")
    parser.add_argument("--baud", type=int, default=1000000, help="Console baud rate (default: 1000000)")
    parser.add_argument("-o", "--out", help="Output PNG path (single port) or directory/prefix")
    parser.add_argument("--nibble", choices=["low", "high"], default="low", help="low=desired buffer (default), high=settled buffer")
    parser.add_argument("--both", action="store_true", help="Dump both low and high nibbles")
    parser.add_argument("--wait", action="store_true", help="Wait for panel scan idle before capturing")
    parser.add_argument("--landscape", action="store_true", help="Save native 1216x684 instead of portrait 684x1216")
    parser.add_argument("--timeout", type=float, default=15.0, help="Capture timeout in seconds")
    args = parser.parse_args(argv)

    ts = dt.datetime.now().strftime("%Y%m%d_%H%M%S")
    nibbles = ["low", "high"] if args.both else [args.nibble]
    portrait = not args.landscape
    multi = len(args.port) > 1 or len(nibbles) > 1

    for port in args.port:
        for nib in nibbles:
            if args.out:
                out_p = Path(args.out)
                if multi:
                    if out_p.suffix.lower() == ".png":
                        out_file = out_p.with_name(f"{out_p.stem}_{port}_{nib}.png")
                    else:
                        out_file = out_p / f"epd_{port}_{nib}_{ts}.png"
                else:
                    out_file = out_p
            else:
                out_file = Path("outputs") / "screenshots" / f"epd_{port}_{nib}_{ts}.png"

            meta = dump_epd_from_port(
                port=port,
                out_path=out_file,
                baud=args.baud,
                nibble=nib,
                wait_idle=args.wait,
                portrait=portrait,
                timeout=args.timeout,
            )
            print(
                f"[{port}] saved {meta['path']} ({meta['out_size'][0]}x{meta['out_size'][1]}, "
                f"nibble={meta['nibble']}, busy={meta['busy']}, pipe={meta['pipe']}, "
                f"enc={meta['enc_bytes']}B/{meta['raw_len']}B ({meta['ratio']*100:.1f}%), "
                f"crc={meta['crc32']}, {meta['elapsed_ms']} ms)"
            )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
