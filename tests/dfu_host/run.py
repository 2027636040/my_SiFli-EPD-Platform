# SPDX-License-Identifier: Apache-2.0
"""Direct-compile host tests for project/dfu (package + records + inflate) and tools/package_dfu.py."""
import importlib.util
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import zipfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / "tools"))

import package_dfu

PTAB = ROOT / "project/sf32lb57-epd-gyd7n6_hcpu/ptab.json"


def generate_ptab_header(build_dir: Path):
    regions = json.loads(PTAB.read_text(encoding="utf-8"))
    flash = next(bank for bank in regions if isinstance(bank, dict) and bank.get("mem") == "flash2")
    base = package_dfu.ptab_number(flash["base"])
    lines = ["#pragma once", "#include <stdint.h>"]
    for tag in ("HCPU_FLASH_CODE", "BUILTIN_RESOURCE", "DFU_ACPU_FLASH",
                "CUSTOM_EPD_WAVE_TABLE", "DFU_LOADER"):
        matches = [r for r in flash["regions"] if tag in r.get("tags", [])]
        assert len(matches) == 1, tag
        addr = base + package_dfu.ptab_number(matches[0]["offset"])
        size = package_dfu.ptab_number(matches[0]["max_size"])
        lines.append(f"#define {tag}_START_ADDR 0x{addr:08X}u")
        lines.append(f"#define {tag}_SIZE 0x{size:08X}u")
    (build_dir / "ptab.h").write_text("\n".join(lines) + "\n", encoding="utf-8")


