# SPDX-License-Identifier: Apache-2.0
"""Build a TF-card DFU ZIP from selected SF32LB57 EPD firmware images."""

import argparse
import base64
import hashlib
import json
import os
from pathlib import Path
import tempfile
import zipfile

BOARD = "sf32lb57-epd-gyd7n6"
LAYOUT = "epd57-tf-dfu-font-v2"
ROOT = Path(__file__).resolve().parents[1]
BOARD_PROJECT = ROOT / "project" / f"{BOARD}_hcpu"
DEFAULT_BUILD = BOARD_PROJECT.with_name(f"build_{BOARD_PROJECT.name}")
DEFAULT_WAVEFORM = ROOT / "src/boards/epd_e0470a03_57x/waveform/epd_waveform.bin"
ERASE_SIZE = 4096
ZIP_LIMIT = 16 * 1024 * 1024

# The insertion order is also the Flash write order (dfu then ftab ALWAYS last).
TARGETS = {
    "main": ("HCPU_FLASH_CODE", "ER_IROM1.bin", "main.bin/ER_IROM1.bin"),
    "resources": ("BUILTIN_RESOURCE", "ER_IROM2.bin", "main.bin/ER_IROM2.bin"),
    "acpu": ("DFU_ACPU_FLASH", "acpu.bin", "acpu/acpu.bin"),
    "waveform": ("CUSTOM_EPD_WAVE_TABLE", "waveform.bin", DEFAULT_WAVEFORM),
    "dfu": ("DFU_LOADER", "dfu.bin", "dfu/dfu.bin"),
    "ftab": (None, "ftab.bin", "ftab/ftab.bin"),
}
FTAB_ADDRESS = 0x12000000
FTAB_CAPACITY = 0x00020000


def ptab_number(value):
    if isinstance(value, str):
        return int(value, 0)
    if type(value) is int:
        return value
    raise ValueError(f"Invalid partition number {value!r}")


def read_targets(ptab):
    regions = json.loads(ptab.read_text(encoding="utf-8"))
    if (not isinstance(regions, list) or {"version": "2"} not in regions
            or any(not isinstance(bank, dict) for bank in regions)):
        raise ValueError("Expected a version 2 partition table")
    flash, = [bank for bank in regions if bank.get("mem") == "flash2"]
    base = ptab_number(flash["base"])
    partitions = {}
    for target, (tag, _, _) in TARGETS.items():
        if tag is None:
            # Flash table lives at flash2 base (0x12000000, max 128 KiB).
            address, size = base, FTAB_CAPACITY
        else:
            matching = [region for region in flash["regions"] if tag in region.get("tags", [])]
            if len(matching) != 1:
                raise ValueError(f"Expected one flash2 partition tagged {tag}")
            offset = ptab_number(matching[0]["offset"])
            size = ptab_number(matching[0]["max_size"])
            if target == "dfu":
                # Reserve the final two 4 KiB sectors for DFU state/request journals.
                size -= 2 * ERASE_SIZE
            address = base + offset
            if (base < 0 or offset < 0 or size <= 0 or address + size > 2**32
                    or address % ERASE_SIZE or size % ERASE_SIZE):
                raise ValueError(f"Invalid erase-aligned partition for {target}")
        for prior_address, prior_size in partitions.values():
            if address < prior_address + prior_size and prior_address < address + size:
                raise ValueError(f"Overlapping partition for {target}")
        partitions[target] = (address, size)
    return partitions


def add_image(archive, target, path, partition):
    address, capacity = partition
    name = f"images/{TARGETS[target][1]}"
    with path.open("rb") as source:
        initial = os.fstat(source.fileno())
        if not 0 < initial.st_size <= min(capacity, ZIP_LIMIT):
            raise ValueError(f"{target} image has {initial.st_size} bytes; capacity is {capacity}")
        remaining = initial.st_size
        with archive.open(name, "w") as entry:
            while remaining:
                block = source.read(min(remaining, 64 * 1024))
                if not block:
                    raise ValueError(f"Image changed while packaging: {path}")
                entry.write(block)
                remaining -= len(block)
        if source.read(1) or os.fstat(source.fileno()).st_mtime_ns != initial.st_mtime_ns:
            raise ValueError(f"Image changed while packaging: {path}")

    info = archive.getinfo(name)
    return {"target": target, "file": name, "address": address,
            "size": info.file_size, "crc32": info.CRC}


