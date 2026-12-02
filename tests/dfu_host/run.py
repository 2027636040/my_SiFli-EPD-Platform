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
    includes = [build_dir, HERE, ROOT / "project/dfu"]
    sources = [
        HERE / "host.c",
        ROOT / "project/dfu/dfu_package.c",
        ROOT / "project/dfu/dfu_records.c",
        ROOT / "project/dfu/dfu_zip_inflate.c",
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


if __name__ == "__main__":
    main()