def compile_host(build_dir: Path):
    spec = importlib.util.spec_from_file_location("compiler", ROOT / "tests/reader_prefetch/cache_run.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    cc, env = mod.compiler_environment(os.environ.get("CC"))

    generate_ptab_header(build_dir)
    exe = build_dir / ("dfu_host.exe" if os.name == "nt" else "dfu_host")
    includes = [build_dir, HERE, ROOT / "project/dfu", ROOT / "src/thirdparty/ed25519"]
    sources = [
        HERE / "host.c",
        ROOT / "project/dfu/dfu_package.c",
        ROOT / "project/dfu/dfu_records.c",
        ROOT / "project/dfu/dfu_zip_inflate.c",
        ROOT / "src/thirdparty/ed25519/ed25519_verify.c",
    ]
    if Path(cc).stem.lower() == "cl":
        cmd = [
            cc, "/nologo", "/std:c11", "/utf-8", "/W3", "/WX", "/wd4244", "/wd4267",
            "/Od", "/RTC1", "/D_CRT_SECURE_NO_WARNINGS",
            *(f"/I{p}" for p in includes), *map(str, sources), f"/Fe:{exe}",
        ]
    else:
        cmd = [
            cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
            "-fno-omit-frame-pointer",
            *(f"-I{p}" for p in includes), *map(str, sources), "-o", str(exe),
        ]
    subprocess.run(cmd, cwd=build_dir, env=env, check=True, timeout=90)
    return exe, env


def run_host(exe, env, *args):
    out = subprocess.check_output([str(exe), *map(str, args)], env=env, text=True, timeout=30).strip()
    lines = out.splitlines()
    head = dict(part.split("=", 1) for part in lines[0].split() if "=" in part) if lines else {}
    return head, lines


def write_mutated_zip(src_zip: Path, dst_zip: Path, mutate_manifest=None, corrupt_entry=None):
    with zipfile.ZipFile(src_zip, "r") as zin, zipfile.ZipFile(dst_zip, "w", compression=zipfile.ZIP_DEFLATED) as zout:
        for info in zin.infolist():
            data = zin.read(info.filename)
            if info.filename == "manifest.json" and mutate_manifest is not None:
                obj = json.loads(data.decode("utf-8"))
                obj = mutate_manifest(obj)
                data = json.dumps(obj, separators=(",", ":")).encode("utf-8") if isinstance(obj, dict) else obj
            if corrupt_entry == info.filename:
                ba = bytearray(data)
                ba[len(ba) // 2] ^= 0xFF
                data = bytes(ba)
            zout.writestr(info.filename, data)


def main():
    with tempfile.TemporaryDirectory(prefix="dfu-host-") as tmp:
        work = Path(tmp)
        build = work / "build"
        build.mkdir()
        tf = work / "tf"
        tf.mkdir()

        exe, env = compile_host(build)

        # 1. Records & flash state machine tests
        subprocess.run([str(exe), "records"], env=env, check=True, timeout=30)

        # 2. Generate valid 4-target DFU ZIP with real tools/package_dfu.py + real ptab.json
        bins = work / "bins"
        bins.mkdir()
        payloads = {
            "main": (b"MAIN-PAYLOAD-" * 600) + bytes(range(256)),
            "resources": (b"RES-BLOB-" * 400),
            "acpu": (b"ACPU-CODE-" * 300),
            "waveform": (b"WAVE-LUT-" * 200),
        }
        paths = {}
        for target, data in payloads.items():
            p = bins / f"{target}.bin"
            p.write_bytes(data)
            paths[target] = p

        valid_zip = tf / "valid_deflate.zip"
        manifest = package_dfu.package_dfu(valid_zip, PTAB, paths, store=False)
        assert len(manifest["images"]) == 4

        valid_stored = tf / "valid_store.zip"
        package_dfu.package_dfu(valid_stored, PTAB, {"main": paths["main"], "acpu": paths["acpu"]}, store=True)

        # Open & prepare deflated 4-target package and verify byte-exact staging
        head, _ = run_host(exe, env, "open", tf, "0:/valid_deflate.zip")
        assert int(head["rc"]) == 0 and int(head["count"]) == 4, head
        assert int(head["total"]) == sum(len(v) for v in payloads.values()), head

        head, _ = run_host(exe, env, "prepare", tf, "0:/valid_deflate.zip")
        assert int(head["rc"]) == 0 and int(head["count"]) == 4, head
        stage_dir = tf / "EPDDFU"
        assert (stage_dir / "MAIN.BIN").read_bytes() == payloads["main"]
        assert (stage_dir / "RES.BIN").read_bytes() == payloads["resources"]
        assert (stage_dir / "ACPU.BIN").read_bytes() == payloads["acpu"]
        assert (stage_dir / "WAVE.BIN").read_bytes() == payloads["waveform"]
        run_host(exe, env, "cleanup", tf, "0:/valid_deflate.zip")
        assert not any((stage_dir / f).exists() for f in ("MAIN.BIN", "RES.BIN", "ACPU.BIN", "WAVE.BIN"))

        # Stored (uncompressed) package also prepares cleanly
        head, _ = run_host(exe, env, "prepare", tf, "0:/valid_store.zip")
        assert int(head["rc"]) == 0 and int(head["count"]) == 2, head
        assert (stage_dir / "MAIN.BIN").read_bytes() == payloads["main"]
        assert (stage_dir / "ACPU.BIN").read_bytes() == payloads["acpu"]
        run_host(exe, env, "cleanup", tf, "0:/valid_store.zip")
        print("PASS dfu_package valid deflate & store roundtrip (Python package_dfu <-> C bootloader parity)")

        # 3. Negative cases: wrong board, wrong layout, wrong address, CRC mismatch, no space, invalid path
        wrong_board = tf / "wrong_board.zip"
        write_mutated_zip(valid_zip, wrong_board, mutate_manifest=lambda m: {**m, "board": "sf32lb52-other"})
        head, _ = run_host(exe, env, "open", tf, "0:/wrong_board.zip")
        assert int(head["rc"]) == -5, head  # DFU_PACKAGE_LAYOUT_MISMATCH

        wrong_layout = tf / "wrong_layout.zip"
        write_mutated_zip(valid_zip, wrong_layout, mutate_manifest=lambda m: {**m, "layout": "legacy-v1"})
        head, _ = run_host(exe, env, "open", tf, "0:/wrong_layout.zip")
        assert int(head["rc"]) == -5, head  # DFU_PACKAGE_LAYOUT_MISMATCH

        wrong_addr = tf / "wrong_addr.zip"
        def shift_addr(m):
            m["images"][0]["address"] += 4096
            return m
        write_mutated_zip(valid_zip, wrong_addr, mutate_manifest=shift_addr)
        head, _ = run_host(exe, env, "open", tf, "0:/wrong_addr.zip")
        assert int(head["rc"]) == -6, head  # DFU_PACKAGE_RANGE

        bad_crc = tf / "bad_crc.zip"
        write_mutated_zip(valid_zip, bad_crc, corrupt_entry="images/ER_IROM1.bin")
        head, _ = run_host(exe, env, "prepare", tf, "0:/bad_crc.zip")
        assert int(head["rc"]) == -7, head  # DFU_PACKAGE_CRC
        assert not (stage_dir / "MAIN.BIN").exists()  # failed prepare must clean staging

        # Corrupted raw deflate bytes inside archive (bitflip compressed payload)
        bad_deflate = tf / "bad_deflate.zip"
        raw = bytearray(valid_zip.read_bytes())
        # Flip bytes inside the first entry's compressed payload (right after 30-byte LFH + filename)
        name_len = struct.unpack_from("<H", raw, 26)[0]
        extra_len = struct.unpack_from("<H", raw, 28)[0]
        payload_off = 30 + name_len + extra_len
        for idx in range(payload_off + 8, payload_off + 24):
            raw[idx] ^= 0xA5
        bad_deflate.write_bytes(bytes(raw))
        head, _ = run_host(exe, env, "prepare", tf, "0:/bad_deflate.zip")
        assert int(head["rc"]) in (-3, -7), head  # DFU_PACKAGE_ZIP or DFU_PACKAGE_CRC
        assert not (stage_dir / "MAIN.BIN").exists()

        # Insufficient TF card free space
        head, _ = run_host(exe, env, "nospace", tf, "0:/valid_deflate.zip")
        assert int(head["rc"]) == -8, head  # DFU_PACKAGE_NO_SPACE

        # Invalid path / traversal rejected
        head, _ = run_host(exe, env, "open", tf, "0:/../valid_deflate.zip")
        assert int(head["rc"]) == -1, head  # DFU_PACKAGE_INVALID

        # Python packager negative check: empty images & overlapping ptab
        try:
            package_dfu.package_dfu(work / "empty.zip", PTAB, {})
            raise AssertionError("Expected empty images to fail")
        except ValueError:
            pass

        bad_ptab = work / "overlap_ptab.json"
        regions = json.loads(PTAB.read_text(encoding="utf-8"))
        flash = next(b for b in regions if isinstance(b, dict) and b.get("mem") == "flash2")
        flash["regions"][1]["offset"] = flash["regions"][0]["offset"]
        bad_ptab.write_text(json.dumps(regions), encoding="utf-8")
        try:
            package_dfu.read_targets(bad_ptab)
            raise AssertionError("Expected overlapping ptab to fail")
        except ValueError as err:
            assert "Overlapping" in str(err), err

        print("PASS dfu_package negative controls (board/layout/range/CRC/corrupt-deflate/no-space/path/ptab)")

        # 4. Ed25519 signed one-step RAM DFU (including dfu + ftab last + dynamic address + tamper rejection)
        from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
        from cryptography.hazmat.primitives.serialization import Encoding, NoEncryption, PrivateFormat, PublicFormat

        priv = Ed25519PrivateKey.generate()
        pub_hex = priv.public_key().public_bytes(Encoding.Raw, PublicFormat.Raw).hex()
        priv_pem = work / "ota_priv.pem"
        priv_pem.write_bytes(priv.private_bytes(Encoding.PEM, PrivateFormat.PKCS8, NoEncryption()))

        dfu_bin = bins / "dfu.bin"
        ftab_bin = bins / "ftab.bin"
        dfu_bin.write_bytes(b"DFU-LOADER-" * 200)
        ftab_bin.write_bytes(b"FTAB-TABLE-" * 100)

        # Unsigned ftab/dfu MUST be rejected (-9 DFU_PACKAGE_SIGNATURE)
        unsigned_ftab = tf / "unsigned_ftab.zip"
        package_dfu.package_dfu(unsigned_ftab, PTAB, {"main": paths["main"], "dfu": dfu_bin, "ftab": ftab_bin})
        head, _ = run_host(exe, env, "open", tf, "0:/unsigned_ftab.zip", pub_hex)
        assert int(head["rc"]) == -9, head

        # Signed 6-target package succeeds, stages cleanly, and orders ftab LAST (target=5)
        signed_all = tf / "signed_all.zip"
        package_dfu.package_dfu(
            signed_all, PTAB,
            {**paths, "dfu": dfu_bin, "ftab": ftab_bin},
            sign_key=priv_pem,
            migrate_flash_config=True,
        )
        head, lines = run_host(exe, env, "open", tf, "0:/signed_all.zip", pub_hex)
        assert int(head["rc"]) == 0 and int(head["count"]) == 6, (head, lines)
        assert int(head["signed"]) == 1 and int(head["migrate"]) == 1, head
        assert "target=4" in lines[-2] and "target=5" in lines[-1], lines  # dfu then ftab LAST

        head, _ = run_host(exe, env, "prepare", tf, "0:/signed_all.zip", pub_hex)
        assert int(head["rc"]) == 0 and int(head["count"]) == 6, head
        assert (stage_dir / "DFU.BIN").read_bytes() == dfu_bin.read_bytes()
        assert (stage_dir / "FTAB.BIN").read_bytes() == ftab_bin.read_bytes()
        run_host(exe, env, "cleanup", tf, "0:/signed_all.zip")

        # Tampering 1 byte in manifest.json MUST fail Ed25519 signature verification (-9)
        tampered = tf / "tampered_sig.zip"
        write_mutated_zip(signed_all, tampered, mutate_manifest=lambda m: {**m, "layout": "tampered-layout"})
        head, _ = run_host(exe, env, "open", tf, "0:/tampered_sig.zip", pub_hex)
        assert int(head["rc"]) == -9, head

        # Signed dynamic target address shift (e.g. moving resources +4 KiB) succeeds with valid sig
        dyn_zip = tf / "signed_dyn.zip"
        with zipfile.ZipFile(signed_all, "r") as zin, zipfile.ZipFile(dyn_zip, "w", compression=zipfile.ZIP_DEFLATED) as zout:
            m_obj = json.loads(zin.read("manifest.json").decode("utf-8"))
            # Move resources to an unused sector within Flash2 that doesn't overlap anything
            m_obj["images"] = [img for img in m_obj["images"] if img["target"] in ("main", "ftab")]
            m_obj["images"][0]["address"] = 0x12030000
            m_obj["layout"] = "epd57-layout-v3"
            m_bytes = json.dumps(m_obj, separators=(",", ":")).encode("utf-8")
            for info in zin.infolist():
                if info.filename in ("manifest.json", "manifest.sig"):
                    continue
                if info.filename in ("images/ER_IROM1.bin", "images/ftab.bin"):
                    zout.writestr(info.filename, zin.read(info.filename))
            zout.writestr("manifest.json", m_bytes)
            zout.writestr("manifest.sig", priv.sign(m_bytes))
        head, lines = run_host(exe, env, "open", tf, "0:/signed_dyn.zip", pub_hex)
        assert int(head["rc"]) == 0 and int(head["count"]) == 2 and "addr=0x12030000" in lines[1], (head, lines)
        print("PASS dfu_package Ed25519 signed 1-step DFU (dfu+ftab last, dynamic address, tamper rejection)")


if __name__ == "__main__":
    main()