_ED25519_P = (1 << 255) - 19
_ED25519_L = (1 << 252) + 27742317777372353535851937790883648493
_ED25519_D = (-121665 * pow(121666, -1, _ED25519_P)) % _ED25519_P
_ED25519_GY = (4 * pow(5, -1, _ED25519_P)) % _ED25519_P
_ED25519_GX = 15112221349535400772501151409588531511454012693041857206046113283949847762202
_ED25519_B = (_ED25519_GX, _ED25519_GY, 1, (_ED25519_GX * _ED25519_GY) % _ED25519_P)
_ED25519_PKCS8_PREFIX = bytes.fromhex("302e020100300506032b657004220420")


def _ed_add(p1, p2):
    x1, y1, z1, t1 = p1
    x2, y2, z2, t2 = p2
    p = _ED25519_P
    a = ((y1 - x1) * (y2 - x2)) % p
    b = ((y1 + x1) * (y2 + x2)) % p
    c = (2 * t1 * t2 * _ED25519_D) % p
    d = (2 * z1 * z2) % p
    e, f, g, h = (b - a) % p, (d - c) % p, (d + c) % p, (b + a) % p
    return ((e * f) % p, (g * h) % p, (f * g) % p, (e * h) % p)


def _ed_scalarmult(point, scalar):
    acc = (0, 1, 1, 0)
    cur = point
    while scalar > 0:
        if scalar & 1:
            acc = _ed_add(acc, cur)
        cur = _ed_add(cur, cur)
        scalar >>= 1
    return acc


def _ed_encode_point(point):
    x, y, z, _ = point
    inv_z = pow(z, -1, _ED25519_P)
    x = (x * inv_z) % _ED25519_P
    y = (y * inv_z) % _ED25519_P
    out = bytearray(y.to_bytes(32, "little"))
    out[31] |= (x & 1) << 7
    return bytes(out)


def _ed_clamp(digest_first_32: bytes) -> int:
    a = bytearray(digest_first_32)
    a[0] &= 248
    a[31] = (a[31] & 63) | 64
    return int.from_bytes(a, "little")


def ed25519_public_key(seed: bytes) -> bytes:
    if len(seed) != 32:
        raise ValueError("Ed25519 seed must be 32 bytes")
    h = hashlib.sha512(seed).digest()
    return _ed_encode_point(_ed_scalarmult(_ED25519_B, _ed_clamp(h[:32])))


def ed25519_sign_seed(seed: bytes, message: bytes) -> bytes:
    if len(seed) != 32:
        raise ValueError("Ed25519 seed must be 32 bytes")
    h = hashlib.sha512(seed).digest()
    a = _ed_clamp(h[:32])
    pub = _ed_encode_point(_ed_scalarmult(_ED25519_B, a))
    r = int.from_bytes(hashlib.sha512(h[32:] + message).digest(), "little") % _ED25519_L
    r_enc = _ed_encode_point(_ed_scalarmult(_ED25519_B, r))
    k = int.from_bytes(hashlib.sha512(r_enc + pub + message).digest(), "little") % _ED25519_L
    s = (r + k * a) % _ED25519_L
    return r_enc + s.to_bytes(32, "little")


def ed25519_encode_pkcs8_pem(seed: bytes) -> bytes:
    if len(seed) != 32:
        raise ValueError("Ed25519 seed must be 32 bytes")
    b64 = base64.b64encode(_ED25519_PKCS8_PREFIX + seed).decode("ascii")
    return f"-----BEGIN PRIVATE KEY-----\n{b64}\n-----END PRIVATE KEY-----\n".encode("ascii")


def _ed25519_seed_from_pem(pem_bytes: bytes) -> bytes:
    lines = [ln.strip() for ln in pem_bytes.decode("ascii").splitlines()
             if ln.strip() and not ln.strip().startswith("-----")]
    der = base64.b64decode("".join(lines))
    if len(der) == 48 and der[:16] == _ED25519_PKCS8_PREFIX:
        return der[16:]
    # Support PKCS#8 v2 PEMs carrying an optional publicKey field after the 32-byte seed.
    marker = bytes.fromhex("06032b657004220420")
    pos = der.find(marker)
    if pos != -1 and pos + len(marker) + 32 <= len(der):
        return der[pos + len(marker):pos + len(marker) + 32]
    raise ValueError("sign-key must be an unencrypted Ed25519 PKCS#8 private key PEM")


def sign_ed25519(priv_pem_path: Path, message: bytes) -> bytes:
    pem_bytes = priv_pem_path.read_bytes()
    try:
        from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
        from cryptography.hazmat.primitives.serialization import load_pem_private_key
    except ImportError:
        return ed25519_sign_seed(_ed25519_seed_from_pem(pem_bytes), message)
    key = load_pem_private_key(pem_bytes, password=None)
    if not isinstance(key, Ed25519PrivateKey):
        raise ValueError("sign-key must be an Ed25519 private key PEM")
    return key.sign(message)


def package_dfu(output, ptab, images, *, store=False, sign_key=None, migrate_flash_config=False):
    if not images or images.keys() - TARGETS.keys():
        raise ValueError("Select at least one supported upgrade target")
    if output.resolve() in {path.resolve() for path in (ptab, *images.values())}:
        raise ValueError("The output path must differ from the partition table and inputs")

    partitions = read_targets(ptab)
    manifest = {"format_version": 1, "board": BOARD, "layout": LAYOUT}
    if migrate_flash_config:
        manifest["migrate_flash_config"] = True
    compression = zipfile.ZIP_STORED if store else zipfile.ZIP_DEFLATED
    temp_path = None
    try:
        with tempfile.NamedTemporaryFile(dir=output.parent, prefix=f".{output.name}.",
                                         suffix=".tmp", delete=False) as temp:
            temp_path = Path(temp.name)
            with zipfile.ZipFile(temp, "w", compression=compression, allowZip64=False) as archive:
                manifest["images"] = [
                    add_image(archive, target, images[target], partitions[target])
                    for target in TARGETS if target in images
                ]
                manifest_bytes = json.dumps(manifest, separators=(",", ":")).encode("utf-8")
                archive.writestr("manifest.json", manifest_bytes)
                if sign_key is not None:
                    sig = sign_ed25519(Path(sign_key), manifest_bytes)
                    archive.writestr("manifest.sig", sig)
            if temp.tell() > ZIP_LIMIT:
                raise ValueError(f"ZIP exceeds {ZIP_LIMIT} bytes")
        temp_path.replace(output)
    finally:
        if temp_path is not None:
            temp_path.unlink(missing_ok=True)
    return manifest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-o", "--output", type=Path, required=True, help="Output ZIP path")
    parser.add_argument("--ptab", type=Path, default=BOARD_PROJECT / "ptab.json",
                        help="Project partition table")
    parser.add_argument("--build-dir", type=Path, default=DEFAULT_BUILD,
                        help="Directory containing the main, resources and ACPU binaries")
    parser.add_argument("--store", action="store_true", help="Store entries without compression")
    parser.add_argument("--all", action="store_true", help="Include classic four targets (main/resources/acpu/waveform)")
    parser.add_argument("--sign-key", type=Path, default=None, help="Ed25519 private key PEM to sign manifest.json")
    parser.add_argument("--migrate-flash-config", action="store_true", help="Mark manifest for flash config backup/restore")
    for target, (_, filename, _) in TARGETS.items():
        parser.add_argument(f"--{target}", type=Path, metavar="BIN", nargs="?", const=True,
                            help=f"Include {filename}; omit BIN to use the project artifact")
    args = parser.parse_args()

    images = {}
    classic_targets = {"main", "resources", "acpu", "waveform"}
    for target, (_, _, default) in TARGETS.items():
        value = getattr(args, target)
        if value is True or (args.all and value is None and target in classic_targets):
            value = args.build_dir / default
        if value is not None:
            images[target] = value

    try:
        manifest = package_dfu(args.output, args.ptab, images, store=args.store,
                               sign_key=args.sign_key, migrate_flash_config=args.migrate_flash_config)
    except (OSError, TypeError, ValueError, KeyError, zipfile.LargeZipFile) as exc:
        parser.error(str(exc))
    for image in manifest["images"]:
        print(f"{image['target']:9} 0x{image['address']:08X} {image['size']:8} bytes  "
              f"CRC32 {image['crc32']:08X}")
    print(args.output)


if __name__ == "__main__":
    main()
